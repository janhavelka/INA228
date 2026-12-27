# Fix INA228 calibration range checks and preserve observed accumulator overflows

Implement both changes in this repository in one session. Carry them through
tests, documentation, independent review, commits, pushes and final CI. Start
from the current branch. The [reviewed audit](../functional-audit-2026-12-25.md)
at `4199ffd` explains the evidence. Finding 1 is a confirmed bug. For finding 2,
adopt the stronger per-channel validity rule specified below. The previous API
only promised to report overflow when observed.

## Start with the repository and assign reviewers

1. Read `AGENTS.md`, any applicable nested instructions, `CONTRIBUTING.md`,
   `.github/workflows/ci.yml`, `platformio.ini` and the relevant contract checks
   before editing. Follow the repository's agent workflow. Fetch, inspect the
   branch, upstream, worktree and index, fast-forward only when safe, and record
   the starting SHA. Preserve unrelated work, including staged hunks. Stay on
   this branch. Never stash, discard, force-push or create extra worktrees.
2. **Spawn two read-only subagents in parallel.** Give them this prompt and
   the same baseline. Have each trace current code and tests, try to disprove
   the reported behavior, and return concrete failure cases, file and symbol
   references, and a proposed test plan.
   - The calibration reviewer independently derives register capacity, checks
     both ranges and rounding directions, and traces binding and range changes.
   - The accumulator reviewer traces every diagnostic capture, destructive
     read, epoch transition, reset failure and acknowledgement path.
3. The lead owns all edits, build directories and Git mutations. The two
   changes share files. Reconcile reviewer findings against the actual code.
   If a subagent is unavailable, perform and report the equivalent review
   yourself. Do not claim independent review that did not happen.
4. Check `README.md`, public Doxygen, the [device reference](../reference/ina228-device-reference.md)
   and the local TI INA228 datasheet in `docs/reference/vendor/`. Verify the
   edition. The audit used SLYS021A Rev. A, Tables 7-12 and 7-14 through 7-16,
   §7.3.4 and §8.1.2, equations 2–7. Keep vendor material and private links
   out of changes. Record unavailable evidence and continue independent work.

Run the native baseline. For each change, add focused Unity tests in
`test/test_basic.cpp`, register them with `RUN_TEST` in `main()` and demonstrate
the relevant failure on the old behavior before fixing it. Reuse `FakeBus`,
`makeCooperativeConfig`, existing failure injection and transfer histories.
If the branch already contains a fix, prove it with the tests and address only
remaining gaps. Keep each completed change independently green.

## 1. Validate fixed-unit calibration against the programmed scale

Trace `INA228::calculateCalibration()`, `_validateBinding()`, `bind()`,
`_plannedCurrentLsbAmps()`, `setAdcRange()` and `readCurrent()` in
`src/INA228.cpp`. Check `CalibrationConfig`, `CalibrationPlan` and the constants
in `include/INA228/`. Today rounding the effective LSB to whole nA before
multiplication causes both false acceptance and false rejection.

- Use the final masked, rounded or clamped `SHUNT_CAL` and the positive signed
  20-bit maximum of 524287. Preserve upward selection for
  `FROM_MAXIMUM_CURRENT`, nearest rounding for `EXPLICIT_CURRENT_LSB`, and the
  range multiplier of 1 for `MV_163_84` or 4 for `MV_40_96`.
- Compute `representableCurrentMilliAmps` by flooring the positive capacity
  **once** at whole mA precision. Compare the integer request to that capacity
  with strict `>` for `maxCurrentExceedsCurrentRegister`. An exact reference
  derived from TI equation 2 with the shunt in micro-ohms is

  ```text
  numerator   = uint64_t(shuntCal) * 524287 * 625
  denominator = uint64_t(shuntMicroOhms) * rangeMultiplier * 8192
  capacity_mA = numerator / denominator        (integer division)
  ```

  Use an integer multiplier here. Check the nonzero denominator and widen
  before multiplication. Both products fit in 64 bits. Multiplying the
  request by the denominator can overflow. Explain the reduced ratio if used.
  Do not add a tolerance, use
  the rounded nA field for validation or derive capacity from a cached float.
- Preserve the rounded nA reporting fields, existing quantization reporting,
  electrical shunt-range checks, underflow, clamp, invalid-input and opt-in
  behavior. Keep the separate legacy float planner and its two-LSB admission
  allowance intact. Never change the requested current to make a plan pass.
  A failed calculation must leave the caller's output unchanged.

### Required calibration regressions

Use fixed-unit inputs. The last column is the expected default status with
`allowUnsafePlan = false`. Inspect rejected plans only on a second successful
call with opt-in. Assert the capacity and exceedance flag even with opt-in.

| Shunt µΩ | Max mA | Mode or explicit nA | ADC multiplier | SHUNT_CAL | Capacity in whole mA | Exceeds | Default |
| ---: | ---: | --- | ---: | ---: | ---: | --- | --- |
| 50000 | 1 | 2 | 1 | 1 | 0 | Yes | `INVALID_CONFIG` |
| 50000 | 1 | 2 | 4 | 5 | 0 | Yes | `INVALID_CONFIG` |
| 50000 | 1 | From maximum | 1 | 2 | 1 | No | `OK` |
| 13300 | 6 | 12 | 1 | 2 | 6 | No | `OK` |
| 5500 | 11 | 21 | 1 | 2 | 14 | No | `OK` |
| 5500 | 11 | 21 | 4 | 6 | 10 | Yes | `INVALID_CONFIG` |

- In the first row the shunt drop is 50 µV. Assert no shunt-range or clamp
  error. Check strict `bind()` rejection with zero transfers. With opt-in,
  initialize and inject `REG_CURRENT = 0x7FFFF0`. Verify about 0.79999847 mA
  using a justified float tolerance. The second row reaches only 0.99999809 mA.
  The fourth covers the opposite error at 6.015026 mA. Use independent expected
  values in tests so a duplicate of the production calculation cannot hide a bug.
- Initialize the fifth row, verify an accumulator reset, then request the sixth
  via `setAdcRange()`. Expect rejection before any transfer. Check the original
  range, plan, scale, synchronization and readable epoch survive. Retain the
  existing 25000 µΩ profile, legacy boundary and partial-write rollback tests.

## 2. Reject a known wrapped total until verified accumulator reset

Implement this as a deliberate strengthening of the API for **observed**
`ENERGYOF` and `CHARGEOF`. Track each channel independently for the current
accumulation epoch. Keep the other channel usable whenever its own conditions
hold. Do not attempt to reconstruct totals or count wraps.

- Prefer a small private mask in the existing driver. Audit
  `_captureDiagAlert(raw, observedAtMs)` and all callers, including cooperative
  verification. Accumulate the two bits from each successful fresh capture in
  the active epoch, before any later transfer can clear them or fail. Never
  infer them from merged snapshots, sticky history or newly observed events.
  A clear live bit, successful read-only configuration verification or
  `acknowledgeDiagnosticEvents()` must never restore a wrapped channel.
- Preserve the normal readiness, mode, hardware, calibration and generation
  gates. Keep fresh diagnostic reads and transport errors. Give live
  `MATHOF` its existing `MATH_OVERFLOW` precedence. In otherwise valid conditions,
  `readEnergy()` and `readCharge()` must return `ACCUMULATION_OVERFLOW` for their
  affected channel, include its bit in `Status.detail`, leave output unchanged
  and skip the affected 40-bit read. Inspect `_validateAccumulatorDiag()` and
  both `_ensure*AccumulatorReadable()` helpers. An invalid mode or epoch still
  returns `ACCUMULATION_INVALID` before any accumulator I/O.
- `readMeasurement()` must still return usable instantaneous fields and any
  valid unaffected accumulator. Skip the wrapped register and set its validity
  false. Preserve the fresh diagnostic fields even when both channels wrapped.
  `readRawSample()` still reads both raw values for diagnostics and keeps each
  affected validity flag false. Keep `diagAlertRaw`, `energyOverflow` and
  `chargeOverflow` faithful to that read's live evidence. A later sample may
  have a clear overflow flag and an invalid total.
- Start a clean readable epoch only on successful `JobPhase::ACCUMULATOR_VERIFY`
  after `CONFIG.RSTACC` readback. Cover the synchronous wrapper and cooperative
  job with the same implementation. Keep the two-transfer bound. Failed,
  ambiguous, cancelled or timed-out resets cannot restore validity. Preserve
  existing dirty/resync, invalidation, rebind, recovery and generation rules.
  No stale state may leak into a new verified epoch. Preserve snapshot cleanup
  and unacknowledged sticky history across verified reset.
- Keep `readRegister40()` diagnostic-only with its documented side effects.
  Do not add a diagnostic pre-read. Document the limits of detection when a raw
  register read consumes an unseen flag or a wrap occurs between transfers.

### Required accumulator regressions

Use the following expectations after a raw read clears the live bits in an
otherwise healthy `CONT_ALL` epoch. Both aggregates should succeed. The last
column counts transfers for `readMeasurement()` alone, including one diagnostic
read and five instantaneous channels. A complete `readRawSample()` still takes
eight transfers. Each scalar reads diagnostics and only reads its register
if valid.

| Initially observed | `readEnergy()` | `readCharge()` | `energyValid` | `chargeValid` | Transfers |
| --- | --- | --- | --- | --- | ---: |
| Neither | `OK` | `OK` | true | true | 8 |
| `ENERGYOF` | `ACCUMULATION_OVERFLOW` | `OK` | false | true | 7 |
| `CHARGEOF` | `OK` | `ACCUMULATION_OVERFLOW` | true | false | 7 |
| Both | `ACCUMULATION_OVERFLOW` | `ACCUMULATION_OVERFLOW` | false | false | 6 |

1. Use a fresh calibrated `CONT_ALL` fixture per case with
   `bus.autoClearAccumulatorReset = true`. Verify reset, then inject
   `REG_ENERGY = 50`, `REG_CHARGE = 40` and healthy `DIAG_MEMSTAT` with neither
   bit, each alone, and both. Call `readRawSample()` first. Check raw values,
   the original flags, per-channel validity and clearing of the live bits.
   Follow with both scalars, `readMeasurement()` and another raw sample.
   Assert exact statuses, unchanged output sentinels, validity, live flags
   and register read history. Verify unwrapped channels remain usable.
2. Repeat with scalar and converted aggregate reads before the raw read.
   Check the affected register stays unread. Observe one channel, then the
   other, and ensure the second observation cannot erase the first. Acknowledge
   the events after clearing the hardware bits. Verify acknowledgement is
   bus-silent and clears only the documented history, leaving totals invalid.
3. Use `startVerifyConfiguration()` and `pollJob()` to capture overflow in the
   verification job. Consume the successful result via `takeJobResult()`,
   then clear the bit via `readRegister40()`. Verify the corresponding
   scalar still rejects.
4. In a separate fresh verified epoch, inject `ENERGYOF`. Set
   `bus.consumeThenFailReadReg = cmd::REG_ENERGY` and
   `bus.consumeThenFailReadMatch = bus.readMatchCount[cmd::REG_ENERGY] + 1`.
   Call `readRawSample()` so the diagnostic read succeeds but the energy read
   clears the live bit and then fails. Assert the exact transport error,
   unchanged caller output and cleared live bit. The next `readEnergy()`
   must still reject the wrapped value.
5. Verify a successful reset restores eligible channels with old sticky events
   still present. Inject the same overflow again before acknowledgement to
   detect dependence on event novelty. Cover failed readback and cancellation
   after the reset write, invalidation and recovery, live `MATHOF` plus overflow,
   and `CONT_SHUNT` where only charge can be valid. Reuse existing coverage
   where applicable. Maintain health accounting and exact job budgets.

## Verify, audit your work and deliver

- Keep the library framework-neutral C++17 with fixed storage, caller-owned I²C
  and time, tracked transport wrappers and bounded jobs. Preserve public
  signatures, enum values, status precision, transfer limits and footprint
  assertions. Add no new I/O, retries, waits, heap use, dependencies or logging.
- Update the affected public Doxygen, `README.md`, device reference and relevant
  CLI guidance. Record calibration under `Fixed` and the stronger overflow
  policy under `Changed` in `CHANGELOG.md` under `[Unreleased]`. Preserve the
  dated audit evidence. Do not edit generated `Version.h`, bump a version,
  release, tag, change CI triggers or commit scratch reports.
- **Audit your own diff before each commit.** Trace the old failure and new
  behavior against every table row and test sequence. Check error precedence,
  cache consistency, transfer counts, test registration and assertions that
  could pass for the wrong reason. Have the relevant subagent challenge the
  diff. Before the final commit, spawn a fresh read-only reviewer to inspect
  both changes together against the starting SHA, including uncommitted work.
  Require evidence and severity for each objection. Resolve valid issues,
  explain rejected ones, and rerun affected checks after edits.
- Run the full native suite for each change. Run the workflow's static checks
  and build checks on the combined result. On Windows use the managed wrapper
  and these PowerShell commands from the repository root. Check each exit code.

  ```powershell
  .\scripts\pio.cmd test -e native
  Get-ChildItem tools/*.py | ForEach-Object { python -m py_compile $_.FullName }
  python -m py_compile scripts/generate_version.py
  python tools/run_i2c_hil.py --parser-self-test
  python tools/run_i2c_hil.py --dry-run --suite exhaustive --include-not-run --benchmark-count 100
  python tools/test_run_i2c_hil_parser.py
  python tools/test_cli_regressions.py
  python tools/check_cli_contract.py
  python tools/check_idf_example_contract.py
  python tools/check_core_timing_guard.py
  python tools/check_owner_contract.py
  python scripts/generate_version.py check
  doxygen Doxyfile
  .\scripts\pio.cmd run -e esp32s3dev -e esp32s2dev
  .\scripts\pio.cmd pkg pack
  git diff --check
  ```

- Follow the workflow for package contents, README links and standalone C++17
  compilation. Use the pinned PlatformIO Core and ESP-IDF versions. Build the
  native ESP-IDF example for both ESP32-S3 and ESP32-S2 locally when available
  and verify both CI targets. Distinguish host tests, builds, HIL dry runs and
  physical evidence. Do not flash hardware or claim hardware validation.
- After each green chunk, stage only your hunks, inspect the staged diff and
  run `git diff --cached --check`. Commit and push calibration first, then
  overflow, each with its own tests and documentation. Follow attribution rules.
  Confirm upstream sync. For this behavior change verify the complete CI run
  for the **exact final SHA** to a terminal result. Use the existing push run
  when available and dispatch only if needed. Fix confirmed failures at their
  cause, push and recheck the new SHA. Never weaken checks.
- Report each finding's outcome, changed contracts, regression evidence before
  and after, review conclusions, commit IDs, upstream status, local results
  and exact CI link and result. State any blocked or skipped checks and
  remaining limitations. Do not report an earlier green run as final proof.
