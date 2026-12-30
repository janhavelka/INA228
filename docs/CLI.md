# INA228 diagnostic CLI

The repository provides the same diagnostic command contract in two example
firmwares:

- Arduino/PlatformIO bring-up CLI: `examples/01_basic_bringup_cli/README.md`
- native ESP-IDF bring-up CLI: `examples/esp_idf/basic/README.md`

These CLIs are development, validation, and hardware-in-the-loop (HIL) tools.
They are not part of the INA228 library API and are not intended to be copied
unchanged into a production command interface.

> **Electrical safety:** neither the INA228, this library, nor these examples
> make an 85 V system safe. Use a qualified high-voltage design, suitable
> isolation, fusing, creepage and clearance, shunt power/thermal analysis, and
> deliberate USB-ground handling. The documented HIL flow is not evidence of
> high-voltage validation.

## Arduino and native ESP-IDF parity

The Arduino and native ESP-IDF examples have identical help rows, command
names, aliases, argument grammar, strict parsing rules, library-status names,
and `hilrun` framing. Repository contract checks compare the help rows in order
and verify that every documented alias has dispatch code in both examples.

Parity does not mean byte-for-byte console output. The startup banner,
framework provenance, logging decoration, and I2C transport implementation are
platform-specific:

- Arduino reports its Arduino-ESP32 and underlying ESP-IDF versions and uses
  the application-owned `Wire` adapter in `examples/common/`.
- The native example reports `Runtime: native ESP-IDF ...` and uses the ESP-IDF
  `i2c_master` driver directly. It does not use Arduino compatibility types.

Use a 115200 baud serial terminal with LF line endings. Enter `help` or `?` to
print the command list implemented by the flashed firmware. Keep the line to
127 bytes before LF, including any HIL prefix.

## Argument parsing

Arguments are parsed strictly and must consume the complete token:

- Integers use base detection. Use decimal without leading zeroes, or prefix
  hexadecimal values with `0x`. A leading zero selects octal. Unsigned
  arguments reject a leading minus sign.
- Signed and unsigned overflow is rejected.
- Floating-point arguments must be finite and in range; trailing characters,
  `nan`, and `inf` are rejected.
- Boolean arguments accept only numeric `0` or `1`. Values such as `true`,
  `yes`, `2`, and `1junk` are invalid.
- Missing, extra, malformed, or out-of-range arguments produce a usage/error
  message. Inside `hilrun`, these failures are reported as
  `status=INVALID_PARAM`.

For example, `mode 3`, `addr 0x41`, and `tempcomp 1` are valid; `mode 3x`,
`addr -1`, and `tempcomp true` are not.

## Command reference

Square brackets mean that the argument is optional. Angle brackets mean that
it is required.

### Common and measurement

| Command | Purpose |
| --- | --- |
| `help` / `?` | Show help. |
| `version` / `ver` | Print firmware, framework, library version, commit, and source-tree status. |
| `scan` | Scan the I2C bus and probe addresses `0x40`-`0x4F` for INA228 identities. The INA228 identity pass reads `DIAG_ALRT`/`MEMSTAT`. |
| `scanina` | Probe INA228 identities and read `DIAG_ALRT`/`MEMSTAT`. This consumes status-sensitive evidence. |
| `read` | Read converted measurements, accumulator-validity flags, overflow flags, and the live `DIAG_ALRT` value. |
| `raw` | Read the raw measurement registers with accumulator-validity and overflow flags. See [status-sensitive reads](#status-sensitive-and-raw-access). |
| `integer` / `int` | Run one bounded cooperative instantaneous sample and print fixed-unit integer results. |
| `diagsnap` | Print the cached `DIAG_ALRT` snapshot without performing I2C. |
| `timing` | Print conversion-ready, estimated conversion time, and calibration information. |
| `vbus` | Read bus voltage. |
| `vshunt` | Read shunt voltage. |
| `temp` | Read die temperature. |
| `current` | Read calibrated current. |
| `power` | Read calibrated power. |
| `energy` | Read accumulated energy; valid only under continuous-accumulation conditions. |
| `charge` | Read accumulated charge; valid only under continuous-accumulation conditions. |
| `ready` | Read the live conversion-ready flag once any trigger wait has elapsed. |
| `trigger [mode]` | Trigger a single conversion; optional mode is `1`-`7`. |
| `ready_step <1..255>` | Poll a tracked trigger. In continuous mode, one `DIAG_ALRT` read checks `CNVRF` if the mode can refresh stale counts. Otherwise an idle driver reports ready without I2C, even in shutdown. |
| `sample_step <0..255>` | Start or advance an instantaneous sample by at most the specified I2C-transfer budget. |

### Configuration and cooperative jobs

| Command | Purpose |
| --- | --- |
| `mode [0..15]` | Show or set the INA228 operating mode. |
| `convtime [vbus\|vsh\|vshunt\|temp <0..7>]` | Show conversion times or set one channel's conversion-time index. |
| `averaging [0..7]` | Show or set the averaging index. |
| `adcrange [0\|1]` | Show or set the shunt ADC range. Calibration can reject an incompatible range. A change restarts continuous shunt conversion or an unconfirmed shunt trigger and its wait, even if the chip has finished the one-shot. |
| `cal [shunt_ohm max_current_a]` | Show calibration. With the fixed-unit profile the library rejects runtime changes with `INVALID_CONFIG`; see [fixed calibration](#fixed-demo-calibration-contract). |
| `tempco [0..16383]` | Show or set the shunt temperature coefficient. |
| `tempcomp [0\|1]` | Show or enable/disable temperature compensation. |
| `delay [0..255]` | Show or set conversion delay in 2 ms steps. |
| `cfg` / `settings` | Print active settings. |
| `addr [0x40..0x4F]` | Show or select the address for the next `init`. This leaves an initialized device bound to its current address. |
| `init [0x40..0x4F]` | Try the selected address (initially `0x40`). As at startup, failure triggers a search and a second attempt only if exactly one healthy device is found at another address. An explicit address disables fallback. |
| `end` | End the driver session without changing hardware mode. For ADC shutdown, issue `mode 0` first. |
| `reset` | Perform the example's bounded software-reset flow. |
| `reset_start` / `reset_step <0..255>` | Start or advance the cooperative reset job. |
| `verify_start` / `verify_step <0..255>` | Start or advance read-only verification of the cached configuration. |
| `rstacc` | Reset energy and charge accumulators and establish a new accumulation epoch. |
| `apply_start` / `apply_step <0..255>` | Start or advance verified cooperative reinitialization. |
| `replay_start` / `replay_step <0..255>` | Alias for the verified reinitialization job. |

`integer` and `sample_step` require a continuous or shutdown base mode. Their
one-shot conversion invalidates accumulated totals. To resume accumulation,
select a compatible continuous mode and run `rstacc`.

A cooperative `*_start` command creates a job. Repeated `*_step <budget>` calls
advance it by no more than the supplied instruction/I2C-transfer budget.
`IN_PROGRESS` is a normal nonterminal result; continue polling until `OK` or a
terminal error is returned. A zero budget is meaningful for the job poll APIs,
but `ready_step` requires a positive budget.

While a cooperative job is active, `scan`, `scanina`, `probe`, `selftest`, and
`recover` return `BUSY` before performing out-of-band I2C or invalidating the
job. Finish the matching `*_step` sequence before using those commands.

### Alerts and register diagnostics

| Command | Purpose |
| --- | --- |
| `diag` | Decode `DIAG_ALRT`; the hardware read is destructive/status-clearing. |
| `diagraw` | Print raw `DIAG_ALRT`; the hardware read is destructive/status-clearing. |
| `limits` | Read all alert-limit registers. Shunt units require a synchronized ADC range; power units require valid calibration. A sticky threshold warning is printed when limits may need reapplication. |
| `alatch [0\|1]` | Show or set alert latch mode. The query reads `DIAG_ALRT`. |
| `cnvralert [0\|1]` | Show or set conversion-ready alert output. The query reads `DIAG_ALRT`. |
| `alslow [0\|1]` | Show or set slow-alert mode. The query reads `DIAG_ALRT`. |
| `apol [0\|1]` | Show or set alert polarity. The query reads `DIAG_ALRT`. |
| `sovl [volts]` | Show or set shunt-overvoltage threshold. |
| `suvl [volts]` | Show or set shunt-undervoltage threshold. |
| `bovl [volts]` | Show or set bus-overvoltage threshold. |
| `buvl [volts]` | Show or set bus-undervoltage threshold. |
| `tmplim [degC]` | Show or set temperature-over-limit threshold. |
| `pwrlim [watts]` | Show or set power-over-limit threshold. The query prints watts only while calibration is valid. |
| `mfgid` | Read manufacturer ID; expected value is `0x5449`. |
| `devid` | Read `DEVICE_ID`; expected die ID is `0x228` plus a revision nibble. |
| `reg16 <addr>` | Read an arbitrary 16-bit register. This can clear flags for a status-sensitive address. |
| `reg24 <addr>` | Read an arbitrary 24-bit register. Intended for diagnosis only. |
| `reg40 <addr>` | Read an arbitrary 40-bit register. Accumulator reads can consume overflow evidence. |
| `wreg16 <addr> <val> confirm` | Write an arbitrary 16-bit register after an explicit confirmation token. This can desynchronize cached configuration. |

### Driver, stress, and HIL diagnostics

| Command | Purpose |
| --- | --- |
| `drv` | Print driver state and health counters. |
| `probe` | Probe the initialized address, or the selected address before initialization. The CLI adds a destructive `DIAG_ALRT` read to the raw identity checks. On an initialized device this goes through the driver to preserve evidence. |
| `recover` | Invalidate cached hardware state and run bounded reinitialization. Rejected during an active cooperative operation. |
| `verbose [0\|1]` | Show or set verbose example output. |
| `stress [1..100000]` | Check one measurement, then run `N` measurement cycles. The default is 10. |
| `stress_mix [1..100000]` | Check one measurement, then run `N` mixed operations. The default is 50. |
| `hilrun <token> <seq> <cmd>` | Execute one inner command inside a machine-readable HIL frame. |
| `xfer_reset` | Reset example-transport read/write counters. |
| `xfer_stats` | Print example-transport counters. |
| `xfer_assert <r> <w> <t>` | Assert exact read, write, and total transport counts. |
| `selftest` | Read diagnostics including `DIAG_ALRT`. If `readMeasurement` returns `MEASUREMENT_NOT_READY`, it and its range check show `[SKIP]`. `readRawSample` shows `[SKIP]` only if it returns that status itself. Other read errors give `[FAIL]`. The test reinitializes the driver and invalidates the accumulation epoch. |

Stress counts must be positive and are capped at 100000 by the example. Stress
commands are diagnostics, not qualification or lifetime tests.

<a id="fixed-demo-calibration-contract"></a>

## Fixed demo calibration contract

Both examples bind the same calibration during initialization:

| Setting | Value |
| --- | --- |
| Shunt resistance | `15000` micro-ohms (`0.015` ohm, 15 mΩ) |
| Calibration mode | `FROM_MAXIMUM_CURRENT` |
| Maximum expected current | `10000` mA (10 A) |
| Initial operating mode | `CONT_ALL` |

This is a fixture-specific demonstration profile, not a universal sensor-board
default. Change the source configuration and rebuild for hardware with a
different shunt or current range. The command `cal` reports the active values,
but `cal <shunt_ohm> <max_current_a>` returns `INVALID_CONFIG` because changing
a fixed-unit calibration requires rebinding/reinitialization. Do not interpret
plausible current, power, energy, or charge output as valid if the firmware
profile does not match the physical shunt.

The fixed-unit planner checks positive current capacity at the programmed
`SHUNT_CAL` scale. With the demo's strict `allowUnsafePlan = false` setting,
an `adcrange` change that would exceed the shunt or current-register range
returns `INVALID_CONFIG` before any write.

The [measurement readiness rule](../README.md#when-measurements-are-ready)
applies after `init`, completed `apply_start` / `apply_step`, `recover`,
`selftest`, a range change or software reset (`reset` or `reset_start` /
`reset_step`). If a trigger is pending, poll `ready_step 1` until ready, then
repeat the command without restarting the trigger. If the measurement still
needs a refresh and no trigger is pending, follow the current mode.

- In continuous modes 11 and 15, wait for a conversion with shunt and bus
  enabled, then repeat the command.
- In every other mode, run `trigger 7`, poll `ready_step 1` until ready, then
  repeat the command. This includes an idle one-shot that omitted either channel.

When both reads return `MEASUREMENT_NOT_READY`, `selftest` skips all three
measurement checks. During a scale refresh alone, `readRawSample` can still
pass with older counts while the other two checks show `[SKIP]`.

`read`, `stress` and `stress_mix` print guidance and the status when the
first measurement returns `MEASUREMENT_NOT_READY`. Neither stress loop
starts in that case. Once running, only successful operations count.
The HIL runner allows 50 ms for default continuous conversion after
`init`, `recover`, `reset_step 15` and `selftest`. A not-ready read or
stress command fails the step.

<a id="status-sensitive-and-raw-access"></a>

## Status-sensitive and raw access

`DIAG_ALRT` combines configuration with live clear-on-read diagnostic evidence.
The following operations therefore need deliberate use:

- `diag`, `diagraw`, `scan`, `scanina`, `probe`, `selftest`, and the alert-mode
  query forms read `DIAG_ALRT` and can clear live hardware flags.
- `reg16 0x0B` is the raw form of the same destructive read. Other arbitrary
  register reads must still use the width defined by the datasheet.
- `read` and `raw` show the live `DIAG_ALRT` bits captured before any
  accumulator reads, even when both totals are invalid. `diagsnap` retrieves
  the driver's merged evidence without another I2C read and can show older
  overflow bits.
- While waiting for a continuous shunt conversion after a reset or range change,
  `vshunt` can also read and clear live `DIAG_ALRT` flags.
- `current`, `power`, `energy`, and `charge` consume a diagnostic snapshot to
  validate math/overflow state. `ready`, `ready_step`, `timing`, `integer`, and
  `sample_step` can also read `DIAG_ALRT` while checking readiness or producing
  a current-derived sample. The driver preserves every successful tracked
  diagnostic read in the same cache.
- `raw` values are not automatically valid engineering results. In particular,
  ENERGY and CHARGE must be interpreted only when their printed validity flags
  are true. Accumulator mode, epoch, and overflow state still apply.
- If `raw` reports `ENERGYOF` or `CHARGEOF`, a later `read` can show a clear
  overflow bit and a false validity flag for that channel. In an otherwise
  valid epoch, `energy` or `charge` still reports `ACCUMULATION_OVERFLOW` for
  the affected channel unless a transport or math error takes precedence.
  Use `rstacc` to reset **both** counters and verify a new epoch. An unseen
  wrap can escape detection between transfers or if `reg40` clears the bit.

`wreg16` is more dangerous than the read commands. It requires the literal,
lowercase final token `confirm`, for example:

```text
wreg16 0x00 0x0000 confirm
```

This confirmation prevents an accidental write; it does not make the value
safe. A direct write can reset the chip, change modes or scaling, alter reserved
bits, clear evidence, or leave the driver's cached configuration different from
hardware. The CLI invalidates the driver's hardware state after a successful
write. Run `recover` and check for successful reinitialization before trusting
measurements. Prefer typed configuration commands when available.

## Framed HIL protocol

The preferred automation command is:

```text
hilrun <token> <sequence> <inner command>
```

For a valid frame request, the firmware emits exactly one begin boundary,
command payload, and end boundary:

```text
HIL_BEGIN token=T123 seq=7
  Status: OK (code=0, detail=0)
HIL_END token=T123 seq=7 status=OK elapsed_ms=3
```

The token and sequence in both boundaries echo the request. `elapsed_ms` is the
firmware-side elapsed time for the inner command. Nested frames are rejected
with `INVALID_PARAM`. A malformed request such as a missing inner command can
print usage without a frame. The runner stops reading on the matching end
marker, timeout or byte limit. It checks `--max-frame-bytes` after each
serial chunk, so the final chunk can cross that limit.

Some commands print values directly. Commands using the status display print
`Status: OK` on success and reserve `Message:` for diagnostic context.

The `status` field is an uppercase `INA228::Err` name. Important classes are:

| Status | Meaning in a frame |
| --- | --- |
| `OK` | The command succeeded. A cooperative step can report `IN_PROGRESS` in the payload while the frame reports `OK`. Keep polling until the job finishes. |
| `INVALID_PARAM` | Command grammar, numeric conversion, confirmation, or range validation failed. |
| `INVALID_CONFIG`, `NOT_INITIALIZED`, `NOT_BOUND`, `BUSY` | A library precondition or active configuration prevented the operation. |
| `MEASUREMENT_NOT_READY`, `RESULT_NOT_AVAILABLE`, `STALE_RESULT` | Measurement/job result is not currently consumable. |
| `I2C_NACK_ADDR`, `I2C_NACK_DATA`, `I2C_NACK_UNKNOWN_PHASE`, `I2C_TIMEOUT`, `I2C_BUS`, `I2C_ERROR` | Transport failure, with as much phase detail as the platform provides. |
| `DEVICE_NOT_FOUND`, `DEVICE_ID_MISMATCH`, `UNSUPPORTED_REVISION`, `MEMORY_ERROR` | Device identity, revision, or trim-memory validation failed. |
| `MATH_OVERFLOW`, `ACCUMULATION_INVALID`, `ACCUMULATION_OVERFLOW` | Measurement or accumulator validity failed. `MATHOF` remains latched across `DIAG_ALRT` reads; start another triggered conversion or reset accumulators before retrying current-derived conversions. |
| `HARDWARE_DIRTY`, `HARDWARE_STATE_UNKNOWN`, `CONFIG_MISMATCH` | Cached/desired configuration is not verified against hardware. |
| `TIMEOUT`, `OPERATION_TIMEOUT`, `CANCELLED` | A bounded operation did not complete or was cancelled. |

The exhaustive list and numeric values are defined by `INA228::Err` in
`include/INA228/Status.h`. Automation should compare the symbolic name, not its
numeric value.

Raw unframed serial commands are intended for interactive diagnosis only.

## HIL runner

`tools/run_i2c_hil.py` drives either flashed CLI through pyserial. Its suite
selection is cumulative:

| Suite | Coverage |
| --- | --- |
| `smoke` | Provenance, discovery, initialization, health, diagnostic, and raw-read basics. |
| `functional` | Smoke plus normal help and measurement paths. |
| `targeted` | Smoke plus feature sweep, strict rejection cases, and cooperative-job behavior. |
| `transfer` | Smoke plus exact I2C-transfer budget assertions. |
| `exhaustive` | Smoke, functional, feature sweep, targeted, and transfer coverage. |

Run parser checks and inspect a plan without hardware:

```powershell
python tools\run_i2c_hil.py --parser-self-test
python tools\test_run_i2c_hil_parser.py
python tools\run_i2c_hil.py --suite exhaustive --dry-run --include-not-run --benchmark-count 100
```

For a provenance-bound Arduino run from a clean tree:

```powershell
$Version = (Get-Content library.json -Raw | ConvertFrom-Json).version
$Commit = git rev-parse --short=12 HEAD
python tools\run_i2c_hil.py --port COMx --baud 115200 --profile arduino --expected-library-version $Version --expected-commit $Commit --expected-git-status clean --suite exhaustive --timeout-s 30 --require-framed --fail-on-unknown --include-not-run --benchmark-count 100 --report hil-arduino.md --transcript hil-arduino.txt
```

For the native ESP-IDF firmware:

```powershell
$Version = (Get-Content library.json -Raw | ConvertFrom-Json).version
$Commit = git rev-parse --short=12 HEAD
python tools\run_i2c_hil.py --port COMx --baud 115200 --profile idf --expected-library-version $Version --expected-commit $Commit --expected-git-status clean --suite exhaustive --timeout-s 30 --require-framed --fail-on-unknown --include-not-run --benchmark-count 100 --report hil-idf.md --transcript hil-idf.txt
```

Replace `COMx` and add the report metadata options (`--operator`, `--board`,
`--environment`, `--fixture`, `--safety`, and `--notes`) for retained evidence.
The 30-second per-command timeout allows the 1,000-iteration stress commands
to finish on slower targets. The runner defaults the expected library version from `library.json`, the
expected commit from the current 12-character `HEAD`, and expected status to
`clean`; the explicit arguments above make the evidence contract visible.

Add `--health-after-command --verbose` when diagnosing intermittent failures.
After each framed command except `drv`, the runner issues a separate framed
`drv` command and requires its complete cache-only state, counters, timestamps,
success rate, and last-error details. A missing or malformed snapshot fails the
original command without replacing its original status. Health capture is
skipped after framing loss or a detected target reset because another command
could no longer be correlated safely.

The current profile defaults require these `version` output tokens:

- `arduino`: `Arduino-ESP32: 3.3.11` and `ESP-IDF: v5.5.5`
- `idf`: `Runtime: native ESP-IDF v6.0.1`

Use repeatable `--framework-token` arguments only when intentionally validating
a different framework build. `--expected-library-version any`,
`--expected-commit any`, and `--expected-git-status any` relax provenance and
should not be used for release evidence. If a test firmware was intentionally
built from a dirty worktree, specify `--expected-git-status dirty` and record
why; do not claim it as clean release evidence.

### Runner verdicts

The frame `status` and runner verdict are different layers:

| Verdict | Meaning |
| --- | --- |
| `PASS` | Required output tokens appeared and no unexpected failure signature was present. Expected negative tests can pass by producing their specified error. |
| `FAIL` | A failure signature, unexpected non-OK status, failed assertion, self-test failure, or provenance mismatch was observed. |
| `UNKNOWN` | Output was incomplete or ambiguous, required tokens were missing, or framing was missing/mismatched/truncated. |
| `NOT RUN` | A known fixture-dependent check or unrequested soak was recorded as not executed. It is not a pass. |

Framed `hilrun` mode is the default. `--no-command-framing` opts out of it;
`--require-framed` rejects that opt-out and promotes a missing or mismatched
frame from `UNKNOWN` to `FAIL`, so release evidence cannot silently degrade to
unframed output.

Any `FAIL` makes the runner return nonzero. `UNKNOWN` returns nonzero when
`--fail-on-unknown` is supplied; use that option for validation gates.
`--include-not-run` records known gaps such as disconnected-target, bus-fault,
alert-pin, reset/power-control, or an unrequested eight-hour soak. Use
`--soak-hours 8` for the documented long soak and `--stop-on-non-pass` when an
`UNKNOWN` should stop that soak immediately (`FAIL` always stops it).
In generated reports, `Commands executed` excludes these explicit `NOT RUN`
rows; `Commands recorded in detail` includes them so fixture gaps remain
visible.


HIL hosts must wait for the complete newline-terminated `HIL_END` record;
end-of-current-read is not end-of-line. The Arduino example leaves its output
queued in order instead of forcing `Serial.flush()`: Arduino-ESP32 native USB
can discard queued output when that call observes a transient disconnect. Host
command writes are timeout-bounded, must complete in full, and do not drain
device output between partial write attempts.
