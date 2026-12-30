# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Changed

- `RawSample` now records `configurationGeneration` and `scaleStale`. Rebuild
  consumers with the updated headers. Each instance rejects its own samples
  from an earlier range, calibration or session with `STALE_RESULT` after
  refresh. It cannot verify caller-staged counts or another instance's samples.
- `JobSnapshot` configuration generations now continue across `end()` and
  `bind()`. Repeating identical legacy calibration keeps the generation and
  saved samples valid. It still ends accumulation and sets `thresholdsDirty`.
- After `begin()`, cooperative initialization, `recover()`, software reset
  or a range change, shunt voltage, current, power, `readMeasurement()` and
  `readIntegerSample()` now return `MEASUREMENT_NOT_READY` until a new
  conversion is confirmed. This includes replay with unchanged settings.
  Conversion estimates are nominal. See the [timing and readiness
  guidance](README.md#when-measurements-are-ready) for oscillator tolerance
  and initial delay. In shutdown, call `triggerConversion(Mode::TRIG_ALL)`
  and use `pollMeasurementReady()`.
- Both example CLIs explain when to poll a pending trigger, wait for a
  continuous conversion or run `trigger 7`. On `MEASUREMENT_NOT_READY`,
  `selftest` skips the measurement and range checks. It skips the raw check
  only if that read also reports pending. `stress` and `stress_mix` check
  readiness before the loop. The HIL runner allows 50 ms after setup and
  replay. A not-ready read or stress command still fails the step.
- Changing range or legacy calibration adds one `ADC_CONFIG` write in
  continuous shunt modes or for an unconfirmed shunt trigger. This restarts
  the conversion and its wait even if the chip has finished the one-shot.
  While a refresh is pending, `pollMeasurementReady()` and `readShuntVoltage()`
  can read `DIAG_ALRT` in continuous mode and clear live flags.
- A pending refresh takes precedence over `MATH_OVERFLOW` and returns
  `MEASUREMENT_NOT_READY` without reading `DIAG_ALRT` in shutdown.
- An observed ENERGY or CHARGE wrap now invalidates that channel until a
  verified accumulator reset, even after a raw read clears the hardware bit
  or the application acknowledges the event. Sample overflow flags still
  reflect the current diagnostic read.
- PlatformIO adds build time and commit metadata only to project sources,
  allowing incremental builds to reuse the compiled framework.
- Updated the project homepage, author and contact details.
- Settings now read `SHUNT_CAL` and range warnings directly from the calibration
  plan. Rebuild consumers with the updated header and driver together because
  the private instance layout changed.
- Excluded local ESP-IDF build output and contributor instructions from the
  PlatformIO package.

### Fixed

- Configuration readback could succeed while the chip still held reset
  values or counts from an earlier range or calibration. Interpreting
  wide-range counts at the narrow scale reported only a quarter of the
  actual shunt voltage.
- An inconclusive verification read of `DIAG_ALRT` no longer releases an
  unfinished trigger. Take the failed result and use `pollMeasurementReady()`.
  If the flag was lost, a successful readiness read can confirm completion
  after the upper time bound. The clock hook and explicit timestamps must
  use the same monotonic clock with 1 ms steps, even when polling less often.
- A legacy calibration change now blocks current and power until fresh
  counts arrive. Shunt voltage keeps its scale. On write failure, restore
  the old settings with `recover()` and follow the
  [measurement readiness rule](README.md#when-measurements-are-ready).
- The Arduino CLI rejects negative addresses that could wrap to a valid
  device address. Both CLIs now explain that `end` leaves the hardware mode
  unchanged, avoid reporting a missing device when its identity probe succeeds,
  and list the `vshunt` alias in conversion-time help.
- Converted and triggered samples now report live overflow flags even when
  neither accumulator is read. Raw samples keep both totals invalid without
  calibration.
- Fixed-unit calibration now checks the positive CURRENT limit at the
  programmed `SHUNT_CAL` scale. Rounding the effective LSB to whole nA
  previously accepted some undersized plans and rejected some valid ones.
  Exact register values now stay unchanged when rounding upward, and exact
  half-nA reporting ties round up.
- Corrected the integration and validation guides for job results, recovery,
  accumulator readiness and the distinction between tagged and unreleased behavior.

## [3.0.4] - 2026-09-12

### Added

- Opt-in HIL health capture after each framed command retains a complete,
  timestamped, cache-only state/counter/error snapshot without bus access or job
  advancement. Missing or malformed capture fails the associated command while
  preserving its original error.

### Changed

- Completed triggered conversions keep the configured `ADC_CONFIG.MODE` value
  in the cache and clear only `triggeredConversionPending`. An instantaneous
  sample must therefore start from shutdown or a continuous base mode.
- Read-only configuration verification preserves synchronized state and the
  accumulator epoch after inconclusive transport failures. Definite absence,
  identity/revision/MEMSTAT failures, and register mismatches still require
  verified reinitialization.
- Diagnostic acknowledgement clears matching bits from both preserved event
  caches. Unacknowledged evidence survives recovery and invalidation.
- Instantaneous samples include a bounded whole-device timing margin before
  their single conversion-ready check. Transfer limits and retry counts are
  unchanged.

### Fixed

- HIL framing requires a complete newline-terminated trailer, uses bounded
  full-command host writes, and retains queued Arduino USB output without
  `Serial.flush()`. Scanner output likewise remains queued in order.

- Successful verified initialization/reinitialization/reset now clears the
  current transport-failure streak after owner invalidation. Previously READY
  could retain an old nonzero streak and the legacy offline latch could trip
  early on the next failure. Lifetime counters and recorded error history stay
  available; failed recovery does not clear the streak.

- Arduino read failures no longer issue a second address probe or infer the
  failed read's cause from that later transaction. When `requestFrom` hides the
  original phase, the callback preserves a generic `I2C_ERROR` and the short
  byte count, using one bounded physical read attempt.

- ESP32 example Wire callbacks now apply each supplied timeout to the selected
  bus instead of silently retaining the startup timeout. Values wider than
  Wire's 16-bit timeout are clamped without wrapping.

- ESP32 example startup supplies the desired frequency directly to `Wire.begin`.
  This avoids Arduino-ESP32 3.3.11's false `setClock` failure on a newly opened
  bus with no device handles, which could stop initialization before any sensor
  transfer.
- Example startup bus clear now releases SDA/SCL with open-drain outputs,
  bounds all SCL-release waits with one timeout, and rejects either held-low
  line before Wire initialization.

- The HIL stop flag now covers fixed plans and benchmarks as well as the soak.
  Framing loss always stops further commands; skipped dependent phases remain
  explicit `NOT RUN` evidence and the failing response stays in the live log.
- Instantaneous sample preflight timeouts preserve verified configuration and
  accumulator epochs; proven register/presence failures still require resync.
- Runtime cooperative jobs obey `LATCH_OFFLINE`, and adapter-returned
  `INVALID_PARAM`/`INVALID_CONFIG` errors count toward transport health.
- Legacy calibration checks the maximum current in amperes at the converted
  scale on bind, calibration changes and ADC-range changes. It allows two
  LSBs for the signed-code boundary and float rounding.
- Unknown job kinds return `INVALID_PARAM` without changing the limits output.
  The legacy sample-step API only consumes jobs it started itself.
- Both CLIs display fixed-unit calibration correctly, reject configuration
  queries before initialization, propagate self-test failures to HIL status,
  reject whitespace-prefixed negative unsigned inputs, and document readiness
  budgets starting at one. Arduino startup exposes its prompt after bus-init
  failure, and mode locals are initialized.
- Stress loops block briefly to allow idle-task scheduling.
- A failed destructive DIAG read during verification clears uncertain trigger
  timing without invalidating otherwise verified configuration.
- MATHOF errors and public Doxygen consistently describe the latch, its
  `MATH_OVERFLOW` result, and which DIAG_ALRT flags a destructive read does and
  does not clear.
- Hardware APIs distinguish an active cooperative owner from an unconsumed
  terminal result in `BUSY` diagnostics.
- Health success percentages use widened arithmetic, avoiding overflow in long
  sessions on both example CLIs.
- Conversion and reset waits are no longer skipped when the monotonic clock
  advances during the blocking register write that arms them. A caller timestamp
  older than the post-write origin no longer underflows into an elapsed wait.
- Software and raw `CONFIG.RST` resets mark all reset-restored registers and
  alert thresholds dirty before an ambiguous write can return. Invalidation
  preserves the first dirty cause and register set; MEMSTAT sample failures,
  failed threshold writes, rebinding, and uncalibrated ADC-range changes now
  maintain their documented dirty/calibration snapshots.
- Examples: an operation-deadline timeout no longer wedges the CLI permanently in
  `BUSY`; `mode 1`–`mode 7` report `IN_PROGRESS` as acceptance rather than
  failure; the ESP-IDF poll loop no longer busy-spins at the default FreeRTOS
  tick rate; Arduino short reads preserve their original generic error without a
  second probe or physical read; and a raw `wreg16` write invalidates cached
  hardware state.
- Example limit queries consistently warn when engineering-unit thresholds need
  reapplication, and verbose stress mode reports failures on both platforms.
  Arduino counts partial-buffer discard transactions as bus traffic.
  ESP-IDF retains failed temporary-device removals for bounded
  cleanup retry instead of leaking handles when a transfer also fails.
- Tooling wires `--require-framed` through `run_step`, ignores historical
  counters in any driver-health block while retaining live consecutive failures,
  emits report-induced NOT RUN rows in dry-run plans, and permits parser tests
  and dry runs from source exports. Static guards scan every native-IDF source,
  balance nested CMake calls, check owner guards per command, and detect quoted
  framework includes in core code.
- Importing `scripts/generate_version.py` from ordinary Python is read-only;
  automatic synchronization is limited to PlatformIO pre-build use or explicit
  commands.
- Version synchronization accepts and canonicalizes quoted or unquoted ESP-IDF
  manifest versions, so an external YAML rewrite cannot break the next clean
  build. Release packaging excludes `.orig` tool backups, and CI rejects them.

### Removed

- Retired `hilmark` CLI commands and the runner's unused legacy-marker mode.
- Generated per-run hardware reports and raw transcripts; the compact dated
  evidence summary remains under `docs/validation/`.
- `tools/INA228_HIL_COMMAND_SEQUENCE.md`; its unique transfer-budget command
  sequences moved into `docs/validation/hardware-validation-procedure.md`.
- Completed internal code-audit reports; lasting findings and verification
  evidence are reflected in the changelog and maintained documentation.

## [3.0.3] - 2026-08-04

Includes work tagged `v3.0.2`, which had no separate published release.

### Added

**Validation**

- Added native fake-bus regressions for idle-tick bus silence, hookless
  synchronous jobs with a deferred trigger origin, and accumulator-reset
  diagnostic cleanup, ambiguous trigger invalidation, legacy range-boundary
  planning, and failed calibration/alert writes preserving committed cache
  state while marking the affected hardware registers dirty.
- Added standalone HIL parser regressions and strengthened CLI/ESP-IDF static
  contracts to cover every published alias, strict parsing, raw-write
  confirmation, exact cross-framework help parity, and embedded provenance.
  The [hardware summary](docs/validation/hardware-evidence.md) records the
  targeted ESP32-S3 run and the dirty-worktree CLI smoke check.

### Changed

- Consolidated duplicated conversion-wait, ADC-configuration, alert-bit,
  threshold-encoding, calibration-planning, measurement-read preparation,
  job-invalidation, owner-step, and CLI stress-summary paths. Removed orphaned
  private state, helpers, constants, includes, and redundant lifecycle
  invalidations. Public API, transfer bounds, device wait durations, and retry
  behavior are unchanged.
- Clarified triggered-timestamp ownership, idle `tick()` behavior, accumulator
  evidence lifecycle, and the current release installation pin in user and API
  documentation.
- Kept the Arduino and native ESP-IDF diagnostic CLIs on one checked command
  and alias contract, made raw writes require explicit confirmation, and
  documented command parsing, destructive reads, framing, verdicts, and
  firmware provenance in one CLI/HIL reference.
- Tightened public API Doxygen coverage with extraction limited to documented
  interfaces and warnings treated as errors; added focused READMEs for both
  diagnostic CLI examples.
- Migrated GitHub-owned CI actions to their Node.js 24 runtime majors after the
  v3.0.3 release-candidate run exposed Node.js 20 deprecation warnings.

**Earlier development work**

- Valid triggered `Config::mode` values can now be initialized and verified;
  the cooperative instantaneous-sample job continues to require a shutdown or
  continuous active base mode because it owns its one-shot trigger.

### Fixed

- Arduino and native ESP-IDF CLI status output no longer repeats a successful
  `OK` as a yellow warning-style `Message`; non-OK diagnostic messages remain.
- HIL reports now exclude explicit `NOT RUN` rows from `Commands executed`
  while retaining them in the detailed and verdict counts.
- `tick()` is now bus-silent when no driver-tracked conversion is pending; it
  no longer performs non-advancing, status-clearing `DIAG_ALRT` reads merely
  because the accumulator epoch is invalid.
- Hookless synchronous recovery and accumulator-reset conveniences no longer
  fabricate timestamp zero or consume an unrelated deferred trigger origin.
- A verified accumulator reset clears obsolete conversion-ready and
  accumulator-overflow bits from the latest diagnostic snapshot while keeping
  sticky diagnostic event history intact.
- Legacy calibration planning now rejects finite current-LSB values that do
  not fit the public nanoampere fields before any narrowing conversion or I2C.
- Failed or ambiguous ADC-configuration writes and raw conversion-invalidating
  writes now discard pending trigger timing, so an older deadline cannot be
  trusted after hardware state becomes uncertain.
- HIL soak report generation no longer references a removed summary field;
  the parser self-test now exercises report construction as well as parsing.
- CLI integer, floating-point, boolean, and enum arguments now reject malformed,
  overflowed, negative-unsigned, and non-finite input instead of accepting
  partial strings or silently converting junk to zero. Local command rejection
  now produces an explicit `INVALID_PARAM` HIL status.
- Expected-invalid HIL cases no longer hide unrelated transport failure text,
  and maximum-consecutive-failure accounting now resets on every non-failure
  verdict, including unstored soak passes. Framed runs use only the matching
  payload to satisfy expectations and provenance, while stale or trailing
  failure text cannot produce a pass. They reject mismatched library versions,
  exact 12-character commit identities, source status, and profile-specific
  framework versions.
- Native ESP-IDF argument splitting rejects overlong tokens instead of silently
  truncating them, and its generated commit/status provenance refreshes before
  every incremental build.

**Earlier development work**

- Cooperative sample, reset, and configured-trigger time origins are now
  established only after the successful blocking register write completes.
  With `Config::nowMs`, the driver samples the post-write time immediately.
- Without the optional timing hook, the next explicit caller timestamp
  establishes the origin and the full device wait follows. This adds one
  bus-silent owner activation instead of reusing a pre-write timestamp.
- Direct trigger and triggered-mode setter paths share the same post-write
  timing behavior, so hookless applications no longer fabricate timestamp zero
  as a conversion origin.
- Device wait durations, transfer budgets, retry behavior, and public APIs are
  unchanged.

**Earlier validation**

- Native fake-bus regressions cover exact post-write boundaries for sample,
  reset, configured-trigger initialization/reinitialization, hookless anchoring,
  `uint32_t` wraparound, failed/ambiguous writes, and cancellation/timeout
  lifetime. No new hardware validation was claimed.

## [3.0.1] - 2026-07-31

### Changed

- Pinned Arduino builds to PIOArduino `55.03.311` (Arduino-ESP32 `3.3.11`,
  ESP-IDF `5.5.5`) with PlatformIO Core `6.1.19`, and declared the tested
  ESP32-S3 QIO/QSPI PSRAM layout.
- Updated the ESP32-S2 post-upload reset spelling for esptool 5 and removed the
  obsolete classic-ESP32 PSRAM cache workaround from the ESP32-S3 flags.
- Added Arduino core, ESP-IDF, MCU, flash, and PSRAM details to the diagnostic
  CLI version output.
- Reconciled the HIL runner with the v3 cooperative-owner contract and restored
  comprehensive mode, timing, averaging, alert, raw-width, validation, job,
  transfer-budget, and stress coverage to the exhaustive suite.
- Consolidated release HIL guidance on one framed exhaustive suite, tightened
  report taxonomy and evidence claims, and completed installation, package,
  Doxygen, and release-checklist documentation.
- Removed completed implementation-audit and migration-review documents after
  preserving their durable release and validation conclusions here.
- Simplified release metadata generation so `library.json` synchronizes only
  this library's `Version.h`, ESP-IDF component version, and Doxygen version.
- Removed unused example helper layers, no-op transport/address helpers,
  duplicate bus recovery, dead logging levels, and stale HIL retry/parser state.
- Pinned CI to PlatformIO Core `6.1.19` and added Doxygen plus standalone
  exported-package compile checks.

### Fixed

- Maximum-current-derived calibration now divides by the signed 20-bit positive
  limit and rounds `SHUNT_CAL` upward. This prevents register quantization from
  reducing the representable current below the requested maximum; the documented
  15 mOhm/10 A example profile is covered by a native regression test.

**Validation**

- On 2026-07-31, native tests passed 101/101 and Arduino ESP32-S2/S3 builds
  passed with PIOArduino `55.03.311`, GCC `14.2.0`, and esptool `5.3.0`.
- A low-voltage ESP32-S3/INA228 run from the dirty migration worktree passed
  851 executable exhaustive/benchmark checks with zero FAIL/UNKNOWN results,
  including 1,000 measurement samples and 1,000 mixed operations. A separate
  60-second shakedown passed 5,932 soak commands with zero FAIL/UNKNOWN results.
  This is implementation evidence, not clean-commit release qualification.
- The cleanup worktree passed 101/101 native tests, exhaustive cppcheck,
  warnings-as-errors Doxygen generation, standalone exported-package compile,
  both Arduino target builds, and a fresh 851-check framed S3 exhaustive HIL
  with zero FAIL/UNKNOWN results. The HIL report was temporary, so it is not
  checked-in release evidence.

## [3.0.0] - 2026-07-19

This breaking release adds a bounded, fixed-memory cooperative operation model
for external I2C-owner tasks. The application remains responsible for the bus,
serialization, transfer timeouts, operation deadlines, retries, health policy,
and recovery.

**Compatibility**

- The release is major because configuration gained fixed-unit calibration,
  deterministic alerts, revision, and health-policy contracts, and the
  recommended lifecycle changes from synchronous `begin()`/`recover()` to
  bind/start/poll/take.
- Existing synchronous typed functionality remains available as bounded
  convenience/diagnostic APIs. Legacy stepped helper names remain for source
  compatibility but are not the recommended external-owner path.
- No TunnelMonitor-node source or dependency pin is changed by this release.
  Product calibration choice, private adapter integration, immutable exact pin,
  and HIL remain external gates.

### Added

- Zero-I2C `bind()` and typed cooperative starts for initialization,
  reinitialization, configuration verification, instantaneous sampling,
  software reset, and accumulator reset.
- `pollJob(nowMs, maxTransfers)` with a hard per-call transport-callback budget,
  valid zero-budget/bus-silent wait advancement, and no driver retry.
- Cache-only job snapshots, nonzero operation IDs, caller request tokens, and
  exactly-once terminal result delivery with stale-result rejection.
- Bus-silent, idempotent cancellation and timeout with explicit
  `NONE`, `CONFIRMED`, `PARTIAL`, and `INDETERMINATE` hardware-effect reporting.
- `HardwareState` and explicit invalidation so desired cache is not presented as
  synchronized hardware until full readback verification succeeds.
- Fixed-unit calibration modes for maximum-current-derived and explicit current
  LSB planning, including quantization, clamping, current-register range, and
  shunt-voltage range results. Unsafe plans require explicit opt-in.
- Atomic triggered instantaneous samples with request/operation provenance,
  configuration generation, channel validity, raw and fixed-unit values, and
  correlated diagnostic evidence.
- Fixed-memory diagnostic event lifecycle with new/sticky evidence,
  first-observed timestamps, and bus-silent acknowledgement.
- Pure DEVICE_ID parsing that separates DIEID `0x228` from the revision nibble,
  plus configurable supported-revision policy.
- Exact job limits for operation class, maximum transfers, additional wait, and
  retry count.
- Atomic identity publication: initialization/reinitialization keeps parsed
  identity in job-local scratch, and failed/cancelled reconciliation or active
  invalidation revokes previously synchronized identity state.
- Static owner-contract guard and CI coverage for the cooperative API, example
  usage, framework neutrality, passive health, and effective C++17 flags.

### Changed

- `HealthPolicy::PASSIVE` is the default so diagnostic health never takes
  scheduling or recovery authority from an external owner. The legacy latched
  OFFLINE policy remains explicit opt-in behavior.
- Initialization writes deterministic alert configuration and verifies
  identity, revision, MEMSTAT, configuration, ADC profile, calibration,
  temperature coefficient, and writable DIAG_ALRT state.
- Software reset now has an owner-visible zero-I2C startup wait and a verified
  full initialization sequence.
- Accumulator validity is generation/epoch based. Range, calibration,
  mode/timing, triggered operation, temperature compensation, and reset changes
  invalidate energy/charge until a verified accumulator reset establishes a
  coherent epoch.
- Arduino and native ESP-IDF examples use the cooperative lifecycle for
  initialization, fixed-unit sampling, reset, and reinitialization.
- Arduino builds now remove the framework's GNU++11 flag and apply GNU++17
  effectively; native code remains C++17.
- Documentation now separates owner-safe production operations, pure helpers,
  synchronous convenience APIs, diagnostics, implemented behavior, build/native
  evidence, historical HIL, and external hardware-validation gates.

**Validation**

- Native fake-bus tests inject failures at every distinct cooperative transfer
  phase, including verification, reset, and accumulator reset; they also cover
  zero-I2C waits, exact budgets, cancellation/timeout, ambiguous writes,
  stale/exactly-once results, revision policy, deterministic alerts, calibration
  boundaries, atomic reinitialization identity, retained synchronous wrappers,
  diagnostic lifecycle, accumulator epochs, passive health, and explicit
  legacy offline policy.
- CI is configured for native tests, Arduino ESP32-S2/S3 builds, native ESP-IDF
  ESP32-S2/S3 builds, static contract guards, version synchronization, and
  package validation.
- Historical v2 low-voltage HIL evidence is not v3 validation. Version 3 has no
  release-grade hardware-validation claim until the documented hardware gates
  are completed on an exact clean commit.

## [2.0.0] - 2026-06-26

This major release deletes copy/move operations for `INA228::INA228`, adds
public statuses/snapshots, and changes several measurement APIs to return
explicit semantic errors instead of silently returning stale or invalid
converted values.

### Added

- Hardware validation matrix template documenting required board, shunt,
  equipment, framework, command, evidence-path, and pass/fail fields. All
  initial hardware rows are marked `NOT RUN` until dated logs are checked in.
- Expanded high-voltage safety, shunt dissipation, Kelvin layout, measurement
  validity, and validation-honesty documentation.
- Release checklist and HIL command-sequence template to keep hardware
  validation repeatable and release claims blocked until logs exist.
- `getDiagAlertSnapshot()` and `pollConversionReady(nowMs, ready)` public
  helpers for explicit diagnostic status and caller-timestamped readiness
  polling.
- Explicit status coverage for accumulation invalidity, accumulation overflow,
  dirty hardware/cache state, and INA228 math overflow.
- Native fake-bus coverage increased to 138 tests, including datasheet-style
  calibration/scaling vectors, destructive diagnostic reads, scripted
  transaction failures, reset/recovery, output atomicity, and copy/move
  prevention.
- Pure ESP-IDF build guide and CI matrix documentation for reproducible
  `idf.py` ESP32-S2/ESP32-S3 checks.
- `Err::I2C_NACK_UNKNOWN_PHASE` and `errName(Err)` for precise status names
  and ESP-IDF transfers whose NACK phase is not reported by the platform.
- Example-only framed HIL command support (`hilrun`) and transfer counters
  (`xfer_reset`, `xfer_stats`, `xfer_assert`) for serial framing and
  max-instruction transfer-budget evidence.
- Compatible `startConfigReplayJob()` / `pollConfigReplayJob()` aliases for
  the fixed-step cached config/calibration replay job.

### Changed

- `DIAG_ALRT` handling now separates cached alert configuration from
  destructive live status reads, preserves evidence observed by internal
  conversion polling, and documents status-clearing public reads.
- Triggered conversion APIs now distinguish latest register contents from fresh
  triggered measurements; driver-tracked triggered reads return
  `MEASUREMENT_NOT_READY` until completion is observed.
- ENERGY and CHARGE reads are guarded by calibration, mode, accumulation
  readiness, accumulator reset, and overflow state instead of reporting
  datasheet-invalid values as valid.
- `MATHOF` now blocks scalar current/power and aggregate converted measurement
  reads.
- Calibration, `ADCRANGE`, `SHUNT_CAL`, current LSB, shunt resistance, maximum
  expected current, and threshold scaling are treated as one coherent dirty
  state contract.
- Reset, `RSTACC`, and `recover()` behavior is bounded and replays cached state
  with explicit dirty-state reporting after partial failures.
- `begin()` and `probe()` now preserve timeout, data NACK, bus, and generic I2C
  transport errors instead of collapsing them to `DEVICE_NOT_FOUND`; definite
  address NACK still maps to device-not-found for presence checks.
- Public API documentation now states the non-thread-safe/non-ISR-safe contract,
  callback re-entry restrictions, output-parameter commit rules, raw-register
  diagnostic risks, and calibration requirements for converted channels.
- Public docs now describe the library with conservative validation claims,
  compact partial low-voltage Arduino ESP32-S3 HIL evidence, and no
  release-grade hardware-validation claim.
- PlatformIO Arduino ESP32-S2/S3 builds are pinned to
  `platformio/espressif32@7.0.1` for more reproducible local and CI package
  resolution.
- Hardware validation matrix now uses per-row evidence columns for setup,
  procedure, expected/actual result, commit, date/time, equipment, log path,
  and operator notes. All hardware rows remain `NOT RUN`.

### Removed

- Deleted implicit copy and move operations for `INA228::INA228`; keep driver
  instances stable and pass them by pointer or reference.
- Removed internal process artifacts and generated raw extraction archives from
  the public docs tree; retained release-relevant status in README,
  `docs/validation/`, `docs/integration/`, compact reference notes, and source
  PDFs.

**Validation**

- Local native tests pass with 138/138 tests on this release checkout.
- Local PlatformIO Arduino builds pass for `esp32s2dev` and `esp32s3dev`.
- GitHub Actions is configured for pure ESP-IDF ESP32-S2/S3 builds, but current
  CI results must be reviewed before claiming ESP-IDF build verification.
- Compact HIL evidence summarizes dirty-worktree Arduino ESP32-S3/COM21 runs:
  a targeted feature sweep with 196 PASS, 0 FAIL, 0 UNKNOWN; a transfer suite
  with 53 PASS, 0 FAIL, 0 UNKNOWN; an 8-hour low-voltage run with 256931 PASS,
  0 FAIL, 48 UNKNOWN; and an incomplete 20-hour attempt with 128416 PASS,
  0 FAIL, 1 UNKNOWN. These remain partial low-voltage evidence only;
  release-grade hardware validation, field validation, high-voltage validation,
  clean-commit soak evidence, and hardware-safety validation are not claimed.

## [1.3.0] - 2026-05-20

### Added
- ESP-IDF component metadata, root `CMakeLists.txt`, and a native
  `examples/esp_idf/basic` application using the ESP-IDF new I2C master driver
  with the same user-visible CLI coverage as the Arduino example.
- `tools/check_idf_example_contract.py` to guard ESP-IDF example structure,
  native-driver dependencies, and CLI parity.
- IDF port implementation notes documenting the framework-neutral core boundary
  and validation status.

### Changed
- Removed the Arduino `millis()` fallback from the driver core. Applications
  should provide `Config::nowMs` when health timestamps or triggered-conversion
  waits need wall-clock time.
- Declared `espidf` framework support in PlatformIO metadata while keeping the
  driver core framework-neutral.
- The ESP-IDF example now exposes the same commands, help, address scan,
  measurement, configuration, calibration, alert, raw-register, health,
  stress, and self-test workflows as the Arduino CLI without including Arduino
  CLI sources or compatibility facades.
- `examples/common/` is now Arduino example glue only; the IDF example owns its
  native stdio CLI, scan/probe, timing, and transport code.
- Release metadata, README installation instructions, and Doxygen project
  metadata now target `v1.3.0`.

### Fixed
- Corrected validation notes: Arduino and ESP-IDF examples provide matching CLI
  coverage, but no checked-in hardware validation artifacts are present.

## [1.2.0] - 2026-05-17

### Changed
- Bring-up CLI no-argument alert commands now read back the active chip state:
  `alatch`, `cnvralert`, `alslow`, `apol`, `sovl`, `suvl`, `bovl`, `buvl`,
  `tmplim`, and `pwrlim`.
- README bring-up notes now document shared-bus probing behavior, shunt
  calibration commands, and alert command query/set forms more explicitly.
- Public Doxygen comments now describe alert flag readback, threshold scaling,
  calibration persistence, and accumulator reset behavior more precisely.

### Fixed
- INA228 address-window probing in the bring-up CLI now performs an address ACK
  preflight before register-level ID reads, avoiding noisy ESP-IDF NACK logs for
  known-empty addresses on mixed I2C buses.
- CLI help now shows alert commands as query-or-set commands instead of
  setter-only commands.

## [1.1.0] - 2026-05-14

### Added
- `SettingsSnapshot` and `getSettings(SettingsSnapshot&)` for cache-only config, calibration, trigger, and health inspection.
- Bring-up CLI `settings`, alert-limit `limits`, and no-argument query forms for `convtime`, `averaging`, and `adcrange`.
- Native tests for calibration clamping, setter rollback, triggered conversion readiness, unsigned raw bus/energy values, and threshold validation.
- Native coverage proving latched `OFFLINE` blocks normal I2C operations without touching the bus while `recover()` remains the explicit recovery path.

### Changed
- Triggered conversions now return `IN_PROGRESS` and block measurement reads with `MEASUREMENT_NOT_READY` until conversion time has elapsed and CNVRF is set.
- Explicit recovery/reset bypass internals now use the shared `ScopedOfflineI2cAllowance` / `_reassertOfflineLatch()` procedure so failed recovery attempts that begin from `OFFLINE` keep the latch asserted.
- Reference documentation now uses human-readable vendor PDF names and compact power-monitor notes under `docs/reference/`.
- Calibration now adjusts `currentLsb()` to the actual programmed `SHUNT_CAL` value when register clamping occurs.
- `SHUNT_TEMPCO` is programmed from the configured coefficient even when temperature compensation is disabled; the enable flag controls use of that coefficient.
- Raw bus voltage and raw energy API types now reflect unsigned device registers.
- Failed `begin()` clears stale config/calibration/trigger state, successful startup no longer increments health counters, and `IN_PROGRESS` remains health-neutral.
- Health behavior is now standardized on latched `OFFLINE`: normal public I2C operations return `BUSY` with `Driver is offline; call recover()` and do not touch I2C until `recover()` succeeds.

### Fixed
- Config and calibration setters no longer commit cached values when I2C writes fail.
- `begin()` and threshold APIs now reject invalid enum values, NaN/Inf, and out-of-range values before touching I2C.
- `recover()` now records identity and MEMSTAT failures in health state.
- CLI trigger reporting now treats `IN_PROGRESS` as an accepted operation and prints granular `I2C_*` errors.

## [1.0.0] - 2026-04-05

### Added
- Initial public release of the INA228 driver library.
- Full register map support for all 20 INA228 registers.
- Managed synchronous driver with 4-state health tracking (UNINIT/READY/DEGRADED/OFFLINE).
- Injected I2C transport (no Wire dependency in library code).
- All ADC operating modes: shutdown, triggered (7 variants), continuous (7 variants).
- Configurable conversion times (50 µs to 4120 µs) and averaging (1 to 1024 samples).
- Shunt full-scale range selection (±163.84 mV or ±40.96 mV).
- Automatic calibration (SHUNT_CAL) based on shunt resistance and max expected current.
- Shunt temperature compensation support (SHUNT_TEMPCO register).
- Configurable conversion delay (0–510 ms in 2 ms steps).
- Measurement API: shunt voltage, bus voltage, temperature, current, power, energy, charge.
- Raw sample readout for all channels.
- 6 alert threshold registers (shunt OV/UV, bus OV/UV, temperature, power).
- Full DIAG_ALRT register support with parsed flag struct.
- Device identity verification (manufacturer ID 0x5449, device ID 0x2281).
- NV memory checksum (MEMSTAT) validation during begin().
- Conversion time estimation based on current configuration.
- Software reset and accumulator reset support.
- probe() diagnostic (raw I2C, no health tracking) and recover() with config reapply.
- Example bringup CLI with interactive serial command interface.
- Native Unity tests for lifecycle, health tracking, and transport layer.
- Auto-generated Version.h from library.json.
- Public lifecycle/config introspection helpers: `isInitialized()` and `getConfig()`.
- Public tracked raw-register helpers: `readRegister16()`, `readRegister24()`, `readRegister40()`, and `writeRegister16()`.
- `Err::CONVERSION_NOT_READY` alias for cross-library uniformity.
- Bringup CLI address-selection, low-level register access, calibration, temperature-compensation, conversion-delay, and alert-threshold commands.

### Changed
- `recover()` now re-validates manufacturer ID, device ID, and MEMSTAT before reapplying cached configuration and calibration.
- Bringup `scan` now includes an INA228-specific address probe, and startup can auto-detect a single healthy INA228 on `0x40..0x4F`.

[Unreleased]: https://github.com/janhavelka/INA228/compare/v3.0.4...HEAD
[3.0.4]: https://github.com/janhavelka/INA228/compare/v3.0.3...v3.0.4
[3.0.3]: https://github.com/janhavelka/INA228/compare/v3.0.1...v3.0.3
[3.0.1]: https://github.com/janhavelka/INA228/compare/v3.0.0...v3.0.1
[3.0.0]: https://github.com/janhavelka/INA228/compare/v2.0.0...v3.0.0
[2.0.0]: https://github.com/janhavelka/INA228/compare/v1.3.0...v2.0.0
[1.3.0]: https://github.com/janhavelka/INA228/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/janhavelka/INA228/compare/v1.1.0...v1.2.0
[1.1.0]: https://github.com/janhavelka/INA228/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/janhavelka/INA228/releases/tag/v1.0.0
