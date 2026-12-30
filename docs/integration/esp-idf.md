# Native ESP-IDF integration

## Boundary

INA228 is a framework-neutral component. An ESP-IDF application owns the
`i2c_master_bus_handle_t`, device handles, pins, clock, serialization, callback
timeout, job deadline, retry, health, and bus-recovery policy. The library stores
only the callback functions and opaque user pointer.

The native example under `examples/esp_idf/basic` uses `app_main`,
`driver/i2c_master.h`, `esp_timer`, FreeRTOS task delays, fixed command buffers,
and a native callback adapter. It contains no Arduino compatibility layer.

## Component use

Place the repository under `components/INA228/` or add its root to
`EXTRA_COMPONENT_DIRS`, as the native example does. The component requires
C++17 and declares `idf >= 6.0.0`. CI builds the example with ESP-IDF v6.0.1
for ESP32-S2 and ESP32-S3.

Keep handles in application-owned context. In this sketch the application
provides the callback bodies, locking, timeouts and error mapping.

```cpp
struct Ina228TransportContext {
  i2c_master_bus_handle_t bus;
  i2c_master_dev_handle_t device;
};

INA228::Status writeRead(uint8_t address,
                         const uint8_t* tx, size_t txLength,
                         uint8_t* rx, size_t rxLength,
                         uint32_t timeoutMs, void* user);
```

Do not expose `esp_err_t` or an IDF handle through a public INA228 type. Do not
reconfigure or recover the bus inside a driver callback. A callback is one
physical transfer attempt and must honor `timeoutMs`.

Handle removal is also fallible. Do not clear or overwrite an owned device/bus
handle until ESP-IDF confirms its removal; retain it for one bounded later
cleanup attempt and surface the original `esp_err_t` through `Status::detail`.

## Fixed-unit configuration

This fragment assumes application-defined `write`, `writeRead`, `transport`,
and `monotonicMilliseconds` symbols.

```cpp
INA228::Config config;
config.i2cWrite = write;
config.i2cWriteRead = writeRead;
config.i2cUser = &transport;
config.nowMs = monotonicMilliseconds;
config.timeUser = nullptr;
config.i2cAddress = 0x41;
config.i2cTimeoutMs = 20;
config.mode = INA228::Mode::CONT_ALL;
config.healthPolicy = INA228::HealthPolicy::PASSIVE;

config.calibration.shuntMicroOhms = 25000;
config.calibration.mode = INA228::CalibrationMode::FROM_MAXIMUM_CURRENT;
config.calibration.maxCurrentMilliAmps = 2500;

config.alerts.latched = false;
config.alerts.conversionReady = false;
config.alerts.slowAlert = false;
config.alerts.activeHigh = false;
```

This example uses 25 mΩ and 2.5 A. The supplied CLI uses 15 mΩ and 10 A.
Select and validate the calibration against your shunt, ADC range and load.

## External owner lifecycle

In the bus-owner task, keep `monitor` and `operationId` alive between calls.
Bind once and start initialization with an application-supplied request token.

```cpp
INA228::INA228 monitor;
INA228::Status status = monitor.bind(config); // validates, zero I2C
uint32_t operationId = 0;
if (status.ok()) {
  status = monitor.startInitialize(requestToken, operationId); // zero I2C
}
```

Only after a successful start, call `monitor.pollJob(nowMs, 1)` once per
activation. Repeat while the return status is `IN_PROGRESS`. A zero budget
can advance a time gate without invoking a transport callback.

The owner must maintain an operation deadline independently of the library.
Before starting, use `getJobLimits()` to ensure the configured conversion wait
plus callback/scheduling allowance fits that deadline. Progress does not renew
the deadline. On expiry call `timeoutJob()`; on cancellation call `cancelJob()`.
Both are idempotent and perform no I2C.

Use one wrap-safe monotonic clock for `config.nowMs` and every timestamp
passed to `pollJob()`, `tick()`, `pollConversionReady()`, `pollMeasurementReady()`
and their wrappers, even when the hook is omitted. Use
`static_cast<uint32_t>(esp_timer_get_time() / 1000)` so the clock advances in
1 ms steps. Polls may be farther apart. At the ESP-IDF default of 100 Hz,
a clock derived from the FreeRTOS tick jumps by 10 ms at each tick boundary.
Crossing that boundary can end a conversion wait too early.

The wait after a trigger or reset write starts at the hook time sampled after
the transport callback succeeds. Without the hook, the next timestamped owner
activation establishes the post-write origin without I2C, then the complete
unchanged device wait elapses. This adds one bus-silent activation; it does not
change transfer budgets, device wait durations, or retries. With no hook,
`isConversionReady()` cannot advance an unresolved trigger; call
`pollConversionReady(nowMs, ...)` or `tick(nowMs)`.

After terminal state, call `takeJobResult(expectedOperationId, result)` once.
A successful take reports delivery, not necessarily job success. Inspect
`result.job.state`, `result.job.status`, and `result.job.effect`. If effect is
`PARTIAL` or `INDETERMINATE`, do not publish the measurement or blindly retry a
side-effecting transfer. `INDETERMINATE` also covers a destructive
`DIAG_ALRT` read that may have consumed evidence before its callback failed.
Reconcile through `invalidateHardwareState()` and verified
reinitialization/readback under application policy.

After initialization or recovery, the first converted read can return
`MEASUREMENT_NOT_READY`. In continuous mode, try the read again on a later
activation. For shutdown and partial modes, follow the
[measurement readiness rule](../../README.md#when-measurements-are-ready).

If either `DIAG_ALRT` read in `startVerifyConfiguration()` fails inconclusively,
the driver keeps synchronization. Take the failed result and check driver
health. If the driver is `OFFLINE` under `LATCH_OFFLINE`, call `recover()` first.
In triggered mode this starts a new conversion. Use
`pollMeasurementReady(nowMs, 1, ready)` because an earlier verification read
may have confirmed the trigger and cleared `CNVRF`. A successful readiness
read completes a pending trigger on `CNVRF` or, if the flag was lost, after the
[upper time bound](../reference/ina228-device-reference.md#timing-and-modes).
This does not recover lost diagnostic evidence.

For a one-shot measurement use `startInstantaneousSample()` from shutdown
or a continuous base mode. Check job success and `validChannels` before using
the payload. A failed job can still carry diagnostic evidence. The trigger
invalidates accumulation. For running totals, use continuous conversion and
a verified accumulator reset, then read without triggering another sample.

## Status mapping

Map IDF failures as precisely as the active API permits:

| IDF result/context | INA228 status |
|---|---|
| success | `OK` |
| definite address NACK | `I2C_NACK_ADDR` |
| definite data NACK | `I2C_NACK_DATA` |
| NACK with phase unavailable | `I2C_NACK_UNKNOWN_PHASE` |
| transfer timeout | `I2C_TIMEOUT` |
| invalid argument | `INVALID_PARAM` |
| arbitration/bus error | `I2C_BUS` |
| other transport failure | `I2C_ERROR` with `esp_err_t` in `detail` |

Initialization maps an address NACK on the first manufacturer-ID read to
`DEVICE_NOT_FOUND`. Later reads preserve the transport error. A generic
`ESP_FAIL` alone cannot identify a NACK phase.

With the ESP-IDF 6.x master-bus API used by the example,
`ESP_ERR_INVALID_RESPONSE` is the documented transfer NACK result. A combined
transmit/receive call does not expose whether that NACK came from the address or
data phase, so normal transfers map it to `I2C_NACK_UNKNOWN_PHASE`; the explicit
`i2c_master_probe()` path maps that response or `ESP_ERR_NOT_FOUND` to
`I2C_NACK_ADDR`. Other unclassified `esp_err_t` values map to `I2C_ERROR`.

## Removal, recovery, and retries

The INA228 core does not call an IDF bus-recovery API. On removal, a bus fault,
or suspected device reset:

1. stop publishing the affected result;
2. cancel/timeout and consume any active inner job;
3. perform application-owned bus recovery if policy permits;
4. call `invalidateHardwareState(cause)` without I2C;
5. start reinitialization and advance it under the original/new owner deadline.

Read retry policy belongs to the application. A callback invoked for a write is
one attempt; if it fails ambiguously, preserve the `INDETERMINATE` effect and
reconcile rather than retrying blindly.

## Local checks

CI currently builds with ESP-IDF v6.0.1. Confirm the locally selected toolchain
before comparing results:

```sh
idf.py --version
python tools/check_idf_example_contract.py
python tools/check_owner_contract.py
python tools/test_run_i2c_hil_parser.py
idf.py -C examples/esp_idf/basic set-target esp32s3 build
idf.py -C examples/esp_idf/basic set-target esp32s2 build
```

Build output is created under `examples/esp_idf/basic/build/`. CI performs both
native ESP-IDF builds and the static contract check. A successful build proves
framework and target compilation only; it is not hardware validation.
