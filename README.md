# INA228

Framework-neutral C++17 driver for the Texas Instruments INA228 power monitor.
Read shunt and bus voltage, die temperature, current, power, energy and charge.
The application owns the I2C bus and clock. It supplies bounded transport
callbacks and controls serialization, deadlines, retries and recovery.

**Release and development versions.** The installation examples pin
[v3.0.4](https://github.com/janhavelka/INA228/releases/tag/v3.0.4).
This guide describes the checked-out source. The stricter fixed-unit
calibration checks and per-channel validity after an observed accumulator
wrap are [unreleased](CHANGELOG.md). On v3.0.4, track observed
wraps in the application until a verified reset.

> Safety: INA228 measurements and ALERT output are monitoring signals, not
> certified safety functions. This library and its examples do not make an
> 85 V system safe. Use appropriate isolation, fusing, creepage/clearance,
> shunt-power analysis, independent protection, and qualified design review.

## Supported environments

- ESP32-S2 and ESP32-S3
- Arduino/PlatformIO
- Native ESP-IDF component use; `idf_component.yml` declares `idf >= 6.0.0`
- Host/native tests
- C++17 or GNU++17

Core files under `include/INA228/` and `src/` contain no Arduino, ESP-IDF,
FreeRTOS, logging, platform delay, or bus-handle dependencies.

## Installation

For a PlatformIO application, pin the current release tag in `platformio.ini`:

```ini
lib_deps =
  https://github.com/janhavelka/INA228.git#v3.0.4
build_unflags =
  -std=gnu++11
build_flags =
  -std=gnu++17
```

If the application already selects C++17 or newer effectively, keep its
existing language-standard settings instead. The INA228 public headers and
implementation require C++17.

Then include the public header:

```cpp
#include <INA228/INA228.h>
```

For native ESP-IDF, place the tagged repository under the application's
`components/INA228/` directory. The root `CMakeLists.txt` registers the library
as an ESP-IDF component and requires C++17. The application still supplies its
own `driver/i2c_master.h` transport; see the native example and
[ESP-IDF integration guide](docs/integration/esp-idf.md).

Release tags are appropriate for normal consumers. Integrators testing an
unreleased fix should pin an exact reviewed commit rather than tracking a
branch.

## Recommended cooperative owner API

The external owner first calls `bind()`, which validates and stores the desired
configuration without touching I2C. It then starts one operation and advances it
with `pollJob(nowMs, maxTransfers)`.

In this fragment the application provides the callbacks, `busContext` and
`requestToken`. Keep the monitor, context and operation ID alive across
owner activations. Run the setup once.

```cpp
INA228::INA228 monitor;
INA228::Config config;
config.i2cWrite = appI2cWrite;
config.i2cWriteRead = appI2cWriteRead;
config.i2cUser = &busContext;
config.i2cAddress = 0x41;
config.i2cTimeoutMs = 20;  // bound for each transport callback
config.mode = INA228::Mode::CONT_ALL;
config.healthPolicy = INA228::HealthPolicy::PASSIVE;

config.calibration.shuntMicroOhms = 25000;
config.calibration.mode = INA228::CalibrationMode::FROM_MAXIMUM_CURRENT;
config.calibration.maxCurrentMilliAmps = 2500;

INA228::Status status = monitor.bind(config);  // zero I2C
uint32_t operationId = 0;
if (status.ok()) {
  status = monitor.startInitialize(requestToken, operationId);  // zero I2C
}
```

If setup succeeded, run the following block once per activation until a
terminal result arrives. Supply the current `nowMs` and check the operation's
deadline on each activation. A budget of one permits at most one callback.

```cpp
status = deadlineExpired ? monitor.timeoutJob() : monitor.pollJob(nowMs, 1);
if (!status.inProgress()) {
  INA228::JobResult result{};
  const auto delivery = monitor.takeJobResult(operationId, result);
  status = delivery.ok() ? result.job.status : delivery;
  // Stop polling. On delivery, also inspect result.job.state and effect.
}
```

Only one cooperative job or unconsumed terminal result exists per instance.
Every successful start returns a nonzero `operationId` and retains the caller's
`requestToken`. `takeJobResult()` checks the operation ID and delivers the
terminal result exactly once. A mismatched ID returns `STALE_RESULT`; a second
take returns `RESULT_NOT_AVAILABLE`. The driver reserves hardware access until
the result is consumed. Cache-only inspection, result take, `end()` and
explicit invalidation remain available.

After initialization, check [when measurements are ready](#when-measurements-are-ready)
before using converted values.

### Job kinds and declared bounds

After `bind()`, `getJobLimits()` reports the maximum callbacks and device wait
for each operation. The driver performs zero retries.

| Job | Class | Maximum transfers | Additional wait |
|---|---|---:|---:|
| `INITIALIZE` | multi-step runtime | 14 | 0 |
| `REINITIALIZE` | multi-step runtime | 14 | 0 |
| `VERIFY_CONFIGURATION` | multi-step runtime | 8 | 0 |
| `INSTANTANEOUS_SAMPLE` | steady-state sample | 11 | conversion, wake-up, delay and timing margin |
| `RESET` | maintenance | 16 | reset startup |
| `ACCUMULATOR_RESET` | multi-step runtime | 2 | 0 |

The transfer count is a maximum, not a requirement. Failure can terminate a job
earlier. `pollJob(..., 0)` is valid and bus-silent; it can advance an elapsed
time gate but cannot call the transport. A positive budget is a maximum for that
call. The library performs no automatic retry.

`Config::nowMs` and explicit timestamps supplied to cooperative/readiness APIs
must use the same wrap-safe monotonic millisecond domain. A successful trigger,
reset, or configured-trigger write starts its software wait only after the
blocking callback returns. With `Config::nowMs`, the driver samples that
post-write time immediately. Without the optional hook, the next explicit
caller timestamp establishes the origin in one bus-silent activation, and the
full unchanged device wait follows. Hookless `isConversionReady()` cannot
advance an unresolved origin; use `pollConversionReady(nowMs, ...)` or
`tick(nowMs)`.

Internal synchronous conveniences never treat a missing timing hook's zero
fallback as an explicit caller timestamp, so they do not consume an unrelated
deferred trigger origin. `tick(nowMs)` is bus-silent when no driver-tracked
trigger is pending; a verified accumulator reset establishes its new epoch
directly and does not require background diagnostic polling.

The caller owns the operation deadline. `timeoutJob()` and `cancelJob()` are
idempotent and bus-silent. Inspect `JobEffect` on every terminal result.

- `NONE`: no unresolved hardware mutation or evidence loss; any successful
  destructive status read was captured in the diagnostic cache;
- `CONFIRMED`: the desired effect was verified;
- `PARTIAL`: an earlier write succeeded but final verification did not;
- `INDETERMINATE`: a failed side-effecting callback may still have changed
  hardware or consumed destructive diagnostic evidence.

After removal, bus recovery, a suspected reset or an external configuration
write, call `invalidateHardwareState(cause)`. Consume any outstanding result,
then run `startReinitialize()` or `recover()` to restore synchronization.
`startVerifyConfiguration()` checks an already synchronized device. A
register mismatch or a failed configuration write requires reinitialization.
After an inconclusive `DIAG_ALRT` failure, take the failed verification
result and check driver health. If the driver is `OFFLINE` under
`LATCH_OFFLINE`, call `recover()` first. In triggered mode this starts a new
conversion.
Use `pollMeasurementReady(nowMs, 1, ready)`. An earlier read may have
confirmed the trigger and cleared `CNVRF`. If the failed read consumed the
flag, a successful readiness check can release a pending trigger after its
[upper time bound](docs/reference/ina228-device-reference.md#timing-and-modes).

### Atomic instantaneous sample

`startInstantaneousSample()` is accepted only after successful calibration and
verified hardware synchronization. `Config::mode` may select any valid INA228
mode for initialization, including a triggered mode. The instantaneous-sample
job itself still requires the active configured base mode to be shutdown or
continuous because that job owns its one-shot transition.

The job verifies critical configuration, triggers all channels, waits without
I2C, captures `DIAG_ALRT`, reads the five instantaneous channels while the
device is shut down, restores the configured mode, and verifies the restore.
Publish measurements only after successful delivery, a successful job and
the required `validChannels` bits. A failed job can set
`hasInstantaneousSample` to return captured diagnostics with invalid channels.
After a triggered conversion the cached mode still reflects `ADC_CONFIG.MODE`.
Select shutdown or continuous mode before starting another cooperative sample
if the configured mode is triggered.

## Calibration contract

Prefer the fixed-unit `CalibrationConfig`:

- `NONE`: voltage and temperature only;
- `FROM_MAXIMUM_CURRENT`: choose the smallest representable current LSB for the
  declared maximum current;
- `EXPLICIT_CURRENT_LSB`: use the declared nanoampere-per-bit design value.

`shuntMicroOhms`, `maxCurrentMilliAmps`, `currentLsbNanoAmps`, `ADCRANGE`, and
`SHUNT_CAL` are planned as one contract. `calculateCalibration()` is pure and
reports the selected/effective LSB, register value, quantization, clamping,
current-register range, and shunt-voltage range. The fixed-unit planner checks
the largest positive CURRENT code (524287) at the programmed `SHUNT_CAL` scale.
It rounds capacity down to whole mA. Unsafe plans fail unless the caller
explicitly sets `allowUnsafePlan`. On success, check the plan's range flags.
The effective LSB reported in whole nA can hide a fractional step.

Legacy float calibration compares the request against the positive limit at
the converted scale. It allows two LSBs for its `2^19` design convention and
float rounding. Fixed-unit plans use the strict limit.

Current, power, energy, charge, and power-threshold conversions require valid
calibration.

When `setAdcRange()` or legacy `setCalibration()` changes the scale, budget
one extra `ADC_CONFIG` write in continuous modes that include shunt or
for an unconfirmed shunt trigger. This restarts the conversion and its wait
even if the chip has finished the one-shot. On write failure, call
`recover()` to restore the previous settings.

<a id="when-measurements-are-ready"></a>

### When measurements are ready

The chip can keep counts from an earlier range or calibration. After
`begin()`, `bind()` with `startInitialize()`, `startReinitialize()`,
`recover()`, a software reset or a range change, shunt voltage, current
and power need a confirmed new conversion.
This applies even when initialization or recovery repeats the same settings.
Changing only the legacy calibration affects current and power.
Until then, affected reads return `MEASUREMENT_NOT_READY` and leave the
output unchanged. This includes `readMeasurement()` and `readIntegerSample()`.

- In continuous mode, repeat the read or call
  `pollMeasurementReady(nowMs, 1, ready)`. The driver checks `CNVRF` in
  `DIAG_ALRT`. The nominal time for a full conversion is about 3.2 ms by
  default or 12.7 s at the slowest settings. At the slowest settings, budget
  12.8 s to cover oscillator tolerance, plus the configured initial delay
  (TI SLYS021A §6.5, §7.3.4 and Table 7-6).
- In shutdown, call `triggerConversion(Mode::TRIG_ALL)` and use
  `pollMeasurementReady()` until ready. Polling alone cannot start the ADC.
- Without shunt conversion, shunt voltage, current and power stay pending.
  Shunt conversion alone releases shunt voltage and current. Power and
  aggregate reads need shunt and bus in the same conversion sequence.
- Bus voltage and temperature need no scale refresh. The usual wait for a
  pending trigger still applies.

`readRawSample()` still returns diagnostic counts. While a refresh is pending,
`convertRawSample()` returns `MEASUREMENT_NOT_READY`. Afterward it returns
`STALE_RESULT` for a sample marked `scaleStale` or from a different nonzero
configuration generation. Each instance rejects its own samples from an
earlier range, calibration or session. It cannot verify the scale of
caller-staged counts (generation zero) or samples from another instance.
Discard those counts on scale changes.

## Accumulator validity

Start a new accumulation epoch with a verified `resetAccumulators()` or
`startAccumulatorReset()` job after initialization, recovery, a trigger, a
device reset or a change to range, calibration, conversion mode, timing or
temperature compensation. Repeating the same legacy calibration also ends
the epoch. Charge requires continuous shunt conversion.
Energy also requires bus conversion.

Once the driver observes `ENERGYOF` or `CHARGEOF`, the affected total stays
invalid until the next verified accumulator reset. An otherwise eligible
`readEnergy()` or `readCharge()` returns `ACCUMULATION_OVERFLOW` for that
channel. The other channel can still be valid. Acknowledging a diagnostic
event cannot restore a total. A verified reset clears both totals and the
obsolete snapshot bits while retaining unacknowledged event history.

Always check `energyValid` and `chargeValid` on aggregate reads.
`readMeasurement()` skips known wrapped totals. `readRawSample()` still
returns the raw counts and can clear the hardware flags. Without calibration
both raw totals are invalid. Both calls report the overflow bits seen in
that sample, even when neither total is eligible. A clear bit can accompany
an invalid total. A wrap can escape detection between I²C transfers or when
`readRegister40()` clears a flag before the driver observes it.

## Identity and diagnostics

Initialization requires manufacturer ID `0x5449`, parses DEVICE_ID DIEID bits
15:4 as `0x228`, and treats bits 3:0 as a separate revision. Revision acceptance
is controlled by `supportedRevisionMask`; the default accepts revision 1.
Initialization also requires `DIAG_ALRT.MEMSTAT`.

`DIAG_ALRT` contains configuration and clear-on-read/live evidence. Cooperative
operations use deterministic configuration writes rather than an unsafe
read-modify-write. `DiagnosticEvents` retains latest, newly observed, sticky,
and first-observed timestamps in fixed storage. Reading or acknowledging this
cache is bus-silent. Acknowledgement does not claim that hardware has been read.
It also clears matching event bits in `DiagAlertSnapshot`; unacknowledged
evidence survives recovery and may be older than current hardware status.

## Health, ownership, and concurrency

`HealthPolicy::PASSIVE` is the default. Transfer counters and last
success/error information remain diagnostic, but the library does not suppress
an owner-requested transaction or take recovery authority. The legacy
`LATCH_OFFLINE` policy blocks runtime jobs and normal scalar I2C calls once
latched. Initialize, reinitialize and software reset can pass the latch.
The library's `probe()` checks the two ID registers without health tracking.

Under `PASSIVE`, failed transfers report `DEGRADED` even after the configured
offline threshold. Only `LATCH_OFFLINE` escalates to `OFFLINE`. Successful I/O
or verified recovery returns `READY` and clears the current failure streak;
recovery preserves counters and recorded error history. A successful
`bind()` starts a new session and resets those counters. Initial bring-up
and reinitialization after explicit invalidation do not count as tracked I2C.

Instances are neither thread-safe nor ISR-safe. The application must serialize
all calls and must not re-enter an instance from its transport or time callback.
The core owns no task, queue, mutex, allocation, delay, retry loop, or bus.
Transport callbacks must honor `i2cTimeoutMs` and return the most precise status
available (`I2C_NACK_ADDR`, `I2C_NACK_DATA`, `I2C_NACK_UNKNOWN_PHASE`,
`I2C_TIMEOUT`, `I2C_BUS`, or `I2C_ERROR`).

Every fallible API returns `Status { code, detail, msg }`. `msg` always points
to static storage; `detail` carries transport- or implementation-specific
numeric context and must not be treated as a portable error code. `ok()` means
only `code == OK`; `IN_PROGRESS` is a nonterminal state exposed separately by
`inProgress()`. Output parameters remain unchanged on non-OK status unless the
specific API explicitly documents readiness-output clearing.

## Other API groups

The public surface remains complete, but integration code should distinguish:

- Recommended cooperative owner operations: `bind`, cooperative starts, `pollJob`,
  cancellation/timeout, cache-only state/result/diagnostic access, and explicit
  invalidation.
- Pure helpers: calibration planning, identity parsing, register encoding,
  conversion, and timing calculations.
- Synchronous calls such as `begin()`, `recover()`, `resetAccumulators()` and
  typed reads can use multiple bounded callbacks in one call.
- Use `startReset()`, `pollJob()` and `takeJobResult()` for a software reset.
  See [when measurements are ready](#when-measurements-are-ready).
  The deprecated `softReset()` returns `INVALID_CONFIG` without I2C. Reset
  and scale changes can invalidate alert thresholds. Check
  `SettingsSnapshot::thresholdsDirty` and reapply the required limits.
  The advisory remains set until a fresh bind or teardown.
- Diagnostic/advanced operations: raw register access and destructive status or
  accumulator reads. Raw writes can desynchronize cache and hardware; explicitly
  invalidate/reconcile afterward.

No public hardware API is safe to call during an active cooperative job or an
unconsumed terminal-result window. Only APIs documented as cache-only,
bus-silent, or lifecycle cleanup may be used there.

## Arduino and ESP-IDF examples

- `examples/01_basic_bringup_cli/` is an Arduino diagnostic CLI. It uses the
  cooperative lifecycle for initialization, integer sampling, resets, and
  reinitialization. Board pins and `Wire` transport live under `examples/common`.
- `examples/esp_idf/basic/` is native ESP-IDF code using `app_main`,
  `driver/i2c_master.h`, `esp_timer`, FreeRTOS delays, fixed C buffers, and an
  injected native transport. It does not use Arduino compatibility types.

Both examples use a 15 mΩ/10 A demonstration profile. Replace it with the
actual Kelvin-sensed shunt and validated maximum current for your hardware.
The Arduino example defaults to GPIO8 SDA, GPIO9 SCL, and address `0x40`, then
attempts INA228 discovery during startup. Override the pins, bus settings,
address, and calibration for the actual board before connecting a load.

Both CLIs share command names, aliases and framed HIL commands. Raw writes
require an explicit trailing `confirm`. Review the [CLI and HIL reference](docs/CLI.md)
and the [Arduino](examples/01_basic_bringup_cli/README.md) or
[ESP-IDF](examples/esp_idf/basic/README.md) example before using service commands.

On Windows, build, upload, and monitor this repository's Arduino example
through the checked-in wrapper:

```powershell
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s3dev -t upload --upload-port COMx
.\scripts\pio.cmd device monitor -e esp32s3dev -p COMx
```

Use `esp32s2dev` for the supplied ESP32-S2 environment.

See [ESP-IDF integration](docs/integration/esp-idf.md), the
[device reference](docs/reference/ina228-device-reference.md), and the
[validation status](docs/validation/validation-status.md).

## Build and validation

Repository and CI builds use PlatformIO Core `6.1.19` and pin PIOArduino
`55.03.311`, which supplies
Arduino-ESP32 `3.3.11` and ESP-IDF `5.5.5`. The Arduino diagnostic CLI `version`
command prints the running framework versions and detected flash/PSRAM so HIL
evidence can verify the firmware stack instead of relying only on build logs.

```powershell
.\scripts\pio.cmd test -e native
.\scripts\pio.cmd run -e esp32s2dev
.\scripts\pio.cmd run -e esp32s3dev
python tools/check_core_timing_guard.py
python tools/check_owner_contract.py
python tools/check_cli_contract.py
python tools/check_idf_example_contract.py
python tools/test_cli_regressions.py
python tools/test_run_i2c_hil_parser.py
python tools/run_i2c_hil.py --parser-self-test
python tools/run_i2c_hil.py --dry-run --suite exhaustive --include-not-run --benchmark-count 100
python scripts/generate_version.py check
doxygen Doxyfile
```

CI also builds the native example with ESP-IDF v6.0.1 for ESP32-S2 and
ESP32-S3. See [validation status](docs/validation/validation-status.md) for
dated CI results, historical hardware runs and remaining physical checks.

## Versioning

`library.json` is the version source of truth. `include/INA228/Version.h` is
generated; do not edit it directly.

```sh
python scripts/generate_version.py bump patch
# Or set an explicit release version:
python scripts/generate_version.py set X.Y.Z
python scripts/generate_version.py check
# Rewrite the generated files from library.json without changing the version:
python scripts/generate_version.py sync
```

The generator synchronizes `Version.h`, `idf_component.yml`, and Doxygen's
project version from `library.json`. `check` verifies they agree and fails
otherwise. PlatformIO also runs it as `pre:` and `post:` extra scripts; the
`post:` run adds the build time and commit to project sources only, so repeat
builds reuse the compiled framework.

## License

MIT. See [LICENSE](https://github.com/janhavelka/INA228/blob/main/LICENSE).
