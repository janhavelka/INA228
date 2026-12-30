/// @file Config.h
/// @brief Configuration structure for INA228 driver
#pragma once

#include <cstddef>
#include <cstdint>
#include "INA228/Status.h"

/// @brief Framework-neutral INA228 driver API.
namespace INA228 {

/// @brief I2C write callback signature.
///
/// The callback must be bounded by @p timeoutMs, must not re-enter the same
/// INA228 instance, and should map platform errors to the most precise Status
/// code available (address NACK, data NACK, timeout, bus, or generic I2C).
/// @param addr     I2C device address (7-bit)
/// @param data     Pointer to data to write
/// @param len      Number of bytes to write
/// @param timeoutMs Maximum time to wait for completion
/// @param user     User context pointer passed through from Config
/// @return Status indicating success or failure
using I2cWriteFn = Status (*)(uint8_t addr, const uint8_t* data, size_t len,
                              uint32_t timeoutMs, void* user);

/// @brief I2C write-then-read callback signature.
///
/// The callback must be bounded by @p timeoutMs, must not re-enter the same
/// INA228 instance, and should map platform errors to the most precise Status
/// code available (address NACK, data NACK, timeout, bus, or generic I2C).
/// @param addr     I2C device address (7-bit)
/// @param txData   Pointer to data to write
/// @param txLen    Number of bytes to write
/// @param rxData   Pointer to buffer for read data
/// @param rxLen    Number of bytes to read
/// @param timeoutMs Maximum time to wait for completion
/// @param user     User context pointer passed through from Config
/// @return Status indicating success or failure
using I2cWriteReadFn = Status (*)(uint8_t addr, const uint8_t* txData, size_t txLen,
                                  uint8_t* rxData, size_t rxLen, uint32_t timeoutMs,
                                  void* user);

/// @brief Optional monotonic millisecond timestamp callback.
/// @param user User context pointer passed through from Config
/// @return Current monotonic milliseconds
/// @note Use one wrap-safe monotonic clock with 1 ms or finer resolution,
/// expressed in whole milliseconds. This applies to the hook and all timestamps
/// passed to pollJob(), tick(), pollConversionReady(), pollMeasurementReady()
/// and their wrappers, even without the hook. The clock must advance in 1 ms
/// steps. Polls may be farther apart. A 100 Hz FreeRTOS tick advances in
/// 10 ms steps and can end a conversion wait early. On ESP-IDF use
/// `esp_timer_get_time() / 1000`.
/// After a successful blocking write that starts a timed device action, the
/// hook is sampled after the transport callback returns. If unset, health
/// timestamps use 0 and the next explicit caller timestamp anchors the full
/// device wait in one bus-silent activation. Hookless isConversionReady()
/// cannot establish or advance that origin; use pollConversionReady() or
/// tick().
using NowMsFn = uint32_t (*)(void* user);

/// @brief ADC operating mode (MODE field in ADC_CONFIG register, bits 15:12).
enum class Mode : uint8_t {
  SHUTDOWN         = 0x0,  ///< ADC off
  TRIG_BUS         = 0x1,  ///< Triggered bus voltage only
  TRIG_SHUNT       = 0x2,  ///< Triggered shunt voltage only
  TRIG_SHUNT_BUS   = 0x3,  ///< Triggered shunt + bus voltage
  TRIG_TEMP        = 0x4,  ///< Triggered temperature only
  TRIG_TEMP_BUS    = 0x5,  ///< Triggered temperature + bus voltage
  TRIG_TEMP_SHUNT  = 0x6,  ///< Triggered temperature + shunt voltage
  TRIG_ALL         = 0x7,  ///< Triggered all three
  SHUTDOWN2        = 0x8,  ///< ADC off (alternate)
  CONT_BUS         = 0x9,  ///< Continuous bus voltage only
  CONT_SHUNT       = 0xA,  ///< Continuous shunt voltage only
  CONT_SHUNT_BUS   = 0xB,  ///< Continuous shunt + bus voltage
  CONT_TEMP        = 0xC,  ///< Continuous temperature only
  CONT_TEMP_BUS    = 0xD,  ///< Continuous temperature + bus voltage
  CONT_TEMP_SHUNT  = 0xE,  ///< Continuous temperature + shunt voltage
  CONT_ALL         = 0xF   ///< Continuous all three (default)
};

/// @brief ADC conversion time for VBUSCT, VSHCT, and VTCT fields.
enum class ConvTime : uint8_t {
  US_50   = 0x0,  ///< 50 µs
  US_84   = 0x1,  ///< 84 µs
  US_150  = 0x2,  ///< 150 µs
  US_280  = 0x3,  ///< 280 µs
  US_540  = 0x4,  ///< 540 µs
  US_1052 = 0x5,  ///< 1052 µs (default)
  US_2074 = 0x6,  ///< 2074 µs
  US_4120 = 0x7   ///< 4120 µs
};

/// @brief Averaging count (AVG field in ADC_CONFIG register).
enum class Averaging : uint8_t {
  AVG_1    = 0x0,  ///< 1 sample (default)
  AVG_4    = 0x1,  ///< 4 samples
  AVG_16   = 0x2,  ///< 16 samples
  AVG_64   = 0x3,  ///< 64 samples
  AVG_128  = 0x4,  ///< 128 samples
  AVG_256  = 0x5,  ///< 256 samples
  AVG_512  = 0x6,  ///< 512 samples
  AVG_1024 = 0x7   ///< 1024 samples
};

/// @brief Shunt full-scale range (ADCRANGE bit in CONFIG register).
enum class AdcRange : uint8_t {
  MV_163_84 = 0,  ///< ±163.84 mV (default)
  MV_40_96  = 1   ///< ±40.96 mV (4x higher resolution)
};

/// @brief How CURRENT_LSB is selected for SHUNT_CAL planning.
enum class CalibrationMode : uint8_t {
  NONE = 0,                 ///< Current-derived channels are disabled
  FROM_MAXIMUM_CURRENT,     ///< Select the minimum LSB representing max current
  EXPLICIT_CURRENT_LSB      ///< Use currentLsbNanoAmps as the design value
};

/// @brief Fixed-unit calibration request.
///
/// maxCurrentMilliAmps is required in both calibrated modes. The planner
/// checks the electrical shunt range and the positive CURRENT capacity at
/// the programmed scale without changing the requested maximum.
struct CalibrationConfig {
  uint32_t shuntMicroOhms = 0; ///< Installed shunt resistance in micro-ohms
  CalibrationMode mode = CalibrationMode::NONE; ///< CURRENT_LSB selection mode
  uint32_t maxCurrentMilliAmps = 0; ///< Maximum expected current in milliamps
  uint32_t currentLsbNanoAmps = 0; ///< Requested CURRENT_LSB in nanoamps
  bool allowUnsafePlan = false; ///< Explicit opt-in to clamp/range exceedance
};

/// @brief Deterministic writable DIAG_ALRT configuration.
struct AlertConfig {
  bool latched = false; ///< True for latched ALERT behavior
  bool conversionReady = false; ///< Route conversion-ready state to ALERT
  bool slowAlert = false; ///< Compare averaged values for alert limits
  bool activeHigh = false; ///< True for active-high ALERT polarity
};

/// @brief Transport health behavior.
enum class HealthPolicy : uint8_t {
  PASSIVE = 0,       ///< Observe transfers but never suppress owner-requested I2C
  /// Legacy latch; only initialize/reinitialize/reset jobs (including recover()) bypass it.
  LATCH_OFFLINE
};

/// @brief Configuration for INA228 driver.
///
/// The core driver is framework-neutral and does not own the I2C bus. The
/// application-provided transport owns bus handles, locking, recovery, pins,
/// pull-ups, and platform timeout policy. Shunt calibration fields describe
/// software scaling only; they do not protect hardware from unsafe current,
/// shunt heating, or high-voltage faults.
struct Config {
  // === I2C Transport (required) ===
  I2cWriteFn i2cWrite = nullptr;         ///< I2C write function pointer
  I2cWriteReadFn i2cWriteRead = nullptr; ///< I2C write-read function pointer
  void* i2cUser = nullptr;               ///< User context for callbacks

  // === Timing Hooks (optional) ===
  NowMsFn nowMs = nullptr;               ///< Optional clock with 1 ms steps. See NowMsFn.
  void* timeUser = nullptr;              ///< User context for timing hook

  // === Device Settings ===
  uint8_t i2cAddress = 0x40;             ///< 0x40–0x4F (A0/A1 pin config)
  uint32_t i2cTimeoutMs = 50;            ///< I2C transaction timeout in ms

  // === ADC Settings ===
  Mode mode = Mode::CONT_ALL;            ///< Initial shutdown, triggered, or continuous operating mode
  ConvTime vbusConvTime = ConvTime::US_1052;  ///< Bus voltage conversion time
  ConvTime vshuntConvTime = ConvTime::US_1052; ///< Shunt voltage conversion time
  ConvTime vtempConvTime = ConvTime::US_1052;  ///< Temperature conversion time
  Averaging averaging = Averaging::AVG_1;      ///< Number of averages
  AdcRange adcRange = AdcRange::MV_163_84;     ///< Shunt full-scale range (+/-163.84 mV or +/-40.96 mV)

  // === Calibration ===
  CalibrationConfig calibration{};          ///< Preferred fixed-unit calibration contract
  /// Legacy calibration compares maxExpectedCurrentA with the positive
  /// CURRENT limit at the converted scale, allowing two LSBs for the 2^19
  /// design convention and float rounding. Fixed-unit limits are strict.
  float shuntResistanceOhm = 0.0f;      ///< Legacy shunt value in ohms. Leave zero for fixed-unit calibration.
  float maxExpectedCurrentA = 0.0f;     ///< Legacy design current in amps. Leave zero for fixed-unit calibration.

  // === Temperature Compensation (optional) ===
  bool tempCompEnabled = false;          ///< Enable shunt temperature compensation
  uint16_t shuntTempCoeffPpmC = 0;       ///< Shunt temp coefficient in ppm/°C (max 16383)

  // === Conversion Delay (optional) ===
  uint8_t convDelayMs2 = 0;             ///< Conversion delay in 2-ms steps (0–255 = 0–510 ms)

  // === Alert Output ===
  AlertConfig alerts{};                 ///< Explicit writable DIAG_ALRT startup state

  // === Identity Policy ===
  uint16_t supportedRevisionMask = 0x0002; ///< Bit N accepts REV_ID N (default revision 1)

  // === Health Tracking ===
  uint8_t offlineThreshold = 5;          ///< Consecutive failures before OFFLINE state
  HealthPolicy healthPolicy = HealthPolicy::PASSIVE; ///< Passive external-owner default
};

} // namespace INA228
