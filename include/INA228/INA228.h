/// @file INA228.h
/// @brief Main driver class for INA228 85-V, 20-bit power/energy/charge monitor
/// @warning The driver and examples do not provide isolation, fusing,
/// creepage/clearance, or electrical safety protection. High-voltage systems
/// require qualified hardware design, validation, and operating procedures.
/// The 85-V input capability is an IC rating, not a system safety rating.
/// Do not connect non-isolated or high-energy rails to development boards,
/// debug probes, or USB-connected PCs without appropriate protection.
#pragma once

#include <cstddef>
#include <cstdint>
#include "INA228/Status.h"
#include "INA228/Config.h"
#include "INA228/CommandTable.h"
#include "INA228/Version.h"

namespace INA228 {

/// @brief Driver state for health monitoring.
enum class DriverState : uint8_t {
  UNINIT,    ///< No initialized driver session
  READY,     ///< Operational, consecutiveFailures == 0
  DEGRADED,  ///< Transport failures; PASSIVE stays here until successful I/O/recovery
  OFFLINE    ///< LATCH_OFFLINE only: consecutiveFailures >= offlineThreshold
};

/// @brief Converted measurement result.
struct Measurement {
  float shuntVoltageV = 0.0f;  ///< Shunt voltage in volts
  float busVoltageV = 0.0f;    ///< Bus voltage in volts
  float temperatureC = 0.0f;   ///< Die temperature in Celsius
  float currentA = 0.0f;       ///< Current in amperes
  float powerW = 0.0f;         ///< Power in watts
  double energyJ = 0.0;        ///< Accumulated energy in joules
  double chargeC = 0.0;        ///< Accumulated charge in coulombs
  bool energyValid = false;    ///< True when energyJ is valid for this read
  bool chargeValid = false;    ///< True when chargeC is valid for this read
  bool energyOverflow = false; ///< ENERGYOF in this sample's DIAG_ALRT
  bool chargeOverflow = false; ///< CHARGEOF in this sample's DIAG_ALRT
  bool mathOverflow = false;   ///< MATHOF was observed before accumulator read
  bool diagAlertValid = false; ///< True when diagAlertRaw came from DIAG_ALRT
  uint16_t diagAlertRaw = 0;   ///< DIAG_ALRT captured before accumulator reads
};

/// @brief Raw measurement register values.
///
/// The driver records the generation and scale state before reading any counts.
/// A later DIAG_ALRT read cannot establish the scale of these earlier counts.
struct RawSample {
  int32_t vshunt = 0;   ///< Raw shunt voltage (20-bit, signed, bits 23:4)
  uint32_t vbus = 0;    ///< Raw bus voltage (20-bit, unsigned, bits 23:4)
  int16_t dietemp = 0;  ///< Raw die temperature (16-bit, signed)
  int32_t current = 0;  ///< Raw current (20-bit, signed, bits 23:4)
  uint32_t power = 0;   ///< Raw power (24-bit, unsigned)
  uint64_t energy = 0;  ///< Raw energy (40-bit, unsigned)
  int64_t charge = 0;   ///< Raw charge (40-bit, signed)
  bool energyValid = false;    ///< True when raw energy is valid for this read
  bool chargeValid = false;    ///< True when raw charge is valid for this read
  bool energyOverflow = false; ///< ENERGYOF in this sample's DIAG_ALRT
  bool chargeOverflow = false; ///< CHARGEOF in this sample's DIAG_ALRT
  bool mathOverflow = false;   ///< MATHOF was observed before accumulator read
  bool diagAlertValid = false; ///< True when diagAlertRaw came from DIAG_ALRT
  uint16_t diagAlertRaw = 0;   ///< DIAG_ALRT captured before accumulator reads
  uint32_t configurationGeneration = 0; ///< Driver generation, or zero for caller-staged counts
  bool scaleStale = false;     ///< Counts may reflect reset defaults or an earlier scale
};

/// @brief Fixed-unit integer measurement sample for bounded poll consumers.
///
/// Values are rounded to the nearest integer engineering unit. Current and
/// power require a valid SHUNT_CAL/current-LSB contract.
struct IntegerSample {
  int32_t shuntMicrovolts = 0;     ///< Shunt voltage in microvolts
  uint32_t busMillivolts = 0;      ///< Bus voltage in millivolts
  int32_t dieTemperatureMilliC = 0; ///< Die temperature in milli-degrees C
  int32_t currentMilliamps = 0;    ///< Current in milliamps
  uint32_t powerMilliwatts = 0;    ///< Power in milliwatts
  bool diagAlertValid = false;     ///< True when diagAlertRaw came from DIAG_ALRT
  uint16_t diagAlertRaw = 0;       ///< DIAG_ALRT captured before current-derived reads
};

/// @brief Snapshot of cached settings and runtime state without I2C access.
struct SettingsSnapshot {
  bool initialized = false;             ///< True after verified initialization
  DriverState state = DriverState::UNINIT; ///< Current transport-health state
  uint8_t i2cAddress = 0x40;            ///< Bound 7-bit device address
  uint32_t i2cTimeoutMs = 0;            ///< Bound per-transaction timeout
  uint8_t offlineThreshold = 0;         ///< Consecutive-failure OFFLINE threshold
  bool hasNowMsHook = false;            ///< True when Config::nowMs is configured
  Mode mode = Mode::CONT_ALL;           ///< Cached ADC_CONFIG.MODE field
  ConvTime vbusConvTime = ConvTime::US_1052; ///< Cached bus-voltage conversion time
  ConvTime vshuntConvTime = ConvTime::US_1052; ///< Cached shunt conversion time
  ConvTime vtempConvTime = ConvTime::US_1052; ///< Cached temperature conversion time
  Averaging averaging = Averaging::AVG_1; ///< Cached ADC averaging selection
  AdcRange adcRange = AdcRange::MV_163_84; ///< Cached shunt ADC range
  float shuntResistanceOhm = 0.0f;      ///< Legacy shunt value, zero for fixed-unit calibration
  float maxExpectedCurrentA = 0.0f;     ///< Legacy maximum, zero for fixed-unit calibration
  bool tempCompEnabled = false;         ///< Cached temperature-compensation state
  uint16_t shuntTempCoeffPpmC = 0;      ///< Cached shunt coefficient in ppm/C
  uint8_t convDelayMs2 = 0;             ///< Cached conversion delay in 2-ms units
  float currentLsb = 0.0f;             ///< Actual amps/LSB used for converted current-derived values
  uint16_t shuntCal = 0;               ///< Desired SHUNT_CAL value, even before initialization
  bool calibrated = false;             ///< True when SHUNT_CAL/currentLsb are usable and hardware is clean
  bool calibrationClamped = false;     ///< True when requested calibration was clamped to SHUNT_CAL range
  bool maxCurrentExceedsShuntRange = false; ///< True when max A * shunt ohms exceeds ADC full-scale
  bool hardwareDirty = false;          ///< True after unresolved partial config/calibration hardware state
  uint64_t dirtyRegisterMask = 0;      ///< Bit mask of possibly dirty registers, indexed by register address
  Status hardwareDirtyCause{};         ///< First failure/status that made hardwareDirty true
  bool thresholdsDirty = false;        ///< Sticky advisory that thresholds may not match active scale
  bool triggeredConversionPending = false; ///< Triggered MODE conversion still awaits confirmation
  uint32_t triggeredConversionStartMs = 0; ///< Stored origin; zero is also a valid timestamp
};

/// @brief Diagnostic, alert configuration, and alert flag bits from DIAG_ALRT.
/// @note Values produced by readDiagAlert() come from a destructive hardware
/// read. That read can clear CNVRF and latched limit status bits according to
/// the INA228 datasheet; it does not clear ENERGYOF, CHARGEOF, or MATHOF.
struct DiagAlert {
  bool alatch = false;     ///< Alert latch enabled
  bool cnvr = false;       ///< Conversion ready on ALERT pin
  bool slowAlert = false;  ///< Alert on averaged value
  bool apol = false;       ///< Alert polarity (true = active-high)
  bool energyOF = false;   ///< Energy register overflowed
  bool chargeOF = false;   ///< Charge register overflowed
  bool mathOF = false;     ///< Arithmetic overflow
  bool tmpOL = false;      ///< Temperature over-limit
  bool shntOL = false;     ///< Shunt over-voltage
  bool shntUL = false;     ///< Shunt under-voltage
  bool busOL = false;      ///< Bus over-voltage
  bool busUL = false;      ///< Bus under-voltage
  bool pOL = false;        ///< Power over-limit
  bool cnvrf = false;      ///< Conversion ready flag
  bool memstat = false;    ///< Memory status (true = OK)
};

/// @brief Cache-only preserved DIAG_ALRT evidence from prior driver reads.
/// @note This snapshot does not touch I2C and may be older than the current
/// hardware state. It exists so internal CNVRF polling does not discard alert
/// evidence when a DIAG_ALRT read clears hardware status bits. Clearable/event
/// evidence is sticky until acknowledgeDiagnosticEvents() clears matching bits
/// or bind()/begin()/end() clears the cache. Recovery and reset preserve evidence;
/// accumulator reset clears accumulator/CNVRF evidence. Alert config bits and
/// MEMSTAT reflect the latest captured read.
struct DiagAlertSnapshot {
  bool valid = false;       ///< True after the driver captured a DIAG_ALRT value
  uint16_t raw = 0;         ///< Preserved DIAG_ALRT evidence plus latest config/MEMSTAT bits
  DiagAlert diag{};         ///< Parsed DIAG_ALRT fields
  uint32_t capturedMs = 0;  ///< Owner poll/hook capture time; zero is valid or unavailable by context
};

/// @brief SHUNT_CAL plan with fixed-unit reporting.
/// Fixed-unit requests use the programmed scale for capacity. Legacy float
/// plans report capacity from rounded nA and check admission in amperes.
struct CalibrationPlan {
  uint16_t shuntCal = 0;                 ///< Planned SHUNT_CAL register value
  uint32_t selectedCurrentLsbNanoAmps = 0; ///< Requested/selected CURRENT_LSB
  uint32_t effectiveCurrentLsbNanoAmps = 0; ///< Effective CURRENT_LSB rounded to whole nA
  uint32_t representableCurrentMilliAmps = 0; ///< Positive CURRENT capacity in whole mA
  uint32_t shuntFullScaleMicrovolts = 0; ///< Active shunt ADC full-scale voltage
  bool quantized = false;                ///< True when the two reported whole-nA values differ
  bool clamped = false;                  ///< True when SHUNT_CAL was clamped
  bool maxCurrentExceedsShuntRange = false; ///< Requested current exceeds shunt ADC range
  bool maxCurrentExceedsCurrentRegister = false; ///< Requested current exceeds CURRENT range
};

/// @brief Parsed DEVICE_ID identity fields.
struct DeviceIdentity {
  uint16_t manufacturerId = 0; ///< Raw MANUFACTURER_ID register
  uint16_t dieId = 0;          ///< Parsed 12-bit die identifier
  uint8_t revision = 0;        ///< Parsed 4-bit silicon revision
};

/// @brief Verification relationship between desired cache and hardware.
enum class HardwareState : uint8_t {
  UNBOUND,
  UNKNOWN,
  SYNCHRONIZED,
  RESYNC_REQUIRED
};

/// @brief One coherent cooperative hardware operation at a time.
enum class JobKind : uint8_t {
  NONE,
  INITIALIZE,
  REINITIALIZE,
  VERIFY_CONFIGURATION,
  INSTANTANEOUS_SAMPLE,
  RESET,
  ACCUMULATOR_RESET
};

/// @brief Observable lifecycle of the most recent cooperative operation.
enum class JobState : uint8_t {
  IDLE,
  ACTIVE,
  SUCCEEDED,
  FAILED,
  CANCELLED,
  TIMED_OUT
};

/// @brief What is known about hardware effects at a terminal boundary.
enum class JobEffect : uint8_t {
  NONE,          ///< No unresolved mutation/evidence loss; successful read effects were captured
  CONFIRMED,     ///< Desired state was verified by readback
  PARTIAL,       ///< A prior write succeeded but the operation did not verify
  INDETERMINATE  ///< A failed side-effecting transfer may have changed hardware/evidence
};

/// @brief Scheduling class for cooperative operations.
enum class OperationClass : uint8_t {
  STEADY_STATE,
  MULTI_STEP_RUNTIME,
  MAINTENANCE
};

/// @brief Declared worst-case work for one job; retries are always zero.
struct JobLimits {
  OperationClass operationClass = OperationClass::MULTI_STEP_RUNTIME; ///< Scheduling class
  uint16_t maxTransfers = 0;          ///< Maximum transport callbacks
  uint32_t maxWaitMicroseconds = 0;   ///< Maximum driver-required wait time
  uint8_t maxRetries = 0;             ///< Driver retry count; always zero
};

/// @brief Fixed diagnostic event cache; acknowledgement is bus-silent.
struct DiagnosticEvents {
  bool valid = false;                  ///< True after diagnostic evidence was captured
  uint16_t latestRaw = 0;              ///< Most recently observed DIAG_ALRT value
  uint16_t newlyObservedEvents = 0;    ///< Event bits first seen in the latest capture
  uint16_t stickyEvents = 0;           ///< Retained event bits awaiting acknowledgement
  uint32_t observedAtMs = 0;           ///< Timestamp of the latest event-bearing capture
  uint32_t firstObservedAtMs[16] = {}; ///< First-observed timestamp by register bit
};

/// @brief Valid-channel bits for InstantaneousSample::validChannels.
enum ChannelFlag : uint16_t {
  CHANNEL_SHUNT_VOLTAGE_VALID = 1U << 0,
  CHANNEL_BUS_VOLTAGE_VALID   = 1U << 1,
  CHANNEL_TEMPERATURE_VALID   = 1U << 2,
  CHANNEL_CURRENT_VALID       = 1U << 3,
  CHANNEL_POWER_VALID         = 1U << 4
};

/// @brief Atomically committed result of one triggered conversion sequence.
struct InstantaneousSample {
  uint32_t operationId = 0;            ///< Driver-assigned operation identity
  uint32_t requestToken = 0;           ///< Caller-supplied correlation token
  uint32_t configurationGeneration = 0; ///< Configuration generation used
  uint32_t capturedAtMs = 0;           ///< Readiness/diagnostic capture timestamp
  uint16_t validChannels = 0;          ///< Bitwise ChannelFlag validity mask
  RawSample raw{};                     ///< Committed raw channel values
  IntegerSample values{};              ///< Committed fixed-unit values
  DiagnosticEvents diagnostics{};      ///< Diagnostic evidence captured with the sample
};

/// @brief Cache-only cooperative job state.
/// Configuration generations continue across sessions of this instance.
/// Initialization starts at the previous generation and advances it on success.
/// The 32-bit counter skips zero on wrap.
struct JobSnapshot {
  JobKind kind = JobKind::NONE;         ///< Operation kind
  JobState state = JobState::IDLE;     ///< Current lifecycle state
  JobEffect effect = JobEffect::NONE;  ///< Known hardware-effect boundary
  uint32_t operationId = 0;            ///< Driver-assigned operation identity
  uint32_t requestToken = 0;           ///< Caller-supplied correlation token
  uint32_t startConfigurationGeneration = 0; ///< Generation captured at start
  uint32_t configurationGeneration = 0; ///< Current configuration generation
  uint32_t startedAtMs = 0;            ///< Start timestamp, or zero if unavailable
  uint32_t finishedAtMs = 0;           ///< Terminal timestamp, or zero if unavailable
  uint16_t phase = 0;                  ///< Internal phase exposed for diagnostics
  uint16_t transfersCompleted = 0;     ///< Completed transport callbacks
  bool resultAvailable = false;        ///< True while terminal result is unconsumed
  Status status{};                     ///< Current or terminal status
};

/// @brief Exactly-once terminal result returned by takeJobResult().
struct JobResult {
  JobSnapshot job{};                   ///< Terminal job snapshot
  bool hasInstantaneousSample = false; ///< Payload present. Check job success and validChannels before use.
  InstantaneousSample instantaneousSample{}; ///< Optional committed sample
};

/// @brief Cooperative external-owner INA228 driver with bounded synchronous conveniences.
///
/// Instances are not thread-safe or ISR-safe. Applications must serialize API
/// calls, provide any shared-bus locking outside the driver, and ensure
/// transport/time callbacks do not re-enter the same INA228 instance.
/// The driver does not own or configure the I2C bus; bus creation, locking,
/// recovery, pins, pull-ups, and platform handles belong to the application
/// or an injected transport adapter.
/// Measurements and ALERT output are monitoring signals only, not certified
/// safety functions or substitutes for independent hardware protection.
/// Unless a method explicitly documents different behavior, output parameters
/// are committed only when Status::Ok() is returned and remain unchanged on
/// non-OK status. Readiness APIs are the exception: they clear their @p ready
/// output before polling, including on error.
class INA228 {
public:
  INA228() = default;

  INA228(const INA228&) = delete;
  INA228& operator=(const INA228&) = delete;
  INA228(INA228&&) = delete;
  INA228& operator=(INA228&&) = delete;

  // =========================================================================
  // Lifecycle
  // =========================================================================

  /// Validate and retain desired configuration without touching I2C.
  /// Rebinding is rejected while a job or unconsumed result exists.
  /// @param config Desired driver and transport configuration
  /// @return Status::Ok() when bound; a validation or lifecycle error otherwise
  Status bind(const Config& config);

  /// Start staged identity/configuration/calibration initialization.
  /// After success, scaled reads can return MEASUREMENT_NOT_READY until
  /// a new conversion is confirmed. See begin() for readiness handling.
  /// @param requestToken Caller-defined correlation token
  /// @param operationId Receives the new driver-assigned operation identity
  /// @return Status::Ok() when started, or a precondition error
  Status startInitialize(uint32_t requestToken, uint32_t& operationId);

  /// Start the same verified sequence after invalidation or reappearance.
  /// Even with unchanged settings, scaled reads can return MEASUREMENT_NOT_READY
  /// until a new conversion is confirmed. See begin().
  /// @param requestToken Caller-defined correlation token
  /// @param operationId Receives the new driver-assigned operation identity
  /// @return Status::Ok() when started, or a precondition error
  Status startReinitialize(uint32_t requestToken, uint32_t& operationId);

  /// Start a read-only verification of cached identity and writable registers.
  ///
  /// Inconclusive transport failures preserve the last synchronized state and
  /// accumulator epoch. A semantic mismatch, definite address absence,
  /// identity/revision failure, or MEMSTAT failure disproves that state and
  /// requires verified reinitialization.
  /// After an inconclusive DIAG_ALRT failure, take the failed result and
  /// check driver health. If the driver is OFFLINE under LATCH_OFFLINE,
  /// call recover() first. In triggered mode this starts a new conversion.
  /// Use pollMeasurementReady(nowMs, 1, ready) to check completion. An earlier
  /// read may have confirmed the trigger and cleared the live CNVRF flag.
  /// @param requestToken Caller-defined correlation token
  /// @param operationId Receives the new driver-assigned operation identity
  /// @return Status::Ok() when started, or a precondition error
  Status startVerifyConfiguration(uint32_t requestToken, uint32_t& operationId);

  /// Start one trigger/wait/diagnostic/five-channel/restore operation.
  ///
  /// Requires initialized, synchronized hardware, valid calibration, and a
  /// shutdown or continuous base mode. Starting is bus-silent. Completion is
  /// delivered exactly once through takeJobResult() after pollJob() terminates.
  /// After a triggered conversion completes, select shutdown or a continuous
  /// mode with setMode() before starting this operation.
  /// @param requestToken Caller-defined correlation token
  /// @param operationId Receives the new driver-assigned operation identity
  /// @return Status::Ok() when started, or a precondition error
  Status startInstantaneousSample(uint32_t requestToken, uint32_t& operationId);

  /// Start staged software reset followed by full verified initialization.
  ///
  /// Requires initialized, synchronized hardware and is bus-silent until
  /// pollJob() performs the reset write. The startup wait begins after that
  /// callback returns and the terminal result remains available exactly once.
  /// After reset, shunt voltage, current and power return MEASUREMENT_NOT_READY
  /// until a new conversion refreshes them. In shutdown, call
  /// triggerConversion(Mode::TRIG_ALL) first. Use pollMeasurementReady()
  /// for that trigger or for continuous conversion with shunt and bus enabled.
  /// @param requestToken Caller-defined correlation token
  /// @param operationId Receives the new driver-assigned operation identity
  /// @return Status::Ok() when started, or a precondition error
  Status startReset(uint32_t requestToken, uint32_t& operationId);

  /// Start staged accumulator reset and readback verification.
  /// Only successful verification starts a new epoch free of prior wraps.
  /// @param requestToken Caller-defined correlation token
  /// @param operationId Receives the new driver-assigned operation identity
  /// @return Status::Ok() when started, or a precondition error
  Status startAccumulatorReset(uint32_t requestToken, uint32_t& operationId);

  /// Advance the active job with at most @p maxTransfers transport callbacks.
  /// A zero budget is valid and can advance an elapsed wait gate without I2C.
  /// Timed write transitions use Config::nowMs after callback return, or use
  /// the next call's @p nowMs as a bus-silent origin when the hook is unset.
  /// Explicit and hooked timestamps must share the 1 ms clock described by NowMsFn.
  /// There are no driver retries.
  /// @param nowMs Current monotonic timestamp in milliseconds
  /// @param maxTransfers Maximum transport callbacks permitted on this call
  /// @return Err::IN_PROGRESS while active, Status::Ok() at success, or the terminal error
  Status pollJob(uint32_t nowMs, uint8_t maxTransfers);

  /// Cancel the active job with no I2C. Partial writes require resync.
  /// @return Err::CANCELLED when cancelled, Status::Ok() when idle
  Status cancelJob();

  /// Cancel as an owner deadline expiry with no I2C.
  /// @return Err::OPERATION_TIMEOUT on expiry, Status::Ok() when idle
  Status timeoutJob();

  /// Return the current job snapshot without I2C.
  /// @param out Receives the current snapshot
  /// @return Status::Ok()
  Status getJobState(JobSnapshot& out) const;

  /// Consume one terminal result exactly once and without I2C.
  /// @param expectedOperationId Operation identity expected by the caller
  /// @param out Receives the matching terminal result
  /// @return Status::Ok(), or a result-availability/identity error
  Status takeJobResult(uint32_t expectedOperationId, JobResult& out);

  /// Mark cached hardware verification invalid without I2C.
  /// An OK cause is normalized to Err::HARDWARE_STATE_UNKNOWN.
  /// @param cause Reason for invalidation
  /// @return Status::Ok(), or a lifecycle error
  Status invalidateHardwareState(const Status& cause);

  /// @brief Return the cache-to-hardware verification state without I2C.
  /// @return Current hardware verification state
  HardwareState hardwareState() const { return _hardwareState; }

  /// Return verified identity without I2C.
  /// @param out Receives cached verified identity
  /// @return Status::Ok(), or an initialization/verification error
  Status getDeviceIdentity(DeviceIdentity& out) const;

  /// Return the selected/effective fixed-unit calibration plan without I2C.
  /// @param out Receives the cached calibration plan
  /// @return Status::Ok(), or an initialization/calibration error
  Status getCalibrationPlan(CalibrationPlan& out) const;

  /// Return diagnostic event lifecycle state without I2C.
  /// @param out Receives retained diagnostic evidence
  /// @return Status::Ok()
  Status getDiagnosticEvents(DiagnosticEvents& out) const;

  /// Acknowledge retained event bits without reading DIAG_ALRT.
  /// Clears matching preserved bits in DiagAlertSnapshot as well. This does
  /// not restore a wrapped accumulator. Bits outside the acknowledgeable event
  /// mask are ignored. latestRaw remains historical.
  /// @param mask DIAG_ALRT event bits to remove from sticky evidence
  /// @return Status::Ok()
  Status acknowledgeDiagnosticEvents(uint16_t mask);

  /// Pure fixed-unit calibration planner; performs no I2C.
  /// Uses the programmed SHUNT_CAL scale and maximum positive CURRENT code
  /// to compute capacity, rounding down only at whole mA. The rounded nA
  /// fields are for reporting. Insufficient capacity requires allowUnsafePlan.
  /// @param config Fixed-unit calibration request
  /// @param range Shunt ADC full-scale selection
  /// @param out Receives the plan on success. Unchanged on failure.
  /// @return Status::Ok(), or a calibration validation/range error
  static Status calculateCalibration(const CalibrationConfig& config,
                                     AdcRange range, CalibrationPlan& out);

  /// Pure DEVICE_ID parser; revision policy is applied during initialization.
  /// @param manufacturerId Raw MANUFACTURER_ID register value
  /// @param deviceId Raw DEVICE_ID register value
  /// @param out Receives parsed identity on success
  /// @return Status::Ok(), or a manufacturer/die identity error
  static Status parseDeviceIdentity(uint16_t manufacturerId, uint16_t deviceId,
                                    DeviceIdentity& out);

  /// Return exact transfer/wait/retry bounds for the current desired profile.
  /// @param kind Cooperative operation kind
  /// @param out Receives the declared bounds
  /// @return Status::Ok(), Err::NOT_BOUND or Err::INVALID_PARAM for unsupported kinds
  Status getJobLimits(JobKind kind, JobLimits& out) const;

  /// Initialize the driver with configuration
  /// @param config Configuration including transport callbacks and calibration
  /// @return Status::Ok() on success. A definite address NACK on the first
  /// MANUFACTURER_ID read maps to DEVICE_NOT_FOUND. Later reads preserve
  /// the transport error code.
  /// @note Startup verifies MEMSTAT by reading DIAG_ALRT. The observed evidence
  /// is preserved in getDiagAlertSnapshot(), but the hardware read can still
  /// clear CNVRF and latched diagnostic evidence.
  /// @note Shunt voltage, current and power return MEASUREMENT_NOT_READY
  /// until a new conversion confirms their scale. In continuous mode repeat
  /// the read or call pollMeasurementReady(). In shutdown first call
  /// triggerConversion(Mode::TRIG_ALL), then use pollMeasurementReady().
  /// Shunt voltage and current need shunt conversion. Power also needs bus.
  /// @note If @p config selects a triggered mode without Config::nowMs, a
  /// successful initialization leaves its conversion origin unresolved until
  /// pollJob(), pollConversionReady(), pollMeasurementReady(), or tick()
  /// supplies the next explicit timestamp. Snapshot timestamp zero does not
  /// distinguish an unresolved origin from a valid wrapped timestamp.
  Status begin(const Config& config);

  /// Process pending operations (call regularly from loop)
  /// @param nowMs Current monotonic timestamp in milliseconds. This timestamp
  /// is used directly for triggered-conversion deadline checks.
  /// @note This is bus-silent unless a driver-tracked triggered conversion is
  /// pending. Once its software deadline elapses, this can perform a
  /// status-clearing DIAG_ALRT read; observed evidence is preserved in
  /// getDiagAlertSnapshot().
  void tick(uint32_t nowMs);

  /// End the driver session and clear local runtime state without I2C.
  ///
  /// This is local teardown only. Use setMode(Mode::SHUTDOWN) first when the
  /// application wants an observable, status-returning hardware shutdown.
  /// A pending scale refresh survives teardown because hardware retains counts.
  void end();

  /// Check whether cooperative or synchronous initialization is still valid
  /// @return True when the driver session is initialized
  bool isInitialized() const { return _initialized; }

  /// Get the cached configuration snapshot currently owned by the driver
  /// @return Read-only cached desired configuration
  const Config& getConfig() const { return _config; }

  // =========================================================================
  // Diagnostics
  // =========================================================================

  /// Check if device is present on the bus (no health tracking)
  /// @return Status::Ok() if device responds with correct IDs. Definite
  /// address NACK maps to DEVICE_NOT_FOUND; other transport errors are
  /// returned unchanged.
  Status probe();

  /// Attempt recovery by re-validating IDs, MEMSTAT, and cached configuration.
  /// @return Status::Ok() if the device responds and configuration is reapplied;
  /// otherwise the precise validation or transport error.
  /// @note Recovery verifies MEMSTAT by reading DIAG_ALRT. The observed
  /// evidence is preserved, but the hardware read is status-clearing.
  /// @note As with begin(), scaled reads can return MEASUREMENT_NOT_READY
  /// until the driver confirms a new conversion with the restored settings.
  /// @note Without Config::nowMs, this synchronous convenience does not use
  /// the zero clock fallback to resolve a deferred triggered-conversion origin.
  /// The next explicit readiness timestamp still establishes that origin.
  Status recover();

  /// Populate a cache-only settings snapshot without touching I2C.
  /// @param out Destination snapshot.
  /// @return Status::Ok(); inspect SettingsSnapshot::initialized for state.
  Status getSettings(SettingsSnapshot& out) const;

  /// Populate the last preserved DIAG_ALRT snapshot without touching I2C.
  /// @param out Destination snapshot.
  /// @return Status::Ok(); valid is false until DIAG_ALRT evidence exists.
  Status getDiagAlertSnapshot(DiagAlertSnapshot& out) const;

  // =========================================================================
  // Driver State
  // =========================================================================

  /// Get current driver state
  /// @return Current transport-health state
  DriverState state() const { return _driverState; }

  /// Get current driver state; compatibility alias for shared I2C library APIs
  /// @return Current transport-health state
  DriverState driverState() const { return state(); }

  /// Check if driver is ready for operations
  /// @return True in READY or DEGRADED state
  bool isOnline() const {
    return _driverState == DriverState::READY ||
           _driverState == DriverState::DEGRADED;
  }

  // =========================================================================
  // Health Tracking
  // =========================================================================

  /// Timestamp of last successful I2C operation
  /// @return Timestamp from Config::nowMs, or zero when unavailable
  uint32_t lastOkMs() const { return _lastOkMs; }

  /// Timestamp of last failed I2C operation
  /// @return Timestamp from Config::nowMs, or zero when unavailable
  uint32_t lastErrorMs() const { return _lastErrorMs; }

  /// Most recent error status
  /// @return Last tracked transport error
  Status lastError() const { return _lastError; }

  /// Consecutive failures since the last tracked success or verified reinitialization
  /// @return Saturating consecutive-failure counter
  uint8_t consecutiveFailures() const { return _consecutiveFailures; }

  /// Total failures since the last successful bind()
  /// @return Saturating tracked failure count
  uint32_t totalFailures() const { return _totalFailures; }

  /// Total successes since the last successful bind()
  /// @return Saturating tracked success count
  uint32_t totalSuccess() const { return _totalSuccess; }

  // =========================================================================
  // Measurement API
  // =========================================================================

  /// Read all available measurements into a float structure.
  ///
  /// Requires valid calibration because the aggregate includes current and
  /// power fields. Use scalar voltage/temperature reads or readRawSample() for
  /// uncalibrated bring-up.
  ///
  /// Continuous reads can repeat values. An unfinished trigger or pending
  /// scale refresh returns MEASUREMENT_NOT_READY and leaves @p out unchanged.
  /// After setup, recovery, reset or a scale change, confirm a conversion
  /// with both shunt and bus enabled. ENERGY and CHARGE are
  /// reported only when their validity flags are true. After observing a wrap,
  /// the driver skips that register and keeps its validity flag false until
  /// verified accumulator reset. The other channels remain available subject
  /// to their own checks. A successful sample reports the live DIAG_ALRT
  /// bits even when neither accumulator is eligible. Reading an accumulator
  /// can clear its hardware overflow flag.
  /// @note A pending scale refresh takes precedence over MATH_OVERFLOW.
  /// In shutdown this returns MEASUREMENT_NOT_READY without reading DIAG_ALRT.
  /// In continuous mode one destructive DIAG_ALRT read checks CNVRF and saves
  /// evidence in getDiagAlertSnapshot(). MATHOF stays latched until a triggered
  /// conversion or resetAccumulators() clears it.
  /// @param out Measurement result
  /// @return Status::Ok() on success
  Status readMeasurement(Measurement& out);

  /// Read raw register values for all channels.
  ///
  /// Retained counts remain readable after setup, recovery, reset or a scale change.
  /// Check RawSample::scaleStale before using them for conversion.
  /// Continuous modes return the latest hardware register contents available at
  /// read time; they do not guarantee freshness since the previous call. While
  /// a driver-tracked triggered conversion is pending, this returns
  /// MEASUREMENT_NOT_READY and leaves @p out unchanged. ENERGY and CHARGE
  /// register values are accompanied by validity and overflow flags because
  /// accumulator reads can clear overflow evidence. This diagnostic/raw call
  /// preserves DIAG_ALRT and reads both raw accumulators even after overflow
  /// or without calibration. Both validity flags are false without calibration.
  /// A clear overflow flag describes this sample only. An earlier observed
  /// wrap keeps the affected validity flag false until verified accumulator
  /// reset. A wrap between diagnostic and register reads can go undetected.
  /// @param out RawSample structure
  /// @return Status::Ok() on success
  Status readRawSample(RawSample& out);

  /// Read fixed-unit integer values for voltage, temperature, current, and power.
  ///
  /// An unfinished trigger or pending scale refresh returns MEASUREMENT_NOT_READY
  /// and leaves @p out unchanged. After setup, recovery, reset or a scale
  /// change, confirm a conversion with shunt and bus enabled.
  ///
  /// This convenience call does not read ENERGY or CHARGE, so it does not
  /// consume accumulator overflow evidence. It performs multiple transfers on
  /// success. For one register transfer per poll, stage raw register reads and
  /// use convertRawSample().
  /// @note A pending scale refresh takes precedence over MATH_OVERFLOW.
  /// In shutdown this returns MEASUREMENT_NOT_READY without reading DIAG_ALRT.
  /// In continuous mode one destructive DIAG_ALRT read checks CNVRF and saves
  /// evidence in getDiagAlertSnapshot(). MATHOF stays latched until a triggered
  /// conversion or resetAccumulators() clears it.
  /// @param out IntegerSample result
  /// @return Status::Ok() on success
  Status readIntegerSample(IntegerSample& out);

  /// Convert raw register values to fixed-unit integer values without I2C.
  ///
  /// This is intended for callers that stage raw register reads themselves.
  /// It requires an initialized, calibrated, clean driver because current and
  /// power scaling depend on the cached SHUNT_CAL/current-LSB contract.
  /// ENERGY and CHARGE fields in @p raw are ignored.
  /// While any scale refresh is pending this returns MEASUREMENT_NOT_READY.
  /// It then rejects scaleStale or a different nonzero configurationGeneration
  /// with STALE_RESULT. Both errors leave @p out unchanged. This rejects the
  /// instance's own samples from an earlier range, calibration or session.
  /// The driver cannot verify the scale of caller-staged counts (generation
  /// zero) or samples from another instance. Discard them on scale changes.
  /// @note The refresh and sample checks precede MATH_OVERFLOW. This call
  /// uses only the supplied DIAG_ALRT evidence and never reads the device.
  /// A valid MATHOF bit returns MATH_OVERFLOW. The hardware latch stays set
  /// until another triggered conversion or resetAccumulators() clears it.
  /// @param raw Raw register sample or staged raw values
  /// @param out IntegerSample result
  /// @return Status::Ok(), MEASUREMENT_NOT_READY, STALE_RESULT, MATH_OVERFLOW,
  /// or a calibration/state error
  Status convertRawSample(const RawSample& raw, IntegerSample& out) const;

  /// Start a triggered one-shot measurement.
  ///
  /// This is a named wrapper around triggerConversion() for fixed-step users.
  /// It performs one ADC_CONFIG write and returns Err::IN_PROGRESS when the
  /// conversion was started.
  /// @param mode One of the triggered operating modes
  /// @return Err::IN_PROGRESS when started, or a validation/transport error
  Status startTriggeredMeasurement(Mode mode = Mode::TRIG_ALL);

  /// Poll measurement readiness with an explicit instruction budget.
  ///
  /// Pending triggers follow pollConversionReady(), including its bounded
  /// wait after an inconclusive verification read. Delay gates use no I2C.
  /// If continuous conversion can refresh a stale channel, one destructive
  /// DIAG_ALRT read reports CNVRF. Otherwise an idle driver
  /// reports ready without I2C, even in shutdown. A channel omitted from
  /// the conversion can still require a scale refresh.
  /// @param nowMs Current monotonic timestamp in milliseconds
  /// @param maxInstructions Maximum transport callbacks allowed, from 1 upward
  /// @param ready True when no applicable wait remains
  /// @return Status::Ok() when polled, or a validation/transport error
  Status pollMeasurementReady(uint32_t nowMs, uint8_t maxInstructions,
                              bool& ready);

  /// Legacy fixed-step instantaneous-sample convenience.
  ///
  /// Requires Config::nowMs and a positive transfer budget. Drives the same
  /// triggered job as startInstantaneousSample(), including configuration
  /// checks, DIAG_ALRT, measurement reads and ADC mode restoration. Triggering
  /// invalidates accumulation. Outputs change only on success.
  /// Only resumes jobs started by this convenience. An owner-started job or
  /// result returns BUSY and remains available to that owner.
  /// @deprecated Prefer startInstantaneousSample(), pollJob(), and
  /// takeJobResult() so the owner supplies time, cancellation, and identity.
  /// @param rawOut Receives the committed raw sample on completion
  /// @param integerOut Receives the committed fixed-unit sample on completion
  /// @param maxInstructions Maximum transport callbacks allowed on this call
  /// @return Err::IN_PROGRESS while active, Status::Ok() at completion, or an error
  Status readPowerSampleRawStep(RawSample& rawOut, IntegerSample& integerOut,
                                uint8_t maxInstructions);

  /// Start replaying cached static configuration and calibration as a job.
  /// @return Status::Ok() when started, or a precondition error
  Status startApplyCalibration();

  /// Poll cached configuration/calibration replay.
  ///
  /// Each side-effecting register write consumes one instruction and the job
  /// stops on first failure, leaving dirty-state evidence for recovery.
  /// @param nowMs Current monotonic timestamp in milliseconds
  /// @param maxInstructions Maximum transport callbacks allowed on this call
  /// @return Err::IN_PROGRESS while active, Status::Ok() at completion, or an error
  Status pollApplyCalibration(uint32_t nowMs, uint8_t maxInstructions);

  /// Start replaying cached static configuration and calibration as a job.
  ///
  /// Preferred clearer alias for startApplyCalibration().
  /// @return Status::Ok() when started, or a precondition error
  Status startConfigReplayJob() { return startApplyCalibration(); }

  /// Poll cached static configuration and calibration replay.
  ///
  /// Preferred clearer alias for pollApplyCalibration().
  /// @param nowMs Current monotonic timestamp in milliseconds
  /// @param maxInstructions Maximum transport callbacks allowed on this call
  /// @return Err::IN_PROGRESS while active, Status::Ok() at completion, or an error
  Status pollConfigReplayJob(uint32_t nowMs, uint8_t maxInstructions) {
    return pollApplyCalibration(nowMs, maxInstructions);
  }

  /// Read shunt voltage in volts
  /// @note An unfinished trigger or pending shunt refresh returns
  /// MEASUREMENT_NOT_READY and leaves @p out unchanged. Setup, recovery,
  /// reset and range changes require a new shunt conversion.
  /// During a refresh, continuous shunt mode reads DIAG_ALRT once to check
  /// CNVRF. This can clear live flags. Calibration alone leaves VSHUNT usable.
  /// @param out Shunt voltage (V)
  /// @return Status::Ok() on success
  Status readShuntVoltage(float& out);

  /// Read bus voltage in volts
  /// @note Returns MEASUREMENT_NOT_READY while a triggered conversion is pending.
  /// @param out Bus voltage (V)
  /// @return Status::Ok() on success
  Status readBusVoltage(float& out);

  /// Read die temperature in Celsius
  /// @note Returns MEASUREMENT_NOT_READY while a triggered conversion is pending.
  /// @param out Temperature (°C)
  /// @return Status::Ok() on success
  Status readTemperature(float& out);

  /// Read calculated current in amperes (requires calibration)
  /// @note An unfinished trigger or pending current refresh returns
  /// MEASUREMENT_NOT_READY and leaves @p out unchanged. Setup, recovery,
  /// reset and scale changes require a new shunt conversion.
  /// @note A pending refresh takes precedence over MATH_OVERFLOW. In shutdown
  /// the driver skips DIAG_ALRT while waiting. In continuous mode it reads
  /// DIAG_ALRT once to check CNVRF. The destructive read preserves evidence in
  /// getDiagAlertSnapshot(). Once refreshed, a latched MATHOF returns
  /// MATH_OVERFLOW until another triggered conversion or resetAccumulators().
  /// @param out Current (A)
  /// @return Status::Ok() on success
  Status readCurrent(float& out);

  /// Read calculated power in watts (requires calibration)
  /// @note An unfinished trigger or pending power refresh returns
  /// MEASUREMENT_NOT_READY and leaves @p out unchanged. Setup, recovery,
  /// reset and scale changes require a new conversion with shunt and bus enabled.
  /// @note A pending refresh takes precedence over MATH_OVERFLOW. In shutdown
  /// the driver skips DIAG_ALRT while waiting. In continuous mode it reads
  /// DIAG_ALRT once to check CNVRF. The destructive read preserves evidence in
  /// getDiagAlertSnapshot(). Once refreshed, a latched MATHOF returns
  /// MATH_OVERFLOW until another triggered conversion or resetAccumulators().
  /// @param out Power (W)
  /// @return Status::Ok() on success
  Status readPower(float& out);

  /// Read accumulated energy in joules (requires calibration and valid continuous accumulation)
  /// @note Returns MEASUREMENT_NOT_READY while a triggered conversion is pending.
  /// @note Returns ACCUMULATION_INVALID outside valid continuous accumulation.
  /// Observed ENERGYOF causes ACCUMULATION_OVERFLOW until verified accumulator
  /// reset, even after the live flag clears. A diagnostic transfer failure or
  /// live MATHOF (MATH_OVERFLOW) takes precedence.
  /// @param out Energy (J). Unchanged on failure.
  /// @return Status::Ok() on success
  Status readEnergy(double& out);

  /// Read accumulated charge in coulombs (requires calibration and valid continuous accumulation)
  /// @note Returns MEASUREMENT_NOT_READY while a triggered conversion is pending.
  /// @note Returns ACCUMULATION_INVALID outside valid continuous accumulation.
  /// Observed CHARGEOF causes ACCUMULATION_OVERFLOW until verified accumulator
  /// reset, even after the live flag clears. A diagnostic transfer failure or
  /// live MATHOF (MATH_OVERFLOW) takes precedence.
  /// @param out Charge (C). Unchanged on failure.
  /// @return Status::Ok() on success
  Status readCharge(double& out);

  /// Check if conversion is ready using Config::nowMs when a trigger is pending.
  /// Uses the same verification failure rule as pollConversionReady().
  /// @note With no Config::nowMs hook, this remains bus-silent and reports not
  /// ready while a trigger is pending. Use pollConversionReady(nowMs, ...) or
  /// tick(nowMs) to establish and advance the time origin.
  /// @note After the software deadline elapses this performs a destructive
  /// DIAG_ALRT read to observe CNVRF. Evidence from that read is preserved in
  /// getDiagAlertSnapshot(), but hardware status bits can still be cleared.
  /// @param ready Cleared before polling, then set true if conversion complete
  /// @return Status::Ok() on success
  Status isConversionReady(bool& ready);

  /// Poll conversion readiness using the caller-provided timestamp.
  ///
  /// This is the status-returning variant used by tick(). It allows triggered
  /// conversions to advance deterministically even when Config::nowMs is unset.
  /// In that case the first explicit timestamp after the successful trigger
  /// write only anchors the origin and performs no I2C; the full conversion
  /// interval follows before CNVRF can be inspected.
  /// A pending trigger normally requires CNVRF. An inconclusive DIAG_ALRT
  /// failure during configuration verification may have consumed it. Only
  /// then can a successful poll without CNVRF confirm completion after the
  /// upper bound. This includes wake-up, oscillator and whole-ms margins.
  /// The longer of the initial and current timing bounds applies.
  /// @note After the software deadline elapses this performs a destructive
  /// DIAG_ALRT read to observe CNVRF. Evidence from that read is preserved in
  /// getDiagAlertSnapshot(), but hardware status bits can still be cleared.
  /// @param nowMs Current monotonic timestamp in milliseconds
  /// @param ready Cleared before polling, then set true on CNVRF or bounded completion
  /// @return Status::Ok() on success
  Status pollConversionReady(uint32_t nowMs, bool& ready);

  // =========================================================================
  // Configuration
  // =========================================================================

  /// Set operating mode.
  ///
  /// @note Selecting a triggered mode starts a conversion after the successful
  /// write and returns Err::IN_PROGRESS. Its wait origin follows the same
  /// post-write hook/deferred-timestamp rule as triggerConversion().
  /// @param mode New operating mode
  /// @return Err::IN_PROGRESS when a triggered mode starts; Status::Ok() otherwise
  Status setMode(Mode mode);

  /// Get the cached ADC_CONFIG.MODE field.
  ///
  /// After a triggered conversion completes, the device powers down but keeps
  /// the triggered MODE field. SettingsSnapshot::triggeredConversionPending
  /// stays true until the driver confirms completion, even if the ADC is idle.
  /// @param out Receives the cached ADC_CONFIG.MODE field
  /// @return Status::Ok(), or Err::NOT_INITIALIZED
  Status getMode(Mode& out) const;

  /// Trigger a one-shot conversion with specified inputs
  /// Writing the MODE bits restarts any conversion in progress.
  /// With Config::nowMs, the conversion origin is sampled after the successful
  /// blocking write returns. Without the hook, the next explicit readiness or
  /// tick timestamp anchors the origin bus-silently before the full wait.
  /// @param mode One of TRIG_* modes
  /// @return Err::IN_PROGRESS when the conversion was started
  Status triggerConversion(Mode mode);

  /// Set bus voltage conversion time.
  /// @note In a triggered mode, the successful ADC_CONFIG write restarts the
  /// conversion using the documented post-write/deferred-origin timing rule.
  /// @param ct New bus-voltage conversion time
  /// @return Status::Ok() after a successful write, or an error
  Status setVbusConvTime(ConvTime ct);

  /// Set shunt voltage conversion time.
  /// @note In a triggered mode, the successful ADC_CONFIG write restarts the
  /// conversion using the documented post-write/deferred-origin timing rule.
  /// @param ct New shunt-voltage conversion time
  /// @return Status::Ok() after a successful write, or an error
  Status setVshuntConvTime(ConvTime ct);

  /// Set temperature conversion time.
  /// @note In a triggered mode, the successful ADC_CONFIG write restarts the
  /// conversion using the documented post-write/deferred-origin timing rule.
  /// @param ct New die-temperature conversion time
  /// @return Status::Ok() after a successful write, or an error
  Status setTempConvTime(ConvTime ct);

  /// Set averaging count.
  /// @note In a triggered mode, the successful ADC_CONFIG write restarts the
  /// conversion using the documented post-write/deferred-origin timing rule.
  /// @param avg New averaging selection
  /// @return Status::Ok() after a successful write, or an error
  Status setAveraging(Averaging avg);

  /// Set shunt ADC range.
  ///
  /// The driver validates the new calibration before I2C. A rejected plan
  /// leaves the range, scale and accumulator epoch unchanged. If the
  /// SHUNT_CAL write fails, the driver attempts to roll back CONFIG. Even
  /// after successful rollback, converted reads return Err::HARDWARE_STATE_UNKNOWN
  /// until verified recovery. A failed rollback marks CONFIG dirty too.
  /// A range change rewrites ADC_CONFIG once after SHUNT_CAL in continuous
  /// shunt modes or for an unconfirmed shunt trigger. This restarts the
  /// conversion and its wait even if the chip already finished the one-shot.
  /// A failed restart leaves the old cache in place. Call recover() on write
  /// failure. Even after recovery, confirm a shunt conversion for VSHUNT and
  /// CURRENT. POWER needs shunt and bus in the same conversion. Repeating the
  /// current range adds no restart or refresh requirement.
  ///
  /// @note Existing alert thresholds are not re-encoded. SettingsSnapshot
  /// thresholdsDirty is set after a scale change so applications can reapply
  /// engineering-unit limits deliberately. It is sticky and is not cleared by
  /// successful threshold writes.
  /// @param range New shunt ADC range
  /// @return Status::Ok(), or a calibration/transport error
  Status setAdcRange(AdcRange range);

  /// Update shunt calibration for the installed shunt resistor.
  ///
  /// This programs SHUNT_CAL and updates the cached shunt resistance,
  /// maximum expected current, and CURRENT_LSB used for current, power, energy,
  /// and charge conversion.
  ///
  /// This legacy setter rejects clamping and range violations before I2C.
  /// Rebind to change a fixed-unit configuration. Cache and scaling update
  /// only after all writes succeed. Changed inputs cause one ADC_CONFIG write
  /// in continuous shunt modes or for an unconfirmed shunt trigger. This
  /// restarts the conversion and its wait even if the chip already finished it.
  /// On write failure, call recover() to restore the previous plan.
  /// After a change or an uncertain write, confirm a fresh shunt conversion
  /// for CURRENT. Include bus conversion for POWER. VSHUNT keeps its scale.
  ///
  /// Every successful call ends the accumulator epoch and sets
  /// SettingsSnapshot::thresholdsDirty. The flag stays set until bind() or end().
  /// Repeating both inputs writes only SHUNT_CAL and keeps the generation
  /// unchanged. Instantaneous readings and saved raw samples remain usable.
  /// @param shuntOhm Shunt resistance in ohms
  /// @param maxCurrentA Maximum expected current in amps
  /// @return Status::Ok() on success
  Status setCalibration(float shuntOhm, float maxCurrentA);

  /// Set shunt temperature coefficient register value.
  ///
  /// The coefficient is programmed even when temperature compensation is
  /// disabled so register readback stays deterministic.
  /// @param ppmPerC Temperature coefficient in ppm/°C (0–16383)
  /// @return Status::Ok() on success
  Status setShuntTempCoeff(uint16_t ppmPerC);

  /// Enable or disable temperature compensation
  /// @param enable True to enable TEMPCOMP
  /// @return Status::Ok(), or a transport/precondition error
  Status setTempCompensation(bool enable);

  /// Set conversion delay
  /// @param steps2ms Delay in 2-ms steps (0–255 = 0–510 ms)
  /// @return Status::Ok(), or a transport/precondition error
  Status setConversionDelay(uint8_t steps2ms);

  // =========================================================================
  // Alert Configuration
  // =========================================================================

  /// Read diagnostic, alert configuration, and alert flag bits.
  ///
  /// This performs a destructive hardware read of DIAG_ALRT. It can clear
  /// CNVRF and latched limit flags. ENERGYOF, CHARGEOF and MATHOF remain set.
  /// getDiagnosticEvents() returns the exact read in DiagnosticEvents::latestRaw.
  /// getDiagAlertSnapshot() merges it with previously retained evidence.
  /// @param out Receives parsed DIAG_ALRT fields
  /// @return Status::Ok(), or a transport/precondition error
  Status readDiagAlert(DiagAlert& out);

  /// Read raw DIAG_ALRT register value.
  ///
  /// This has the same side effects as readDiagAlert(). The returned value
  /// contains only the live bits, even when getDiagAlertSnapshot() retains
  /// evidence from earlier reads.
  /// @param raw Receives the DIAG_ALRT register value
  /// @return Status::Ok(), or a transport/precondition error
  Status readDiagAlertRaw(uint16_t& raw);

  /// Read and clear status-sensitive DIAG_ALRT evidence explicitly.
  ///
  /// This is equivalent to readDiagAlertRaw() and is named for callers that
  /// want to make the clear-on-read behavior visible in their poll jobs.
  /// ENERGYOF, CHARGEOF, and MATHOF are not cleared by this read.
  /// @param raw Receives the consumed DIAG_ALRT register value
  /// @return Status::Ok(), or a transport/precondition error
  Status readAndClearDiagAlert(uint16_t& raw);

  /// Configure alert latch mode
  /// @param latch true = latched (hold until read), false = transparent
  /// @return Status::Ok(), or a transport/precondition error
  Status setAlertLatch(bool latch);

  /// Configure conversion ready on ALERT pin
  /// @param enable True to route conversion-ready state to ALERT
  /// @return Status::Ok(), or a transport/precondition error
  Status setConversionReadyAlert(bool enable);

  /// Configure slow alert (compare averaged values)
  /// @param enable True to compare averaged values
  /// @return Status::Ok(), or a transport/precondition error
  Status setSlowAlert(bool enable);

  /// Configure alert pin polarity
  /// @param activeHigh true = active-high, false = active-low (default)
  /// @return Status::Ok(), or a transport/precondition error
  Status setAlertPolarity(bool activeHigh);

  /// @warning Alert thresholds and ALERT output are monitoring aids, not a
  /// safety interlock. Use independent hardware protection for hazardous rails.

  /// Set shunt overvoltage threshold
  /// Uses the signed shunt threshold register scale for the active ADC range
  /// (5 uV/LSB at +/-163.84 mV, 1.25 uV/LSB at +/-40.96 mV).
  /// @param voltageV Threshold voltage in volts
  /// @return Status::Ok(), or a range/transport error
  Status setShuntOvervoltageThreshold(float voltageV);

  /// Set shunt undervoltage threshold
  /// Uses the signed shunt threshold register scale for the active ADC range
  /// (5 uV/LSB at +/-163.84 mV, 1.25 uV/LSB at +/-40.96 mV).
  /// @param voltageV Threshold voltage in volts
  /// @return Status::Ok(), or a range/transport error
  Status setShuntUndervoltageThreshold(float voltageV);

  /// Set bus overvoltage threshold
  /// Uses the unsigned bus threshold register scale (3.125 mV/LSB).
  /// @param voltageV Threshold voltage in volts (0–85V)
  /// @return Status::Ok(), or a range/transport error
  Status setBusOvervoltageThreshold(float voltageV);

  /// Set bus undervoltage threshold
  /// Uses the unsigned bus threshold register scale (3.125 mV/LSB).
  /// @param voltageV Threshold voltage in volts (0–85V)
  /// @return Status::Ok(), or a range/transport error
  Status setBusUndervoltageThreshold(float voltageV);

  /// Set temperature over-limit threshold
  /// @param tempC Threshold temperature in Celsius
  /// @return Status::Ok(), or a range/transport error
  Status setTemperatureOverlimitThreshold(float tempC);

  /// Set power over-limit threshold
  /// Requires calibration because the threshold register scale is derived from
  /// CURRENT_LSB.
  /// @param powerW Threshold power in watts (requires calibration)
  /// @return Status::Ok(), or a calibration/range/transport error
  Status setPowerOverlimitThreshold(float powerW);

  // =========================================================================
  // Device Control
  // =========================================================================

  /// Legacy synchronous software-reset entry point.
  ///
  /// This entry point is deliberately restricted because a correct reset has
  /// an owner-visible startup wait. It is bus-silent and returns
  /// Err::INVALID_CONFIG. Use startReset(), pollJob(), and takeJobResult() for
  /// bounded reset, readback verification, and configuration replay.
  /// @deprecated Use the cooperative reset job.
  /// @return Err::INVALID_CONFIG; this legacy entry point is bus-silent
  Status softReset();

  /// Start software reset as a fixed-step job.
  ///
  /// The job writes reset, waits the datasheet startup time through
  /// pollResetJob(), verifies CONFIG, IDs, and MEMSTAT one register read at a
  /// time, then replays cached configuration/calibration.
  /// Shunt voltage, current and power return MEASUREMENT_NOT_READY until a
  /// new conversion refreshes them. In shutdown, trigger Mode::TRIG_ALL first.
  /// Use pollMeasurementReady() for that trigger or continuous conversion
  /// with shunt and bus enabled.
  /// @return Status::Ok() when started, or a precondition error
  Status startResetJob();

  /// Poll a software reset job.
  ///
  /// Delay gates consume zero instructions. Every register read or write
  /// consumes one instruction. A zero budget is valid and bus-silent.
  /// @param nowMs Current monotonic timestamp in milliseconds
  /// @param maxInstructions Maximum transport callbacks allowed on this call
  /// @return Err::IN_PROGRESS while active, Status::Ok() at completion, or an error
  Status pollResetJob(uint32_t nowMs, uint8_t maxInstructions);

  /// Reset energy and charge accumulators.
  ///
  /// This bounded synchronous convenience drives the same two-transfer
  /// cooperative operation: one CONFIG.RSTACC write and one readback verifying
  /// that RSTACC self-cleared. Successful verification establishes a new zero
  /// accumulator epoch immediately for the current configuration generation.
  /// It clears both channels' prior wrap state and obsolete conversion-ready
  /// and accumulator-overflow snapshot bits. Sticky DiagnosticEvents history
  /// remains until acknowledged.
  /// Without Config::nowMs, this convenience does not use the zero clock
  /// fallback to resolve an unrelated deferred triggered-conversion origin.
  /// Use startAccumulatorReset()/pollJob()/takeJobResult() when the owner must
  /// limit work to one callback per poll.
  /// @return Status::Ok() after verified reset, or a transport/precondition error
  Status resetAccumulators();

  /// Read manufacturer ID (expect 0x5449)
  /// @param id Receives the raw MANUFACTURER_ID value
  /// @return Status::Ok(), or a transport/precondition error
  Status readManufacturerId(uint16_t& id);

  /// Read raw DEVICE_ID (DIEID 0x228 in bits 15:4, revision in bits 3:0)
  /// @param id Receives the raw DEVICE_ID value
  /// @return Status::Ok(), or a transport/precondition error
  Status readDeviceId(uint16_t& id);

  // =========================================================================
  // Raw Register Access
  // =========================================================================

  /// Read a 16-bit register using tracked transport.
  ///
  /// Diagnostic/service access only. Status-sensitive registers can have read
  /// side effects; REG_DIAG_ALRT reads consume live diagnostic evidence and
  /// accumulator register reads can clear overflow evidence.
  /// @param reg Register address
  /// @param value Receives the big-endian 16-bit register value
  /// @return Status::Ok(), or a transport/precondition error
  Status readRegister16(uint8_t reg, uint16_t& value);

  /// Read a 24-bit register using tracked transport.
  ///
  /// Diagnostic/service access only. Prefer typed APIs for normal operation.
  /// @param reg Register address
  /// @param value Receives the big-endian 24-bit register value
  /// @return Status::Ok(), or a transport/precondition error
  Status readRegister24(uint8_t reg, uint32_t& value);

  /// Read a 40-bit register using tracked transport.
  ///
  /// Diagnostic/service access only. This helper reads no DIAG_ALRT snapshot.
  /// ENERGY/CHARGE reads can clear an unseen overflow bit. They cannot restore
  /// a total already known to have wrapped.
  /// @param reg Register address
  /// @param value Receives the big-endian 40-bit register value
  /// @return Status::Ok(), or a transport/precondition error
  Status readRegister40(uint8_t reg, uint64_t& value);

  /// Write a 16-bit register using tracked transport.
  ///
  /// Diagnostic/service access only. Raw writes bypass typed cache/calibration
  /// helpers and can make cached driver state differ from hardware; use
  /// invalidateHardwareState() and a verified reinitialization to resynchronize
  /// after manual writes. A CONFIG.RST request immediately marks every
  /// reset-touched writable register and all alert thresholds suspect, even if
  /// the transport reports failure, because the reset may already have applied.
  /// @param reg Register address
  /// @param value Big-endian 16-bit value to write
  /// @return Status::Ok(), or a transport/precondition error
  Status writeRegister16(uint8_t reg, uint16_t value);

  // =========================================================================
  // Timing
  // =========================================================================

  /// Estimate nominal conversion time, including the configured initial delay.
  /// Allow for oscillator tolerance and check CNVRF before using new counts.
  /// @return Nominal conversion time in microseconds
  uint32_t estimateConversionTimeUs() const;

  /// Round the nominal estimate from estimateConversionTimeUs() up to milliseconds.
  /// @return Nominal conversion time in milliseconds
  uint32_t estimateConversionTimeMs() const;

  /// Get cached CURRENT_LSB value (amps per LSB)
  /// @return CURRENT_LSB, or 0 if calibration was never configured. Check
  /// SettingsSnapshot::calibrated and SettingsSnapshot::hardwareDirty before
  /// treating the value as usable for converted readings.
  float currentLsb() const { return _currentLsb; }

private:
  enum class JobPhase : uint16_t {
    IDLE,
    READ_MANUFACTURER,
    READ_DEVICE,
    READ_DIAG,
    WRITE_ADC_SHUTDOWN,
    WRITE_CONFIG,
    WRITE_DIAG,
    WRITE_TEMPCO,
    WRITE_SHUNT_CAL,
    WRITE_ADC_CONFIG,
    VERIFY_CONFIG,
    VERIFY_ADC_CONFIG,
    VERIFY_SHUNT_CAL,
    VERIFY_DIAG,
    VERIFY_TEMPCO,
    SAMPLE_VERIFY_CONFIG,
    SAMPLE_VERIFY_SHUNT_CAL,
    SAMPLE_TRIGGER,
    SAMPLE_WAIT,
    SAMPLE_DIAG,
    SAMPLE_VSHUNT,
    SAMPLE_VBUS,
    SAMPLE_DIETEMP,
    SAMPLE_CURRENT,
    SAMPLE_POWER,
    SAMPLE_RESTORE_ADC,
    SAMPLE_VERIFY_ADC,
    RESET_WRITE,
    RESET_WAIT,
    RESET_VERIFY_CLEAR,
    ACCUMULATOR_WRITE,
    ACCUMULATOR_VERIFY
  };

  enum class DeferredTimeOrigin : uint8_t {
    NONE,
    JOB_WAIT,
    TRIGGERED_CONVERSION
  };

  // =========================================================================
  // Transport Wrappers
  // =========================================================================

  /// Raw I2C write-read (no health tracking)
  Status _i2cWriteReadRaw(const uint8_t* txBuf, size_t txLen,
                          uint8_t* rxBuf, size_t rxLen);

  /// Raw I2C write (no health tracking)
  Status _i2cWriteRaw(const uint8_t* buf, size_t len);

  /// Tracked I2C write-read (updates health)
  Status _i2cWriteReadTracked(const uint8_t* txBuf, size_t txLen,
                              uint8_t* rxBuf, size_t rxLen);

  /// Tracked I2C write (updates health)
  Status _i2cWriteTracked(const uint8_t* buf, size_t len);

  // =========================================================================
  // Register Access
  // =========================================================================

  /// Read 16-bit register (tracked)
  Status readReg16(uint8_t reg, uint16_t& value);

  /// Read 24-bit register (tracked)
  Status readReg24(uint8_t reg, uint32_t& value);

  /// Read 40-bit register (tracked)
  Status readReg40(uint8_t reg, uint64_t& value);

  /// Write 16-bit register (tracked)
  Status writeReg16(uint8_t reg, uint16_t value);

  /// Read 16-bit register (raw, no health tracking)
  Status _readReg16Raw(uint8_t reg, uint16_t& value);

  /// Read DIAG_ALRT through tracked transport and preserve diagnostic evidence.
  Status _readDiagAlertTracked(uint16_t& raw);

  /// Parse and store a DIAG_ALRT value without touching I2C.
  void _captureDiagAlert(uint16_t raw);
  void _captureDiagAlert(uint16_t raw, uint32_t observedAtMs);

  /// Write cached DIAG_ALRT alert configuration bits without reading live flags.
  Status _writeDiagAlertConfig(uint16_t configBits);
  Status _setAlertConfigBit(uint16_t bit, bool enabled);

  // =========================================================================
  // Health Management
  // =========================================================================

  /// Update health counters and state based on operation result
  /// Called ONLY from tracked transport wrappers
  Status _updateHealth(const Status& st);

  /// Reject normal public I2C while the driver is latched OFFLINE.
  Status _ensureNormalI2cAllowed() const;

  // =========================================================================
  // Internal Helpers
  // =========================================================================

  Status _ensureHardwareClean() const;
  Status _ensureCalibrated() const;
  Status _ensureMeasurementReadyForRead();
  Status _prepareCalibratedMeasurementRead(uint16_t& diagAlert, uint16_t channels);
  Status _restartShuntConversion(bool rangeChanged);
  uint32_t _nowMs() const;
  bool _modeSupportsEnergyAccumulation() const;
  bool _modeSupportsChargeAccumulation() const;
  Status _ensureEnergyAccumulatorReadable() const;
  Status _ensureChargeAccumulatorReadable() const;
  Status _validateAccumulatorDiag(uint16_t raw, uint16_t overflowBit) const;
  bool _triggerDeadlineElapsed(uint32_t nowMs) const;
  uint32_t _triggerUpperBoundMs() const;
  void _markTriggeredConversionStarted();
  void _invalidateTriggeredConversionTiming();
  void _confirmConversion();
  void _clearCapturedConversionReadyFlag();
  void _clearCapturedAccumulatorEvidence();
  void _markHardwareDirty(uint8_t reg);
  void _markHardwareDirty(uint8_t reg, const Status& cause);
  void _clearHardwareDirty();
  void _markThresholdsDirty();
  Status _writeThresholdRegister(uint8_t reg, uint16_t value);
  bool _isThresholdRegister(uint8_t reg) const;
  Status _validateBinding(const Config& config, CalibrationPlan& plan,
                          bool& usesFixedCalibration) const;
  Status _startJob(JobKind kind, JobPhase firstPhase, uint32_t requestToken,
                   uint32_t& operationId);
  Status _pollJobImpl(uint32_t nowMs, uint8_t maxTransfers,
                      bool explicitTimestamp);
  Status _pollJobTransfer(uint32_t nowMs);
  Status _finishJob(const Status& status, JobState state, JobEffect effect,
                    uint32_t nowMs);
  Status _failJob(const Status& status, bool failedSideEffectingTransfer,
                  uint32_t nowMs);
  Status _cancelJob(const Status& status, JobState state);
  void _invalidateJobHardwareState(const Status& cause);
  void _setJobPhase(JobPhase phase);
  uint32_t _nextOperationIdValue();
  uint16_t _desiredDiagConfigBits() const;
  uint32_t _instantaneousSampleWaitUs() const;
  uint32_t _instantaneousSampleWaitMs() const;
  float _plannedCurrentLsbAmps() const;
  Status _verifyRegister(uint8_t reg, uint16_t actual, uint16_t expected,
                         uint16_t mask) const;
  bool _cooperativeJobActive() const;
  bool _hardwareAccessAllowed() const;
  Status _hardwareAccessBusyStatus() const;
  void _clearCooperativeState();
  void _invalidateAccumulatorEpoch();
  void _armPostWriteTimeOrigin(DeferredTimeOrigin origin);

  /// Build ADC_CONFIG register value from current config
  uint16_t _buildAdcConfig() const;
  uint16_t _buildAdcConfig(Mode mode) const;

  /// Build CONFIG register value from current config
  uint16_t _buildConfig() const;

  /// Sign-extend 20-bit value stored in bits 23:4 of a 24-bit register
  static int32_t _signExtend20(uint32_t raw24);

  /// Sign-extend 40-bit value from uint64_t
  static int64_t _signExtend40(uint64_t raw40);

  // =========================================================================
  // State
  // =========================================================================

  Config _config;
  bool _bound = false;
  bool _initialized = false;
  DriverState _driverState = DriverState::UNINIT;
  HardwareState _hardwareState = HardwareState::UNBOUND;
  DeviceIdentity _deviceIdentity{};
  bool _deviceIdentityValid = false;

  // Health counters
  uint32_t _lastOkMs = 0;
  uint32_t _lastErrorMs = 0;
  Status _lastError = Status::Ok();
  uint8_t _consecutiveFailures = 0;
  uint32_t _totalFailures = 0;
  uint32_t _totalSuccess = 0;

  // Calibration state
  float _currentLsb = 0.0f;  ///< Amps per LSB (0 = uncalibrated)
  CalibrationPlan _calibrationPlan{};
  bool _usesFixedCalibration = false;
  bool _hardwareDirty = false;
  uint64_t _dirtyRegisterMask = 0;
  Status _hardwareDirtyCause = Status::Ok();
  bool _thresholdsDirty = false;
  uint16_t _staleScaleChannels = 0;  ///< Retained counts survive teardown and recovery

  // Triggered conversion tracking
  bool _trigPending = false;
  bool _trigReadyMayBeConsumed = false;
  uint32_t _trigStartMs = 0;
  uint32_t _trigInitialBoundMs = 0;
  DeferredTimeOrigin _deferredTimeOrigin = DeferredTimeOrigin::NONE;

  // Accumulator validity tracking
  bool _accumulationReady = false;
  uint16_t _accumulatorOverflowMask = 0;  ///< Wraps observed in the current epoch
  uint32_t _configurationGeneration = 0;
  uint32_t _accumulatorGeneration = 0;

  // DIAG_ALRT cache and preserved evidence
  uint16_t _diagAlertConfigBits = 0;
  DiagAlertSnapshot _diagAlertSnapshot{};
  DiagnosticEvents _diagnosticEvents{};

  // Unified cooperative operation state. All fields are fixed-size; terminal
  // results remain available until explicitly consumed exactly once.
  JobSnapshot _jobSnapshot{};
  JobPhase _jobPhase = JobPhase::IDLE;
  JobResult _terminalResult{};
  bool _terminalResultAvailable = false;
  uint32_t _nextOperationId = 1;
  uint32_t _legacySampleOperationId = 0;
  bool _jobPollActive = false;
  bool _jobHadSuccessfulWrite = false;
  uint64_t _jobTouchedRegisterMask = 0;
  DeviceIdentity _jobIdentityScratch{};
  InstantaneousSample _sampleScratch{};
  uint32_t _jobWaitStartMs = 0;
  Status _jobDeferredStatus = Status::Ok();

};

} // namespace INA228
