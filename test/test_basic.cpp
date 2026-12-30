/// @file test_basic.cpp
/// @brief Native contract tests for INA228 lifecycle and health behavior.

#include <unity.h>

#include <cstring>
#include <initializer_list>
#include <limits>
#include <type_traits>

#include "Arduino.h"
#include "Wire.h"

TwoWire Wire;

#include "INA228/INA228.h"
#define ARDUINO_ARCH_ESP32 1
#include "common/I2cTransport.h"
#undef ARDUINO_ARCH_ESP32

static_assert(std::is_default_constructible<::INA228::INA228>::value,
              "INA228 must remain default constructible");
static_assert(!std::is_copy_constructible<::INA228::INA228>::value,
              "INA228 must not be copy constructible");
static_assert(!std::is_copy_assignable<::INA228::INA228>::value,
              "INA228 must not be copy assignable");
static_assert(!std::is_move_constructible<::INA228::INA228>::value,
              "INA228 must not be move constructible");
static_assert(!std::is_move_assignable<::INA228::INA228>::value,
              "INA228 must not be move assignable");
static_assert(std::is_standard_layout<::INA228::CalibrationPlan>::value,
              "CalibrationPlan must remain a plain fixed-memory contract");
static_assert(std::is_trivially_copyable<::INA228::JobSnapshot>::value,
              "JobSnapshot must remain trivially copyable");
static_assert(std::is_trivially_copyable<::INA228::JobResult>::value,
              "JobResult must remain trivially copyable");
static_assert(std::is_trivially_copyable<::INA228::InstantaneousSample>::value,
              "InstantaneousSample must remain trivially copyable");
static_assert(sizeof(::INA228::INA228) <= 1024,
              "Driver fixed-memory footprint unexpectedly grew above 1 KiB");
static_assert(sizeof(::INA228::JobResult) <= 256,
              "Terminal result fixed-memory footprint unexpectedly grew");

using namespace INA228;

namespace {

enum class TransferKind : uint8_t {
  WRITE,
  WRITE_READ
};

struct TransferEvent {
  TransferKind kind = TransferKind::WRITE;
  uint8_t address = 0;
  uint8_t reg = 0;
  uint32_t timeoutMs = 0;
};

struct FakeBus {
  uint16_t reg16[64] = {};
  uint32_t reg24[64] = {};
  uint64_t reg40[64] = {};
  uint16_t manufacturerId = cmd::MANUFACTURER_ID;
  uint16_t deviceId = cmd::DEVICE_ID;
  uint16_t diagAlrt = cmd::DIAG_ALRT_RESET;
  bool clearDiagOnRead = false;
  uint16_t diagClearOnReadMask = cmd::DIAG_CLEAR_ON_READ_MASK;
  uint32_t nowMs = 1000;
  uint32_t writeCalls = 0;
  uint32_t readCalls = 0;
  uint8_t lastWriteAddr = 0;
  uint8_t lastReadAddr = 0;
  uint8_t lastWriteReg = 0;
  uint16_t lastWrite16 = 0;
  uint8_t readHistory[256] = {};
  size_t readHistoryCount = 0;
  size_t writeAttemptCount = 0;
  TransferEvent transferHistory[512] = {};
  size_t transferHistoryCount = 0;
  uint8_t writeFailureRegs[8] = {};
  size_t writeFailureCount = 0;
  uint8_t nthWriteFailureRegs[8] = {};
  uint8_t nthWriteFailureMatches[8] = {};
  Status nthWriteFailureStatus[8] = {};
  size_t nthWriteFailureCount = 0;
  uint8_t nthReadFailureRegs[8] = {};
  uint8_t nthReadFailureMatches[8] = {};
  Status nthReadFailureStatus[8] = {};
  size_t nthReadFailureCount = 0;
  uint8_t writeMatchCount[64] = {};
  uint8_t readMatchCount[64] = {};
  bool autoClearAccumulatorReset = false;
  uint8_t configReadOverrideRemaining = 0;
  uint16_t configReadOverrideValue = 0;
  uint8_t applyThenFailWriteReg = 0xFF;
  uint8_t applyThenFailWriteMatch = 0;
  uint8_t successfulWriteDurationReg = 0xFF;
  uint8_t successfulWriteDurationMatch = 0;
  uint32_t advanceNowMsOnWrite = 0;
  uint8_t consumeThenFailReadReg = 0xFF;
  uint8_t consumeThenFailReadMatch = 0;

  int readErrorRemaining = 0;
  int writeErrorRemaining = 0;
  Status readError = Status::Error(Err::I2C_ERROR, "forced read error", -1);
  Status writeError = Status::Error(Err::I2C_ERROR, "forced write error", -2);
};

Status fakeWrite(uint8_t addr, const uint8_t* data, size_t len, uint32_t timeoutMs,
                 void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->writeCalls++;
  bus->lastWriteAddr = addr;
  if (data == nullptr || len == 0) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake write args");
  }
  const uint8_t reg = data[0];
  if (bus->transferHistoryCount <
      sizeof(bus->transferHistory) / sizeof(bus->transferHistory[0])) {
    bus->transferHistory[bus->transferHistoryCount++] =
        TransferEvent{TransferKind::WRITE, addr, reg, timeoutMs};
  }
  const uint16_t value = (len == 3) ?
      static_cast<uint16_t>((static_cast<uint16_t>(data[1]) << 8) | data[2]) : 0;
  if (reg < 64) {
    bus->writeMatchCount[reg]++;
  }
  bus->writeAttemptCount++;
  const bool applyThenFail =
      bus->applyThenFailWriteReg == reg &&
      bus->applyThenFailWriteMatch == bus->writeMatchCount[reg];
  for (size_t i = 0; i < bus->nthWriteFailureCount; ++i) {
    if (bus->nthWriteFailureRegs[i] == reg &&
        bus->nthWriteFailureMatches[i] == bus->writeMatchCount[reg]) {
      const Status status = bus->nthWriteFailureStatus[i];
      for (size_t j = i + 1; j < bus->nthWriteFailureCount; ++j) {
        bus->nthWriteFailureRegs[j - 1] = bus->nthWriteFailureRegs[j];
        bus->nthWriteFailureMatches[j - 1] = bus->nthWriteFailureMatches[j];
        bus->nthWriteFailureStatus[j - 1] = bus->nthWriteFailureStatus[j];
      }
      bus->nthWriteFailureCount--;
      return status;
    }
  }
  if (bus->writeFailureCount > 0 && bus->writeFailureRegs[0] == reg) {
    for (size_t i = 1; i < bus->writeFailureCount; ++i) {
      bus->writeFailureRegs[i - 1] = bus->writeFailureRegs[i];
    }
    bus->writeFailureCount--;
    return bus->writeError;
  }
  if (bus->writeErrorRemaining > 0) {
    bus->writeErrorRemaining--;
    return bus->writeError;
  }
  if (len == 3) {
    bus->lastWriteReg = reg;
    bus->lastWrite16 = value;
    if (reg < 64) {
      bus->reg16[reg] = value;
    }
    if (reg == cmd::REG_CONFIG && ((value & cmd::CONFIG_RST) != 0)) {
      for (size_t i = 0; i < 64; ++i) {
        bus->reg16[i] = 0;
        bus->reg24[i] = 0;
        bus->reg40[i] = 0;
      }
      bus->reg16[cmd::REG_ADC_CONFIG] = cmd::ADC_CONFIG_RESET;
      bus->reg16[cmd::REG_SHUNT_CAL] = cmd::SHUNT_CAL_RESET;
      bus->reg16[cmd::REG_SHUNT_TEMPCO] = 0;
      bus->reg16[cmd::REG_SOVL] = cmd::SOVL_RESET;
      bus->reg16[cmd::REG_SUVL] = cmd::SUVL_RESET;
      bus->reg16[cmd::REG_BOVL] = cmd::BOVL_RESET;
      bus->reg16[cmd::REG_BUVL] = cmd::BUVL_RESET;
      bus->reg16[cmd::REG_TEMP_LIMIT] = cmd::TEMP_LIMIT_RESET;
      bus->reg16[cmd::REG_PWR_LIMIT] = cmd::PWR_LIMIT_RESET;
      bus->diagAlrt = cmd::DIAG_ALRT_RESET;
      bus->reg16[cmd::REG_CONFIG] = cmd::CONFIG_RST;
    }
    if (reg == cmd::REG_CONFIG && ((value & cmd::CONFIG_RSTACC) != 0)) {
      bus->reg40[cmd::REG_ENERGY] = 0;
      bus->reg40[cmd::REG_CHARGE] = 0;
      bus->diagAlrt &= ~(cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF |
                         cmd::DIAG_MATHOF | cmd::DIAG_CNVRF);
      if (bus->autoClearAccumulatorReset) {
        bus->reg16[cmd::REG_CONFIG] &= ~cmd::CONFIG_RSTACC;
      }
    }
    if (reg == cmd::REG_DIAG_ALRT) {
      bus->diagAlrt = (bus->diagAlrt & ~cmd::DIAG_CONFIG_MASK) |
                      (value & cmd::DIAG_CONFIG_MASK);
    } else if (reg == cmd::REG_ADC_CONFIG) {
      const uint16_t modeBits = value & cmd::MASK_ADC_MODE;
      const uint16_t shutdownBits =
          static_cast<uint16_t>(Mode::SHUTDOWN) << cmd::BIT_ADC_MODE;
      const uint16_t shutdown2Bits =
          static_cast<uint16_t>(Mode::SHUTDOWN2) << cmd::BIT_ADC_MODE;
      if (modeBits != shutdownBits && modeBits != shutdown2Bits) {
        bus->diagAlrt &= ~cmd::DIAG_CNVRF;
      }
    }
  }
  if (applyThenFail) {
    bus->applyThenFailWriteReg = 0xFF;
    bus->applyThenFailWriteMatch = 0;
    return bus->writeError;
  }
  if (bus->successfulWriteDurationReg == reg &&
      bus->successfulWriteDurationMatch == bus->writeMatchCount[reg]) {
    bus->nowMs += bus->advanceNowMsOnWrite;
    bus->successfulWriteDurationReg = 0xFF;
    bus->successfulWriteDurationMatch = 0;
    bus->advanceNowMsOnWrite = 0;
  }
  return Status::Ok();
}

Status fakeWriteRead(uint8_t addr, const uint8_t* txData, size_t txLen, uint8_t* rxData,
                     size_t rxLen, uint32_t timeoutMs, void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->readCalls++;
  bus->lastReadAddr = addr;
  if (txData == nullptr || txLen == 0 || (rxLen > 0 && rxData == nullptr)) {
    return Status::Error(Err::INVALID_PARAM, "invalid fake write-read args");
  }
  if (bus->readErrorRemaining > 0) {
    bus->readErrorRemaining--;
    return bus->readError;
  }

  const uint8_t reg = txData[0];
  if (bus->transferHistoryCount <
      sizeof(bus->transferHistory) / sizeof(bus->transferHistory[0])) {
    bus->transferHistory[bus->transferHistoryCount++] =
        TransferEvent{TransferKind::WRITE_READ, addr, reg, timeoutMs};
  }
  if (reg < 64) {
    bus->readMatchCount[reg]++;
  }
  const bool consumeThenFail =
      bus->consumeThenFailReadReg == reg &&
      bus->consumeThenFailReadMatch == bus->readMatchCount[reg];
  if (bus->readHistoryCount < sizeof(bus->readHistory)) {
    bus->readHistory[bus->readHistoryCount++] = reg;
  }
  for (size_t i = 0; i < bus->nthReadFailureCount; ++i) {
    if (bus->nthReadFailureRegs[i] == reg &&
        bus->nthReadFailureMatches[i] == bus->readMatchCount[reg]) {
      const Status status = bus->nthReadFailureStatus[i];
      for (size_t j = i + 1; j < bus->nthReadFailureCount; ++j) {
        bus->nthReadFailureRegs[j - 1] = bus->nthReadFailureRegs[j];
        bus->nthReadFailureMatches[j - 1] = bus->nthReadFailureMatches[j];
        bus->nthReadFailureStatus[j - 1] = bus->nthReadFailureStatus[j];
      }
      bus->nthReadFailureCount--;
      return status;
    }
  }
  for (size_t i = 0; i < rxLen; ++i) {
    rxData[i] = 0;
  }

  // Manufacturer ID: 0x5449
  if (reg == cmd::REG_MANUFACTURER_ID && rxLen >= 2) {
    rxData[0] = static_cast<uint8_t>(bus->manufacturerId >> 8);
    rxData[1] = static_cast<uint8_t>(bus->manufacturerId & 0xFF);
  }
  // Device ID: 0x2281
  else if (reg == cmd::REG_DEVICE_ID && rxLen >= 2) {
    rxData[0] = static_cast<uint8_t>(bus->deviceId >> 8);
    rxData[1] = static_cast<uint8_t>(bus->deviceId & 0xFF);
  }
  // DIAG_ALRT: MEMSTAT=1 (bit 0)
  else if (reg == cmd::REG_DIAG_ALRT && rxLen >= 2) {
    const uint16_t diag = bus->diagAlrt;
    rxData[0] = static_cast<uint8_t>(diag >> 8);
    rxData[1] = static_cast<uint8_t>(diag & 0xFF);
    if (bus->clearDiagOnRead) {
      bus->diagAlrt &= ~bus->diagClearOnReadMask;
    }
  } else if (rxLen == 2 && reg < 64) {
    if (reg == cmd::REG_CONFIG && bus->configReadOverrideRemaining > 0) {
      bus->configReadOverrideRemaining--;
      rxData[0] = static_cast<uint8_t>(bus->configReadOverrideValue >> 8);
      rxData[1] = static_cast<uint8_t>(bus->configReadOverrideValue & 0xFF);
      return Status::Ok();
    }
    if (reg == cmd::REG_CONFIG && ((bus->reg16[reg] & cmd::CONFIG_RST) != 0)) {
      bus->reg16[reg] &= ~cmd::CONFIG_RST;
    }
    const uint16_t value = bus->reg16[reg];
    rxData[0] = static_cast<uint8_t>(value >> 8);
    rxData[1] = static_cast<uint8_t>(value & 0xFF);
  } else if (rxLen == 3 && reg < 64) {
    const uint32_t value = bus->reg24[reg] & 0xFFFFFFu;
    rxData[0] = static_cast<uint8_t>((value >> 16) & 0xFF);
    rxData[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    rxData[2] = static_cast<uint8_t>(value & 0xFF);
  } else if (rxLen == 5 && reg < 64) {
    const uint64_t value = bus->reg40[reg] & 0xFFFFFFFFFFULL;
    rxData[0] = static_cast<uint8_t>((value >> 32) & 0xFF);
    rxData[1] = static_cast<uint8_t>((value >> 24) & 0xFF);
    rxData[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    rxData[3] = static_cast<uint8_t>((value >> 8) & 0xFF);
    rxData[4] = static_cast<uint8_t>(value & 0xFF);
    if (reg == cmd::REG_ENERGY) {
      bus->diagAlrt &= ~cmd::DIAG_ENERGYOF;
    } else if (reg == cmd::REG_CHARGE) {
      bus->diagAlrt &= ~cmd::DIAG_CHARGEOF;
    }
  }

  if (consumeThenFail) {
    bus->consumeThenFailReadReg = 0xFF;
    bus->consumeThenFailReadMatch = 0;
    return bus->readError;
  }
  return Status::Ok();
}

uint32_t fakeNowMs(void* user) {
  return static_cast<FakeBus*>(user)->nowMs;
}

Config makeConfig(FakeBus& bus) {
  Config cfg;
  cfg.i2cWrite = fakeWrite;
  cfg.i2cWriteRead = fakeWriteRead;
  cfg.i2cUser = &bus;
  cfg.nowMs = fakeNowMs;
  cfg.timeUser = &bus;
  cfg.i2cTimeoutMs = 10;
  cfg.offlineThreshold = 3;
  cfg.mode = Mode::CONT_ALL;
  return cfg;
}

Config makeCooperativeConfig(FakeBus& bus) {
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x41;
  cfg.i2cTimeoutMs = 20;
  cfg.offlineThreshold = 1;
  cfg.healthPolicy = HealthPolicy::PASSIVE;
  cfg.calibration.shuntMicroOhms = 25000;
  cfg.calibration.mode = CalibrationMode::EXPLICIT_CURRENT_LSB;
  cfg.calibration.maxCurrentMilliAmps = 2500;
  cfg.calibration.currentLsbNanoAmps = 5000;
  return cfg;
}

bool wasRegisterRead(const FakeBus& bus, uint8_t reg) {
  for (size_t i = 0; i < bus.readHistoryCount; ++i) {
    if (bus.readHistory[i] == reg) {
      return true;
    }
  }
  return false;
}

void clearReadHistory(FakeBus& bus) {
  bus.readHistoryCount = 0;
  for (size_t i = 0; i < 64; ++i) {
    bus.readMatchCount[i] = 0;
  }
}

void resetWriteTracking(FakeBus& bus) {
  bus.writeAttemptCount = 0;
  bus.lastWriteReg = 0;
  bus.lastWrite16 = 0;
  for (size_t i = 0; i < 64; ++i) {
    bus.writeMatchCount[i] = 0;
  }
}

void clearTransferHistory(FakeBus& bus) {
  bus.transferHistoryCount = 0;
}

Status pollCooperativeToTerminal(INA228::INA228& dev, FakeBus& bus,
                                 uint8_t budget = 1, uint8_t maxPolls = 80) {
  Status st{Err::IN_PROGRESS, 0, "test poll pending"};
  for (uint8_t poll = 0; poll < maxPolls; ++poll) {
    const uint32_t transfersBefore = bus.readCalls + bus.writeCalls;
    st = dev.pollJob(bus.nowMs, budget);
    const uint32_t used = bus.readCalls + bus.writeCalls - transfersBefore;
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(budget, used);
    if (!st.inProgress()) {
      return st;
    }
    if (used == 0) {
      ++bus.nowMs;
    }
  }
  TEST_FAIL_MESSAGE("cooperative job did not reach a terminal state");
  return Status::Error(Err::TIMEOUT, "test poll limit reached");
}

uint32_t initializeCooperativeDevice(INA228::INA228& dev, FakeBus& bus,
                                     uint32_t requestToken = 1) {
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startInitialize(requestToken, operationId).ok());
  TEST_ASSERT_NOT_EQUAL(0u, operationId);
  const Status st = pollCooperativeToTerminal(dev, bus);
  TEST_ASSERT_TRUE(st.ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SUCCEEDED),
                          static_cast<uint8_t>(result.job.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                          static_cast<uint8_t>(result.job.effect));
  TEST_ASSERT_EQUAL_UINT32(requestToken, result.job.requestToken);
  return operationId;
}

void queueWriteFailure(FakeBus& bus, uint8_t reg) {
  if (bus.writeFailureCount < sizeof(bus.writeFailureRegs)) {
    bus.writeFailureRegs[bus.writeFailureCount++] = reg;
  }
}

void queueNthWriteFailure(FakeBus& bus, uint8_t reg, uint8_t nthMatch) {
  if (bus.nthWriteFailureCount < sizeof(bus.nthWriteFailureRegs)) {
    const size_t index = bus.nthWriteFailureCount++;
    bus.nthWriteFailureRegs[index] = reg;
    bus.nthWriteFailureMatches[index] = nthMatch;
    bus.nthWriteFailureStatus[index] = bus.writeError;
  }
}

void queueNthReadFailure(FakeBus& bus, uint8_t reg, uint8_t nthMatch) {
  if (bus.nthReadFailureCount < sizeof(bus.nthReadFailureRegs)) {
    const size_t index = bus.nthReadFailureCount++;
    bus.nthReadFailureRegs[index] = reg;
    bus.nthReadFailureMatches[index] = nthMatch;
    bus.nthReadFailureStatus[index] = bus.readError;
  }
}



}  // namespace


void test_example_bus_clear_releases_lines_and_bounds_stuck_clock() {
  const int stuckPins[] = {-1, 8, 9};
  for (int stuckPin : stuckPins) {
    Wire = TwoWire{};
    resetStubPins();
    gMicrosValue = UINT32_MAX - 1000U;
    const uint32_t startedUs = gMicrosValue;
    if (stuckPin >= 0) gStubPins[stuckPin].heldLow = true;
    TEST_ASSERT_EQUAL(stuckPin < 0, transport::initWire(8, 9, 400000, 3));
    TEST_ASSERT_EQUAL_UINT32(stuckPin < 0 ? 1U : 0U, Wire._beginCalls);
    TEST_ASSERT_EQUAL_UINT32(0, gActiveHighWrites);
    TEST_ASSERT_EQUAL_INT(OUTPUT_OPEN_DRAIN, gStubPins[8].mode);
    TEST_ASSERT_EQUAL_INT(OUTPUT_OPEN_DRAIN, gStubPins[9].mode);
    TEST_ASSERT_EQUAL_INT(HIGH, gStubPins[8].level);
    TEST_ASSERT_EQUAL_INT(HIGH, gStubPins[9].level);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(3000U, gMicrosValue - startedUs);
  }
  Wire = TwoWire{};
  resetStubPins();
  gMicrosValue = 0;
  gStubPins[9].lowReadsRemaining = 2;
  TEST_ASSERT_TRUE(transport::initWire(8, 9, 400000, 3));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2000U, gMicrosValue);
  TEST_ASSERT_EQUAL_UINT32(400000, Wire._beginFrequency);
  TEST_ASSERT_EQUAL_UINT32(0, Wire._clockCalls);
  TEST_ASSERT_EQUAL_UINT32(0, gActiveHighWrites);
  resetStubPins();
  Wire = TwoWire{};
}

void setUp() {
  setMillis(0);
  Wire._clearEndTransmissionResult();
  Wire._clearRequestFromOverride();
}

void tearDown() {}

void loadPositiveMeasurementRegisters(FakeBus& bus) {
  bus.reg24[cmd::REG_VSHUNT] = 0x4BF000;
  bus.reg24[cmd::REG_VBUS] = 0x3C0000;
  bus.reg16[cmd::REG_DIETEMP] = 0x0C80;
  bus.reg24[cmd::REG_CURRENT] = 0x4CCCC0;
  bus.reg24[cmd::REG_POWER] = 0x48000C;
  bus.reg40[cmd::REG_ENERGY] = 0x003F480000ULL;
  bus.reg40[cmd::REG_CHARGE] = 0x0043800000ULL;
}



RawSample sentinelRawSample() {
  RawSample raw{};
  raw.vshunt = -1;
  raw.vbus = 2;
  raw.dietemp = -3;
  raw.current = -4;
  raw.power = 5;
  raw.energy = 6;
  raw.charge = -7;
  raw.energyValid = true;
  raw.chargeValid = true;
  raw.energyOverflow = true;
  raw.chargeOverflow = true;
  raw.mathOverflow = true;
  raw.diagAlertValid = true;
  raw.diagAlertRaw = 0x5AA5;
  raw.configurationGeneration = 23;
  raw.scaleStale = true;
  return raw;
}

void assertSentinelRawSample(const RawSample& raw) {
  TEST_ASSERT_EQUAL_INT32(-1, raw.vshunt);
  TEST_ASSERT_EQUAL_UINT32(2u, raw.vbus);
  TEST_ASSERT_EQUAL_INT16(-3, raw.dietemp);
  TEST_ASSERT_EQUAL_INT32(-4, raw.current);
  TEST_ASSERT_EQUAL_UINT32(5u, raw.power);
  TEST_ASSERT_EQUAL_UINT64(6u, raw.energy);
  TEST_ASSERT_EQUAL_INT64(-7, raw.charge);
  TEST_ASSERT_TRUE(raw.energyValid);
  TEST_ASSERT_TRUE(raw.chargeValid);
  TEST_ASSERT_TRUE(raw.energyOverflow);
  TEST_ASSERT_TRUE(raw.chargeOverflow);
  TEST_ASSERT_TRUE(raw.mathOverflow);
  TEST_ASSERT_TRUE(raw.diagAlertValid);
  TEST_ASSERT_EQUAL_HEX16(0x5AA5u, raw.diagAlertRaw);
  TEST_ASSERT_EQUAL_UINT32(23, raw.configurationGeneration);
  TEST_ASSERT_TRUE(raw.scaleStale);
}

void assertPositiveIntegerSample(const IntegerSample& sample) {
  TEST_ASSERT_EQUAL_INT32(97200, sample.shuntMicrovolts);
  TEST_ASSERT_EQUAL_UINT32(48000u, sample.busMillivolts);
  TEST_ASSERT_EQUAL_INT32(25000, sample.dieTemperatureMilliC);
  TEST_ASSERT_EQUAL_INT32(6000, sample.currentMilliamps);
  TEST_ASSERT_EQUAL_UINT32(288001u, sample.powerMilliwatts);
}




// ===========================================================================
// Status tests
// ===========================================================================

void test_status_ok() {
  Status st = Status::Ok();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::OK), static_cast<uint8_t>(st.code));
}

void test_status_error() {
  Status st = Status::Error(Err::I2C_ERROR, "Test error", 42);
  TEST_ASSERT_FALSE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR), static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(42, st.detail);
}

void test_status_in_progress() {
  Status st{Err::IN_PROGRESS, 0, "In progress"};
  TEST_ASSERT_FALSE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::IN_PROGRESS), static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(st.inProgress());
}

void test_status_is_and_bool_conversion() {
  Status ok = Status::Ok();
  TEST_ASSERT_TRUE(ok.is(Err::OK));
  TEST_ASSERT_TRUE(static_cast<bool>(ok));

  Status st = Status::Error(Err::I2C_TIMEOUT, "timeout", -7);
  TEST_ASSERT_TRUE(st.is(Err::I2C_TIMEOUT));
  TEST_ASSERT_FALSE(st.is(Err::I2C_BUS));
  TEST_ASSERT_FALSE(static_cast<bool>(st));
}

void test_err_name_contract_and_append_values() {
  struct Case {
    Err err;
    const char* name;
  };
  const Case cases[] = {
      {Err::OK, "OK"},
      {Err::NOT_INITIALIZED, "NOT_INITIALIZED"},
      {Err::INVALID_CONFIG, "INVALID_CONFIG"},
      {Err::I2C_ERROR, "I2C_ERROR"},
      {Err::TIMEOUT, "TIMEOUT"},
      {Err::INVALID_PARAM, "INVALID_PARAM"},
      {Err::DEVICE_NOT_FOUND, "DEVICE_NOT_FOUND"},
      {Err::DEVICE_ID_MISMATCH, "DEVICE_ID_MISMATCH"},
      {Err::MEMORY_ERROR, "MEMORY_ERROR"},
      {Err::MEASUREMENT_NOT_READY, "MEASUREMENT_NOT_READY"},
      {Err::MATH_OVERFLOW, "MATH_OVERFLOW"},
      {Err::BUSY, "BUSY"},
      {Err::IN_PROGRESS, "IN_PROGRESS"},
      {Err::I2C_NACK_ADDR, "I2C_NACK_ADDR"},
      {Err::I2C_NACK_DATA, "I2C_NACK_DATA"},
      {Err::I2C_TIMEOUT, "I2C_TIMEOUT"},
      {Err::I2C_BUS, "I2C_BUS"},
      {Err::ACCUMULATION_INVALID, "ACCUMULATION_INVALID"},
      {Err::ACCUMULATION_OVERFLOW, "ACCUMULATION_OVERFLOW"},
      {Err::HARDWARE_DIRTY, "HARDWARE_DIRTY"},
      {Err::I2C_NACK_UNKNOWN_PHASE, "I2C_NACK_UNKNOWN_PHASE"},
  };

  for (const Case& c : cases) {
    TEST_ASSERT_EQUAL_STRING(c.name, errName(c.err));
  }

  TEST_ASSERT_EQUAL_UINT8(13u, static_cast<uint8_t>(Err::I2C_NACK_ADDR));
  TEST_ASSERT_EQUAL_UINT8(14u, static_cast<uint8_t>(Err::I2C_NACK_DATA));
  TEST_ASSERT_EQUAL_UINT8(15u, static_cast<uint8_t>(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_UINT8(16u, static_cast<uint8_t>(Err::I2C_BUS));
  TEST_ASSERT_EQUAL_UINT8(17u, static_cast<uint8_t>(Err::ACCUMULATION_INVALID));
  TEST_ASSERT_EQUAL_UINT8(18u, static_cast<uint8_t>(Err::ACCUMULATION_OVERFLOW));
  TEST_ASSERT_EQUAL_UINT8(19u, static_cast<uint8_t>(Err::HARDWARE_DIRTY));
  TEST_ASSERT_EQUAL_UINT8(20u, static_cast<uint8_t>(Err::I2C_NACK_UNKNOWN_PHASE));
}

// ===========================================================================
// Config defaults
// ===========================================================================

void test_config_defaults() {
  Config cfg;
  TEST_ASSERT_NULL(cfg.i2cWrite);
  TEST_ASSERT_NULL(cfg.i2cWriteRead);
  TEST_ASSERT_EQUAL_HEX8(0x40, cfg.i2cAddress);
  TEST_ASSERT_EQUAL_UINT32(50, cfg.i2cTimeoutMs);
  TEST_ASSERT_EQUAL_UINT8(5, cfg.offlineThreshold);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::CONT_ALL),
                          static_cast<uint8_t>(cfg.mode));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConvTime::US_1052),
                          static_cast<uint8_t>(cfg.vbusConvTime));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConvTime::US_1052),
                          static_cast<uint8_t>(cfg.vshuntConvTime));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConvTime::US_1052),
                          static_cast<uint8_t>(cfg.vtempConvTime));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Averaging::AVG_1),
                          static_cast<uint8_t>(cfg.averaging));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AdcRange::MV_163_84),
                          static_cast<uint8_t>(cfg.adcRange));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, cfg.shuntResistanceOhm);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, cfg.maxExpectedCurrentA);
}


void test_get_settings_before_begin_is_cache_only_uninitialized_snapshot() {
  INA228::INA228 dev;
  SettingsSnapshot settings{};
  DiagAlertSnapshot diag{};

  Status st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(settings.initialized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(settings.state));

  st = dev.getDiagAlertSnapshot(diag);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(diag.valid);
}

void test_driver_state_alias_matches_state() {
  FakeBus bus;
  INA228::INA228 dev;

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(dev.state()),
                          static_cast<uint8_t>(dev.driverState()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.driverState()));

  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(dev.state()),
                          static_cast<uint8_t>(dev.driverState()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.driverState()));

  bus.readErrorRemaining = 1;
  bus.readError = Status::Error(Err::I2C_BUS, "forced bus error", -11);
  float volts = 0.0f;
  Status st = dev.readBusVoltage(volts);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(dev.state()),
                          static_cast<uint8_t>(dev.driverState()));
}

void test_get_settings_is_bus_silent_and_does_not_consume_diag() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  clearReadHistory(bus);
  resetWriteTracking(bus);
  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF | cmd::DIAG_SHNTOL;

  SettingsSnapshot settings{};
  Status st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF | cmd::DIAG_SHNTOL,
                          bus.diagAlrt);

  DiagAlertSnapshot snap{};
  st = dev.getDiagAlertSnapshot(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(snap.valid);
  TEST_ASSERT_FALSE(snap.diag.cnvrf);
  TEST_ASSERT_FALSE(snap.diag.shntOL);
}

// ===========================================================================
// Lifecycle tests
// ===========================================================================

void test_begin_rejects_missing_callbacks() {
  INA228::INA228 dev;
  Config cfg;
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

void test_begin_success_sets_ready_without_health_counts() {
  FakeBus bus;
  INA228::INA228 dev;
  Status st = dev.begin(makeConfig(bus));
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_TRUE(dev.isOnline());
  TEST_ASSERT_GREATER_THAN_UINT32(0u, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(0u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastOkMs());
}

void test_configured_i2c_address_reaches_transport_callbacks() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x4F;

  Status st = dev.begin(cfg);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX8(0x4F, bus.lastReadAddr);
  TEST_ASSERT_EQUAL_HEX8(0x4F, bus.lastWriteAddr);
}

void test_begin_rejects_invalid_address() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x39;  // below valid range
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
}

void test_begin_rejects_zero_timeout() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.i2cTimeoutMs = 0;
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
}

void test_begin_rejects_invalid_adc_range() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.adcRange = static_cast<AdcRange>(2);
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
}




void test_begin_rejects_identity_and_memstat_mismatch_without_writes() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    bus.manufacturerId = 0x1234;
    Status st = dev.begin(makeConfig(bus));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(0x1234, st.detail);
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    bus.deviceId = 0x4321;
    Status st = dev.begin(makeConfig(bus));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(0x4321, st.detail);
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    bus.diagAlrt = 0;
    Status st = dev.begin(makeConfig(bus));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEMORY_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
}


void test_begin_normalizes_offline_threshold_on_stored_copy() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 0;

  Status st = dev.begin(cfg);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(0u, cfg.offlineThreshold);
  TEST_ASSERT_EQUAL_UINT8(1u, dev.getConfig().offlineThreshold);
}

void test_begin_programs_tempco_even_when_tempcomp_disabled() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.tempCompEnabled = false;
  cfg.shuntTempCoeffPpmC = 3900;

  Status st = dev.begin(cfg);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(3900u, bus.reg16[cmd::REG_SHUNT_TEMPCO]);
  TEST_ASSERT_FALSE(dev.getConfig().tempCompEnabled);
  TEST_ASSERT_EQUAL_UINT16(3900u, dev.getConfig().shuntTempCoeffPpmC);
}

void test_begin_rejects_non_finite_calibration() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = std::numeric_limits<float>::quiet_NaN();
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  Status st = dev.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
}

void test_end_returns_to_uninit() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  dev.end();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
}

// ===========================================================================
// Missing NowMs hook
// ===========================================================================

void test_missing_now_ms_uses_zero_for_health_timestamps() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  setMillis(4321);
  Status st = dev.recover();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastOkMs());
}

void test_begin_without_now_ms_keeps_zero_health_timestamp() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;

  Status st = dev.begin(cfg);
  TEST_ASSERT_TRUE(st.ok());
  setMillis(4242u);
  st = dev.setMode(Mode::CONT_ALL);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.lastOkMs());
}

// ===========================================================================
// Probe (raw I2C, no health tracking)
// ===========================================================================

void test_probe_failure_does_not_update_health() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t beforeSuccess = dev.totalSuccess();
  const uint32_t beforeFailures = dev.totalFailures();
  const DriverState beforeState = dev.state();

  bus.readErrorRemaining = 1;
  bus.readError = Status::Error(Err::I2C_ERROR, "forced probe error", -7);
  Status st = dev.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(beforeSuccess, dev.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(beforeFailures, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(beforeState),
                          static_cast<uint8_t>(dev.state()));
}

void test_probe_preserves_transport_errors_without_health_tracking() {
  const uint8_t regs[] = {
      cmd::REG_MANUFACTURER_ID,
      cmd::REG_DEVICE_ID,
  };
  struct Case {
    Err transport;
    Err expected;
  };
  const Case cases[] = {
      {Err::I2C_NACK_ADDR, Err::DEVICE_NOT_FOUND},
      {Err::I2C_NACK_DATA, Err::I2C_NACK_DATA},
      {Err::I2C_TIMEOUT, Err::I2C_TIMEOUT},
      {Err::I2C_BUS, Err::I2C_BUS},
      {Err::I2C_ERROR, Err::I2C_ERROR},
      {Err::TIMEOUT, Err::TIMEOUT},
  };

  for (uint8_t reg : regs) {
    for (const Case& c : cases) {
      FakeBus bus;
      INA228::INA228 dev;
      TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
      const uint32_t beforeSuccess = dev.totalSuccess();
      const uint32_t beforeFailures = dev.totalFailures();
      const DriverState beforeState = dev.state();

      clearReadHistory(bus);
      bus.readError = Status::Error(c.transport, "forced probe read error", -44);
      queueNthReadFailure(bus, reg, 1);

      Status st = dev.probe();
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.expected),
                              static_cast<uint8_t>(st.code));
      TEST_ASSERT_EQUAL_INT32(-44, st.detail);
      TEST_ASSERT_EQUAL_UINT32(beforeSuccess, dev.totalSuccess());
      TEST_ASSERT_EQUAL_UINT32(beforeFailures, dev.totalFailures());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(beforeState),
                              static_cast<uint8_t>(dev.state()));
    }
  }
}

// ===========================================================================
// Recover (tracked I2C, updates health)
// ===========================================================================

void test_recover_failure_updates_health_once() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.readErrorRemaining = 1;
  bus.readError = Status::Error(Err::I2C_ERROR, "forced recover error", -8);
  Status st = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, dev.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, dev.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::UNINIT),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(dev.lastError().code));
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, dev.lastErrorMs());
}






















void test_recover_replay_failures_mark_dirty_for_each_write_position() {
  struct Case {
    uint8_t reg;
    uint8_t nth;
  };
  const Case cases[] = {
      {cmd::REG_ADC_CONFIG, 1},
      {cmd::REG_CONFIG, 1},
      {cmd::REG_DIAG_ALRT, 1},
      {cmd::REG_SHUNT_TEMPCO, 1},
      {cmd::REG_SHUNT_CAL, 1},
      {cmd::REG_ADC_CONFIG, 2},
  };

  for (const Case& c : cases) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.shuntResistanceOhm = 0.0162f;
    // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
    cfg.maxExpectedCurrentA = 9.999f;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_TRUE(dev.setAlertLatch(true).ok());
    TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_SHUNT_TEMPCO, 0x1234).ok());

    resetWriteTracking(bus);
    queueNthWriteFailure(bus, c.reg, c.nth);
    Status st = dev.recover();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));

    SettingsSnapshot snap{};
    TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
    TEST_ASSERT_TRUE(snap.hardwareDirty);
    TEST_ASSERT_TRUE((snap.dirtyRegisterMask & (uint64_t{1} << c.reg)) != 0);
  }
}

// ===========================================================================
// Transport helper tests (example layer)
// ===========================================================================

void test_example_transport_applies_read_timeout_to_supplied_bus() {
  TwoWire selected;
  selected.setTimeOut(77);
  Wire.setTimeOut(88);
  const uint8_t tx = 0;
  uint8_t rx = 0;
  TEST_ASSERT_TRUE(transport::wireWriteRead(0x40, &tx, 1, &rx, 1, 3, &selected).ok());
  TEST_ASSERT_EQUAL_UINT32(3u, selected.getTimeOut());
  TEST_ASSERT_EQUAL_UINT32(88u, Wire.getTimeOut());
  TEST_ASSERT_TRUE(transport::wireWriteRead(0x40, &tx, 1, &rx, 1, 70000, &selected).ok());
  TEST_ASSERT_EQUAL_UINT32(65535u, selected.getTimeOut());
  TEST_ASSERT_TRUE(transport::wireWrite(0x40, &tx, 1, 2, &selected).ok());
  TEST_ASSERT_EQUAL_UINT32(2u, selected.getTimeOut());
  TEST_ASSERT_TRUE(transport::wireWrite(0x40, &tx, 1, 70000, &selected).ok());
  TEST_ASSERT_EQUAL_UINT32(65535u, selected.getTimeOut());
}

void test_example_transport_maps_wire_errors_and_applies_callback_timeout() {
  Wire._clearEndTransmissionResult();
  Wire._clearRequestFromOverride();

  TEST_ASSERT_TRUE(transport::initWire(8, 9, 400000, 77));
  TEST_ASSERT_EQUAL_UINT32(77u, Wire.getTimeOut());

  Wire._setBeginResult(false);
  TEST_ASSERT_FALSE(transport::initWire(8, 9, 400000, 88));
  TEST_ASSERT_EQUAL_UINT32(77u, Wire.getTimeOut());
  Wire._setBeginResult(true);

  const uint8_t byte = 0x55;

  Wire._setEndTransmissionResult(2);
  Status st = transport::wireWrite(0x40, &byte, 1, 123, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_ADDR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(123u, Wire.getTimeOut());

  Wire._setEndTransmissionResult(3);
  st = transport::wireWrite(0x40, &byte, 1, 999, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_DATA),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(999u, Wire.getTimeOut());

  Wire._setEndTransmissionResult(4);
  st = transport::wireWrite(0x40, &byte, 1, 999, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_BUS),
                          static_cast<uint8_t>(st.code));

  Wire._setEndTransmissionResult(5);
  st = transport::wireWrite(0x40, &byte, 1, 999, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));

  Wire._setEndTransmissionResult(1);
  st = transport::wireWrite(0x40, &byte, 1, 999, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
}

void test_example_transport_validates_params_and_handles_write_read() {
  const uint8_t tx = 0x00;
  uint8_t rx = 0;

  Status st = transport::wireWrite(0x40, nullptr, 1, 50, nullptr);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = transport::wireWrite(0x40, &tx, 0, 50, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));

  st = transport::wireWriteRead(0x40, nullptr, 1, &rx, 1, 50, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));

  st = transport::wireWriteRead(0x40, &tx, 1, nullptr, 1, 50, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));

  Wire._clearEndTransmissionResult();
  Wire._setRequestFromResult(1);
  transport::resetTransferStats();
  st = transport::wireWriteRead(0x40, &tx, 1, &rx, 1, 50, &Wire);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(1u, transport::transferStats().read);
  TEST_ASSERT_EQUAL_UINT32(0u, transport::transferStats().write);

  // Arduino hides the failed read phase. Preserve a generic error without
  // adding a second transaction or attributing a later probe to this read.
  Wire._setRequestFromResult(0);
  Wire._queueEndTransmissionResult(0);
  Wire._queueEndTransmissionResult(0);
  transport::resetTransferStats();
  st = transport::wireWriteRead(0x40, &tx, 1, &rx, 1, 50, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, transport::transferStats().read);
  TEST_ASSERT_EQUAL_UINT32(0u, transport::transferStats().write);

  // A hypothetical later probe NACK must remain unconsumed: it cannot
  // identify the cause or phase of the completed failed read.
  Wire._clearEndTransmissionResult();
  Wire._queueEndTransmissionResult(0);
  Wire._queueEndTransmissionResult(2);
  transport::resetTransferStats();
  st = transport::wireWriteRead(0x40, &tx, 1, &rx, 1, 50, &Wire);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, transport::transferStats().read);
  TEST_ASSERT_EQUAL_UINT32(0u, transport::transferStats().write);
  Wire._clearEndTransmissionResult();
  Wire._clearRequestFromOverride();

  const uint8_t twoBytes[] = {0x00, 0x55};
  Wire._setWriteResult(1);
  Wire._resetTransmissionObservations();
  transport::resetTransferStats();
  st = transport::wireWrite(0x40, twoBytes, sizeof(twoBytes), 50, &Wire);
  TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
  TEST_ASSERT_EQUAL_UINT32(2u, Wire._beginTransmissionCallCount());
  TEST_ASSERT_EQUAL_UINT32(1u, Wire._endTransmissionCallCount());
  TEST_ASSERT_EQUAL_UINT32(0u, Wire._lastEndTransmissionLength());
  TEST_ASSERT_EQUAL_UINT32(2u, transport::transferStats().write);

  Wire._resetTransmissionObservations();
  transport::resetTransferStats();
  st = transport::wireWriteRead(0x40, twoBytes, sizeof(twoBytes), &rx, 1, 50, &Wire);
  TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
  TEST_ASSERT_EQUAL_UINT32(2u, Wire._beginTransmissionCallCount());
  TEST_ASSERT_EQUAL_UINT32(1u, Wire._endTransmissionCallCount());
  TEST_ASSERT_EQUAL_UINT32(0u, Wire._lastEndTransmissionLength());
  TEST_ASSERT_EQUAL_UINT32(1u, transport::transferStats().read);
  TEST_ASSERT_EQUAL_UINT32(1u, transport::transferStats().write);
  Wire._clearWriteOverride();

  uint8_t boundary[transport::WIRE_BUFFER_LIMIT + 1U] = {};
  Wire._clearEndTransmissionResult();
  Wire._clearRequestFromOverride();
  TEST_ASSERT_TRUE(transport::wireWrite(
      0x40, boundary, transport::WIRE_BUFFER_LIMIT, 50, &Wire).ok());
  TEST_ASSERT_TRUE(transport::wireWrite(
      0x40, boundary, transport::WIRE_BUFFER_LIMIT + 1U, 50, &Wire)
      .is(Err::INVALID_PARAM));
  TEST_ASSERT_TRUE(transport::wireWriteRead(
      0x40, boundary, transport::WIRE_BUFFER_LIMIT,
      boundary, 1U, 50, &Wire).ok());
  TEST_ASSERT_TRUE(transport::wireWriteRead(
      0x40, boundary, 1U,
      boundary, transport::WIRE_BUFFER_LIMIT, 50, &Wire).ok());
  TEST_ASSERT_TRUE(transport::wireWriteRead(
      0x40, boundary, transport::WIRE_BUFFER_LIMIT + 1U,
      boundary, 1U, 50, &Wire).is(Err::INVALID_PARAM));
  TEST_ASSERT_TRUE(transport::wireWriteRead(
      0x40, boundary, 1U,
      boundary, transport::WIRE_BUFFER_LIMIT + 1U, 50, &Wire)
      .is(Err::INVALID_PARAM));
}

// ===========================================================================
// Conversion time estimate
// ===========================================================================

void test_conversion_time_estimate() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONT_ALL;
  cfg.vbusConvTime = ConvTime::US_1052;
  cfg.vshuntConvTime = ConvTime::US_1052;
  cfg.vtempConvTime = ConvTime::US_1052;
  cfg.averaging = Averaging::AVG_1;
  cfg.convDelayMs2 = 0;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  // 3 channels × 1052 µs × 1 avg = 3156 µs
  TEST_ASSERT_EQUAL_UINT32(3156u, dev.estimateConversionTimeUs());
  TEST_ASSERT_EQUAL_UINT32(4u, dev.estimateConversionTimeMs());  // ceil(3156/1000)
}

void test_conversion_time_with_averaging() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONT_SHUNT_BUS;
  cfg.vbusConvTime = ConvTime::US_540;
  cfg.vshuntConvTime = ConvTime::US_540;
  cfg.averaging = Averaging::AVG_4;
  cfg.convDelayMs2 = 0;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  // 2 channels × 540 µs × 4 avg = 4320 µs
  TEST_ASSERT_EQUAL_UINT32(4320u, dev.estimateConversionTimeUs());
}

void test_shutdown_conversion_time_ignores_configured_delay() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::SHUTDOWN;
  cfg.convDelayMs2 = 7;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  TEST_ASSERT_EQUAL_UINT32(0u, dev.estimateConversionTimeUs());
  TEST_ASSERT_EQUAL_UINT32(0u, dev.estimateConversionTimeMs());
}

void test_conversion_time_defaults_and_maximum() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.mode = Mode::CONT_ALL;
  cfg.vbusConvTime = ConvTime::US_4120;
  cfg.vshuntConvTime = ConvTime::US_4120;
  cfg.vtempConvTime = ConvTime::US_4120;
  cfg.averaging = Averaging::AVG_1024;
  cfg.convDelayMs2 = 255;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  // CONVDLY 510 ms + (3 channels x 4120 us x 1024 avg) = 13,166,640 us.
  TEST_ASSERT_EQUAL_UINT32(13166640u, dev.estimateConversionTimeUs());
  TEST_ASSERT_EQUAL_UINT32(13167u, dev.estimateConversionTimeMs());
}

void test_conversion_time_table_vectors() {
  const ConvTime times[] = {
      ConvTime::US_50,
      ConvTime::US_84,
      ConvTime::US_150,
      ConvTime::US_280,
      ConvTime::US_540,
      ConvTime::US_1052,
      ConvTime::US_2074,
      ConvTime::US_4120,
  };
  const uint32_t expectedTimes[] = {50, 84, 150, 280, 540, 1052, 2074, 4120};

  for (size_t i = 0; i < sizeof(times) / sizeof(times[0]); ++i) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONT_BUS;
    cfg.vbusConvTime = times[i];
    cfg.averaging = Averaging::AVG_1;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_EQUAL_UINT32(expectedTimes[i], dev.estimateConversionTimeUs());
  }

  const Averaging averages[] = {
      Averaging::AVG_1,
      Averaging::AVG_4,
      Averaging::AVG_16,
      Averaging::AVG_64,
      Averaging::AVG_128,
      Averaging::AVG_256,
      Averaging::AVG_512,
      Averaging::AVG_1024,
  };
  const uint32_t expectedAverages[] = {50, 200, 800, 3200, 6400, 12800, 25600, 51200};

  for (size_t i = 0; i < sizeof(averages) / sizeof(averages[0]); ++i) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONT_BUS;
    cfg.vbusConvTime = ConvTime::US_50;
    cfg.averaging = averages[i];
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_EQUAL_UINT32(expectedAverages[i], dev.estimateConversionTimeUs());
  }

  FakeBus delayBus;
  INA228::INA228 delayDev;
  Config delayCfg = makeConfig(delayBus);
  delayCfg.mode = Mode::CONT_BUS;
  delayCfg.vbusConvTime = ConvTime::US_50;
  delayCfg.averaging = Averaging::AVG_1;
  delayCfg.convDelayMs2 = 7;
  TEST_ASSERT_TRUE(delayDev.begin(delayCfg).ok());
  TEST_ASSERT_EQUAL_UINT32(14050u, delayDev.estimateConversionTimeUs());
}

void test_config_register_encoding_vectors() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_EQUAL_HEX16(0xFB68u, bus.reg16[cmd::REG_ADC_CONFIG]);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONT_TEMP_SHUNT;
    cfg.vbusConvTime = ConvTime::US_50;
    cfg.vshuntConvTime = ConvTime::US_84;
    cfg.vtempConvTime = ConvTime::US_150;
    cfg.averaging = Averaging::AVG_16;
    cfg.convDelayMs2 = 7;
    cfg.tempCompEnabled = true;
    cfg.adcRange = AdcRange::MV_40_96;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_EQUAL_HEX16(0xE052u, bus.reg16[cmd::REG_ADC_CONFIG]);
    TEST_ASSERT_EQUAL_HEX16(0x01F0u, bus.reg16[cmd::REG_CONFIG]);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.mode = Mode::CONT_ALL;
    cfg.vbusConvTime = ConvTime::US_4120;
    cfg.vshuntConvTime = ConvTime::US_4120;
    cfg.vtempConvTime = ConvTime::US_4120;
    cfg.averaging = Averaging::AVG_1024;
    cfg.convDelayMs2 = 255;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, bus.reg16[cmd::REG_ADC_CONFIG]);
    TEST_ASSERT_EQUAL_HEX16(0x3FC0u, bus.reg16[cmd::REG_CONFIG]);
  }
}



void test_conversion_ready_clears_completed_trigger_state() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());
  bus.nowMs += dev.estimateConversionTimeMs();
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;

  bool ready = false;
  st = dev.isConversionReady(ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(ready);

  SettingsSnapshot snap;
  st = dev.getSettings(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(snap.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(0u, snap.triggeredConversionStartMs);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::TRIG_ALL),
                          static_cast<uint8_t>(snap.mode));
  TEST_ASSERT_TRUE(dev.estimateConversionTimeUs() > 0u);

  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x2281u, operationId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
}

void test_triggered_conversion_gates_reads_until_cnvrf() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());

  float volts = 1.0f;
  st = dev.readBusVoltage(volts);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                          static_cast<uint8_t>(st.code));

  bus.nowMs += dev.estimateConversionTimeMs();
  st = dev.readBusVoltage(volts);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEASUREMENT_NOT_READY),
                          static_cast<uint8_t>(st.code));

  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  bus.reg24[cmd::REG_VBUS] = 0x001000;
  st = dev.readBusVoltage(volts);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(volts > 0.0f);

  SettingsSnapshot snap;
  st = dev.getSettings(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(snap.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(0u, snap.triggeredConversionStartMs);
}

void test_tick_timestamp_completes_trigger_without_now_hook() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  bus.nowMs = 9000U;
  Status st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());
  TEST_ASSERT_TRUE(dev.setVbusConvTime(ConvTime::US_84).ok());
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;

  const uint32_t dueMs = dev.estimateConversionTimeMs();
  const uint32_t anchorMs = 12000U;
  const uint32_t readsBefore = bus.readCalls;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.isConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);

  dev.tick(anchorMs);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  SettingsSnapshot settings{};
  st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(anchorMs, settings.triggeredConversionStartMs);

  dev.tick(anchorMs + dueMs - 1U);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  dev.tick(anchorMs + dueMs);
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);

  st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(0u, settings.triggeredConversionStartMs);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::TRIG_ALL),
                          static_cast<uint8_t>(settings.mode));
}

void test_tick_deadline_is_wraparound_safe() {
  FakeBus bus;
  bus.nowMs = std::numeric_limits<uint32_t>::max() - 1u;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());
  const uint32_t startMs = bus.nowMs;
  const uint32_t dueMs = dev.estimateConversionTimeMs();
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  const uint32_t readsBefore = bus.readCalls;

  dev.tick(startMs + dueMs - 1u);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  SettingsSnapshot settings{};
  st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);

  dev.tick(startMs + dueMs);
  TEST_ASSERT_TRUE(bus.readCalls > readsBefore);
  st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::TRIG_ALL),
                          static_cast<uint8_t>(settings.mode));
}

void test_tick_is_bus_silent_without_a_pending_trigger() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF |
                 cmd::DIAG_ENERGYOF | cmd::DIAG_MATHOF;
  const uint32_t transfersBefore = bus.readCalls + bus.writeCalls;
  dev.tick(1000U);
  TEST_ASSERT_EQUAL_UINT32(transfersBefore,
                           bus.readCalls + bus.writeCalls);

  TEST_ASSERT_TRUE(dev.setVbusConvTime(ConvTime::US_84).ok());
  const uint32_t transfersAfterSetter = bus.readCalls + bus.writeCalls;
  dev.tick(2000U);
  TEST_ASSERT_EQUAL_UINT32(transfersAfterSetter,
                           bus.readCalls + bus.writeCalls);
}

void test_configured_trigger_uses_hooked_post_write_origin_for_initialize_and_reinitialize() {
  FakeBus bus;
  bus.nowMs = std::numeric_limits<uint32_t>::max() - 1U;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.mode = Mode::TRIG_ALL;
  bus.successfulWriteDurationReg = cmd::REG_ADC_CONFIG;
  bus.successfulWriteDurationMatch = 2U;
  bus.advanceNowMsOnWrite = 3U;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());

  uint32_t operationId = 0;
  const uint32_t preWriteMs = bus.nowMs;
  TEST_ASSERT_TRUE(dev.startInitialize(0x3101U, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(preWriteMs, 14U).ok());
  const uint32_t postWriteMs = bus.nowMs;
  TEST_ASSERT_EQUAL_UINT32(preWriteMs + 3U, postWriteMs);
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT16(14U, result.job.transfersCompleted);

  const uint32_t waitMs = dev.estimateConversionTimeMs();
  clearReadHistory(bus);
  const uint32_t readsBefore = bus.readCalls;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.pollConversionReady(postWriteMs + waitMs - 1U, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(dev.pollConversionReady(postWriteMs + waitMs, ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);

  TEST_ASSERT_TRUE(dev.setMode(Mode::TRIG_ALL).inProgress());
  TEST_ASSERT_TRUE(dev.invalidateHardwareState(Status::Ok()).ok());
  clearReadHistory(bus);
  resetWriteTracking(bus);
  clearTransferHistory(bus);
  bus.nowMs = 4000U;
  bus.successfulWriteDurationReg = cmd::REG_ADC_CONFIG;
  bus.successfulWriteDurationMatch = 2U;
  bus.advanceNowMsOnWrite = 3U;
  const uint32_t replayPreWriteMs = bus.nowMs;
  TEST_ASSERT_TRUE(dev.startReinitialize(0x3102U, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(replayPreWriteMs, 14U).ok());
  const uint32_t replayPostWriteMs = bus.nowMs;
  TEST_ASSERT_EQUAL_UINT32(replayPreWriteMs + 3U, replayPostWriteMs);
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT16(14U, result.job.transfersCompleted);
  TEST_ASSERT_EQUAL_UINT32(14U, bus.transferHistoryCount);

  clearReadHistory(bus);
  const uint32_t replayReadsBefore = bus.readCalls;
  ready = true;
  TEST_ASSERT_TRUE(dev.pollConversionReady(
      replayPostWriteMs + waitMs - 1U, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(replayReadsBefore, bus.readCalls);
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(dev.pollConversionReady(
      replayPostWriteMs + waitMs, ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(replayReadsBefore + 1U, bus.readCalls);
}

void test_configured_trigger_without_hook_anchors_after_successful_terminal() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.mode = Mode::TRIG_ALL;
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());

  uint32_t operationId = 0;
  bus.nowMs = 7000U;
  bus.successfulWriteDurationReg = cmd::REG_ADC_CONFIG;
  bus.successfulWriteDurationMatch = 2U;
  bus.advanceNowMsOnWrite = 3U;
  TEST_ASSERT_TRUE(dev.startInitialize(0x3201U, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(7000U, 14U).ok());
  TEST_ASSERT_EQUAL_UINT32(7003U, bus.nowMs);
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT16(14U, result.job.transfersCompleted);

  clearReadHistory(bus);
  const uint32_t readsBefore = bus.readCalls;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.isConversionReady(ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);

  const uint32_t waitMs = dev.estimateConversionTimeMs();
  const uint32_t anchorMs = std::numeric_limits<uint32_t>::max() - 2U;
  TEST_ASSERT_TRUE(dev.pollConversionReady(anchorMs, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(anchorMs, settings.triggeredConversionStartMs);

  TEST_ASSERT_TRUE(dev.pollConversionReady(anchorMs + waitMs - 1U, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(dev.pollConversionReady(anchorMs + waitMs, ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore + 1U, bus.readCalls);
}

void test_hookless_internal_sync_jobs_do_not_consume_trigger_origin() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.mode = Mode::TRIG_ALL;
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(0U, settings.triggeredConversionStartMs);

  clearTransferHistory(bus);
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_EQUAL_UINT32(14U, bus.transferHistoryCount);
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(0U, settings.triggeredConversionStartMs);

  clearTransferHistory(bus);
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  TEST_ASSERT_EQUAL_UINT32(2U, bus.transferHistoryCount);
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(0U, settings.triggeredConversionStartMs);

  const uint32_t readsBefore = bus.readCalls;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.pollConversionReady(9000U, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_EQUAL_UINT32(9000U, settings.triggeredConversionStartMs);
}

void test_hookless_configured_trigger_deferral_lifetime_is_bounded() {
  for (uint8_t terminalKind = 0; terminalKind < 3U; ++terminalKind) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeCooperativeConfig(bus);
    cfg.mode = Mode::TRIG_ALL;
    cfg.nowMs = nullptr;
    cfg.timeUser = nullptr;
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());

    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(0x3250U + terminalKind,
                                         operationId).ok());
    if (terminalKind < 2U) {
      TEST_ASSERT_TRUE(dev.pollJob(7100U, 9U).inProgress());
      TEST_ASSERT_EQUAL_UINT32(9U, bus.transferHistoryCount);
      TEST_ASSERT_EQUAL_HEX8(cmd::REG_ADC_CONFIG,
                             bus.transferHistory[8].reg);
      const Status terminal = terminalKind == 0U
          ? dev.cancelJob()
          : dev.timeoutJob();
      TEST_ASSERT_TRUE(terminal.is(terminalKind == 0U
                                      ? Err::CANCELLED
                                      : Err::OPERATION_TIMEOUT));
    } else {
      queueNthReadFailure(bus, cmd::REG_CONFIG, 1U);
      const Status terminal = dev.pollJob(7100U, 10U);
      TEST_ASSERT_TRUE(terminal.is(Err::I2C_ERROR));
      TEST_ASSERT_EQUAL_UINT32(10U, bus.transferHistoryCount);
    }

    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::PARTIAL),
                            static_cast<uint8_t>(result.job.effect));

    TEST_ASSERT_TRUE(dev.startReinitialize(0x3260U + terminalKind,
                                           operationId).ok());
    const uint32_t beforeNextJob = bus.readCalls + bus.writeCalls;
    TEST_ASSERT_TRUE(dev.pollJob(7200U, 1U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(beforeNextJob + 1U,
                             bus.readCalls + bus.writeCalls);
    TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  }
}

void test_write_duration_injection_is_consumed_only_by_success() {
  for (uint8_t applyThenFail = 0; applyThenFail < 2U; ++applyThenFail) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.nowMs = nullptr;
    cfg.timeUser = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    resetWriteTracking(bus);
    bus.nowMs = 6000U;
    bus.successfulWriteDurationReg = cmd::REG_ADC_CONFIG;
    bus.successfulWriteDurationMatch = 1U;
    bus.advanceNowMsOnWrite = 3U;
    if (applyThenFail == 0U) {
      queueNthWriteFailure(bus, cmd::REG_ADC_CONFIG, 1U);
    } else {
      bus.applyThenFailWriteReg = cmd::REG_ADC_CONFIG;
      bus.applyThenFailWriteMatch = 1U;
    }

    const Status st = dev.triggerConversion(Mode::TRIG_ALL);
    TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT32(6000U, bus.nowMs);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_ADC_CONFIG,
                           bus.successfulWriteDurationReg);
    TEST_ASSERT_EQUAL_UINT8(1U, bus.successfulWriteDurationMatch);
    TEST_ASSERT_EQUAL_UINT32(3U, bus.advanceNowMsOnWrite);
    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  }
}

void test_ambiguous_adc_writes_invalidate_pending_trigger_timing() {
  for (uint8_t applyThenFail = 0; applyThenFail < 2U; ++applyThenFail) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.nowMs = nullptr;
    cfg.timeUser = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());

    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.triggeredConversionPending);
    resetWriteTracking(bus);
    if (applyThenFail == 0U) {
      queueNthWriteFailure(bus, cmd::REG_ADC_CONFIG, 1U);
    } else {
      bus.applyThenFailWriteReg = cmd::REG_ADC_CONFIG;
      bus.applyThenFailWriteMatch = 1U;
    }

    const Status st = dev.triggerConversion(Mode::TRIG_BUS);
    TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_FALSE(settings.triggeredConversionPending);
    TEST_ASSERT_EQUAL_UINT32(0U, settings.triggeredConversionStartMs);

    const uint32_t readsBefore = bus.readCalls;
    bool ready = true;
    TEST_ASSERT_TRUE(
        dev.pollConversionReady(9000U, ready).is(Err::HARDWARE_STATE_UNKNOWN));
    TEST_ASSERT_FALSE(ready);
    TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  }
}

void test_raw_conversion_invalidators_clear_pending_trigger_timing() {
  const uint8_t registers[] = {cmd::REG_ADC_CONFIG, cmd::REG_CONFIG};
  const uint16_t values[] = {0x0000U, cmd::CONFIG_RST};
  for (size_t i = 0; i < 2U; ++i) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.nowMs = nullptr;
    cfg.timeUser = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
    TEST_ASSERT_TRUE(dev.writeRegister16(registers[i], values[i]).ok());

    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_FALSE(settings.triggeredConversionPending);
    TEST_ASSERT_EQUAL_UINT32(0U, settings.triggeredConversionStartMs);
  }
}

void test_legacy_range_change_uses_validated_calibration_plan_at_boundary() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.setCalibration(0.015f, 2.7304f).ok());
    TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());

    CalibrationPlan plan{};
    TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
    TEST_ASSERT_EQUAL_UINT32(40960U, plan.shuntFullScaleMicrovolts);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, plan.selectedCurrentLsbNanoAmps);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, plan.effectiveCurrentLsbNanoAmps);
    TEST_ASSERT_FALSE(plan.clamped);
    TEST_ASSERT_FALSE(plan.maxCurrentExceedsShuntRange);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.setCalibration(0.015f, 2.732f).ok());
    CalibrationPlan oldPlan{};
    TEST_ASSERT_TRUE(dev.getCalibrationPlan(oldPlan).ok());
    const uint32_t transfersBefore = bus.readCalls + bus.writeCalls;

    TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96)
                         .is(Err::INVALID_CONFIG));
    TEST_ASSERT_EQUAL_UINT32(transfersBefore, bus.readCalls + bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AdcRange::MV_163_84),
                            static_cast<uint8_t>(dev.getConfig().adcRange));
    CalibrationPlan plan{};
    TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
    TEST_ASSERT_EQUAL_HEX16(oldPlan.shuntCal, plan.shuntCal);
    TEST_ASSERT_EQUAL_UINT32(oldPlan.effectiveCurrentLsbNanoAmps,
                             plan.effectiveCurrentLsbNanoAmps);
  }
}

void test_public_diag_read_consuming_cnvrf_does_not_strand_pending_trigger() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());
  bus.nowMs += dev.estimateConversionTimeMs();
  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF | cmd::DIAG_BUSOL;

  uint16_t raw = 0;
  st = dev.readDiagAlertRaw(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE((raw & cmd::DIAG_CNVRF) != 0);
  TEST_ASSERT_FALSE((bus.diagAlrt & cmd::DIAG_CNVRF) != 0);

  SettingsSnapshot settings{};
  st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Mode::TRIG_ALL),
                          static_cast<uint8_t>(settings.mode));

  DiagAlertSnapshot snap{};
  st = dev.getDiagAlertSnapshot(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(snap.valid);
  TEST_ASSERT_TRUE(snap.diag.cnvrf);
  TEST_ASSERT_TRUE(snap.diag.busOL);
}

void test_tick_preserves_diag_alert_evidence_when_polling_cnvrf() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());
  bus.nowMs += dev.estimateConversionTimeMs();

  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_ALATCH |
                 cmd::DIAG_CNVRF | cmd::DIAG_SHNTOL;

  dev.tick(bus.nowMs);

  SettingsSnapshot settings{};
  st = dev.getSettings(settings);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(0u, settings.triggeredConversionStartMs);
  TEST_ASSERT_FALSE((bus.diagAlrt & cmd::DIAG_CNVRF) != 0);
  TEST_ASSERT_FALSE((bus.diagAlrt & cmd::DIAG_SHNTOL) != 0);

  DiagAlertSnapshot snap{};
  st = dev.getDiagAlertSnapshot(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(snap.valid);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | cmd::DIAG_ALATCH |
                          cmd::DIAG_CNVRF | cmd::DIAG_SHNTOL,
                          snap.raw);
  TEST_ASSERT_TRUE(snap.diag.cnvrf);
  TEST_ASSERT_TRUE(snap.diag.shntOL);
  TEST_ASSERT_TRUE(snap.diag.memstat);
  TEST_ASSERT_EQUAL_UINT32(bus.nowMs, snap.capturedMs);
}


void test_readiness_path_preserves_diag_alert_evidence_for_measurement_gate() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  Status st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());
  bus.nowMs += dev.estimateConversionTimeMs();

  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_ALATCH |
                 cmd::DIAG_CNVRF | cmd::DIAG_BUSOL;
  bus.reg24[cmd::REG_VBUS] = 0x001000;

  float volts = 0.0f;
  st = dev.readBusVoltage(volts);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(volts > 0.0f);
  TEST_ASSERT_FALSE((bus.diagAlrt & cmd::DIAG_BUSOL) != 0);

  DiagAlertSnapshot snap{};
  st = dev.getDiagAlertSnapshot(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(snap.valid);
  TEST_ASSERT_TRUE(snap.diag.busOL);
  TEST_ASSERT_TRUE(snap.diag.cnvrf);
}

void test_alert_config_setters_do_not_read_live_diag_alrt() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF |
                 cmd::DIAG_SHNTOL | cmd::DIAG_BUSOL;
  const uint32_t readsBefore = bus.readCalls;

  Status st = dev.setAlertLatch(true);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.lastWriteReg);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_ALATCH, bus.lastWrite16);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF |
                          cmd::DIAG_SHNTOL | cmd::DIAG_BUSOL | cmd::DIAG_ALATCH,
                          bus.diagAlrt);

  st = dev.setConversionReadyAlert(true);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_ALATCH | cmd::DIAG_CNVR, bus.lastWrite16);

  st = dev.setSlowAlert(true);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_ALATCH | cmd::DIAG_CNVR |
                          cmd::DIAG_SLOWALERT,
                          bus.lastWrite16);

  st = dev.setAlertPolarity(true);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_ALATCH | cmd::DIAG_CNVR |
                          cmd::DIAG_SLOWALERT | cmd::DIAG_APOL,
                          bus.lastWrite16);
  TEST_ASSERT_EQUAL_HEX16(0u, bus.lastWrite16 & ~cmd::DIAG_CONFIG_MASK);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_SHNTOL) != 0);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_BUSOL) != 0);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_CNVRF) != 0);
}

void test_alert_config_write_failure_preserves_cache_and_marks_diag_dirty() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint16_t oldDiag = bus.diagAlrt;
  TEST_ASSERT_FALSE(dev.getConfig().alerts.latched);

  bus.writeError = Status::Error(Err::I2C_NACK_DATA, "forced alert NACK", 17);
  bus.writeErrorRemaining = 1;
  const Status st = dev.setAlertLatch(true);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_NACK_DATA),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(17, st.detail);
  TEST_ASSERT_EQUAL_STRING("forced alert NACK", st.msg);
  TEST_ASSERT_FALSE(dev.getConfig().alerts.latched);
  TEST_ASSERT_EQUAL_HEX16(oldDiag, bus.diagAlrt);

  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.hardwareDirty);
  TEST_ASSERT_TRUE((settings.dirtyRegisterMask &
                    (uint64_t{1} << cmd::REG_DIAG_ALRT)) != 0U);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                          static_cast<uint8_t>(dev.hardwareState()));
}

void test_public_read_diag_alert_is_destructive_and_preserved() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_ALATCH |
                 cmd::DIAG_CNVRF | cmd::DIAG_TMPOL |
                 cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF;

  DiagAlert diag{};
  Status st = dev.readDiagAlert(diag);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(diag.memstat);
  TEST_ASSERT_TRUE(diag.alatch);
  TEST_ASSERT_TRUE(diag.cnvrf);
  TEST_ASSERT_TRUE(diag.tmpOL);
  TEST_ASSERT_TRUE(diag.energyOF);
  TEST_ASSERT_TRUE(diag.chargeOF);

  DiagAlertSnapshot snap{};
  st = dev.getDiagAlertSnapshot(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(snap.valid);
  TEST_ASSERT_TRUE(snap.diag.tmpOL);
  TEST_ASSERT_TRUE(snap.diag.cnvrf);

  TEST_ASSERT_FALSE((bus.diagAlrt & cmd::DIAG_CNVRF) != 0);
  TEST_ASSERT_FALSE((bus.diagAlrt & cmd::DIAG_TMPOL) != 0);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_ENERGYOF) != 0);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_CHARGEOF) != 0);
}

void test_public_read_diag_alert_raw_is_destructive() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.clearDiagOnRead = true;
  const uint16_t seeded = cmd::DIAG_MEMSTAT | cmd::DIAG_ALATCH |
                          cmd::DIAG_CNVRF | cmd::DIAG_BUSOL |
                          cmd::DIAG_ENERGYOF;
  bus.diagAlrt = seeded;

  uint16_t raw = 0;
  Status st = dev.readDiagAlertRaw(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(seeded, raw);

  st = dev.readDiagAlertRaw(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE((raw & cmd::DIAG_CNVRF) != 0);
  TEST_ASSERT_FALSE((raw & cmd::DIAG_BUSOL) != 0);
  TEST_ASSERT_TRUE((raw & cmd::DIAG_MEMSTAT) != 0);
  TEST_ASSERT_TRUE((raw & cmd::DIAG_ALATCH) != 0);
  TEST_ASSERT_TRUE((raw & cmd::DIAG_ENERGYOF) != 0);
}

// ===========================================================================
// Measurement (basic - reads return zeros)
// ===========================================================================

void test_read_bus_voltage_requires_init() {
  INA228::INA228 dev;
  float v = 99.9f;
  Status st = dev.readBusVoltage(v);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
}

void test_read_bus_voltage_zero_on_default() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  float v = 99.9f;
  Status st = dev.readBusVoltage(v);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, v);
}

void test_uncalibrated_current_power_energy_charge_fail_without_i2c() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t readsAfterBegin = bus.readCalls;

  float f = 0.0f;
  Status st = dev.readCurrent(f);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  st = dev.readPower(f);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  double d = 0.0;
  st = dev.readEnergy(d);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  st = dev.readCharge(d);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  Measurement m{};
  m.busVoltageV = 99.9f;
  st = dev.readMeasurement(m);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);
}






void test_diag_alert_surfaces_and_preserves_accumulator_overflow_flags() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF |
                 cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF |
                 cmd::DIAG_MATHOF;

  DiagAlert diag{};
  Status st = dev.readDiagAlert(diag);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(diag.energyOF);
  TEST_ASSERT_TRUE(diag.chargeOF);
  TEST_ASSERT_TRUE(diag.mathOF);

  DiagAlertSnapshot snap{};
  st = dev.getDiagAlertSnapshot(snap);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(snap.valid);
  TEST_ASSERT_TRUE(snap.diag.energyOF);
  TEST_ASSERT_TRUE(snap.diag.chargeOF);
  TEST_ASSERT_TRUE(snap.diag.mathOF);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_ENERGYOF) != 0);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_CHARGEOF) != 0);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_MATHOF) != 0);
}






void test_read_raw_sample_uses_unsigned_vbus_and_energy() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  bus.reg24[cmd::REG_VBUS] = 0xFFF000;
  bus.reg40[cmd::REG_ENERGY] = 0xFFFFFFFFFFULL;

  RawSample raw{};
  Status st = dev.readRawSample(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(0x000FFF00u, raw.vbus);
  TEST_ASSERT_EQUAL_UINT64(0xFFFFFFFFFFULL, raw.energy);
}

void test_raw_accumulators_require_calibration_even_after_verified_reset() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  bus.reg40[cmd::REG_ENERGY] = 50;
  bus.reg40[cmd::REG_CHARGE] = 40;
  clearReadHistory(bus);
  RawSample raw{};
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  TEST_ASSERT_EQUAL_UINT32(8, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, raw.diagAlertRaw);
  TEST_ASSERT_EQUAL_UINT64(50, raw.energy);
  TEST_ASSERT_EQUAL_INT64(40, raw.charge);
  TEST_ASSERT_FALSE(raw.energyValid);
  TEST_ASSERT_FALSE(raw.chargeValid);
}

static void confirmContinuous(INA228::INA228& dev, FakeBus& bus) {
  bus.nowMs += 4;
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  const bool clearOnRead = bus.clearDiagOnRead;
  bus.clearDiagOnRead = true;
  bool ready = false;
  TEST_ASSERT_TRUE(dev.pollConversionReady(bus.nowMs, ready).ok());
  TEST_ASSERT_TRUE(ready);
  bus.clearDiagOnRead = clearOnRead;
}

void test_read_integer_sample_uses_fixed_units_without_accumulators() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);
  loadPositiveMeasurementRegisters(bus);
  bus.diagAlrt = cmd::DIAG_MEMSTAT;
  clearReadHistory(bus);

  IntegerSample sample{};
  Status st = dev.readIntegerSample(sample);
  TEST_ASSERT_TRUE(st.ok());
  assertPositiveIntegerSample(sample);
  TEST_ASSERT_TRUE(sample.diagAlertValid);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, sample.diagAlertRaw);
  TEST_ASSERT_TRUE(wasRegisterRead(bus, cmd::REG_DIAG_ALRT));
  TEST_ASSERT_FALSE(wasRegisterRead(bus, cmd::REG_ENERGY));
  TEST_ASSERT_FALSE(wasRegisterRead(bus, cmd::REG_CHARGE));
}

void test_convert_raw_sample_uses_fixed_units_without_i2c() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);

  RawSample raw{};
  raw.vshunt = 0x4BF00;
  raw.vbus = 0x3C000;
  raw.dietemp = 0x0C80;
  raw.current = 0x4CCCC;
  raw.power = 0x48000C;
  raw.diagAlertValid = true;
  raw.diagAlertRaw = cmd::DIAG_MEMSTAT;

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  IntegerSample sample{};
  Status st = dev.convertRawSample(raw, sample);
  TEST_ASSERT_TRUE(st.ok());
  assertPositiveIntegerSample(sample);
  TEST_ASSERT_TRUE(sample.diagAlertValid);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, sample.diagAlertRaw);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_integer_sample_requires_calibration_and_preserves_output() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint32_t readsBefore = bus.readCalls;

  IntegerSample sample{};
  sample.busMillivolts = 1234;
  Status st = dev.readIntegerSample(sample);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1234u, sample.busMillivolts);
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
}

void test_convert_raw_sample_reports_math_overflow_evidence() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);

  RawSample raw{};
  raw.diagAlertValid = true;
  raw.diagAlertRaw = cmd::DIAG_MEMSTAT | cmd::DIAG_MATHOF;

  IntegerSample sample{};
  sample.currentMilliamps = 77;
  Status st = dev.convertRawSample(raw, sample);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MATH_OVERFLOW),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(77, sample.currentMilliamps);
}

void test_repeated_current_math_overflow_clears_after_accumulator_reset() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);
  bus.reg24[cmd::REG_CURRENT] = 0x100000U;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_MATHOF;

  float current = 7.0f;
  TEST_ASSERT_TRUE(dev.readCurrent(current).is(Err::MATH_OVERFLOW));
  TEST_ASSERT_FLOAT_WITHIN(0.0f, 7.0f, current);
  TEST_ASSERT_TRUE(dev.readCurrent(current).is(Err::MATH_OVERFLOW));
  TEST_ASSERT_FLOAT_WITHIN(0.0f, 7.0f, current);

  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  TEST_ASSERT_TRUE(dev.readCurrent(current).ok());
  TEST_ASSERT_TRUE(current > 0.0f);
}

void test_20bit_edge_vectors_and_low_nibble_masking() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);

  struct Case {
    uint32_t raw24;
    float shuntV;
    float currentA;
  };
  const Case cases[] = {
      {0x000010u, 0.0000003125f, 0.000019073486328125f},
      {0xFFFFF0u, -0.0000003125f, -0.000019073486328125f},
      {0x7FFFF0u, 0.1638396875f, 9.999980926513672f},
      {0x800000u, -0.16384f, -10.0f},
  };

  for (const Case& c : cases) {
    bus.reg24[cmd::REG_VSHUNT] = c.raw24;
    bus.reg24[cmd::REG_CURRENT] = c.raw24;

    float shunt = 0.0f;
    Status st = dev.readShuntVoltage(shunt);
    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_FLOAT_WITHIN(0.00000001f, c.shuntV, shunt);

    float current = 0.0f;
    st = dev.readCurrent(current);
    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_FLOAT_WITHIN(0.00002f, c.currentA, current);
  }

  bus.reg24[cmd::REG_CURRENT] = 0x00001Fu;
  RawSample raw{};
  Status st = dev.readRawSample(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT32(1, raw.current);
}

void test_temperature_negative_and_positive_vectors() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  struct Case {
    uint16_t raw16;
    float tempC;
  };
  const Case cases[] = {
      {0xFFFFu, -0.0078125f},
      {0xF380u, -25.0f},
      {0xEC00u, -40.0f},
      {0x3E80u, 125.0f},
  };

  for (const Case& c : cases) {
    bus.reg16[cmd::REG_DIETEMP] = c.raw16;
    float temp = 0.0f;
    Status st = dev.readTemperature(temp);
    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, c.tempC, temp);
  }
}



void test_read_raw_sample_failures_leave_output_unchanged() {
  const uint8_t regs[] = {
      cmd::REG_VSHUNT,
      cmd::REG_VBUS,
      cmd::REG_DIETEMP,
      cmd::REG_CURRENT,
      cmd::REG_POWER,
      cmd::REG_DIAG_ALRT,
      cmd::REG_ENERGY,
      cmd::REG_CHARGE,
  };

  for (uint8_t reg : regs) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.shuntResistanceOhm = 0.0162f;
    // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
    cfg.maxExpectedCurrentA = 9.999f;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
    dev.tick(bus.nowMs);
    loadPositiveMeasurementRegisters(bus);
    clearReadHistory(bus);
    queueNthReadFailure(bus, reg, 1);

    RawSample raw = sentinelRawSample();
    Status st = dev.readRawSample(raw);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    assertSentinelRawSample(raw);
  }
}





void test_poll_measurement_ready_delay_gate_and_diag_budget() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  Status st = dev.startTriggeredMeasurement(Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(st.inProgress());
  clearReadHistory(bus);

  bool ready = true;
  st = dev.pollMeasurementReady(bus.nowMs, 1, ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readHistoryCount);

  bus.nowMs += dev.estimateConversionTimeMs();
  bus.diagAlrt = cmd::DIAG_MEMSTAT;
  st = dev.pollMeasurementReady(bus.nowMs, 1, ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(1u, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.readHistory[0]);

  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  st = dev.pollMeasurementReady(bus.nowMs, 1, ready);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(2u, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.readHistory[1]);
}












void test_signed_raw_register_vectors_sign_extend() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  bus.reg24[cmd::REG_VSHUNT] = 0xB41000;
  bus.reg24[cmd::REG_CURRENT] = 0x800000;
  bus.reg40[cmd::REG_CHARGE] = 0xFFFFFFFFFFULL;

  RawSample raw{};
  Status st = dev.readRawSample(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT32(-311040, raw.vshunt);
  TEST_ASSERT_EQUAL_INT32(-524288, raw.current);
  TEST_ASSERT_EQUAL_INT64(-1, raw.charge);

  bus.reg24[cmd::REG_CURRENT] = 0xFFFFF0;
  bus.reg40[cmd::REG_CHARGE] = 0x8000000000ULL;
  st = dev.readRawSample(raw);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_INT32(-1, raw.current);
  TEST_ASSERT_EQUAL_INT64(-549755813888LL, raw.charge);
}

void test_datasheet_table_8_4_measurement_vectors_and_negative_shunt() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());

  bus.reg24[cmd::REG_VSHUNT] = 0xB41000U;
  float shuntVoltage = 0.0f;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(shuntVoltage).ok());
  TEST_ASSERT_FLOAT_WITHIN(0.000001f, -0.0972f, shuntVoltage);

  loadPositiveMeasurementRegisters(bus);
  bus.diagAlrt = cmd::DIAG_MEMSTAT;
  Measurement measurement{};
  TEST_ASSERT_TRUE(dev.readMeasurement(measurement).ok());
  TEST_ASSERT_FLOAT_WITHIN(0.000001f, 0.0972f, measurement.shuntVoltageV);
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 48.0f, measurement.busVoltageV);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 25.0f, measurement.temperatureC);
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 6.0f, measurement.currentA);
  TEST_ASSERT_FLOAT_WITHIN(0.002f, 288.0f, measurement.powerW);
  TEST_ASSERT_TRUE(measurement.energyJ > 1036799.99 &&
                   measurement.energyJ < 1036800.01);
  TEST_ASSERT_TRUE(measurement.chargeC > 21599.99 &&
                   measurement.chargeC < 21600.01);
  TEST_ASSERT_TRUE(measurement.energyValid);
  TEST_ASSERT_TRUE(measurement.chargeValid);
}


void test_invalid_begin_calibration_configs_do_not_touch_i2c() {
  struct Case {
    float shunt;
    float maxCurrent;
  };
  const Case cases[] = {
      {0.0162f, 0.0f},
      {0.0f, 10.0f},
      {-0.0162f, 10.0f},
      {0.0162f, -10.0f},
      {std::numeric_limits<float>::quiet_NaN(), 10.0f},
      {0.0162f, std::numeric_limits<float>::infinity()},
      {1.0e-9f, 1.0e8f},
  };

  for (const Case& c : cases) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.shuntResistanceOhm = c.shunt;
    cfg.maxExpectedCurrentA = c.maxCurrent;

    Status st = dev.begin(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  }
}

void test_set_calibration_invalid_params_do_not_touch_i2c_or_cache() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.setCalibration(0.0162f, 9.999f).ok());
  const Config oldConfig = dev.getConfig();
  const float oldLsb = dev.currentLsb();
  const uint16_t oldReg = bus.reg16[cmd::REG_SHUNT_CAL];
  const uint32_t writesBefore = bus.writeCalls;

  struct Case {
    float shunt;
    float maxCurrent;
  };
  const Case cases[] = {
      {0.0f, 10.0f},
      {-0.0162f, 10.0f},
      {std::numeric_limits<float>::quiet_NaN(), 10.0f},
      {0.0162f, 0.0f},
      {0.0162f, -10.0f},
      {0.0162f, std::numeric_limits<float>::infinity()},
      {1.0e-9f, 1.0e8f},
  };

  for (const Case& c : cases) {
    Status st = dev.setCalibration(c.shunt, c.maxCurrent);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_FLOAT_WITHIN(0.000001f, oldConfig.shuntResistanceOhm,
                             dev.getConfig().shuntResistanceOhm);
    TEST_ASSERT_FLOAT_WITHIN(0.000001f, oldConfig.maxExpectedCurrentA,
                             dev.getConfig().maxExpectedCurrentA);
    TEST_ASSERT_FLOAT_WITHIN(oldLsb * 0.0001f, oldLsb, dev.currentLsb());
    TEST_ASSERT_EQUAL_HEX16(oldReg, bus.reg16[cmd::REG_SHUNT_CAL]);
  }
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_set_calibration_write_failure_preserves_committed_scale() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.setCalibration(0.0162f, 9.999f).ok());

  const Config oldConfig = dev.getConfig();
  const float oldLsb = dev.currentLsb();
  const uint16_t oldReg = bus.reg16[cmd::REG_SHUNT_CAL];
  CalibrationPlan oldPlan{};
  TEST_ASSERT_TRUE(dev.getCalibrationPlan(oldPlan).ok());
  JobSnapshot oldJob{};
  TEST_ASSERT_TRUE(dev.getJobState(oldJob).ok());

  bus.writeError = Status::Error(Err::I2C_TIMEOUT, "forced calibration timeout", 91);
  bus.writeErrorRemaining = 1;
  const Status st = dev.setCalibration(0.020f, 5.0f);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(91, st.detail);
  TEST_ASSERT_EQUAL_STRING("forced calibration timeout", st.msg);

  TEST_ASSERT_FLOAT_WITHIN(0.000001f, oldConfig.shuntResistanceOhm,
                           dev.getConfig().shuntResistanceOhm);
  TEST_ASSERT_FLOAT_WITHIN(0.000001f, oldConfig.maxExpectedCurrentA,
                           dev.getConfig().maxExpectedCurrentA);
  TEST_ASSERT_FLOAT_WITHIN(oldLsb * 0.0001f, oldLsb, dev.currentLsb());
  TEST_ASSERT_EQUAL_HEX16(oldReg, bus.reg16[cmd::REG_SHUNT_CAL]);

  CalibrationPlan plan{};
  TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
  TEST_ASSERT_EQUAL_HEX16(oldPlan.shuntCal, plan.shuntCal);
  TEST_ASSERT_EQUAL_UINT32(oldPlan.selectedCurrentLsbNanoAmps,
                           plan.selectedCurrentLsbNanoAmps);
  TEST_ASSERT_EQUAL_UINT32(oldPlan.effectiveCurrentLsbNanoAmps,
                           plan.effectiveCurrentLsbNanoAmps);

  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.hardwareDirty);
  TEST_ASSERT_FALSE(settings.calibrated);
  TEST_ASSERT_TRUE((settings.dirtyRegisterMask &
                    (uint64_t{1} << cmd::REG_SHUNT_CAL)) != 0U);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                          static_cast<uint8_t>(dev.hardwareState()));
  JobSnapshot job{};
  TEST_ASSERT_TRUE(dev.getJobState(job).ok());
  TEST_ASSERT_EQUAL_UINT32(oldJob.configurationGeneration,
                           job.configurationGeneration);
}



void test_begin_uncalibrated_writes_shunt_cal_zero() {
  FakeBus bus;
  bus.reg16[cmd::REG_SHUNT_CAL] = cmd::SHUNT_CAL_RESET;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  SettingsSnapshot snap{};
  TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.calibrated);
  TEST_ASSERT_FALSE(snap.calibrationClamped);
  TEST_ASSERT_FALSE(snap.maxCurrentExceedsShuntRange);
  TEST_ASSERT_EQUAL_HEX16(0u, snap.shuntCal);
  TEST_ASSERT_EQUAL_HEX16(0u, bus.reg16[cmd::REG_SHUNT_CAL]);
}







void test_cached_static_config_write_failures_mark_dirty_registers() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

    bus.writeErrorRemaining = 1;
    Status st = dev.setShuntTempCoeff(100);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT16(0u, dev.getConfig().shuntTempCoeffPpmC);

    SettingsSnapshot snap{};
    TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
    TEST_ASSERT_TRUE(snap.hardwareDirty);
    TEST_ASSERT_TRUE((snap.dirtyRegisterMask &
                      (uint64_t{1} << cmd::REG_SHUNT_TEMPCO)) != 0);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

    bus.writeErrorRemaining = 1;
    Status st = dev.setTempCompensation(true);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_FALSE(dev.getConfig().tempCompEnabled);

    SettingsSnapshot snap{};
    TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
    TEST_ASSERT_TRUE(snap.hardwareDirty);
    TEST_ASSERT_TRUE((snap.dirtyRegisterMask &
                      (uint64_t{1} << cmd::REG_CONFIG)) != 0);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

    bus.writeErrorRemaining = 1;
    Status st = dev.setConversionDelay(5);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(0u, dev.getConfig().convDelayMs2);

    SettingsSnapshot snap{};
    TEST_ASSERT_TRUE(dev.getSettings(snap).ok());
    TEST_ASSERT_TRUE(snap.hardwareDirty);
    TEST_ASSERT_TRUE((snap.dirtyRegisterMask &
                      (uint64_t{1} << cmd::REG_CONFIG)) != 0);
  }
}


void test_threshold_setters_encode_exact_register_vectors() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
  cfg.maxExpectedCurrentA = 9.999f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());

  TEST_ASSERT_TRUE(dev.setShuntOvervoltageThreshold(0.010f).ok());
  TEST_ASSERT_EQUAL_HEX16(0x07D0u, bus.reg16[cmd::REG_SOVL]);

  TEST_ASSERT_TRUE(dev.setShuntUndervoltageThreshold(-0.010f).ok());
  TEST_ASSERT_EQUAL_HEX16(0xF830u, bus.reg16[cmd::REG_SUVL]);

  TEST_ASSERT_TRUE(dev.setBusOvervoltageThreshold(12.5f).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0FA0u, bus.reg16[cmd::REG_BOVL]);
  TEST_ASSERT_EQUAL_HEX16(0u, bus.reg16[cmd::REG_BOVL] & 0x8000u);

  TEST_ASSERT_TRUE(dev.setBusUndervoltageThreshold(1.25f).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0190u, bus.reg16[cmd::REG_BUVL]);
  TEST_ASSERT_EQUAL_HEX16(0u, bus.reg16[cmd::REG_BUVL] & 0x8000u);

  TEST_ASSERT_TRUE(dev.setTemperatureOverlimitThreshold(-25.0f).ok());
  TEST_ASSERT_EQUAL_HEX16(0xF380u, bus.reg16[cmd::REG_TEMP_LIMIT]);

  TEST_ASSERT_TRUE(dev.setPowerOverlimitThreshold(16.0f).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0400u, bus.reg16[cmd::REG_PWR_LIMIT]);
}

void test_threshold_write_failures_preserve_registers() {
  struct Case {
    uint8_t reg;
    uint16_t resetValue;
    float value;
    Status (INA228::INA228::*setter)(float);
  };
  const Case cases[] = {
      {cmd::REG_SOVL, cmd::SOVL_RESET, 0.010f,
       &INA228::INA228::setShuntOvervoltageThreshold},
      {cmd::REG_SUVL, cmd::SUVL_RESET, -0.010f,
       &INA228::INA228::setShuntUndervoltageThreshold},
      {cmd::REG_BOVL, cmd::BOVL_RESET, 12.5f,
       &INA228::INA228::setBusOvervoltageThreshold},
      {cmd::REG_BUVL, cmd::BUVL_RESET, 1.25f,
       &INA228::INA228::setBusUndervoltageThreshold},
      {cmd::REG_TEMP_LIMIT, cmd::TEMP_LIMIT_RESET, -25.0f,
       &INA228::INA228::setTemperatureOverlimitThreshold},
      {cmd::REG_PWR_LIMIT, cmd::PWR_LIMIT_RESET, 16.0f,
       &INA228::INA228::setPowerOverlimitThreshold},
  };

  for (const Case& c : cases) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.shuntResistanceOhm = 0.0162f;
    // Keep SHUNT_CAL=4050 while leaving room below the rounded CURRENT limit.
    cfg.maxExpectedCurrentA = 9.999f;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    bus.reg16[c.reg] = c.resetValue;
    bus.writeError = Status::Error(Err::I2C_ERROR,
                                   "forced threshold write error", -81);
    queueWriteFailure(bus, c.reg);

    Status st = (dev.*(c.setter))(c.value);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-81, st.detail);
    TEST_ASSERT_EQUAL_HEX16(c.resetValue, bus.reg16[c.reg]);
    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.thresholdsDirty);
  }
}

void test_invalid_threshold_values_do_not_touch_bus() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  const uint32_t writesBefore = bus.writeCalls;

  Status st = dev.setBusOvervoltageThreshold(90.0f);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  st = dev.setTemperatureOverlimitThreshold(std::numeric_limits<float>::infinity());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

// ===========================================================================
// Device identity
// ===========================================================================

void test_read_manufacturer_id() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  uint16_t id = 0;
  Status st = dev.readManufacturerId(id);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(0x5449, id);
}

void test_read_device_id() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  uint16_t id = 0;
  Status st = dev.readDeviceId(id);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(0x2281, id);
}

void test_public_register_access_helpers() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  bus.reg16[cmd::REG_SHUNT_TEMPCO] = 0xA5C3u;
  bus.reg24[cmd::REG_POWER] = 0x123456u;
  bus.reg40[cmd::REG_ENERGY] = 0x0102030405ULL;

  uint16_t mfgId = 0;
  Status st = dev.readRegister16(cmd::REG_MANUFACTURER_ID, mfgId);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(0x5449, mfgId);

  uint16_t tempco = 0;
  st = dev.readRegister16(cmd::REG_SHUNT_TEMPCO, tempco);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(0xA5C3u, tempco);

  uint32_t power = 0xFFFFFFFFu;
  st = dev.readRegister24(cmd::REG_POWER, power);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX32(0x123456u, power);

  uint64_t energy = UINT64_MAX;
  st = dev.readRegister40(cmd::REG_ENERGY, energy);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT64(0x0102030405ULL, energy);

  st = dev.writeRegister16(cmd::REG_SHUNT_TEMPCO, 0xBEEFu);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_SHUNT_TEMPCO, bus.lastWriteReg);
  TEST_ASSERT_EQUAL_HEX16(0xBEEFu, bus.lastWrite16);
  TEST_ASSERT_EQUAL_HEX16(0xBEEFu, bus.reg16[cmd::REG_SHUNT_TEMPCO]);
}

void test_raw_software_reset_marks_every_reset_register_dirty() {
  const uint8_t resetRegisters[] = {
      cmd::REG_CONFIG,       cmd::REG_ADC_CONFIG, cmd::REG_SHUNT_CAL,
      cmd::REG_SHUNT_TEMPCO, cmd::REG_DIAG_ALRT,  cmd::REG_SOVL,
      cmd::REG_SUVL,         cmd::REG_BOVL,       cmd::REG_BUVL,
      cmd::REG_TEMP_LIMIT,   cmd::REG_PWR_LIMIT};

  for (uint8_t ambiguous = 0; ambiguous < 2; ++ambiguous) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
    if (ambiguous != 0U) {
      bus.applyThenFailWriteReg = cmd::REG_CONFIG;
      bus.applyThenFailWriteMatch =
          static_cast<uint8_t>(bus.writeMatchCount[cmd::REG_CONFIG] + 1U);
    }

    const Status st = dev.writeRegister16(cmd::REG_CONFIG, cmd::CONFIG_RST);
    if (ambiguous != 0U) {
      TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
    } else {
      TEST_ASSERT_TRUE(st.ok());
    }

    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.hardwareDirty);
    TEST_ASSERT_TRUE(settings.thresholdsDirty);
    TEST_ASSERT_FALSE(settings.triggeredConversionPending);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    for (size_t index = 0;
         index < sizeof(resetRegisters) / sizeof(resetRegisters[0]); ++index) {
      TEST_ASSERT_TRUE((settings.dirtyRegisterMask &
                        (uint64_t{1} << resetRegisters[index])) != 0U);
    }

    TEST_ASSERT_TRUE(dev.recover().ok());
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.thresholdsDirty);
    TEST_ASSERT_FALSE(settings.hardwareDirty);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }
}

void test_raw_accumulator_register_read_does_not_pre_preserve_diag_alert() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF;
  bus.reg40[cmd::REG_ENERGY] = 0x0102030405ULL;

  DiagAlertSnapshot before{};
  Status st = dev.getDiagAlertSnapshot(before);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(before.valid);
  TEST_ASSERT_FALSE(before.diag.energyOF);
  TEST_ASSERT_FALSE(before.diag.chargeOF);

  uint64_t energy = 0;
  st = dev.readRegister40(cmd::REG_ENERGY, energy);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT64(0x0102030405ULL, energy);
  TEST_ASSERT_FALSE((bus.diagAlrt & cmd::DIAG_ENERGYOF) != 0);
  TEST_ASSERT_TRUE((bus.diagAlrt & cmd::DIAG_CHARGEOF) != 0);

  DiagAlertSnapshot after{};
  st = dev.getDiagAlertSnapshot(after);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_HEX16(before.raw, after.raw);
  TEST_ASSERT_FALSE(after.diag.energyOF);
  TEST_ASSERT_FALSE(after.diag.chargeOF);
}

void test_public_register_access_preserves_transport_errors() {
  const Err transportCodes[] = {
      Err::I2C_NACK_ADDR,
      Err::I2C_NACK_DATA,
      Err::I2C_TIMEOUT,
      Err::I2C_BUS,
      Err::I2C_ERROR,
  };

  for (Err err : transportCodes) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    bus.readErrorRemaining = 1;
    bus.readError = Status::Error(err, "forced read16 error", -51);
    uint16_t reg16 = 0;
    Status st = dev.readRegister16(cmd::REG_MANUFACTURER_ID, reg16);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(err),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-51, st.detail);
  }

  for (Err err : transportCodes) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    bus.readErrorRemaining = 1;
    bus.readError = Status::Error(err, "forced read24 error", -52);
    uint32_t reg24 = 0;
    Status st = dev.readRegister24(cmd::REG_POWER, reg24);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(err),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-52, st.detail);
  }

  for (Err err : transportCodes) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    bus.readErrorRemaining = 1;
    bus.readError = Status::Error(err, "forced read40 error", -53);
    uint64_t reg40 = 0;
    Status st = dev.readRegister40(cmd::REG_ENERGY, reg40);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(err),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-53, st.detail);
  }

  for (Err err : transportCodes) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
    bus.writeErrorRemaining = 1;
    bus.writeError = Status::Error(err, "forced write16 error", -54);
    Status st = dev.writeRegister16(cmd::REG_SHUNT_TEMPCO, 0x1234);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(err),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_INT32(-54, st.detail);
  }
}


void test_register_access_after_end_does_not_touch_bus() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  const uint32_t writesAfterBegin = bus.writeCalls;
  const uint32_t readsAfterBegin = bus.readCalls;

  dev.end();
  TEST_ASSERT_EQUAL_UINT32(writesAfterBegin, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  uint16_t mfgId = 0;
  Status st = dev.readRegister16(cmd::REG_MANUFACTURER_ID, mfgId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  uint32_t power = 0;
  st = dev.readRegister24(cmd::REG_POWER, power);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(readsAfterBegin, bus.readCalls);

  st = dev.writeRegister16(cmd::REG_CONFIG, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesAfterBegin, bus.writeCalls);
}

// ===========================================================================
// Cooperative production-contract tests
// ===========================================================================

void test_sample_preflight_failure_preserves_epoch_unless_configuration_disproved() {
  const uint8_t regs[] = {cmd::REG_CONFIG, cmd::REG_SHUNT_CAL};
  const Err errors[] = {Err::I2C_TIMEOUT, Err::I2C_NACK_UNKNOWN_PHASE,
                        Err::I2C_NACK_ADDR, Err::CONFIG_MISMATCH};
  for (uint8_t reg : regs) {
    for (Err error : errors) {
      FakeBus bus;
      bus.autoClearAccumulatorReset = true;
      INA228::INA228 dev;
      TEST_ASSERT_TRUE(dev.begin(makeCooperativeConfig(bus)).ok());
      TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
      bus.reg40[cmd::REG_ENERGY] = 100U;
      if (error == Err::CONFIG_MISMATCH) {
        bus.reg16[reg] ^= reg == cmd::REG_CONFIG ? cmd::CONFIG_ADCRANGE : 1U;
      } else {
        bus.readError = Status::Error(error, "sample preflight failure", -55);
        queueNthReadFailure(bus, reg, bus.readMatchCount[reg] + 1U);
      }
      uint32_t id = 0;
      TEST_ASSERT_TRUE(dev.startInstantaneousSample(99, id).ok());
      TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(error));
      JobResult result{};
      TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                              static_cast<uint8_t>(result.job.effect));
      const bool preserved = error == Err::I2C_TIMEOUT ||
                             error == Err::I2C_NACK_UNKNOWN_PHASE;
      TEST_ASSERT_EQUAL(preserved, dev.isInitialized());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(preserved
          ? HardwareState::SYNCHRONIZED : HardwareState::RESYNC_REQUIRED),
          static_cast<uint8_t>(dev.hardwareState()));
      double energy = 0.0;
      const Status st = dev.readEnergy(energy);
      if (preserved) {
        TEST_ASSERT_TRUE(st.ok());
        TEST_ASSERT_TRUE(energy > 0.0);
      } else {
        TEST_ASSERT_TRUE(st.is(Err::NOT_INITIALIZED));
      }
    }
  }
}

void test_latched_offline_blocks_runtime_jobs_until_verified_recovery() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.healthPolicy = HealthPolicy::LATCH_OFFLINE;
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  bus.readErrorRemaining = 1;
  float value = 0.0f;
  TEST_ASSERT_TRUE(dev.readBusVoltage(value).is(Err::I2C_ERROR));
  const uint32_t before = bus.readCalls + bus.writeCalls;
  uint32_t id = 123;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(1, id).is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(2, id).is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.startAccumulatorReset(3, id).is(Err::BUSY));
  TEST_ASSERT_EQUAL_UINT32(123U, id);
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_EQUAL_UINT32(14U, bus.readCalls + bus.writeCalls - before);
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(4, id).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
}

void test_legacy_calibration_rejects_insufficient_current_register_range() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.0005f;
  cfg.maxExpectedCurrentA = 0.1f;
  TEST_ASSERT_TRUE(dev.bind(cfg).is(Err::INVALID_CONFIG));
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls + bus.writeCalls);
  cfg.shuntResistanceOhm = 0.0f;
  cfg.maxExpectedCurrentA = 0.0f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  const uint32_t before = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.setCalibration(0.0005f, 0.1f).is(Err::INVALID_CONFIG));
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, dev.currentLsb());
}

void test_diagnostic_acknowledgement_clears_matching_snapshot_evidence() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeCooperativeConfig(bus)).ok());
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_SHNTOL | cmd::DIAG_TMPOL;
  DiagAlert diag{};
  TEST_ASSERT_TRUE(dev.readDiagAlert(diag).ok());
  const uint32_t before = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.acknowledgeDiagnosticEvents(cmd::DIAG_SHNTOL).ok());
  DiagAlertSnapshot snapshot{};
  TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
  TEST_ASSERT_FALSE(snapshot.diag.shntOL);
  TEST_ASSERT_TRUE(snapshot.diag.tmpOL);
  TEST_ASSERT_TRUE(snapshot.diag.memstat);
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.acknowledgeDiagnosticEvents(0xFFFF).ok());
  TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
  TEST_ASSERT_FALSE(snapshot.diag.tmpOL);
  // An active hardware condition must be observable again after acknowledgment.
  TEST_ASSERT_TRUE(dev.readDiagAlert(diag).ok());
  DiagnosticEvents events{};
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_BITS_HIGH(cmd::DIAG_SHNTOL | cmd::DIAG_TMPOL, events.newlyObservedEvents);
}

void test_unknown_job_limits_reject_without_modifying_output() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  JobLimits limits{};
  limits.maxTransfers = 123;
  TEST_ASSERT_TRUE(dev.getJobLimits(static_cast<JobKind>(42), limits)
                       .is(Err::INVALID_PARAM));
  TEST_ASSERT_EQUAL_UINT16(123U, limits.maxTransfers);
  TEST_ASSERT_EQUAL_UINT32(0U, bus.readCalls + bus.writeCalls);
}

void test_callback_validation_errors_are_tracked_for_reads_and_writes() {
  const Err errors[] = {Err::INVALID_PARAM, Err::INVALID_CONFIG};
  for (Err error : errors) {
    for (bool write : {false, true}) {
      FakeBus bus;
      INA228::INA228 dev;
      Config cfg = makeCooperativeConfig(bus);
      cfg.healthPolicy = HealthPolicy::LATCH_OFFLINE;
      cfg.offlineThreshold = 1;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      const uint32_t failures = dev.totalFailures();
      bus.readError = bus.writeError = Status::Error(error, "adapter error", -77);
      bus.readErrorRemaining = bus.writeErrorRemaining = 1;
      uint16_t raw = 0;
      const Status st = write ? dev.writeRegister16(cmd::REG_SOVL, 123)
                              : dev.readRegister16(cmd::REG_CONFIG, raw);
      TEST_ASSERT_TRUE(st.is(error));
      TEST_ASSERT_EQUAL_INT32(-77, st.detail);
      TEST_ASSERT_EQUAL_UINT32(failures + 1U, dev.totalFailures());
      TEST_ASSERT_EQUAL_UINT8(1U, dev.consecutiveFailures());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                              static_cast<uint8_t>(dev.state()));
    }
  }
}

void test_legacy_sample_step_does_not_adopt_owner_job() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeCooperativeConfig(bus)).ok());
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(99, id).ok());
  RawSample raw = sentinelRawSample();
  IntegerSample values{};
  const uint32_t before = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.readPowerSampleRawStep(raw, values, 1).is(Err::BUSY));
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
  assertSentinelRawSample(raw);
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_TRUE(dev.readPowerSampleRawStep(raw, values, 1).is(Err::BUSY));
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_EQUAL_UINT32(99U, result.job.requestToken);
  TEST_ASSERT_TRUE(result.hasInstantaneousSample);
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).is(Err::RESULT_NOT_AVAILABLE));

  // Its own job may be advanced by either API, but the result still has one owner.
  TEST_ASSERT_TRUE(dev.readPowerSampleRawStep(raw, values, 3).inProgress());
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_TRUE(dev.readPowerSampleRawStep(raw, values, 1).ok());
  TEST_ASSERT_TRUE(dev.readPowerSampleRawStep(raw, values, 1).inProgress());
  TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
  TEST_ASSERT_TRUE(dev.readPowerSampleRawStep(raw, values, 1).is(Err::CANCELLED));
  // Token zero is not an ownership marker; external zero-token jobs stay external.
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(0, id).ok());
  TEST_ASSERT_TRUE(dev.readPowerSampleRawStep(raw, values, 1).is(Err::BUSY));
  TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
}

void test_cooperative_bind_is_zero_i2c_and_validates_contract() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);

  const uint32_t readsBefore = bus.readCalls;
  const uint32_t writesBefore = bus.writeCalls;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  TEST_ASSERT_EQUAL_UINT32(readsBefore, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::UNKNOWN),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_FALSE(dev.isInitialized());

  CalibrationPlan plan{};
  TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0666u, plan.shuntCal);

  struct InvalidCase {
    uint8_t kind;
  };
  const InvalidCase cases[] = {{0}, {1}, {2}, {3}, {4}, {5}};
  for (const InvalidCase& c : cases) {
    FakeBus invalidBus;
    INA228::INA228 invalidDev;
    Config invalid = makeCooperativeConfig(invalidBus);
    switch (c.kind) {
      case 0: invalid.i2cWrite = nullptr; break;
      case 1: invalid.i2cTimeoutMs = 0; break;
      case 2: invalid.i2cAddress = 0x50; break;
      case 3: invalid.supportedRevisionMask = 0; break;
      case 4:
        invalid.shuntResistanceOhm = 0.025f;
        invalid.maxExpectedCurrentA = 2.5f;
        break;
      case 5: invalid.calibration.currentLsbNanoAmps = 0; break;
    }
    const Status st = invalidDev.bind(invalid);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, invalidBus.readCalls);
    TEST_ASSERT_EQUAL_UINT32(0u, invalidBus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::UNBOUND),
                            static_cast<uint8_t>(invalidDev.hardwareState()));
  }
}

void test_cooperative_job_limits_are_exact_and_retry_free() {
  FakeBus bus;
  INA228::INA228 dev;
  JobLimits limits{};
  Status st = dev.getJobLimits(JobKind::INITIALIZE, limits);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::NOT_BOUND),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());

  struct LimitCase {
    JobKind kind;
    uint16_t transfers;
    OperationClass operationClass;
  };
  const LimitCase cases[] = {
      {JobKind::INITIALIZE, 14, OperationClass::MULTI_STEP_RUNTIME},
      {JobKind::REINITIALIZE, 14, OperationClass::MULTI_STEP_RUNTIME},
      {JobKind::VERIFY_CONFIGURATION, 8, OperationClass::MULTI_STEP_RUNTIME},
      {JobKind::INSTANTANEOUS_SAMPLE, 11, OperationClass::STEADY_STATE},
      {JobKind::RESET, 16, OperationClass::MAINTENANCE},
      {JobKind::ACCUMULATOR_RESET, 2, OperationClass::MULTI_STEP_RUNTIME},
  };
  for (const LimitCase& c : cases) {
    TEST_ASSERT_TRUE(dev.getJobLimits(c.kind, limits).ok());
    TEST_ASSERT_EQUAL_UINT16(c.transfers, limits.maxTransfers);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.operationClass),
                            static_cast<uint8_t>(limits.operationClass));
    TEST_ASSERT_EQUAL_UINT8(0u, limits.maxRetries);
    if (c.kind == JobKind::INSTANTANEOUS_SAMPLE || c.kind == JobKind::RESET) {
      TEST_ASSERT_GREATER_THAN_UINT32(0u, limits.maxWaitMicroseconds);
    } else {
      TEST_ASSERT_EQUAL_UINT32(0u, limits.maxWaitMicroseconds);
    }
  }
  st = dev.getJobLimits(JobKind::NONE, limits);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.readCalls + bus.writeCalls);
}

void test_instantaneous_sample_wait_includes_bounded_device_timing_margin() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeCooperativeConfig(bus);
    cfg.vbusConvTime = ConvTime::US_50;
    cfg.vshuntConvTime = ConvTime::US_50;
    cfg.vtempConvTime = ConvTime::US_50;
    cfg.averaging = Averaging::AVG_1;
    cfg.convDelayMs2 = 255U;
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());
    JobLimits limits{};
    TEST_ASSERT_TRUE(dev.getJobLimits(JobKind::INSTANTANEOUS_SAMPLE, limits).ok());
    // ceil((150 us conversions + 510 ms delay + 60 us wakeup) * 65/64),
    // then rounded up to the public millisecond polling boundary.
    TEST_ASSERT_EQUAL_UINT32(519000U, limits.maxWaitMicroseconds);
    TEST_ASSERT_EQUAL_UINT16(11U, limits.maxTransfers);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeCooperativeConfig(bus);
    cfg.vbusConvTime = ConvTime::US_4120;
    cfg.vshuntConvTime = ConvTime::US_4120;
    cfg.vtempConvTime = ConvTime::US_4120;
    cfg.averaging = Averaging::AVG_1024;
    cfg.convDelayMs2 = 255U;
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());
    JobLimits limits{};
    TEST_ASSERT_TRUE(dev.getJobLimits(JobKind::INSTANTANEOUS_SAMPLE, limits).ok());
    TEST_ASSERT_EQUAL_UINT32(13373000U, limits.maxWaitMicroseconds);
    TEST_ASSERT_EQUAL_UINT16(11U, limits.maxTransfers);
  }
}

// The legacy contract derives CURRENT_LSB as maxExpectedCurrentA / 2^19, which
// lands one LSB above the largest positive CURRENT code by construction. A
// register-range check that does not allow for that quantization (and for float
// storage of the shunt value) rejects every well-formed legacy binding,
// including the datasheet's own worked example.
void test_legacy_calibration_accepts_well_formed_bindings_and_rejects_real_shortfall() {
  struct Case {
    float shuntOhm;
    float maxCurrentA;
    bool expectOk;
  };
  static const Case cases[] = {
      {0.0162f, 10.0f, true},   // datasheet worked example
      {0.002f, 10.0f, true},
      {0.010f, 5.0f, true},
      {0.100f, 1.0f, true},
      {0.001f, 50.0f, true},
      {0.0005f, 0.100f, false}, // SHUNT_CAL quantizes to 1; spans only ~80 mA
  };

  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeConfig(bus);
    cfg.shuntResistanceOhm = cases[i].shuntOhm;
    cfg.maxExpectedCurrentA = cases[i].maxCurrentA;
    const Status st = dev.begin(cfg);
    if (cases[i].expectOk) {
      TEST_ASSERT_TRUE_MESSAGE(st.ok(), "well-formed legacy binding was rejected");
      CalibrationPlan plan{};
      TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
      TEST_ASSERT_FALSE(plan.maxCurrentExceedsCurrentRegister);
      TEST_ASSERT_TRUE(plan.shuntCal > 0);
    } else {
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                              static_cast<uint8_t>(st.code));
    }
  }
}

void test_fixed_calibration_plans_cover_tunnelmonitor_profile_and_strict_limits() {
  CalibrationConfig explicitPlan{};
  explicitPlan.shuntMicroOhms = 25000;
  explicitPlan.mode = CalibrationMode::EXPLICIT_CURRENT_LSB;
  explicitPlan.maxCurrentMilliAmps = 2500;
  explicitPlan.currentLsbNanoAmps = 5000;

  CalibrationPlan plan{};
  TEST_ASSERT_TRUE(INA228::INA228::calculateCalibration(
      explicitPlan, AdcRange::MV_163_84, plan).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0666u, plan.shuntCal);
  TEST_ASSERT_EQUAL_UINT32(5000u, plan.selectedCurrentLsbNanoAmps);
  TEST_ASSERT_EQUAL_UINT32(4999u, plan.effectiveCurrentLsbNanoAmps);
  TEST_ASSERT_EQUAL_UINT32(2620u, plan.representableCurrentMilliAmps);
  TEST_ASSERT_EQUAL_UINT32(163840u, plan.shuntFullScaleMicrovolts);
  TEST_ASSERT_TRUE(plan.quantized);
  TEST_ASSERT_FALSE(plan.clamped);
  TEST_ASSERT_FALSE(plan.maxCurrentExceedsShuntRange);
  TEST_ASSERT_FALSE(plan.maxCurrentExceedsCurrentRegister);

  CalibrationConfig exampleProfile{};
  exampleProfile.shuntMicroOhms = 15000;
  exampleProfile.mode = CalibrationMode::FROM_MAXIMUM_CURRENT;
  exampleProfile.maxCurrentMilliAmps = 10000;
  TEST_ASSERT_TRUE(INA228::INA228::calculateCalibration(
      exampleProfile, AdcRange::MV_163_84, plan).ok());
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(
      exampleProfile.maxCurrentMilliAmps, plan.representableCurrentMilliAmps);
  TEST_ASSERT_FALSE(plan.clamped);
  TEST_ASSERT_FALSE(plan.maxCurrentExceedsShuntRange);
  TEST_ASSERT_FALSE(plan.maxCurrentExceedsCurrentRegister);

  CalibrationConfig derived = explicitPlan;
  derived.mode = CalibrationMode::FROM_MAXIMUM_CURRENT;
  derived.currentLsbNanoAmps = 0;
  TEST_ASSERT_TRUE(INA228::INA228::calculateCalibration(
      derived, AdcRange::MV_163_84, plan).ok());
  TEST_ASSERT_EQUAL_HEX16(0x061Bu, plan.shuntCal);
  TEST_ASSERT_EQUAL_UINT32(4769u, plan.selectedCurrentLsbNanoAmps);
  TEST_ASSERT_EQUAL_UINT32(4770u, plan.effectiveCurrentLsbNanoAmps);
  TEST_ASSERT_EQUAL_UINT32(2500u, plan.representableCurrentMilliAmps);

  CalibrationConfig unsafe = explicitPlan;
  unsafe.maxCurrentMilliAmps = 7000;
  Status st = INA228::INA228::calculateCalibration(
      unsafe, AdcRange::MV_163_84, plan);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  unsafe.allowUnsafePlan = true;
  TEST_ASSERT_TRUE(INA228::INA228::calculateCalibration(
      unsafe, AdcRange::MV_163_84, plan).ok());
  TEST_ASSERT_TRUE(plan.maxCurrentExceedsShuntRange);

  CalibrationConfig underflow = explicitPlan;
  underflow.shuntMicroOhms = 1;
  underflow.currentLsbNanoAmps = 1;
  st = INA228::INA228::calculateCalibration(
      underflow, AdcRange::MV_163_84, plan);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));

  CalibrationConfig none{};
  none.shuntMicroOhms = 1;
  st = INA228::INA228::calculateCalibration(
      none, AdcRange::MV_163_84, plan);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::INVALID_PARAM),
                          static_cast<uint8_t>(st.code));
}

void test_fixed_calibration_capacity_uses_programmed_scale_before_rounding() {
  struct Case {
    uint32_t shuntMicroOhms;
    uint32_t maxMilliAmps;
    uint32_t explicitNanoAmps;  // Zero selects FROM_MAXIMUM_CURRENT.
    AdcRange range;
    uint16_t shuntCal;
    uint32_t reportedNanoAmps;
    uint32_t capacityMilliAmps;
    bool exceeds;
  };
  // Independent positive CURRENT limits include 6.015026, 0.799998 and
  // 0.999998 mA. Rounding the effective nA first gets all three wrong.
  static constexpr Case cases[] = {
      {13300,  6, 12, AdcRange::MV_163_84, 2, 11,  6, false},
      {50000,  1,  2, AdcRange::MV_163_84, 1,  2,  0, true},
      {50000,  1,  2, AdcRange::MV_40_96,  5,  2,  0, true},
      {50000,  1,  0, AdcRange::MV_163_84, 2,  3,  1, false},
      { 5500, 11, 21, AdcRange::MV_163_84, 2, 28, 14, false},
      { 5500, 11, 21, AdcRange::MV_40_96,  6, 21, 10, true},
      // Exactly 4882812.5 nA after programming. Report the tie rounded up.
      {257, 1, 4882813, AdcRange::MV_163_84, 16448, 4882813, 2559995, false},
  };
  for (const auto& c : cases) {
    CalibrationConfig cfg{};
    cfg.shuntMicroOhms = c.shuntMicroOhms;
    cfg.mode = c.explicitNanoAmps == 0 ? CalibrationMode::FROM_MAXIMUM_CURRENT
                                       : CalibrationMode::EXPLICIT_CURRENT_LSB;
    cfg.maxCurrentMilliAmps = c.maxMilliAmps;
    cfg.currentLsbNanoAmps = c.explicitNanoAmps;
    CalibrationPlan plan{};
    plan.shuntCal = 0x1234;
    plan.representableCurrentMilliAmps = 123;
    const Status st = INA228::INA228::calculateCalibration(cfg, c.range, plan);
    if (c.exceeds) {
      TEST_ASSERT_TRUE(st.is(Err::INVALID_CONFIG));
      TEST_ASSERT_EQUAL_HEX16(0x1234, plan.shuntCal);
      TEST_ASSERT_EQUAL_UINT32(123, plan.representableCurrentMilliAmps);
      cfg.allowUnsafePlan = true;
      TEST_ASSERT_TRUE(INA228::INA228::calculateCalibration(cfg, c.range, plan).ok());
    } else {
      TEST_ASSERT_TRUE(st.ok());
    }
    TEST_ASSERT_EQUAL_UINT16(c.shuntCal, plan.shuntCal);
    const uint32_t selected = c.explicitNanoAmps == 0 ? 2 : c.explicitNanoAmps;
    TEST_ASSERT_EQUAL_UINT32(selected, plan.selectedCurrentLsbNanoAmps);
    TEST_ASSERT_EQUAL_UINT32(c.reportedNanoAmps, plan.effectiveCurrentLsbNanoAmps);
    TEST_ASSERT_EQUAL(selected != c.reportedNanoAmps, plan.quantized);
    TEST_ASSERT_EQUAL_UINT32(c.capacityMilliAmps, plan.representableCurrentMilliAmps);
    TEST_ASSERT_EQUAL(c.exceeds, plan.maxCurrentExceedsCurrentRegister);
    TEST_ASSERT_FALSE(plan.maxCurrentExceedsShuntRange);
    TEST_ASSERT_FALSE(plan.clamped);
  }

  // Even the largest clamped code must use a widened product.
  CalibrationConfig clamped{1, CalibrationMode::EXPLICIT_CURRENT_LSB, 1,
                            std::numeric_limits<uint32_t>::max(), true};
  CalibrationPlan plan{};
  TEST_ASSERT_TRUE(INA228::INA228::calculateCalibration(
      clamped, AdcRange::MV_163_84, plan).ok());
  TEST_ASSERT_TRUE(plan.clamped);
  TEST_ASSERT_EQUAL_UINT16(cmd::MASK_SHUNT_CAL, plan.shuntCal);
  TEST_ASSERT_EQUAL_UINT32(1310677500, plan.representableCurrentMilliAmps);
}

void test_fixed_calibration_preserves_exact_shunt_cal_in_both_ranges() {
  // 131 mA selects 250 nA. Equation 2 gives exactly 256 before ADCRANGE.
  const CalibrationConfig cfg{78125, CalibrationMode::FROM_MAXIMUM_CURRENT, 131};
  const AdcRange ranges[] = {AdcRange::MV_163_84, AdcRange::MV_40_96};
  for (AdcRange range : ranges) {
    CalibrationPlan plan{};
    TEST_ASSERT_TRUE(INA228::INA228::calculateCalibration(cfg, range, plan).ok());
    TEST_ASSERT_EQUAL_UINT16(range == AdcRange::MV_163_84 ? 256 : 1024, plan.shuntCal);
    TEST_ASSERT_EQUAL_UINT32(250, plan.selectedCurrentLsbNanoAmps);
    TEST_ASSERT_EQUAL_UINT32(250, plan.effectiveCurrentLsbNanoAmps);
    TEST_ASSERT_FALSE(plan.quantized);
    TEST_ASSERT_EQUAL_UINT32(131, plan.representableCurrentMilliAmps);
  }
}

void test_fixed_calibration_shortfall_requires_opt_in_before_binding() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.calibration = {50000, CalibrationMode::EXPLICIT_CURRENT_LSB, 1, 2};
  TEST_ASSERT_TRUE(dev.bind(cfg).is(Err::INVALID_CONFIG));
  TEST_ASSERT_EQUAL_UINT32(0, bus.readCalls + bus.writeCalls);

  cfg.calibration.allowUnsafePlan = true;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);
  TEST_ASSERT_EQUAL_UINT16(1, bus.reg16[cmd::REG_SHUNT_CAL]);
  bus.reg24[cmd::REG_CURRENT] = 0x7FFFF0;
  float current = 0.0f;
  TEST_ASSERT_TRUE(dev.readCurrent(current).ok());
  // Allow a few float ULPs for the stored scale and final conversion.
  TEST_ASSERT_FLOAT_WITHIN(2.0e-10f, 0.00079999847f, current);
}

void test_settings_follow_fixed_calibration_warnings_after_range_change() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.calibration = {10000, CalibrationMode::EXPLICIT_CURRENT_LSB, 10000, 100000, true};
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_FALSE(settings.calibrationClamped);
  TEST_ASSERT_FALSE(settings.maxCurrentExceedsShuntRange);

  TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_EQUAL_HEX16(0x7FFF, settings.shuntCal);
  TEST_ASSERT_EQUAL_HEX16(bus.reg16[cmd::REG_SHUNT_CAL], settings.shuntCal);
  TEST_ASSERT_TRUE(settings.calibrationClamped);
  TEST_ASSERT_TRUE(settings.maxCurrentExceedsShuntRange);
}

void test_fixed_range_shortfall_preserves_plan_and_accumulator_epoch() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  Config cfg = makeConfig(bus);
  cfg.calibration = {5500, CalibrationMode::EXPLICIT_CURRENT_LSB, 11, 21};
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  const float scale = dev.currentLsb();
  const uint32_t before = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).is(Err::INVALID_CONFIG));
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::SYNCHRONIZED);
  TEST_ASSERT_TRUE(dev.getConfig().adcRange == AdcRange::MV_163_84);
  TEST_ASSERT_EQUAL_FLOAT(scale, dev.currentLsb());
  CalibrationPlan plan{};
  TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
  TEST_ASSERT_EQUAL_UINT16(2, plan.shuntCal);
  TEST_ASSERT_EQUAL_UINT32(163840, plan.shuntFullScaleMicrovolts);
  TEST_ASSERT_EQUAL_UINT32(14, plan.representableCurrentMilliAmps);
  TEST_ASSERT_FALSE(plan.maxCurrentExceedsCurrentRegister);
  bus.reg40[cmd::REG_ENERGY] = 50;
  double energy = 0.0;
  TEST_ASSERT_TRUE(dev.readEnergy(energy).ok());
  TEST_ASSERT_TRUE(energy > 0.0);
}

void test_identity_parser_splits_die_and_revision_strictly() {
  DeviceIdentity identity{};
  TEST_ASSERT_TRUE(INA228::INA228::parseDeviceIdentity(
      0x5449, 0x2281, identity).ok());
  TEST_ASSERT_EQUAL_HEX16(0x5449u, identity.manufacturerId);
  TEST_ASSERT_EQUAL_HEX16(0x0228u, identity.dieId);
  TEST_ASSERT_EQUAL_UINT8(1u, identity.revision);

  TEST_ASSERT_TRUE(INA228::INA228::parseDeviceIdentity(
      0x5449, 0x228Fu, identity).ok());
  TEST_ASSERT_EQUAL_UINT8(15u, identity.revision);

  Status st = INA228::INA228::parseDeviceIdentity(0x0000, 0x2281, identity);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                          static_cast<uint8_t>(st.code));
  st = INA228::INA228::parseDeviceIdentity(0x5449, 0xF228, identity);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::DEVICE_ID_MISMATCH),
                          static_cast<uint8_t>(st.code));
}

void test_cooperative_initialize_budget_order_forwarding_and_alert_determinism() {
  FakeBus bus;
  bus.diagAlrt = cmd::DIAG_CONFIG_MASK | cmd::DIAG_MEMSTAT;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.shuntTempCoeffPpmC = 321;
  cfg.alerts.slowAlert = true;
  cfg.alerts.activeHigh = true;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());

  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startInitialize(0xA5A55A5Au, operationId).ok());
  Status st{Err::IN_PROGRESS, 0, "pending"};
  for (uint8_t phase = 0; phase < 14; ++phase) {
    const uint32_t before = bus.readCalls + bus.writeCalls;
    st = dev.pollJob(bus.nowMs, 1);
    TEST_ASSERT_EQUAL_UINT32(1u, bus.readCalls + bus.writeCalls - before);
    if (phase < 13) {
      TEST_ASSERT_TRUE(st.inProgress());
    }
  }
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(14u, bus.transferHistoryCount);

  const TransferKind kinds[] = {
      TransferKind::WRITE_READ, TransferKind::WRITE_READ, TransferKind::WRITE_READ,
      TransferKind::WRITE, TransferKind::WRITE, TransferKind::WRITE,
      TransferKind::WRITE, TransferKind::WRITE, TransferKind::WRITE,
      TransferKind::WRITE_READ, TransferKind::WRITE_READ, TransferKind::WRITE_READ,
      TransferKind::WRITE_READ, TransferKind::WRITE_READ,
  };
  const uint8_t regs[] = {
      cmd::REG_MANUFACTURER_ID, cmd::REG_DEVICE_ID, cmd::REG_DIAG_ALRT,
      cmd::REG_ADC_CONFIG, cmd::REG_CONFIG, cmd::REG_DIAG_ALRT,
      cmd::REG_SHUNT_TEMPCO, cmd::REG_SHUNT_CAL, cmd::REG_ADC_CONFIG,
      cmd::REG_CONFIG, cmd::REG_ADC_CONFIG, cmd::REG_SHUNT_CAL,
      cmd::REG_DIAG_ALRT, cmd::REG_SHUNT_TEMPCO,
  };
  for (size_t i = 0; i < sizeof(regs); ++i) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(kinds[i]),
                            static_cast<uint8_t>(bus.transferHistory[i].kind));
    TEST_ASSERT_EQUAL_HEX8(regs[i], bus.transferHistory[i].reg);
    TEST_ASSERT_EQUAL_HEX8(0x41u, bus.transferHistory[i].address);
    TEST_ASSERT_EQUAL_UINT32(20u, bus.transferHistory[i].timeoutMs);
  }
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_SLOWALERT | cmd::DIAG_APOL,
                          bus.reg16[cmd::REG_DIAG_ALRT]);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_SLOWALERT | cmd::DIAG_APOL |
                          cmd::DIAG_MEMSTAT, bus.diagAlrt);
  TEST_ASSERT_EQUAL_HEX16(321u, bus.reg16[cmd::REG_SHUNT_TEMPCO]);
  TEST_ASSERT_EQUAL_HEX16(0x0666u, bus.reg16[cmd::REG_SHUNT_CAL]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                          static_cast<uint8_t>(dev.hardwareState()));

  DeviceIdentity identity{};
  TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0228u, identity.dieId);
  TEST_ASSERT_EQUAL_UINT8(1u, identity.revision);

  JobSnapshot snapshot{};
  TEST_ASSERT_TRUE(dev.getJobState(snapshot).ok());
  TEST_ASSERT_EQUAL_UINT32(operationId, snapshot.operationId);
  TEST_ASSERT_EQUAL_UINT32(0xA5A55A5Au, snapshot.requestToken);
  TEST_ASSERT_EQUAL_UINT16(14u, snapshot.transfersCompleted);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::SUCCEEDED),
                          static_cast<uint8_t>(snapshot.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                          static_cast<uint8_t>(snapshot.effect));
  TEST_ASSERT_TRUE(snapshot.resultAvailable);
}

void test_initialize_failure_injection_covers_every_transfer_stage() {
  struct FailureCase {
    TransferKind kind;
    uint8_t reg;
    uint8_t occurrence;
    JobEffect effect;
    HardwareState hardwareState;
  };
  const FailureCase cases[] = {
      {TransferKind::WRITE_READ, cmd::REG_MANUFACTURER_ID, 1, JobEffect::NONE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE_READ, cmd::REG_DEVICE_ID, 1, JobEffect::NONE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE_READ, cmd::REG_DIAG_ALRT, 1, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE, cmd::REG_ADC_CONFIG, 1, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE, cmd::REG_CONFIG, 1, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE, cmd::REG_DIAG_ALRT, 1, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE, cmd::REG_SHUNT_TEMPCO, 1, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE, cmd::REG_SHUNT_CAL, 1, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE, cmd::REG_ADC_CONFIG, 2, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE_READ, cmd::REG_CONFIG, 1, JobEffect::PARTIAL, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE_READ, cmd::REG_ADC_CONFIG, 1, JobEffect::PARTIAL, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE_READ, cmd::REG_SHUNT_CAL, 1, JobEffect::PARTIAL, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE_READ, cmd::REG_DIAG_ALRT, 2, JobEffect::INDETERMINATE, HardwareState::RESYNC_REQUIRED},
      {TransferKind::WRITE_READ, cmd::REG_SHUNT_TEMPCO, 1, JobEffect::PARTIAL, HardwareState::RESYNC_REQUIRED},
  };

  for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
    const FailureCase& c = cases[index];
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    if (c.kind == TransferKind::WRITE) {
      queueNthWriteFailure(bus, c.reg, c.occurrence);
    } else {
      queueNthReadFailure(bus, c.reg, c.occurrence);
    }
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(static_cast<uint32_t>(index + 1),
                                         operationId).ok());
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(index + 1u, bus.transferHistoryCount);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.hardwareState),
                            static_cast<uint8_t>(dev.hardwareState()));

    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                            static_cast<uint8_t>(result.job.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.effect),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(index + 1u),
                             result.job.transfersCompleted);
    TEST_ASSERT_FALSE(result.hasInstantaneousSample);
  }
}

void test_initialize_readback_mismatch_and_ambiguous_effects_are_observable() {
  {
    FakeBus bus;
    bus.configReadOverrideRemaining = 1;
    bus.configReadOverrideValue = cmd::CONFIG_ADCRANGE;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(10, operationId).ok());
    Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONFIG_MISMATCH),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::PARTIAL),
                            static_cast<uint8_t>(result.job.effect));
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    bus.applyThenFailWriteReg = cmd::REG_SHUNT_CAL;
    bus.applyThenFailWriteMatch = 1;
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(11, operationId).ok());
    Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_HEX16(0x0666u, bus.reg16[cmd::REG_SHUNT_CAL]);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::INDETERMINATE),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    TEST_ASSERT_EQUAL_UINT8(1u, bus.writeMatchCount[cmd::REG_SHUNT_CAL]);
  }

  {
    FakeBus bus;
    bus.clearDiagOnRead = true;
    bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_BUSOL;
    bus.consumeThenFailReadReg = cmd::REG_DIAG_ALRT;
    bus.consumeThenFailReadMatch = 1;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(12, operationId).ok());
    Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_HEX16(0u, bus.diagAlrt & cmd::DIAG_BUSOL);
    DiagnosticEvents events{};
    TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
    TEST_ASSERT_FALSE(events.valid);
    TEST_ASSERT_EQUAL_HEX16(0u, events.stickyEvents);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::INDETERMINATE),
                            static_cast<uint8_t>(result.job.effect));
  }
}

void test_initialize_semantic_identity_and_memstat_failures_are_terminal() {
  enum class SemanticFault : uint8_t {
    MANUFACTURER,
    DIE,
    MEMSTAT
  };
  struct Case {
    SemanticFault fault;
    Err expected;
    uint16_t transfers;
  };
  const Case cases[] = {
      {SemanticFault::MANUFACTURER, Err::DEVICE_ID_MISMATCH, 2},
      {SemanticFault::DIE, Err::DEVICE_ID_MISMATCH, 2},
      {SemanticFault::MEMSTAT, Err::MEMORY_ERROR, 3},
  };
  for (const Case& c : cases) {
    FakeBus bus;
    if (c.fault == SemanticFault::MANUFACTURER) {
      bus.manufacturerId = 0x0000;
    } else if (c.fault == SemanticFault::DIE) {
      bus.deviceId = 0xF228;
    } else {
      bus.diagAlrt = 0;
    }
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(0x1D00u + c.transfers,
                                         operationId).ok());
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.expected),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT16(c.transfers,
                             static_cast<uint16_t>(bus.transferHistoryCount));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                            static_cast<uint8_t>(result.job.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                            static_cast<uint8_t>(result.job.effect));
  }
}

void test_reinitialize_identity_commit_cancel_and_invalidation_are_atomic() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);

  DeviceIdentity identity{};
  TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).ok());
  TEST_ASSERT_EQUAL_HEX16(0x0228u, identity.dieId);
  TEST_ASSERT_EQUAL_UINT8(1u, identity.revision);

  clearTransferHistory(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startReinitialize(0xA100u, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.transferHistoryCount);
  TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                          static_cast<uint8_t>(result.job.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).is(Err::HARDWARE_STATE_UNKNOWN));
  float busVoltage = 0.0f;
  TEST_ASSERT_TRUE(dev.readBusVoltage(busVoltage).is(Err::NOT_INITIALIZED));

  TEST_ASSERT_TRUE(dev.startReinitialize(0xA101u, operationId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).ok());

  bus.manufacturerId = 0x0000;
  TEST_ASSERT_TRUE(dev.startReinitialize(0xA102u, operationId).ok());
  Status st = pollCooperativeToTerminal(dev, bus);
  TEST_ASSERT_TRUE(st.is(Err::DEVICE_ID_MISMATCH));
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                          static_cast<uint8_t>(result.job.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).is(Err::HARDWARE_STATE_UNKNOWN));

  bus.manufacturerId = cmd::MANUFACTURER_ID;
  TEST_ASSERT_TRUE(dev.startReinitialize(0xA103u, operationId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(0xA104u, operationId).ok());
  const Status removal = Status::Error(Err::I2C_NACK_ADDR,
                                       "device removed during active job");
  TEST_ASSERT_TRUE(dev.invalidateHardwareState(removal).is(Err::I2C_NACK_ADDR));
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::FAILED),
                          static_cast<uint8_t>(result.job.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_FALSE(dev.isInitialized());
  TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).is(Err::HARDWARE_STATE_UNKNOWN));
}

void test_reinitialize_semantic_failures_revoke_verified_identity() {
  enum class Fault : uint8_t { DIE, REVISION, MEMSTAT };
  struct Case {
    Fault fault;
    Err expected;
    uint16_t transfers;
  };
  const Case cases[] = {
      {Fault::DIE, Err::DEVICE_ID_MISMATCH, 2},
      {Fault::REVISION, Err::UNSUPPORTED_REVISION, 2},
      {Fault::MEMSTAT, Err::MEMORY_ERROR, 3},
  };

  for (const Case& c : cases) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    DeviceIdentity identity{};
    TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).ok());
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);
    if (c.fault == Fault::DIE) {
      bus.deviceId = 0xF228;
    } else if (c.fault == Fault::REVISION) {
      bus.deviceId = 0x2282;
    } else {
      bus.diagAlrt = 0;
    }
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startReinitialize(0xA200u + c.transfers,
                                           operationId).ok());
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_TRUE(st.is(c.expected));
    TEST_ASSERT_EQUAL_UINT16(c.transfers,
                             static_cast<uint16_t>(bus.transferHistoryCount));
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeAttemptCount);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).is(Err::HARDWARE_STATE_UNKNOWN));
  }
}

void test_verify_configuration_failure_injection_covers_every_transfer_stage() {
  struct FailureCase {
    uint8_t reg;
    uint8_t occurrence;
    JobEffect effect;
  };
  const FailureCase cases[] = {
      {cmd::REG_MANUFACTURER_ID, 1, JobEffect::NONE},
      {cmd::REG_DEVICE_ID, 1, JobEffect::NONE},
      {cmd::REG_DIAG_ALRT, 1, JobEffect::INDETERMINATE},
      {cmd::REG_CONFIG, 1, JobEffect::NONE},
      {cmd::REG_ADC_CONFIG, 1, JobEffect::NONE},
      {cmd::REG_SHUNT_CAL, 1, JobEffect::NONE},
      {cmd::REG_DIAG_ALRT, 2, JobEffect::INDETERMINATE},
      {cmd::REG_SHUNT_TEMPCO, 1, JobEffect::NONE},
  };

  for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);
    queueNthReadFailure(bus, cases[index].reg, cases[index].occurrence);
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startVerifyConfiguration(
        static_cast<uint32_t>(0xB100u + index), operationId).ok());
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT32(index + 1u, bus.transferHistoryCount);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cases[index].effect),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                            static_cast<uint8_t>(dev.hardwareState()));
    TEST_ASSERT_TRUE(dev.isInitialized());
  }
}

void test_verify_configuration_is_read_only_bounded_and_generation_stable() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);
  clearTransferHistory(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);

  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x0F00u, operationId).ok());
  const Status st = pollCooperativeToTerminal(dev, bus);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(8u, bus.transferHistoryCount);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeAttemptCount);
  const uint8_t regs[] = {
      cmd::REG_MANUFACTURER_ID, cmd::REG_DEVICE_ID, cmd::REG_DIAG_ALRT,
      cmd::REG_CONFIG, cmd::REG_ADC_CONFIG, cmd::REG_SHUNT_CAL,
      cmd::REG_DIAG_ALRT, cmd::REG_SHUNT_TEMPCO,
  };
  for (size_t i = 0; i < sizeof(regs); ++i) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(TransferKind::WRITE_READ),
                            static_cast<uint8_t>(bus.transferHistory[i].kind));
    TEST_ASSERT_EQUAL_HEX8(regs[i], bus.transferHistory[i].reg);
  }
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT32(result.job.startConfigurationGeneration,
                           result.job.configurationGeneration);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                          static_cast<uint8_t>(result.job.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                          static_cast<uint8_t>(dev.hardwareState()));
}

void test_verify_configuration_distinguishes_inconclusive_transport_from_disproof() {
  {
    FakeBus bus;
    bus.autoClearAccumulatorReset = true;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
    bus.reg40[cmd::REG_ENERGY] = 100U;
    bus.diagAlrt = cmd::DIAG_MEMSTAT;

    bus.readError = Status::Error(Err::I2C_TIMEOUT,
                                  "transient verification timeout", -55);
    queueNthReadFailure(bus, cmd::REG_MANUFACTURER_ID,
                        static_cast<uint8_t>(bus.readMatchCount[
                            cmd::REG_MANUFACTURER_ID] + 1U));
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x4401U, operationId).ok());
    TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(Err::I2C_TIMEOUT));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_TRUE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                            static_cast<uint8_t>(dev.hardwareState()));
    double energy = 0.0;
    TEST_ASSERT_TRUE(dev.readEnergy(energy).ok());
    TEST_ASSERT_TRUE(energy > 0.0);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
    bus.reg16[cmd::REG_CONFIG] ^=
        static_cast<uint16_t>(1U << cmd::BIT_CONFIG_CONVDLY);

    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x4402U, operationId).ok());
    TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(Err::CONFIG_MISMATCH));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    bus.readError = Status::Error(Err::I2C_NACK_ADDR,
                                  "device absent during verification", -56);
    queueNthReadFailure(bus, cmd::REG_MANUFACTURER_ID,
                        static_cast<uint8_t>(bus.readMatchCount[
                            cmd::REG_MANUFACTURER_ID] + 1U));
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x4403U, operationId).ok());
    TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(Err::DEVICE_NOT_FOUND));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    bus.readError = Status::Error(Err::I2C_NACK_ADDR,
                                  "device disappeared mid-verification", -57);
    queueNthReadFailure(bus, cmd::REG_DEVICE_ID,
                        static_cast<uint8_t>(bus.readMatchCount[
                            cmd::REG_DEVICE_ID] + 1U));
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x4404U, operationId).ok());
    TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(Err::I2C_NACK_ADDR));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_FALSE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    bus.readError = Status::Error(Err::I2C_NACK_UNKNOWN_PHASE,
                                  "phase unavailable mid-verification", -58);
    queueNthReadFailure(bus, cmd::REG_DEVICE_ID,
                        static_cast<uint8_t>(bus.readMatchCount[
                            cmd::REG_DEVICE_ID] + 1U));
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x4405U, operationId).ok());
    TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(
        Err::I2C_NACK_UNKNOWN_PHASE));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_TRUE(dev.isInitialized());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }
}

// Either verification read can lose CNVRF on the wire.
enum class TriggerCheck { FLAG, READ, TICK, POLL, HOOKLESS, IS_READY, LONGER_DELAY };

static void checkTriggerAfterVerifyFailure(uint8_t position, bool consumed, TriggerCheck path) {
  FakeBus bus;
  bus.clearDiagOnRead = true;
  bus.nowMs = UINT32_MAX - 100U;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.calibration.maxCurrentMilliAmps = 1000;
  cfg.convDelayMs2 = path == TriggerCheck::LONGER_DELAY ? 0 : 255;
  if (path == TriggerCheck::HOOKLESS) cfg.nowMs = nullptr;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  (void)initializeCooperativeDevice(dev, bus);
  TEST_ASSERT_TRUE(dev.setMode(Mode::SHUTDOWN).ok());
  TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
  bus.reg24[cmd::REG_VBUS] = 0x014000U;  // 1 V retained
  TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
  const uint32_t start = bus.nowMs;
  bool ready = true;
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(start, 1, ready).ok());
  TEST_ASSERT_FALSE(ready);
  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);

  clearReadHistory(bus);
  bus.readError = Status::Error(Err::I2C_TIMEOUT, "verification DIAG timeout", -59);
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(0x4406U, id).ok());
  TEST_ASSERT_TRUE(dev.pollJob(start, position == 1 ? 2 : 6).inProgress());
  if (consumed) {
    bus.nowMs = start + 514U;
    bus.diagAlrt |= cmd::DIAG_CNVRF;
    bus.consumeThenFailReadReg = cmd::REG_DIAG_ALRT;
    bus.consumeThenFailReadMatch = position;
  } else {
    queueNthReadFailure(bus, cmd::REG_DIAG_ALRT, position);
  }
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).is(Err::I2C_TIMEOUT));
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_TRUE(result.job.effect == JobEffect::INDETERMINATE);
  TEST_ASSERT_EQUAL_INT32(-59, result.job.status.detail);
  TEST_ASSERT_EQUAL_UINT8(position, bus.readMatchCount[cmd::REG_DIAG_ALRT]);
  TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.initialized);
  TEST_ASSERT_TRUE(dev.isInitialized());
  TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::SYNCHRONIZED);
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(settings.triggeredConversionPending);
  TEST_ASSERT_EQUAL_UINT32(start, settings.triggeredConversionStartMs);

  float voltage = -1.0f;
  TEST_ASSERT_TRUE(dev.readBusVoltage(voltage).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, voltage);
  if (path == TriggerCheck::LONGER_DELAY) {
    TEST_ASSERT_TRUE(dev.setConversionDelay(255).ok());
  } else if (path == TriggerCheck::READ || path == TriggerCheck::HOOKLESS) {
    TEST_ASSERT_TRUE(dev.setConversionDelay(0).ok());
  }
  // 510 ms delay, 3 x 1052 us, 60 us wake, oscillator and whole-ms margins.
  bus.nowMs = start + 522U;
  TEST_ASSERT_TRUE(dev.readBusVoltage(voltage).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, voltage);
  TEST_ASSERT_FALSE(wasRegisterRead(bus, cmd::REG_VBUS));
  TEST_ASSERT_TRUE(dev.pollConversionReady(bus.nowMs, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
  TEST_ASSERT_FALSE(ready);

  bus.reg24[cmd::REG_VBUS] = 0x028000U;
  if (path == TriggerCheck::FLAG) {
    bus.diagAlrt |= cmd::DIAG_CNVRF;
  } else {
    bus.nowMs = start + 523U;
  }
  if (path == TriggerCheck::READ) {
    TEST_ASSERT_TRUE(dev.readBusVoltage(voltage).ok());
  } else if (path == TriggerCheck::TICK) {
    dev.tick(bus.nowMs);
  } else if (path == TriggerCheck::IS_READY) {
    TEST_ASSERT_TRUE(dev.isConversionReady(ready).ok());
    TEST_ASSERT_TRUE(ready);
  } else if (path == TriggerCheck::POLL) {
    bus.readErrorRemaining = 1;
    TEST_ASSERT_TRUE(dev.pollConversionReady(bus.nowMs, ready).is(Err::I2C_TIMEOUT));
    TEST_ASSERT_FALSE(ready);
    TEST_ASSERT_TRUE(dev.pollConversionReady(bus.nowMs, ready).ok());
    TEST_ASSERT_TRUE(ready);
  } else {
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
    TEST_ASSERT_TRUE(ready);
  }
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  TEST_ASSERT_TRUE(dev.readBusVoltage(voltage).ok());
  TEST_ASSERT_EQUAL_FLOAT(2.0f, voltage);
  float power = -1.0f;
  TEST_ASSERT_TRUE(dev.readPower(power).ok());

  TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs + 600U, 1, ready).ok());
  TEST_ASSERT_FALSE(ready);
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs + 600U, 1, ready).ok());
  TEST_ASSERT_TRUE(ready);
}

void test_verify_configuration_diag_failure_keeps_trigger_until_completion() {
  for (uint8_t position : {1, 2}) {
    checkTriggerAfterVerifyFailure(position, false, TriggerCheck::FLAG);
    checkTriggerAfterVerifyFailure(position, false, TriggerCheck::LONGER_DELAY);
    for (bool consumed : {false, true}) {
      for (TriggerCheck path : {TriggerCheck::READ, TriggerCheck::TICK, TriggerCheck::POLL,
                                TriggerCheck::HOOKLESS, TriggerCheck::IS_READY}) {
        checkTriggerAfterVerifyFailure(position, consumed, path);
      }
    }
  }
}

void test_job_identity_exactly_once_and_rebinding_do_not_leak_context() {
  FakeBus busA;
  FakeBus busB;
  INA228::INA228 dev;
  Config cfgA = makeCooperativeConfig(busA);
  Config cfgB = makeCooperativeConfig(busB);
  cfgB.i2cAddress = 0x4F;
  TEST_ASSERT_TRUE(dev.bind(cfgA).ok());

  uint32_t firstId = 0;
  TEST_ASSERT_TRUE(dev.startInitialize(0x11112222u, firstId).ok());
  TEST_ASSERT_NOT_EQUAL(0u, firstId);
  JobResult result = {};
  Status st = dev.takeJobResult(firstId, result);
  TEST_ASSERT_TRUE(st.inProgress());
  st = dev.takeJobResult(firstId + 1u, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::STALE_RESULT),
                          static_cast<uint8_t>(st.code));

  const uint32_t transfersBeforeBusyBind = busA.readCalls + busA.writeCalls;
  st = dev.bind(cfgB);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(transfersBeforeBusyBind,
                           busA.readCalls + busA.writeCalls);

  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, busA).ok());
  SettingsSnapshot settingsBeforeTerminalTake{};
  TEST_ASSERT_TRUE(dev.getSettings(settingsBeforeTerminalTake).ok());
  const HardwareState hardwareStateBeforeTerminalTake = dev.hardwareState();
  const uint32_t transfersBeforeTerminalTake = busA.readCalls + busA.writeCalls;
  float busVoltage = -1.0f;
  st = dev.readBusVoltage(busVoltage);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.writeRegister16(cmd::REG_CONFIG, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(transfersBeforeTerminalTake,
                           busA.readCalls + busA.writeCalls);
  SettingsSnapshot settingsAfterRejectedAccess{};
  TEST_ASSERT_TRUE(dev.getSettings(settingsAfterRejectedAccess).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(hardwareStateBeforeTerminalTake),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_EQUAL(settingsBeforeTerminalTake.hardwareDirty,
                    settingsAfterRejectedAccess.hardwareDirty);
  TEST_ASSERT_EQUAL_UINT64(settingsBeforeTerminalTake.dirtyRegisterMask,
                           settingsAfterRejectedAccess.dirtyRegisterMask);

  st = dev.bind(cfgB);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.takeJobResult(firstId + 1u, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::STALE_RESULT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.takeJobResult(firstId, result).ok());
  TEST_ASSERT_EQUAL_UINT32(firstId, result.job.operationId);
  TEST_ASSERT_EQUAL_UINT32(0x11112222u, result.job.requestToken);
  TEST_ASSERT_FALSE(result.hasInstantaneousSample);
  st = dev.takeJobResult(firstId, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::RESULT_NOT_AVAILABLE),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(dev.readBusVoltage(busVoltage).ok());
  TEST_ASSERT_EQUAL_UINT32(transfersBeforeTerminalTake + 1u,
                           busA.readCalls + busA.writeCalls);

  const uint32_t busATransfers = busA.readCalls + busA.writeCalls;
  TEST_ASSERT_TRUE(dev.bind(cfgB).ok());
  TEST_ASSERT_EQUAL_UINT32(0u, busB.readCalls + busB.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::UNKNOWN),
                          static_cast<uint8_t>(dev.hardwareState()));

  uint32_t secondId = 0;
  TEST_ASSERT_TRUE(dev.startInitialize(0x33334444u, secondId).ok());
  TEST_ASSERT_NOT_EQUAL(firstId, secondId);
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, busB).ok());
  TEST_ASSERT_EQUAL_UINT32(busATransfers, busA.readCalls + busA.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(14u, busB.transferHistoryCount);
  for (size_t i = 0; i < busB.transferHistoryCount; ++i) {
    TEST_ASSERT_EQUAL_HEX8(0x4Fu, busB.transferHistory[i].address);
    TEST_ASSERT_EQUAL_UINT32(20u, busB.transferHistory[i].timeoutMs);
  }
  TEST_ASSERT_TRUE(dev.takeJobResult(secondId, result).ok());
  TEST_ASSERT_EQUAL_UINT32(0x33334444u, result.job.requestToken);
}

void test_cancel_and_timeout_are_bus_silent_with_precise_effects() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(1, operationId).ok());
    const uint32_t before = bus.readCalls + bus.writeCalls;
    Status st = dev.cancelJob();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::CANCELLED),
                            static_cast<uint8_t>(result.job.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                            static_cast<uint8_t>(result.job.effect));
    st = dev.cancelJob();
    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_TRUE(dev.timeoutJob().ok());
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(2, operationId).ok());
    TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 4).inProgress());
    const uint32_t before = bus.readCalls + bus.writeCalls;
    Status st = dev.cancelJob();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::PARTIAL),
                            static_cast<uint8_t>(result.job.effect));
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInstantaneousSample(3, operationId).ok());
    TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
    const uint32_t before = bus.readCalls + bus.writeCalls;
    Status st = dev.timeoutJob();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::OPERATION_TIMEOUT),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::TIMED_OUT),
                            static_cast<uint8_t>(result.job.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::PARTIAL),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_FALSE(result.hasInstantaneousSample);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startVerifyConfiguration(4, operationId).ok());
    TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 2).inProgress());
    const uint32_t before = bus.readCalls + bus.writeCalls;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CANCELLED),
                            static_cast<uint8_t>(dev.cancelJob().code));
    TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                            static_cast<uint8_t>(dev.hardwareState()));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                            static_cast<uint8_t>(result.job.effect));
  }
}

void test_triggered_sample_sequence_wait_budget_and_atomic_result() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus, 100);
  loadPositiveMeasurementRegisters(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);
  clearTransferHistory(bus);

  JobLimits limits{};
  TEST_ASSERT_TRUE(dev.getJobLimits(JobKind::INSTANTANEOUS_SAMPLE, limits).ok());
  const uint32_t waitMs = (limits.maxWaitMicroseconds + 999U) / 1000U;
  bus.successfulWriteDurationReg = cmd::REG_ADC_CONFIG;
  bus.successfulWriteDurationMatch = 1U;
  bus.advanceNowMsOnWrite = 3U;
  const uint32_t preWriteMs = bus.nowMs;
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(0x12345678u, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(preWriteMs, 3).inProgress());
  const uint32_t postWriteMs = bus.nowMs;
  TEST_ASSERT_EQUAL_UINT32(preWriteMs + 3U, postWriteMs);
  TEST_ASSERT_EQUAL_UINT32(3u, bus.transferHistoryCount);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(TransferKind::WRITE),
                          static_cast<uint8_t>(bus.transferHistory[2].kind));
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_ADC_CONFIG, bus.transferHistory[2].reg);

  constexpr uint16_t diag = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF |
                            cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF;
  bus.diagAlrt = diag;
  const uint32_t beforeWait = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.pollJob(preWriteMs + waitMs, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeWait, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.pollJob(postWriteMs + waitMs - 1U, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeWait, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.pollJob(postWriteMs + waitMs, 0).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeWait, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.pollJob(postWriteMs + waitMs, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeWait + 1u, bus.readCalls + bus.writeCalls);

  bus.nowMs = postWriteMs + waitMs;
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_EQUAL_UINT32(11u, bus.transferHistoryCount);
  const uint8_t regs[] = {
      cmd::REG_CONFIG, cmd::REG_SHUNT_CAL, cmd::REG_ADC_CONFIG,
      cmd::REG_DIAG_ALRT, cmd::REG_VSHUNT, cmd::REG_VBUS,
      cmd::REG_DIETEMP, cmd::REG_CURRENT, cmd::REG_POWER,
      cmd::REG_ADC_CONFIG, cmd::REG_ADC_CONFIG,
  };
  const TransferKind kinds[] = {
      TransferKind::WRITE_READ, TransferKind::WRITE_READ, TransferKind::WRITE,
      TransferKind::WRITE_READ, TransferKind::WRITE_READ, TransferKind::WRITE_READ,
      TransferKind::WRITE_READ, TransferKind::WRITE_READ, TransferKind::WRITE_READ,
      TransferKind::WRITE, TransferKind::WRITE_READ,
  };
  for (size_t i = 0; i < sizeof(regs); ++i) {
    TEST_ASSERT_EQUAL_HEX8(regs[i], bus.transferHistory[i].reg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(kinds[i]),
                            static_cast<uint8_t>(bus.transferHistory[i].kind));
  }

  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_TRUE(result.hasInstantaneousSample);
  const InstantaneousSample& sample = result.instantaneousSample;
  TEST_ASSERT_EQUAL_UINT32(operationId, sample.operationId);
  TEST_ASSERT_EQUAL_UINT32(0x12345678u, sample.requestToken);
  TEST_ASSERT_EQUAL_UINT32(postWriteMs + waitMs, sample.capturedAtMs);
  TEST_ASSERT_EQUAL_HEX16(0x001Fu, sample.validChannels);
  TEST_ASSERT_EQUAL_INT32(0x4BF00, sample.raw.vshunt);
  TEST_ASSERT_EQUAL_UINT32(0x3C000u, sample.raw.vbus);
  TEST_ASSERT_EQUAL_INT16(0x0C80, sample.raw.dietemp);
  TEST_ASSERT_EQUAL_INT32(0x4CCCC, sample.raw.current);
  TEST_ASSERT_EQUAL_UINT32(0x48000Cu, sample.raw.power);
  TEST_ASSERT_FALSE(sample.raw.energyValid);
  TEST_ASSERT_FALSE(sample.raw.chargeValid);
  TEST_ASSERT_TRUE(sample.raw.diagAlertValid);
  TEST_ASSERT_EQUAL_HEX16(diag, sample.raw.diagAlertRaw);
  TEST_ASSERT_TRUE(sample.raw.energyOverflow);
  TEST_ASSERT_TRUE(sample.raw.chargeOverflow);
  TEST_ASSERT_EQUAL_INT32(97200, sample.values.shuntMicrovolts);
  TEST_ASSERT_EQUAL_UINT32(48000u, sample.values.busMillivolts);
  TEST_ASSERT_EQUAL_INT32(25000, sample.values.dieTemperatureMilliC);
  TEST_ASSERT_EQUAL_INT32(1572, sample.values.currentMilliamps);
  TEST_ASSERT_EQUAL_UINT32(75479u, sample.values.powerMilliwatts);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                          static_cast<uint8_t>(dev.hardwareState()));
}

void test_triggered_sample_wait_is_uint32_wrap_safe() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.vbusConvTime = ConvTime::US_50;
  cfg.vshuntConvTime = ConvTime::US_50;
  cfg.vtempConvTime = ConvTime::US_50;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  (void)initializeCooperativeDevice(dev, bus);
  loadPositiveMeasurementRegisters(bus);
  clearTransferHistory(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);

  bus.nowMs = std::numeric_limits<uint32_t>::max();
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(55, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  const uint32_t before = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
  bus.nowMs = 0;
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(before + 1u, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_TRUE(result.hasInstantaneousSample);
  TEST_ASSERT_EQUAL_UINT32(0u, result.instantaneousSample.capturedAtMs);
}

void test_triggered_sample_without_hook_anchors_on_later_bus_silent_poll() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  (void)initializeCooperativeDevice(dev, bus);
  loadPositiveMeasurementRegisters(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);
  clearTransferHistory(bus);

  JobLimits limits{};
  TEST_ASSERT_TRUE(dev.getJobLimits(JobKind::INSTANTANEOUS_SAMPLE, limits).ok());
  const uint32_t waitMs = (limits.maxWaitMicroseconds + 999U) / 1000U;
  bus.nowMs = 7000U;
  bus.successfulWriteDurationReg = cmd::REG_ADC_CONFIG;
  bus.successfulWriteDurationMatch = 1U;
  bus.advanceNowMsOnWrite = 3U;
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(0x3301U, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(7000U, 8U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(7003U, bus.nowMs);
  TEST_ASSERT_EQUAL_UINT32(3U, bus.transferHistoryCount);

  const uint32_t beforeAnchor = bus.readCalls + bus.writeCalls;
  const uint32_t anchorMs = std::numeric_limits<uint32_t>::max() - 1U;
  TEST_ASSERT_TRUE(dev.pollJob(anchorMs, 0U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeAnchor, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.pollJob(anchorMs + waitMs - 1U, 5U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeAnchor, bus.readCalls + bus.writeCalls);

  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(dev.pollJob(anchorMs + waitMs, 1U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeAnchor + 1U, bus.readCalls + bus.writeCalls);
  bus.nowMs = anchorMs + waitMs;
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_EQUAL_UINT32(11U, bus.transferHistoryCount);
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_TRUE(result.hasInstantaneousSample);
  TEST_ASSERT_EQUAL_HEX16(0x001FU,
                          result.instantaneousSample.validChannels);
}

void test_hookless_wait_deferral_is_cleared_by_cancel_and_timeout() {
  for (uint8_t jobKind = 0; jobKind < 2U; ++jobKind) {
    for (uint8_t timedOut = 0; timedOut < 2U; ++timedOut) {
      FakeBus bus;
      INA228::INA228 dev;
      Config cfg = makeCooperativeConfig(bus);
      cfg.nowMs = nullptr;
      cfg.timeUser = nullptr;
      TEST_ASSERT_TRUE(dev.bind(cfg).ok());
      (void)initializeCooperativeDevice(dev, bus);
      clearTransferHistory(bus);
      clearReadHistory(bus);
      resetWriteTracking(bus);

      uint32_t operationId = 0;
      const Status started = jobKind == 0U
          ? dev.startInstantaneousSample(0x3400U + timedOut, operationId)
          : dev.startReset(0x3410U + timedOut, operationId);
      TEST_ASSERT_TRUE(started.ok());
      TEST_ASSERT_TRUE(dev.pollJob(8000U, 8U).inProgress());
      TEST_ASSERT_EQUAL_UINT32(jobKind == 0U ? 3U : 1U,
                               bus.transferHistoryCount);
      const uint32_t transfersBeforeCancel = bus.readCalls + bus.writeCalls;
      const Status terminal = timedOut == 0U
          ? dev.cancelJob()
          : dev.timeoutJob();
      TEST_ASSERT_TRUE(terminal.is(timedOut == 0U
                                      ? Err::CANCELLED
                                      : Err::OPERATION_TIMEOUT));
      TEST_ASSERT_EQUAL_UINT32(transfersBeforeCancel,
                               bus.readCalls + bus.writeCalls);
      JobResult result{};
      TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
      TEST_ASSERT_EQUAL_UINT8(
          static_cast<uint8_t>(timedOut == 0U ? JobState::CANCELLED
                                              : JobState::TIMED_OUT),
          static_cast<uint8_t>(result.job.state));
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::PARTIAL),
                              static_cast<uint8_t>(result.job.effect));

      TEST_ASSERT_TRUE(dev.startReinitialize(
          0x3500U + static_cast<uint32_t>(jobKind) * 0x10U + timedOut,
          operationId).ok());
      const uint32_t beforeNextJob = bus.readCalls + bus.writeCalls;
      TEST_ASSERT_TRUE(dev.pollJob(9000U, 1U).inProgress());
      TEST_ASSERT_EQUAL_UINT32(beforeNextJob + 1U,
                               bus.readCalls + bus.writeCalls);
      TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
      TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    }
  }
}

void test_hookless_positive_budget_anchor_is_bus_silent() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.timeUser = nullptr;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  (void)initializeCooperativeDevice(dev, bus);
  clearTransferHistory(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);

  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(0x3501U, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(10000U, 8U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(3U, bus.transferHistoryCount);
  const uint32_t beforeAnchor = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.pollJob(11000U, 8U).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeAnchor, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
}

void test_sample_diagnostic_failures_restore_adc_and_preserve_correlated_evidence() {
  struct DiagCase {
    uint16_t diag;
    Err expected;
    HardwareState hardwareState;
  };
  const DiagCase cases[] = {
      {cmd::DIAG_MEMSTAT, Err::MEASUREMENT_NOT_READY, HardwareState::SYNCHRONIZED},
      {cmd::DIAG_CNVRF, Err::MEMORY_ERROR, HardwareState::RESYNC_REQUIRED},
      {cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF | cmd::DIAG_MATHOF,
       Err::MATH_OVERFLOW, HardwareState::SYNCHRONIZED},
  };

  for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);

    uint32_t operationId = 0;
    const uint32_t token = static_cast<uint32_t>(0x6000u + index);
    TEST_ASSERT_TRUE(dev.startInstantaneousSample(token, operationId).ok());
    TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
    bus.diagAlrt = cases[index].diag;
    JobLimits limits{};
    TEST_ASSERT_TRUE(dev.getJobLimits(JobKind::INSTANTANEOUS_SAMPLE, limits).ok());
    bus.nowMs += (limits.maxWaitMicroseconds + 999U) / 1000U;
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cases[index].expected),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(cases[index].hardwareState),
                            static_cast<uint8_t>(dev.hardwareState()));
    TEST_ASSERT_EQUAL_UINT32(6u, bus.transferHistoryCount);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.transferHistory[3].reg);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_ADC_CONFIG, bus.transferHistory[4].reg);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_ADC_CONFIG, bus.transferHistory[5].reg);

    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    if (cases[index].expected == Err::MEMORY_ERROR) {
      SettingsSnapshot settings{};
      TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
      TEST_ASSERT_TRUE(settings.hardwareDirty);
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::MEMORY_ERROR),
                              static_cast<uint8_t>(settings.hardwareDirtyCause.code));
      TEST_ASSERT_FALSE(settings.initialized);
    }
    TEST_ASSERT_TRUE(result.hasInstantaneousSample);
    TEST_ASSERT_EQUAL_UINT32(operationId,
                             result.instantaneousSample.operationId);
    TEST_ASSERT_EQUAL_UINT32(token, result.instantaneousSample.requestToken);
    TEST_ASSERT_EQUAL_HEX16(cases[index].diag,
                            result.instantaneousSample.raw.diagAlertRaw);
    TEST_ASSERT_EQUAL_HEX16(0u, result.instantaneousSample.validChannels);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                            static_cast<uint8_t>(result.job.effect));
  }
}

void test_sample_failure_injection_covers_every_transfer_stage_without_retry() {
  struct FailureCase {
    TransferKind kind;
    uint8_t reg;
    uint8_t occurrence;
    JobEffect effect;
  };
  const FailureCase cases[] = {
      {TransferKind::WRITE_READ, cmd::REG_CONFIG, 1, JobEffect::NONE},
      {TransferKind::WRITE_READ, cmd::REG_SHUNT_CAL, 1, JobEffect::NONE},
      {TransferKind::WRITE, cmd::REG_ADC_CONFIG, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE_READ, cmd::REG_DIAG_ALRT, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE_READ, cmd::REG_VSHUNT, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_VBUS, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_DIETEMP, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_CURRENT, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_POWER, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE, cmd::REG_ADC_CONFIG, 2, JobEffect::INDETERMINATE},
      {TransferKind::WRITE_READ, cmd::REG_ADC_CONFIG, 1, JobEffect::PARTIAL},
  };

  for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    loadPositiveMeasurementRegisters(bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);
    const FailureCase& c = cases[index];
    if (c.kind == TransferKind::WRITE) {
      queueNthWriteFailure(bus, c.reg, c.occurrence);
    } else {
      queueNthReadFailure(bus, c.reg, c.occurrence);
    }

    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInstantaneousSample(
        static_cast<uint32_t>(0x7000u + index), operationId).ok());
    Status st{Err::IN_PROGRESS, 0, "pending"};
    for (uint8_t poll = 0; poll < 40 && st.inProgress(); ++poll) {
      const uint32_t before = bus.readCalls + bus.writeCalls;
      st = dev.pollJob(bus.nowMs, 1);
      const uint32_t used = bus.readCalls + bus.writeCalls - before;
      TEST_ASSERT_LESS_OR_EQUAL_UINT32(1u, used);
      if (bus.transferHistoryCount == 3u && st.inProgress()) {
        bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
      }
      if (st.inProgress() && used == 0) {
        ++bus.nowMs;
      }
    }
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(index + 1u, bus.transferHistoryCount);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(index < 2U ? HardwareState::SYNCHRONIZED
                                                        : HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.effect),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(index + 1u),
                             result.job.transfersCompleted);
    if (index >= 4u) {
      TEST_ASSERT_TRUE(result.hasInstantaneousSample);
      TEST_ASSERT_EQUAL_UINT32(operationId,
                               result.instantaneousSample.operationId);
      TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(0x7000u + index),
                               result.instantaneousSample.requestToken);
      TEST_ASSERT_EQUAL_HEX16(0u, result.instantaneousSample.validChannels);
    } else {
      TEST_ASSERT_FALSE(result.hasInstantaneousSample);
    }
  }
}

void test_active_job_excludes_other_hardware_apis_but_allows_cache_access() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);

  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(77, operationId).ok());
  const uint32_t before = bus.readCalls + bus.writeCalls;
  float scalar = 0.0f;
  uint16_t raw16 = 0;
  DiagAlert diag{};
  uint32_t competingId = 0;

  Status st = dev.readBusVoltage(scalar);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_STRING("Cooperative job owns hardware access", st.msg);
  st = dev.setMode(Mode::CONT_ALL);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.triggerConversion(Mode::TRIG_ALL);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.readDiagAlert(diag);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.readRegister16(cmd::REG_CONFIG, raw16);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.writeRegister16(cmd::REG_CONFIG, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.recover();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  st = dev.startReset(78, competingId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);

  JobSnapshot snapshot{};
  DiagnosticEvents events{};
  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getJobState(snapshot).ok());
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_EQUAL_UINT32(operationId, snapshot.operationId);
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);

  TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
  JobResult result{};
  st = dev.readBusVoltage(scalar);
  TEST_ASSERT_TRUE(st.is(Err::BUSY));
  TEST_ASSERT_EQUAL_STRING("Unconsumed terminal result; call takeJobResult()", st.msg);
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
}

void test_invalidate_and_configuration_guard_require_verified_reappearance() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);
  const uint32_t beforeInvalidate = bus.readCalls + bus.writeCalls;
  const Status removal = Status::Error(Err::I2C_NACK_ADDR, "sensor removed", 41);
  TEST_ASSERT_TRUE(dev.invalidateHardwareState(removal).ok());
  TEST_ASSERT_EQUAL_UINT32(beforeInvalidate, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_FALSE(dev.isInitialized());

  uint32_t operationId = 0;
  Status st = dev.startInstantaneousSample(1, operationId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::HARDWARE_STATE_UNKNOWN),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(beforeInvalidate, bus.readCalls + bus.writeCalls);

  bus.reg16[cmd::REG_CONFIG] = cmd::CONFIG_ADCRANGE;
  bus.reg16[cmd::REG_ADC_CONFIG] = cmd::ADC_CONFIG_RESET;
  bus.reg16[cmd::REG_SHUNT_CAL] = cmd::SHUNT_CAL_RESET;
  TEST_ASSERT_TRUE(dev.startReinitialize(2, operationId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_EQUAL_HEX16(0u, bus.reg16[cmd::REG_CONFIG] & cmd::CONFIG_ADCRANGE);
  TEST_ASSERT_EQUAL_HEX16(0x0666u, bus.reg16[cmd::REG_SHUNT_CAL]);

  bus.reg16[cmd::REG_SHUNT_CAL] = 0x0001;
  clearTransferHistory(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(3, operationId).ok());
  st = pollCooperativeToTerminal(dev, bus);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::CONFIG_MISMATCH),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(2u, bus.transferHistoryCount);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                          static_cast<uint8_t>(dev.hardwareState()));
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                          static_cast<uint8_t>(result.job.effect));
  TEST_ASSERT_FALSE(result.hasInstantaneousSample);
}

void test_diagnostic_event_acknowledgement_and_caller_timestamps_are_deterministic() {
  FakeBus bus;
  bus.clearDiagOnRead = true;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_BUSOL;
  bus.nowMs = 1234;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);

  DiagnosticEvents events{};
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_TRUE(events.valid);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, events.latestRaw);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_BUSOL, events.stickyEvents);
  TEST_ASSERT_EQUAL_HEX16(0u, events.newlyObservedEvents);
  TEST_ASSERT_EQUAL_UINT32(1234u, events.firstObservedAtMs[4]);

  const uint32_t beforeAck = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.acknowledgeDiagnosticEvents(cmd::DIAG_BUSOL).ok());
  TEST_ASSERT_EQUAL_UINT32(beforeAck, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(0u, events.stickyEvents);
  TEST_ASSERT_EQUAL_UINT32(0u, events.firstObservedAtMs[4]);

  loadPositiveMeasurementRegisters(bus);
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(0xD1A6u, operationId).ok());
  const uint32_t sampleStart = 7000;
  TEST_ASSERT_TRUE(dev.pollJob(sampleStart, 3).inProgress());
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF | cmd::DIAG_POL;
  JobLimits limits{};
  TEST_ASSERT_TRUE(dev.getJobLimits(JobKind::INSTANTANEOUS_SAMPLE, limits).ok());
  const uint32_t observedAt = sampleStart +
      (limits.maxWaitMicroseconds + 999U) / 1000U;
  TEST_ASSERT_TRUE(dev.pollJob(observedAt, 1).inProgress());
  bus.nowMs = observedAt;
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_POL | cmd::DIAG_CNVRF,
                          events.stickyEvents);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_POL | cmd::DIAG_CNVRF,
                          events.newlyObservedEvents);
  TEST_ASSERT_EQUAL_UINT32(observedAt, events.observedAtMs);
  TEST_ASSERT_EQUAL_UINT32(observedAt, events.firstObservedAtMs[2]);

  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_TRUE(result.hasInstantaneousSample);
  TEST_ASSERT_EQUAL_UINT32(observedAt,
                           result.instantaneousSample.diagnostics.observedAtMs);
  TEST_ASSERT_TRUE(dev.acknowledgeDiagnosticEvents(0xFFFFu).ok());
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(0u, events.stickyEvents);
  TEST_ASSERT_EQUAL_HEX16(0u, events.newlyObservedEvents);
}

static void beginAccumulatorEpoch(INA228::INA228& dev, FakeBus& bus,
                                  Mode mode = Mode::CONT_ALL) {
  bus.autoClearAccumulatorReset = true;
  Config cfg = makeCooperativeConfig(bus);
  cfg.mode = mode;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  loadPositiveMeasurementRegisters(bus);
  bus.reg40[cmd::REG_ENERGY] = 50;
  bus.reg40[cmd::REG_CHARGE] = 40;
}

static void checkConvertedAccumulators(INA228::INA228& dev, FakeBus& bus,
                                        uint16_t observed, uint16_t live) {
  const bool energyValid = (observed & cmd::DIAG_ENERGYOF) == 0;
  const bool chargeValid = (observed & cmd::DIAG_CHARGEOF) == 0;
  clearReadHistory(bus);
  double energy = -1.0;
  double charge = -2.0;
  const Status es = dev.readEnergy(energy);
  TEST_ASSERT_EQUAL_UINT32(1 + energyValid, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.readHistory[0]);
  if (energyValid) TEST_ASSERT_EQUAL_HEX8(cmd::REG_ENERGY, bus.readHistory[1]);
  TEST_ASSERT_TRUE(es.is(energyValid ? Err::OK : Err::ACCUMULATION_OVERFLOW));
  TEST_ASSERT_TRUE(energyValid ? energy > 0.0 : energy == -1.0);
  if (!energyValid) TEST_ASSERT_BITS_HIGH(cmd::DIAG_ENERGYOF, es.detail);

  clearReadHistory(bus);
  const Status cs = dev.readCharge(charge);
  TEST_ASSERT_EQUAL_UINT32(1 + chargeValid, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.readHistory[0]);
  if (chargeValid) TEST_ASSERT_EQUAL_HEX8(cmd::REG_CHARGE, bus.readHistory[1]);
  TEST_ASSERT_TRUE(cs.is(chargeValid ? Err::OK : Err::ACCUMULATION_OVERFLOW));
  TEST_ASSERT_TRUE(chargeValid ? charge > 0.0 : charge == -2.0);
  if (!chargeValid) TEST_ASSERT_BITS_HIGH(cmd::DIAG_CHARGEOF, cs.detail);

  clearReadHistory(bus);
  Measurement m{};
  TEST_ASSERT_TRUE(dev.readMeasurement(m).ok());
  TEST_ASSERT_EQUAL_UINT32(6 + energyValid + chargeValid, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.readHistory[0]);
  TEST_ASSERT_EQUAL(energyValid, wasRegisterRead(bus, cmd::REG_ENERGY));
  TEST_ASSERT_EQUAL(chargeValid, wasRegisterRead(bus, cmd::REG_CHARGE));
  TEST_ASSERT_TRUE(m.currentA > 0.0f && m.powerW > 0.0f);
  TEST_ASSERT_TRUE(m.diagAlertValid);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | live, m.diagAlertRaw);
  TEST_ASSERT_EQUAL((live & cmd::DIAG_ENERGYOF) != 0, m.energyOverflow);
  TEST_ASSERT_EQUAL((live & cmd::DIAG_CHARGEOF) != 0, m.chargeOverflow);
  TEST_ASSERT_EQUAL(energyValid, m.energyValid);
  TEST_ASSERT_EQUAL(chargeValid, m.chargeValid);
  if (energyValid) TEST_ASSERT_TRUE(m.energyJ == energy);
  if (chargeValid) TEST_ASSERT_TRUE(m.chargeC == charge);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | live, bus.diagAlrt);
}

static void checkRawAccumulators(INA228::INA228& dev, FakeBus& bus,
                                  uint16_t observed, uint16_t live) {
  clearReadHistory(bus);
  RawSample raw{};
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  TEST_ASSERT_EQUAL_UINT32(8, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_DIAG_ALRT, bus.readHistory[5]);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_ENERGY, bus.readHistory[6]);
  TEST_ASSERT_EQUAL_HEX8(cmd::REG_CHARGE, bus.readHistory[7]);
  TEST_ASSERT_EQUAL_UINT64(50, raw.energy);
  TEST_ASSERT_EQUAL_INT64(40, raw.charge);
  TEST_ASSERT_TRUE(raw.diagAlertValid);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | live, raw.diagAlertRaw);
  TEST_ASSERT_EQUAL((live & cmd::DIAG_ENERGYOF) != 0, raw.energyOverflow);
  TEST_ASSERT_EQUAL((live & cmd::DIAG_CHARGEOF) != 0, raw.chargeOverflow);
  TEST_ASSERT_EQUAL((observed & cmd::DIAG_ENERGYOF) == 0, raw.energyValid);
  TEST_ASSERT_EQUAL((observed & cmd::DIAG_CHARGEOF) == 0, raw.chargeValid);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, bus.diagAlrt);
}

void test_measurement_reports_live_overflow_before_first_accumulator_reset() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeCooperativeConfig(bus)).ok());
  confirmContinuous(dev, bus);
  loadPositiveMeasurementRegisters(bus);
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF;
  clearReadHistory(bus);
  Measurement m{};
  TEST_ASSERT_TRUE(dev.readMeasurement(m).ok());
  TEST_ASSERT_EQUAL_UINT32(6, bus.readHistoryCount);
  TEST_ASSERT_FALSE(wasRegisterRead(bus, cmd::REG_ENERGY));
  TEST_ASSERT_FALSE(wasRegisterRead(bus, cmd::REG_CHARGE));
  TEST_ASSERT_TRUE(m.currentA > 0.0f && m.powerW > 0.0f);
  TEST_ASSERT_TRUE(m.diagAlertValid);
  TEST_ASSERT_EQUAL_HEX16(bus.diagAlrt, m.diagAlertRaw);
  TEST_ASSERT_TRUE(m.energyOverflow && m.chargeOverflow);
  TEST_ASSERT_FALSE(m.energyValid);
  TEST_ASSERT_FALSE(m.chargeValid);
}

void test_accumulator_overflow_survives_raw_reads_in_either_order() {
  static constexpr uint16_t flags[] = {
      0, cmd::DIAG_ENERGYOF, cmd::DIAG_CHARGEOF,
      cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF};
  for (uint16_t observed : flags) {
    for (int convertedFirst = 0; convertedFirst <= 1; ++convertedFirst) {
      FakeBus bus;
      INA228::INA228 dev;
      beginAccumulatorEpoch(dev, bus);
      confirmContinuous(dev, bus);
      bus.diagAlrt = cmd::DIAG_MEMSTAT | observed;
      const uint32_t successes = dev.totalSuccess();
      const uint32_t reads = bus.readCalls;
      const uint32_t writes = bus.writeCalls;
      if (convertedFirst) checkConvertedAccumulators(dev, bus, observed, observed);

      checkRawAccumulators(dev, bus, observed, observed);
      checkConvertedAccumulators(dev, bus, observed, 0);
      checkRawAccumulators(dev, bus, observed, 0);
      TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
      TEST_ASSERT_EQUAL_UINT32(bus.readCalls - reads, dev.totalSuccess() - successes);
      TEST_ASSERT_EQUAL_UINT32(0, dev.totalFailures());
    }
  }
}

void test_accumulator_overflow_is_independent_of_acknowledgement_and_history() {
  FakeBus bus;
  INA228::INA228 dev;
  beginAccumulatorEpoch(dev, bus);
  confirmContinuous(dev, bus);
  TEST_ASSERT_TRUE(dev.acknowledgeDiagnosticEvents(cmd::DIAG_CNVRF).ok());
  RawSample raw{};
  bus.diagAlrt |= cmd::DIAG_ENERGYOF;
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  bus.diagAlrt |= cmd::DIAG_CHARGEOF;
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  TEST_ASSERT_TRUE(!raw.energyValid && !raw.chargeValid);
  TEST_ASSERT_TRUE(!raw.energyOverflow && raw.chargeOverflow);

  const uint32_t before = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.acknowledgeDiagnosticEvents(cmd::DIAG_ENERGYOF).ok());
  DiagAlertSnapshot snapshot{};
  DiagnosticEvents events{};
  TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | cmd::DIAG_CHARGEOF, snapshot.raw);
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_CHARGEOF, events.stickyEvents);
  TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
  checkConvertedAccumulators(dev, bus, cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF, 0);

  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startAccumulatorReset(1, id).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_EQUAL_UINT16(2, result.job.transfersCompleted);
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_CHARGEOF, events.stickyEvents);
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  TEST_ASSERT_TRUE(raw.energyValid && raw.chargeValid);
  TEST_ASSERT_TRUE(raw.energy == 0 && raw.charge == 0);

  // The same event is still sticky, but this wrap belongs to a new epoch.
  bus.diagAlrt |= cmd::DIAG_CHARGEOF;
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  double charge = -1.0;
  TEST_ASSERT_TRUE(dev.readCharge(charge).is(Err::ACCUMULATION_OVERFLOW));
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  TEST_ASSERT_TRUE(dev.readCharge(charge).ok());
  TEST_ASSERT_TRUE(charge == 0.0);
}

void test_accumulator_overflow_captured_during_configuration_verification() {
  FakeBus bus;
  INA228::INA228 dev;
  beginAccumulatorEpoch(dev, bus);
  confirmContinuous(dev, bus);
  bus.diagAlrt |= cmd::DIAG_ENERGYOF;
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(1, id).ok());
  // The job reads DIAG_ALRT once after identity and once during readback.
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
  DiagnosticEvents events{};
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | cmd::DIAG_ENERGYOF, events.latestRaw);
  bus.diagAlrt |= cmd::DIAG_CHARGEOF;
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_EQUAL_UINT16(8, result.job.transfersCompleted);
  uint64_t value = 0;
  clearReadHistory(bus);
  TEST_ASSERT_TRUE(dev.readRegister40(cmd::REG_ENERGY, value).ok());
  TEST_ASSERT_EQUAL_UINT32(1, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT | cmd::DIAG_CHARGEOF, bus.diagAlrt);
  TEST_ASSERT_TRUE(dev.readRegister40(cmd::REG_CHARGE, value).ok());
  TEST_ASSERT_EQUAL_UINT32(2, bus.readHistoryCount);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, bus.diagAlrt);
  // Verifying again with clear live bits must not restore either total.
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(2, id).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  checkConvertedAccumulators(dev, bus, cmd::DIAG_ENERGYOF | cmd::DIAG_CHARGEOF, 0);
}

void test_accumulator_overflow_survives_destructive_transfer_failure() {
  FakeBus bus;
  INA228::INA228 dev;
  beginAccumulatorEpoch(dev, bus);
  confirmContinuous(dev, bus);
  bus.diagAlrt |= cmd::DIAG_ENERGYOF;
  bus.consumeThenFailReadReg = cmd::REG_ENERGY;
  bus.consumeThenFailReadMatch = bus.readMatchCount[cmd::REG_ENERGY] + 1;
  bus.readError = Status::Error(Err::I2C_TIMEOUT, "energy timeout", 123);
  RawSample raw = sentinelRawSample();
  const Status st = dev.readRawSample(raw);
  TEST_ASSERT_TRUE(st.is(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_INT32(123, st.detail);
  assertSentinelRawSample(raw);
  TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, bus.diagAlrt);
  TEST_ASSERT_EQUAL_UINT32(1, dev.totalFailures());
  checkConvertedAccumulators(dev, bus, cmd::DIAG_ENERGYOF, 0);
}

void test_accumulator_overflow_preserves_transport_math_and_mode_precedence() {
  FakeBus bus;
  INA228::INA228 dev;
  beginAccumulatorEpoch(dev, bus, Mode::CONT_SHUNT);
  bus.diagAlrt |= cmd::DIAG_ENERGYOF;
  RawSample raw{};
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  TEST_ASSERT_TRUE(!raw.energyValid && raw.chargeValid);
  double value = -1.0;
  const uint32_t reads = bus.readCalls;
  TEST_ASSERT_TRUE(dev.readEnergy(value).is(Err::ACCUMULATION_INVALID));
  TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  TEST_ASSERT_TRUE(dev.readCharge(value).ok());
  TEST_ASSERT_TRUE(value > 0.0);

  bus.diagAlrt |= cmd::DIAG_CHARGEOF;
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  clearReadHistory(bus);
  queueNthReadFailure(bus, cmd::REG_DIAG_ALRT, 1);
  value = -1.0;
  TEST_ASSERT_TRUE(dev.readCharge(value).is(Err::I2C_ERROR));
  TEST_ASSERT_TRUE(dev.readCharge(value).is(Err::ACCUMULATION_OVERFLOW));
  bus.diagAlrt |= cmd::DIAG_MATHOF | cmd::DIAG_CHARGEOF;
  TEST_ASSERT_TRUE(dev.readCharge(value).is(Err::MATH_OVERFLOW));
  TEST_ASSERT_TRUE(value == -1.0);
  TEST_ASSERT_FALSE(wasRegisterRead(bus, cmd::REG_CHARGE));
}

void test_stuck_accumulator_reset_preserves_wrap_evidence_and_requires_resync() {
  FakeBus bus;
  INA228::INA228 dev;
  beginAccumulatorEpoch(dev, bus);
  bus.diagAlrt |= cmd::DIAG_ENERGYOF;
  double energy = -1.0;
  TEST_ASSERT_TRUE(dev.readEnergy(energy).is(Err::ACCUMULATION_OVERFLOW));

  bus.autoClearAccumulatorReset = false;
  const uint32_t before = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.resetAccumulators().is(Err::CONFIG_MISMATCH));
  TEST_ASSERT_EQUAL_UINT32(before + 2, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::RESYNC_REQUIRED);
  DiagAlertSnapshot snapshot{};
  TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
  TEST_ASSERT_BITS_HIGH(cmd::DIAG_ENERGYOF, snapshot.raw);
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_TRUE(dev.readEnergy(energy).is(Err::ACCUMULATION_INVALID));
  TEST_ASSERT_TRUE(energy == -1.0);
}

void test_accumulator_overflow_reset_timeout_requires_recovery_and_new_epoch() {
  FakeBus bus;
  INA228::INA228 dev;
  beginAccumulatorEpoch(dev, bus);
  bus.diagAlrt |= cmd::DIAG_ENERGYOF;
  RawSample raw{};
  TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startAccumulatorReset(1, id).ok());
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
  TEST_ASSERT_TRUE(dev.timeoutJob().is(Err::OPERATION_TIMEOUT));
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_TRUE(result.job.effect == JobEffect::PARTIAL);
  TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::RESYNC_REQUIRED);
  TEST_ASSERT_TRUE(dev.recover().ok());
  double energy = -1.0;
  const uint32_t reads = bus.readCalls;
  TEST_ASSERT_TRUE(dev.readEnergy(energy).is(Err::ACCUMULATION_INVALID));
  TEST_ASSERT_EQUAL_UINT32(reads, bus.readCalls);
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  TEST_ASSERT_TRUE(dev.readEnergy(energy).ok());
  TEST_ASSERT_TRUE(energy == 0.0);
}

void test_accumulator_epoch_requires_verified_reset_after_each_generation() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  dev.tick(bus.nowMs);

  double energy = -1.0;
  const uint32_t beforeInvalidRead = bus.readCalls;
  Status st = dev.readEnergy(energy);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::ACCUMULATION_INVALID),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(beforeInvalidRead, bus.readCalls);

  uint32_t resetId = 0;
  TEST_ASSERT_TRUE(dev.startAccumulatorReset(0xACC0u, resetId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult resetResult{};
  TEST_ASSERT_TRUE(dev.takeJobResult(resetId, resetResult).ok());
  TEST_ASSERT_EQUAL_UINT16(2u, resetResult.job.transfersCompleted);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                          static_cast<uint8_t>(resetResult.job.effect));

  bus.reg40[cmd::REG_ENERGY] = 100;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  dev.tick(bus.nowMs);
  TEST_ASSERT_TRUE(dev.readEnergy(energy).ok());
  TEST_ASSERT_TRUE(energy > 0.0);

  uint32_t reinitializeId = 0;
  TEST_ASSERT_TRUE(dev.startReinitialize(0xBEEFu, reinitializeId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(reinitializeId, result).ok());
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
  dev.tick(bus.nowMs);
  const uint32_t beforeSecondInvalidRead = bus.readCalls;
  st = dev.readEnergy(energy);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::ACCUMULATION_INVALID),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(beforeSecondInvalidRead, bus.readCalls);
}

void test_accumulator_reset_clears_obsolete_snapshot_evidence() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());

  constexpr uint16_t ACCUMULATOR_EVIDENCE =
      cmd::DIAG_CNVRF | cmd::DIAG_ENERGYOF |
      cmd::DIAG_CHARGEOF | cmd::DIAG_MATHOF;
  constexpr uint16_t RETAINED_EVIDENCE = cmd::DIAG_MEMSTAT | cmd::DIAG_BUSOL;
  bus.diagAlrt = RETAINED_EVIDENCE | ACCUMULATOR_EVIDENCE;
  uint16_t raw = 0;
  TEST_ASSERT_TRUE(dev.readDiagAlertRaw(raw).ok());
  TEST_ASSERT_EQUAL_HEX16(RETAINED_EVIDENCE | ACCUMULATOR_EVIDENCE, raw);

  DiagAlertSnapshot snapshot{};
  TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
  TEST_ASSERT_EQUAL_HEX16(ACCUMULATOR_EVIDENCE,
                          snapshot.raw & ACCUMULATOR_EVIDENCE);
  TEST_ASSERT_EQUAL_HEX16(RETAINED_EVIDENCE,
                          snapshot.raw & RETAINED_EVIDENCE);
  TEST_ASSERT_TRUE(snapshot.valid);
  const uint32_t capturedMs = snapshot.capturedMs;
  DiagnosticEvents events{};
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(ACCUMULATOR_EVIDENCE,
                          events.stickyEvents & ACCUMULATOR_EVIDENCE);

  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
  TEST_ASSERT_EQUAL_HEX16(0U, snapshot.raw & ACCUMULATOR_EVIDENCE);
  TEST_ASSERT_EQUAL_HEX16(RETAINED_EVIDENCE,
                          snapshot.raw & RETAINED_EVIDENCE);
  TEST_ASSERT_TRUE(snapshot.valid);
  TEST_ASSERT_EQUAL_UINT32(capturedMs, snapshot.capturedMs);
  TEST_ASSERT_TRUE(snapshot.diag.memstat);
  TEST_ASSERT_TRUE(snapshot.diag.busOL);
  TEST_ASSERT_TRUE(dev.getDiagnosticEvents(events).ok());
  TEST_ASSERT_EQUAL_HEX16(ACCUMULATOR_EVIDENCE,
                          events.stickyEvents & ACCUMULATOR_EVIDENCE);
}

void test_accumulator_reset_cancel_and_ambiguous_write_require_resync() {
  {
    FakeBus bus;
    bus.autoClearAccumulatorReset = true;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startAccumulatorReset(1, operationId).ok());
    TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
    const uint32_t before = bus.readCalls + bus.writeCalls;
    TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
    TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::PARTIAL),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }

  {
    FakeBus bus;
    bus.autoClearAccumulatorReset = true;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    resetWriteTracking(bus);
    bus.applyThenFailWriteReg = cmd::REG_CONFIG;
    bus.applyThenFailWriteMatch = 1;
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startAccumulatorReset(2, operationId).ok());
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_ERROR),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT8(1u, bus.writeMatchCount[cmd::REG_CONFIG]);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::INDETERMINATE),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }
}

void test_reset_and_accumulator_failure_injection_cover_every_transfer_stage() {
  struct FailureCase {
    TransferKind kind;
    uint8_t reg;
    uint8_t occurrence;
    JobEffect effect;
  };
  const FailureCase resetCases[] = {
      {TransferKind::WRITE, cmd::REG_CONFIG, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE_READ, cmd::REG_CONFIG, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_MANUFACTURER_ID, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_DEVICE_ID, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_DIAG_ALRT, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE, cmd::REG_ADC_CONFIG, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE, cmd::REG_CONFIG, 2, JobEffect::INDETERMINATE},
      {TransferKind::WRITE, cmd::REG_DIAG_ALRT, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE, cmd::REG_SHUNT_TEMPCO, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE, cmd::REG_SHUNT_CAL, 1, JobEffect::INDETERMINATE},
      {TransferKind::WRITE, cmd::REG_ADC_CONFIG, 2, JobEffect::INDETERMINATE},
      {TransferKind::WRITE_READ, cmd::REG_CONFIG, 2, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_ADC_CONFIG, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_SHUNT_CAL, 1, JobEffect::PARTIAL},
      {TransferKind::WRITE_READ, cmd::REG_DIAG_ALRT, 2, JobEffect::INDETERMINATE},
      {TransferKind::WRITE_READ, cmd::REG_SHUNT_TEMPCO, 1, JobEffect::PARTIAL},
  };

  for (size_t index = 0;
       index < sizeof(resetCases) / sizeof(resetCases[0]); ++index) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);
    const FailureCase& c = resetCases[index];
    if (c.kind == TransferKind::WRITE) {
      queueNthWriteFailure(bus, c.reg, c.occurrence);
    } else {
      queueNthReadFailure(bus, c.reg, c.occurrence);
    }
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startReset(static_cast<uint32_t>(0xC100u + index),
                                    operationId).ok());
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT32(index + 1u, bus.transferHistoryCount);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.effect),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    TEST_ASSERT_FALSE(dev.isInitialized());
  }

  for (uint8_t stage = 0; stage < 2; ++stage) {
    FakeBus bus;
    bus.autoClearAccumulatorReset = true;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);
    if (stage == 0) {
      queueNthWriteFailure(bus, cmd::REG_CONFIG, 1);
    } else {
      queueNthReadFailure(bus, cmd::REG_CONFIG, 1);
    }
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startAccumulatorReset(0xCA00u + stage,
                                                operationId).ok());
    const Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_TRUE(st.is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT32(stage + 1u, bus.transferHistoryCount);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    const JobEffect expected = stage == 0 ? JobEffect::INDETERMINATE
                                          : JobEffect::PARTIAL;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }
}

void test_reset_job_wait_and_zero_budget_are_wrap_safe_and_bus_silent() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);
  clearTransferHistory(bus);
  clearReadHistory(bus);
  resetWriteTracking(bus);

  bus.nowMs = std::numeric_limits<uint32_t>::max();
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startReset(0x5151u, operationId).ok());
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(1u, bus.transferHistoryCount);
  const uint32_t beforeWait = bus.readCalls + bus.writeCalls;
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 0).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeWait, bus.readCalls + bus.writeCalls);
  bus.nowMs = 0;
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 0).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeWait, bus.readCalls + bus.writeCalls);
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  TEST_ASSERT_EQUAL_UINT32(16u, bus.transferHistoryCount);
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_EQUAL_UINT16(16u, result.job.transfersCompleted);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                          static_cast<uint8_t>(result.job.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                          static_cast<uint8_t>(dev.hardwareState()));
}

void test_reset_wait_origin_is_post_write_with_and_without_hook() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);

    bus.nowMs = 2000U;
    bus.successfulWriteDurationReg = cmd::REG_CONFIG;
    bus.successfulWriteDurationMatch = 1U;
    bus.advanceNowMsOnWrite = 3U;
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startReset(0x3601U, operationId).ok());
    TEST_ASSERT_TRUE(dev.pollJob(2000U, 1U).inProgress());
    const uint32_t postWriteMs = bus.nowMs;
    TEST_ASSERT_EQUAL_UINT32(2003U, postWriteMs);
    const uint32_t beforeWait = bus.readCalls + bus.writeCalls;
    TEST_ASSERT_TRUE(dev.pollJob(postWriteMs, 1U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(beforeWait, bus.readCalls + bus.writeCalls);
    TEST_ASSERT_TRUE(dev.pollJob(postWriteMs + 1U, 1U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(beforeWait + 1U, bus.readCalls + bus.writeCalls);
    bus.nowMs = postWriteMs + 1U;
    TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
    TEST_ASSERT_EQUAL_UINT32(16U, bus.transferHistoryCount);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT16(16U, result.job.transfersCompleted);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                            static_cast<uint8_t>(result.job.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeCooperativeConfig(bus);
    cfg.nowMs = nullptr;
    cfg.timeUser = nullptr;
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);

    bus.nowMs = 3000U;
    bus.successfulWriteDurationReg = cmd::REG_CONFIG;
    bus.successfulWriteDurationMatch = 1U;
    bus.advanceNowMsOnWrite = 3U;
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startReset(0x3602U, operationId).ok());
    TEST_ASSERT_TRUE(dev.pollJob(3000U, 8U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(3003U, bus.nowMs);
    TEST_ASSERT_EQUAL_UINT32(1U, bus.transferHistoryCount);
    const uint32_t beforeAnchor = bus.readCalls + bus.writeCalls;
    const uint32_t anchorMs = std::numeric_limits<uint32_t>::max();
    TEST_ASSERT_TRUE(dev.pollJob(anchorMs, 0U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(beforeAnchor, bus.readCalls + bus.writeCalls);
    TEST_ASSERT_TRUE(dev.pollJob(anchorMs, 8U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(beforeAnchor, bus.readCalls + bus.writeCalls);
    TEST_ASSERT_TRUE(dev.pollJob(0U, 1U).inProgress());
    TEST_ASSERT_EQUAL_UINT32(beforeAnchor + 1U, bus.readCalls + bus.writeCalls);
    bus.nowMs = 0U;
    TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
    TEST_ASSERT_EQUAL_UINT32(16U, bus.transferHistoryCount);
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT16(16U, result.job.transfersCompleted);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::CONFIRMED),
                            static_cast<uint8_t>(result.job.effect));
  }
}

void test_revision_policy_and_declared_alert_defaults_are_verified() {
  {
    FakeBus bus;
    bus.deviceId = 0x2282;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInitialize(1, operationId).ok());
    Status st = pollCooperativeToTerminal(dev, bus);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::UNSUPPORTED_REVISION),
                            static_cast<uint8_t>(st.code));
    JobResult result{};
    TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobEffect::NONE),
                            static_cast<uint8_t>(result.job.effect));
  }

  {
    FakeBus bus;
    bus.deviceId = 0x2282;
    bus.diagAlrt = cmd::DIAG_CONFIG_MASK | cmd::DIAG_MEMSTAT;
    INA228::INA228 dev;
    Config cfg = makeCooperativeConfig(bus);
    cfg.supportedRevisionMask = static_cast<uint16_t>(1U << 2);
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());
    (void)initializeCooperativeDevice(dev, bus);
    DeviceIdentity identity{};
    TEST_ASSERT_TRUE(dev.getDeviceIdentity(identity).ok());
    TEST_ASSERT_EQUAL_UINT8(2u, identity.revision);
    TEST_ASSERT_EQUAL_HEX16(0u, bus.reg16[cmd::REG_DIAG_ALRT]);
    TEST_ASSERT_EQUAL_HEX16(cmd::DIAG_MEMSTAT, bus.diagAlrt);
  }
}

void test_retained_configuration_setters_preserve_success_and_failure_contracts() {
  {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeCooperativeConfig(bus);
    cfg.calibration.maxCurrentMilliAmps = 1000;
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);

    TEST_ASSERT_TRUE(dev.setVbusConvTime(ConvTime::US_50).ok());
    TEST_ASSERT_TRUE(dev.setVshuntConvTime(ConvTime::US_84).ok());
    TEST_ASSERT_TRUE(dev.setTempConvTime(ConvTime::US_150).ok());
    TEST_ASSERT_TRUE(dev.setAveraging(Averaging::AVG_4).ok());
    TEST_ASSERT_EQUAL_UINT32(4u, bus.transferHistoryCount);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConvTime::US_50),
                            static_cast<uint8_t>(dev.getConfig().vbusConvTime));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConvTime::US_84),
                            static_cast<uint8_t>(dev.getConfig().vshuntConvTime));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ConvTime::US_150),
                            static_cast<uint8_t>(dev.getConfig().vtempConvTime));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Averaging::AVG_4),
                            static_cast<uint8_t>(dev.getConfig().averaging));

    TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AdcRange::MV_40_96),
                            static_cast<uint8_t>(dev.getConfig().adcRange));
    CalibrationPlan plan{};
    TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
    TEST_ASSERT_EQUAL_HEX16(0x199Au, plan.shuntCal);
    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_FALSE(settings.hardwareDirty);
    TEST_ASSERT_TRUE(settings.thresholdsDirty);

    const uint32_t beforeInvalid = bus.readCalls + bus.writeCalls;
    TEST_ASSERT_TRUE(dev.setAveraging(static_cast<Averaging>(0xFF))
                         .is(Err::INVALID_PARAM));
    TEST_ASSERT_EQUAL_UINT32(beforeInvalid, bus.readCalls + bus.writeCalls);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);
    queueNthWriteFailure(bus, cmd::REG_ADC_CONFIG, 1);
    TEST_ASSERT_TRUE(dev.setAveraging(Averaging::AVG_4).is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Averaging::AVG_1),
                            static_cast<uint8_t>(dev.getConfig().averaging));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.hardwareDirty);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeCooperativeConfig(bus);
    cfg.calibration.maxCurrentMilliAmps = 1000;
    TEST_ASSERT_TRUE(dev.bind(cfg).ok());
    (void)initializeCooperativeDevice(dev, bus);
    const uint16_t oldConfig = bus.reg16[cmd::REG_CONFIG];
    clearTransferHistory(bus);
    clearReadHistory(bus);
    resetWriteTracking(bus);
    queueNthWriteFailure(bus, cmd::REG_SHUNT_CAL, 1);
    TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT32(3u, bus.transferHistoryCount);
    TEST_ASSERT_EQUAL_HEX16(oldConfig, bus.reg16[cmd::REG_CONFIG]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AdcRange::MV_163_84),
                            static_cast<uint8_t>(dev.getConfig().adcRange));
    double energy = -1.0;
    TEST_ASSERT_TRUE(dev.readEnergy(energy).is(Err::HARDWARE_STATE_UNKNOWN));
    TEST_ASSERT_EQUAL_UINT32(3u, bus.transferHistoryCount);
    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.hardwareDirty);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::RESYNC_REQUIRED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }
}

void test_retained_reset_and_replay_wrappers_are_bounded_or_restricted() {
  {
    FakeBus bus;
    bus.autoClearAccumulatorReset = true;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    const uint32_t beforeSoftReset = bus.readCalls + bus.writeCalls;
    TEST_ASSERT_TRUE(dev.softReset().is(Err::INVALID_CONFIG));
    TEST_ASSERT_EQUAL_UINT32(beforeSoftReset, bus.readCalls + bus.writeCalls);

    TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
    TEST_ASSERT_EQUAL_UINT32(2u, bus.transferHistoryCount);
    bus.reg40[cmd::REG_ENERGY] = 100;
    bus.diagAlrt = cmd::DIAG_MEMSTAT;
    double energy = 0.0;
    TEST_ASSERT_TRUE(dev.readEnergy(energy).ok());
    TEST_ASSERT_TRUE(energy > 0.0);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    TEST_ASSERT_TRUE(dev.startApplyCalibration().ok());
    Status st{Err::IN_PROGRESS, 0, "replay pending"};
    for (uint8_t poll = 0; poll < 20 && st.inProgress(); ++poll) {
      st = dev.pollApplyCalibration(bus.nowMs, 1);
    }
    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_EQUAL_UINT32(14u, bus.transferHistoryCount);
    JobSnapshot snapshot{};
    TEST_ASSERT_TRUE(dev.getJobState(snapshot).ok());
    TEST_ASSERT_FALSE(snapshot.resultAvailable);
  }

  {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);
    clearTransferHistory(bus);
    TEST_ASSERT_TRUE(dev.startResetJob().ok());
    Status st{Err::IN_PROGRESS, 0, "reset pending"};
    for (uint8_t poll = 0; poll < 30 && st.inProgress(); ++poll) {
      const uint32_t before = bus.readCalls + bus.writeCalls;
      st = dev.pollResetJob(bus.nowMs, 1);
      if (st.inProgress() && bus.readCalls + bus.writeCalls == before) {
        ++bus.nowMs;
      }
    }
    TEST_ASSERT_TRUE(st.ok());
    TEST_ASSERT_EQUAL_UINT32(16u, bus.transferHistoryCount);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(HardwareState::SYNCHRONIZED),
                            static_cast<uint8_t>(dev.hardwareState()));
  }
}

void test_verified_reinitialization_clears_failure_streak_after_invalidation() {
  for (HealthPolicy policy : {HealthPolicy::PASSIVE, HealthPolicy::LATCH_OFFLINE}) {
    for (uint8_t path = 0; path < 3; ++path) {
      FakeBus bus;
      INA228::INA228 dev;
      Config cfg = makeCooperativeConfig(bus);
      cfg.healthPolicy = policy;
      cfg.offlineThreshold = 3;
      TEST_ASSERT_TRUE(dev.bind(cfg).ok());
      (void)initializeCooperativeDevice(dev, bus);
      float value = 0.0f;
      bus.readError = Status::Error(Err::I2C_ERROR, "observed transport failure", -27);
      bus.readErrorRemaining = 3;
      for (uint8_t attempt = 0; attempt < 3; ++attempt) {
        TEST_ASSERT_TRUE(dev.readBusVoltage(value).is(Err::I2C_ERROR));
      }
      TEST_ASSERT_EQUAL_UINT8(3, dev.consecutiveFailures());
      const uint32_t failures = dev.totalFailures();
      const uint32_t errorMs = dev.lastErrorMs();
      TEST_ASSERT_TRUE(dev.invalidateHardwareState(Status::Ok()).ok());
      // A failed recovery must not erase the existing error streak/history.
      bus.readErrorRemaining = 1;
      TEST_ASSERT_TRUE(dev.recover().is(Err::I2C_ERROR));
      TEST_ASSERT_EQUAL_UINT8(3, dev.consecutiveFailures());
      TEST_ASSERT_EQUAL_UINT32(failures, dev.totalFailures());
      uint32_t id = 0;
      if (path == 0) {
        TEST_ASSERT_TRUE(dev.recover().ok());
      } else {
        TEST_ASSERT_TRUE((path == 1 ? dev.startInitialize(42, id)
                                  : dev.startReinitialize(42, id)).ok());
        TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
        JobResult result{};
        TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
      }
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                              static_cast<uint8_t>(dev.state()));
      TEST_ASSERT_EQUAL_UINT8(0, dev.consecutiveFailures());
      TEST_ASSERT_EQUAL_UINT32(failures, dev.totalFailures());
      TEST_ASSERT_EQUAL_UINT32(errorMs, dev.lastErrorMs());
      TEST_ASSERT_EQUAL_INT32(-27, dev.lastError().detail);
      // A new failure starts a new streak; legacy latch must not re-trip early.
      bus.readErrorRemaining = 1;
      TEST_ASSERT_TRUE(dev.readBusVoltage(value).is(Err::I2C_ERROR));
      TEST_ASSERT_EQUAL_UINT8(1, dev.consecutiveFailures());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                              static_cast<uint8_t>(dev.state()));
      TEST_ASSERT_TRUE(dev.readBusVoltage(value).ok());
    }
  }
}

void test_latched_offline_policy_remains_explicit_legacy_opt_in() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.healthPolicy = HealthPolicy::LATCH_OFFLINE;
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  (void)initializeCooperativeDevice(dev, bus);

  bus.readError = Status::Error(Err::I2C_TIMEOUT, "forced timeout", -9);
  bus.readErrorRemaining = 1;
  float value = 0.0f;
  TEST_ASSERT_TRUE(dev.readBusVoltage(value).is(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::OFFLINE),
                          static_cast<uint8_t>(dev.state()));
  const uint32_t beforeBlocked = bus.readCalls;
  TEST_ASSERT_TRUE(dev.readBusVoltage(value).is(Err::BUSY));
  TEST_ASSERT_EQUAL_UINT32(beforeBlocked, bus.readCalls);
  TEST_ASSERT_TRUE(dev.recover().ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
  TEST_ASSERT_TRUE(dev.readBusVoltage(value).ok());
}

void test_passive_health_never_suppresses_owner_requested_transport() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeCooperativeConfig(bus);
  cfg.offlineThreshold = 1;
  cfg.healthPolicy = HealthPolicy::PASSIVE;
  TEST_ASSERT_TRUE(dev.bind(cfg).ok());
  (void)initializeCooperativeDevice(dev, bus);

  bus.readError = Status::Error(Err::I2C_TIMEOUT, "forced timeout", -9);
  bus.readErrorRemaining = 3;
  for (uint8_t attempt = 0; attempt < 3; ++attempt) {
    float value = 123.0f;
    const Status st = dev.readBusVoltage(value);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(st.code));
  }
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::DEGRADED),
                          static_cast<uint8_t>(dev.state()));
  const uint32_t beforeRecoveryRead = bus.readCalls;
  float value = -1.0f;
  TEST_ASSERT_TRUE(dev.readBusVoltage(value).ok());
  TEST_ASSERT_EQUAL_UINT32(beforeRecoveryRead + 1u, bus.readCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(DriverState::READY),
                          static_cast<uint8_t>(dev.state()));
}

// ===========================================================================
// Regression: wait origins newer than the caller timestamp
// ===========================================================================

// A blocking write can cross a millisecond boundary, so the hook-sampled wait
// origin can be newer than the timestamp the caller sampled before pollJob().
// The gate must treat that as "not elapsed" instead of underflowing.
void test_wait_origin_newer_than_caller_timestamp_does_not_skip_wait() {
  const uint32_t advanceMs[] = {0u, 1u, 5u};
  for (size_t index = 0; index < 3; ++index) {
    FakeBus bus;
    INA228::INA228 dev;
    TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
    (void)initializeCooperativeDevice(dev, bus);

    // Make every write advance the fake clock, then hold the caller's
    // timestamp at the pre-write value for the whole poll.
    bus.successfulWriteDurationReg = cmd::REG_ADC_CONFIG;
    bus.successfulWriteDurationMatch =
        static_cast<uint8_t>(bus.writeMatchCount[cmd::REG_ADC_CONFIG] + 1u);
    bus.advanceNowMsOnWrite = advanceMs[index];

    uint32_t operationId = 0;
    TEST_ASSERT_TRUE(dev.startInstantaneousSample(9u, operationId).ok());
    const uint32_t callerNowMs = bus.nowMs;
    const Status st = dev.pollJob(callerNowMs, 20u);
    TEST_ASSERT_TRUE(st.inProgress());

    JobSnapshot snapshot{};
    TEST_ASSERT_TRUE(dev.getJobState(snapshot).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(JobState::ACTIVE),
                            static_cast<uint8_t>(snapshot.state));
    // Verify/verify/trigger only; the conversion wait must still be pending.
    TEST_ASSERT_EQUAL_UINT16(3u, snapshot.transfersCompleted);
    TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
    JobResult drained{};
    (void)dev.takeJobResult(operationId, drained);
  }
}

// ===========================================================================
// Regression: reset side effects the owner cannot see any other way
// ===========================================================================

void test_reset_marks_thresholds_dirty_and_reports_full_dirty_register_set() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);

  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_FALSE(settings.thresholdsDirty);

  // A successful reset reverts SOVL/SUVL/BOVL/BUVL/TEMP_LIMIT/PWR_LIMIT to
  // datasheet defaults, and the driver never replays them.
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startReset(11u, operationId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.thresholdsDirty);

  // A reset that fails after the reset write must report every register the
  // reset restored, not just CONFIG.
  FakeBus failing;
  INA228::INA228 failedDev;
  TEST_ASSERT_TRUE(failedDev.bind(makeCooperativeConfig(failing)).ok());
  (void)initializeCooperativeDevice(failedDev, failing);
  failing.nthReadFailureRegs[0] = cmd::REG_CONFIG;
  failing.nthReadFailureMatches[0] =
      static_cast<uint8_t>(failing.readMatchCount[cmd::REG_CONFIG] + 1u);
  failing.nthReadFailureStatus[0] =
      Status::Error(Err::I2C_TIMEOUT, "forced reset verify failure", -7);
  failing.nthReadFailureCount = 1;

  uint32_t failedOperationId = 0;
  TEST_ASSERT_TRUE(failedDev.startReset(12u, failedOperationId).ok());
  TEST_ASSERT_FALSE(pollCooperativeToTerminal(failedDev, failing).ok());
  JobResult failedResult{};
  TEST_ASSERT_TRUE(
      failedDev.takeJobResult(failedOperationId, failedResult).ok());

  SettingsSnapshot failedSettings{};
  TEST_ASSERT_TRUE(failedDev.getSettings(failedSettings).ok());
  TEST_ASSERT_TRUE(failedSettings.hardwareDirty);
  const uint8_t resetRegisters[] = {
      cmd::REG_CONFIG,     cmd::REG_ADC_CONFIG, cmd::REG_SHUNT_CAL,
      cmd::REG_SHUNT_TEMPCO, cmd::REG_DIAG_ALRT, cmd::REG_SOVL,
      cmd::REG_SUVL,       cmd::REG_BOVL,       cmd::REG_BUVL,
      cmd::REG_TEMP_LIMIT, cmd::REG_PWR_LIMIT};
  for (size_t i = 0; i < sizeof(resetRegisters) / sizeof(resetRegisters[0]); ++i) {
    TEST_ASSERT_TRUE((failedSettings.dirtyRegisterMask &
                      (uint64_t{1} << resetRegisters[i])) != 0);
  }

  // Even when the reset write itself returns an error, the device may have
  // applied it. Mark the threshold advisory before issuing the write.
  FakeBus ambiguous;
  INA228::INA228 ambiguousDev;
  TEST_ASSERT_TRUE(ambiguousDev.bind(makeCooperativeConfig(ambiguous)).ok());
  (void)initializeCooperativeDevice(ambiguousDev, ambiguous);
  ambiguous.applyThenFailWriteReg = cmd::REG_CONFIG;
  ambiguous.applyThenFailWriteMatch =
      static_cast<uint8_t>(ambiguous.writeMatchCount[cmd::REG_CONFIG] + 1U);
  uint32_t ambiguousOperationId = 0;
  TEST_ASSERT_TRUE(ambiguousDev.startReset(13U, ambiguousOperationId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(ambiguousDev, ambiguous)
                       .is(Err::I2C_ERROR));
  JobResult ambiguousResult{};
  TEST_ASSERT_TRUE(ambiguousDev.takeJobResult(
      ambiguousOperationId, ambiguousResult).ok());
  SettingsSnapshot ambiguousSettings{};
  TEST_ASSERT_TRUE(ambiguousDev.getSettings(ambiguousSettings).ok());
  TEST_ASSERT_TRUE(ambiguousSettings.thresholdsDirty);
}

// ===========================================================================
// Regression: invalidation preserves evidence; bind() clears advisories
// ===========================================================================

void test_invalidate_preserves_dirty_evidence_and_bind_clears_advisories() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  (void)initializeCooperativeDevice(dev, bus);

  bus.writeError = Status::Error(Err::I2C_ERROR,
                                 "forced threshold write error", -98);
  queueWriteFailure(bus, cmd::REG_SOVL);
  TEST_ASSERT_TRUE(dev.setShuntOvervoltageThreshold(0.010f).is(Err::I2C_ERROR));

  bus.writeFailureRegs[0] = cmd::REG_SHUNT_TEMPCO;
  bus.writeFailureCount = 1;
  TEST_ASSERT_FALSE(dev.setShuntTempCoeff(1234u).ok());
  bus.writeFailureCount = 0;

  SettingsSnapshot before{};
  TEST_ASSERT_TRUE(dev.getSettings(before).ok());
  TEST_ASSERT_TRUE(before.hardwareDirty);
  TEST_ASSERT_TRUE(before.thresholdsDirty);
  TEST_ASSERT_TRUE((before.dirtyRegisterMask &
                    (uint64_t{1} << cmd::REG_SHUNT_TEMPCO)) != 0);
  const Err firstCause = before.hardwareDirtyCause.code;
  const int32_t firstDetail = before.hardwareDirtyCause.detail;

  bus.readError = Status::Error(Err::I2C_TIMEOUT, "later job failure", -99);
  queueNthReadFailure(bus, cmd::REG_MANUFACTURER_ID,
                      static_cast<uint8_t>(bus.readMatchCount[
                          cmd::REG_MANUFACTURER_ID] + 1U));
  uint32_t operationId = 0;
  TEST_ASSERT_TRUE(dev.startReinitialize(0x9911U, operationId).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(Err::I2C_TIMEOUT));
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(operationId, result).ok());
  SettingsSnapshot afterJobFailure{};
  TEST_ASSERT_TRUE(dev.getSettings(afterJobFailure).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(firstCause),
                          static_cast<uint8_t>(afterJobFailure.hardwareDirtyCause.code));
  TEST_ASSERT_EQUAL_INT32(firstDetail, afterJobFailure.hardwareDirtyCause.detail);

  // Owner invalidation makes hardware less trusted; it must not erase which
  // registers are suspect, nor rewrite the first recorded cause.
  TEST_ASSERT_TRUE(dev.invalidateHardwareState(
      Status::Error(Err::HARDWARE_STATE_UNKNOWN, "owner invalidation")).ok());
  SettingsSnapshot after{};
  TEST_ASSERT_TRUE(dev.getSettings(after).ok());
  TEST_ASSERT_TRUE(after.hardwareDirty);
  TEST_ASSERT_EQUAL_UINT64(before.dirtyRegisterMask, after.dirtyRegisterMask);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(firstCause),
                          static_cast<uint8_t>(after.hardwareDirtyCause.code));

  // A fresh binding starts from a clean advisory state.
  dev.invalidateHardwareState(Status::Ok());
  TEST_ASSERT_TRUE(dev.bind(makeCooperativeConfig(bus)).ok());
  SettingsSnapshot rebound{};
  TEST_ASSERT_TRUE(dev.getSettings(rebound).ok());
  TEST_ASSERT_FALSE(rebound.thresholdsDirty);
  TEST_ASSERT_EQUAL_UINT64(0u, rebound.dirtyRegisterMask);
}

// ===========================================================================
// Regression: uncalibrated ADC range change keeps the plan coherent
// ===========================================================================

// SLYS021A Tables 7-9 through 7-11 and Equations 2-5.
static Config makeScaleConfig(FakeBus& bus) {
  bus.clearDiagOnRead = true;
  Config cfg = makeConfig(bus);
  cfg.shuntResistanceOhm = 0.010f;
  cfg.maxExpectedCurrentA = 2.0f;
  return cfg;
}

static void checkStalePowerAndSamples(INA228::INA228& dev) {
  float power = -1.0f;
  TEST_ASSERT_TRUE(dev.readPower(power).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, power);
  IntegerSample integer{};
  integer.powerMilliwatts = 17;
  TEST_ASSERT_TRUE(dev.readIntegerSample(integer).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_UINT32(17, integer.powerMilliwatts);
  Measurement measurement{};
  measurement.currentA = 19.0f;
  TEST_ASSERT_TRUE(dev.readMeasurement(measurement).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(19.0f, measurement.currentA);
}

static void confirmTrigger(INA228::INA228& dev, FakeBus& bus, Mode mode) {
  TEST_ASSERT_TRUE(dev.triggerConversion(mode).inProgress());
  bus.nowMs += 4;
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  bool ready = false;
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
  TEST_ASSERT_TRUE(ready);
}

// SLYS021A Tables 7-9 to 7-13 and Equations 2-5. At 10 mV on 10 mOhm
// and 1 V on the bus, SHUNT_CAL=500 gives 262144 current and 81920 power counts.
static void loadWideConversion(FakeBus& bus) {
  bus.reg24[cmd::REG_VSHUNT] = 0x07D000U;
  bus.reg24[cmd::REG_VBUS] = 0x014000U;
  bus.reg16[cmd::REG_DIETEMP] = 0x0C80;
  bus.reg24[cmd::REG_CURRENT] = 0x400000U;
  bus.reg24[cmd::REG_POWER] = 81920U;
}

template <typename Output, typename Check>
static void checkOfflineScaledRead(Status (INA228::INA228::*read)(Output&),
                                   Output sentinel, Check checkValue) {
  for (HealthPolicy policy : {HealthPolicy::LATCH_OFFLINE, HealthPolicy::PASSIVE}) {
    for (Mode mode : {Mode::SHUTDOWN, Mode::TRIG_BUS, Mode::CONT_BUS, Mode::CONT_ALL}) {
      if (policy == HealthPolicy::PASSIVE && mode != Mode::SHUTDOWN) continue;
      FakeBus bus;
      INA228::INA228 dev;
      Config cfg = makeScaleConfig(bus);
      cfg.healthPolicy = policy;
      cfg.offlineThreshold = 1;
      cfg.mode = mode == Mode::TRIG_BUS ? Mode::SHUTDOWN : mode;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      // An idle bus-only one-shot leaves every shunt-dependent scale stale.
      if (mode == Mode::TRIG_BUS) confirmTrigger(dev, bus, mode);
      bus.readErrorRemaining = 1;
      float voltage = 0;
      TEST_ASSERT_TRUE(dev.readBusVoltage(voltage).is(Err::I2C_ERROR));
      const uint32_t before = bus.readCalls + bus.writeCalls;
      Output out = sentinel;
      unsigned char saved[sizeof(out)];
      std::memcpy(saved, &out, sizeof(out));
      const Status st = (dev.*read)(out);
      if (policy == HealthPolicy::LATCH_OFFLINE) {
        TEST_ASSERT_TRUE(dev.state() == DriverState::OFFLINE);
        TEST_ASSERT_TRUE(st.is(Err::BUSY));
        TEST_ASSERT_EQUAL_STRING("Driver is offline; call recover()", st.msg);
      } else {
        TEST_ASSERT_TRUE(dev.state() == DriverState::DEGRADED);
        TEST_ASSERT_TRUE(st.is(Err::MEASUREMENT_NOT_READY));
      }
      TEST_ASSERT_EQUAL_UINT32(before, bus.readCalls + bus.writeCalls);
      TEST_ASSERT_EQUAL_MEMORY(saved, &out, sizeof(out));

      TEST_ASSERT_TRUE(dev.recover().ok());
      TEST_ASSERT_TRUE((dev.*read)(out).is(Err::MEASUREMENT_NOT_READY));
      TEST_ASSERT_EQUAL_MEMORY(saved, &out, sizeof(out));
      loadWideConversion(bus);
      if (mode == Mode::CONT_ALL) confirmContinuous(dev, bus);
      else confirmTrigger(dev, bus, Mode::TRIG_ALL);
      TEST_ASSERT_TRUE((dev.*read)(out).ok());
      checkValue(out);
    }
  }
}

void test_offline_precedes_stale_shunt_voltage() {
  checkOfflineScaledRead(&INA228::INA228::readShuntVoltage, -1.0f,
                         [](float v) { TEST_ASSERT_EQUAL_FLOAT(0.010f, v); });
}

void test_offline_precedes_stale_current() {
  checkOfflineScaledRead(&INA228::INA228::readCurrent, -1.0f,
                         [](float v) { TEST_ASSERT_EQUAL_FLOAT(1.0f, v); });
}

void test_offline_precedes_stale_power() {
  checkOfflineScaledRead(&INA228::INA228::readPower, -1.0f,
                         [](float v) { TEST_ASSERT_EQUAL_FLOAT(1.0f, v); });
}

void test_offline_precedes_stale_measurement() {
  checkOfflineScaledRead(&INA228::INA228::readMeasurement, Measurement{1, 2, 3, 4, 5},
                         [](const Measurement& m) {
    TEST_ASSERT_EQUAL_FLOAT(0.010f, m.shuntVoltageV);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, m.currentA);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, m.powerW);
  });
}

void test_offline_precedes_stale_integer_sample() {
  checkOfflineScaledRead(&INA228::INA228::readIntegerSample, IntegerSample{1, 2, 3, 4, 5},
                         [](const IntegerSample& m) {
    TEST_ASSERT_EQUAL_INT32(10000, m.shuntMicrovolts);
    TEST_ASSERT_EQUAL_INT32(1000, m.currentMilliamps);
    TEST_ASSERT_EQUAL_UINT32(1000, m.powerMilliwatts);
  });
}

// SLYS021A 7.4.2 and Tables 7-5 to 7-7. The same inputs with reset SHUNT_CAL.
static void loadDefaultConversion(FakeBus& bus) {
  bus.reg16[cmd::REG_CONFIG] = 0;
  bus.reg16[cmd::REG_ADC_CONFIG] = 0xFB68;
  bus.reg16[cmd::REG_SHUNT_CAL] = 0x1000;
  loadWideConversion(bus);
  bus.reg24[cmd::REG_CURRENT] = 0x07D000U;
  bus.reg24[cmd::REG_POWER] = 10000U;
  bus.diagAlrt = cmd::DIAG_MEMSTAT | cmd::DIAG_CNVRF;
}

static void checkReplayPending(INA228::INA228& dev, FakeBus& bus, bool zero = false) {
  clearTransferHistory(bus);
  float value = -1.0f;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, value);
  TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, value);
  TEST_ASSERT_TRUE(dev.readPower(value).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, value);
  IntegerSample integer{1, 2, 3, 4, 5, true, 6};
  Measurement measurement{1, 2, 3, 4, 5, 6, 7, true, true, true, true, true, true, 8};
  unsigned char savedInteger[sizeof(integer)];
  unsigned char savedMeasurement[sizeof(measurement)];
  std::memcpy(savedInteger, &integer, sizeof(integer));
  TEST_ASSERT_TRUE(dev.readIntegerSample(integer).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_MEMORY(savedInteger, &integer, sizeof(integer));
  std::memcpy(savedMeasurement, &measurement, sizeof(measurement));
  TEST_ASSERT_TRUE(dev.readMeasurement(measurement).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_MEMORY(savedMeasurement, &measurement, sizeof(measurement));
  for (size_t i = 0; i < bus.transferHistoryCount; ++i) {
    TEST_ASSERT_TRUE(bus.transferHistory[i].kind == TransferKind::WRITE_READ);
    TEST_ASSERT_EQUAL_UINT8(cmd::REG_DIAG_ALRT, bus.transferHistory[i].reg);
  }
  TEST_ASSERT_TRUE(dev.readBusVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(zero ? 0.0f : 1.0f, value);
  TEST_ASSERT_TRUE(dev.readTemperature(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(zero ? 0.0f : 25.0f, value);
}

static void checkReplayConversion(INA228::INA228& dev, FakeBus& bus, const Config& cfg) {
  const bool narrow = cfg.adcRange == AdcRange::MV_40_96;
  const bool doubledLsb = cfg.maxExpectedCurrentA == 4.0f;
  TEST_ASSERT_EQUAL_UINT16(narrow ? 2000 : doubledLsb ? 1000 : 500,
                           bus.reg16[cmd::REG_SHUNT_CAL]);
  loadWideConversion(bus);
  if (narrow) bus.reg24[cmd::REG_VSHUNT] = 0x1F4000U;
  if (doubledLsb) {
    bus.reg24[cmd::REG_CURRENT] = 0x200000U;
    bus.reg24[cmd::REG_POWER] = 40960U;
  }
  confirmTrigger(dev, bus, Mode::TRIG_ALL);
  float value = 0;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.010f, value);
  TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, value);
  TEST_ASSERT_TRUE(dev.readPower(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, value);
  IntegerSample integer{};
  TEST_ASSERT_TRUE(dev.readIntegerSample(integer).ok());
  TEST_ASSERT_EQUAL_INT32(10000, integer.shuntMicrovolts);
  TEST_ASSERT_EQUAL_INT32(1000, integer.currentMilliamps);
  TEST_ASSERT_EQUAL_UINT32(1000, integer.powerMilliwatts);
  Measurement measurement{};
  TEST_ASSERT_TRUE(dev.readMeasurement(measurement).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.010f, measurement.shuntVoltageV);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, measurement.currentA);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, measurement.powerW);
}

void test_shutdown_replay_rejects_retained_counts_across_sessions() {
  enum class Session { BEGIN, BIND, SECOND_DRIVER };
  enum class Scale { NARROW, CALIBRATION, UNCHANGED };
  for (Session session : {Session::BEGIN, Session::BIND, Session::SECOND_DRIVER}) {
    for (Scale scale : {Scale::NARROW, Scale::CALIBRATION, Scale::UNCHANGED}) {
      FakeBus bus;
      INA228::INA228 first, second;
      Config cfg = makeScaleConfig(bus);
      cfg.mode = Mode::SHUTDOWN;
      TEST_ASSERT_TRUE(first.begin(cfg).ok());
      checkReplayConversion(first, bus, cfg);
      TEST_ASSERT_TRUE(first.setMode(Mode::SHUTDOWN).ok());
      if (scale == Scale::NARROW) cfg.adcRange = AdcRange::MV_40_96;
      if (scale == Scale::CALIBRATION) cfg.maxExpectedCurrentA = 4.0f;
      INA228::INA228& dev = session == Session::SECOND_DRIVER ? second : first;
      clearTransferHistory(bus);
      if (session == Session::BIND) {
        TEST_ASSERT_TRUE(dev.bind(cfg).ok());
        initializeCooperativeDevice(dev, bus);
      } else {
        first.end();
        TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      }
      TEST_ASSERT_EQUAL_UINT32(14, bus.transferHistoryCount);
      TEST_ASSERT_EQUAL_HEX32(0x07D000U, bus.reg24[cmd::REG_VSHUNT]);
      checkReplayPending(dev, bus);
      checkReplayConversion(dev, bus, cfg);
    }
  }
}

void test_power_on_and_recovery_reject_default_counts() {
  enum class Start { ZERO, DEFAULT_CONVERSION, LOST_CONFIG, RAW_RESET };
  for (Start start : {Start::ZERO, Start::DEFAULT_CONVERSION, Start::LOST_CONFIG,
                      Start::RAW_RESET}) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeScaleConfig(bus);
    cfg.mode = Mode::SHUTDOWN;
    cfg.adcRange = AdcRange::MV_40_96;
    if (start == Start::ZERO || start == Start::DEFAULT_CONVERSION) {
      bus.reg16[cmd::REG_ADC_CONFIG] = 0xFB68;
      bus.reg16[cmd::REG_SHUNT_CAL] = 0x1000;
      if (start == Start::DEFAULT_CONVERSION) loadDefaultConversion(bus);
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    } else {
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      checkReplayConversion(dev, bus, cfg);
      TEST_ASSERT_TRUE(dev.setMode(Mode::SHUTDOWN).ok());
      if (start == Start::RAW_RESET) {
        TEST_ASSERT_TRUE(dev.writeRegister16(cmd::REG_CONFIG, 0x8000).ok());
        TEST_ASSERT_EQUAL_HEX16(0xFB68, bus.reg16[cmd::REG_ADC_CONFIG]);
      }
      bus.nowMs += 10;
      loadDefaultConversion(bus);
      clearTransferHistory(bus);
      TEST_ASSERT_TRUE(dev.recover().ok());
    }
    TEST_ASSERT_EQUAL_UINT32(14, bus.transferHistoryCount);
    checkReplayPending(dev, bus, start == Start::ZERO);
    checkReplayConversion(dev, bus, cfg);
  }
}

void test_each_continuous_read_confirms_first_conversion_without_polling() {
  for (bool clock : {false, true}) {
    auto check = [clock](auto read, auto& out, auto checkValue) {
      FakeBus bus;
      INA228::INA228 dev;
      Config cfg = makeScaleConfig(bus);
      cfg.adcRange = AdcRange::MV_40_96;
      if (!clock) cfg.nowMs = nullptr;
      for (bool recover : {false, true}) {
        out = {};
        loadDefaultConversion(bus);
        TEST_ASSERT_TRUE((recover ? dev.recover() : dev.begin(cfg)).ok());
        clearReadHistory(bus);
        for (int attempt = 0; attempt < 3; ++attempt) {
          ++bus.nowMs;
          TEST_ASSERT_TRUE((dev.*read)(out).is(Err::MEASUREMENT_NOT_READY));
        }
        TEST_ASSERT_EQUAL_UINT32(3, bus.readHistoryCount);
        TEST_ASSERT_EQUAL_UINT8(3, bus.readMatchCount[cmd::REG_DIAG_ALRT]);
        ++bus.nowMs;
        loadWideConversion(bus);
        bus.reg24[cmd::REG_VSHUNT] = 0x1F4000U;
        bus.diagAlrt |= cmd::DIAG_CNVRF;
        TEST_ASSERT_TRUE((dev.*read)(out).ok());
        checkValue(out);
        TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
      }
    };
    float value = 0;
    check(&INA228::INA228::readCurrent, value, [](float v) { TEST_ASSERT_EQUAL_FLOAT(1.0f, v); });
    check(&INA228::INA228::readShuntVoltage, value, [](float v) { TEST_ASSERT_EQUAL_FLOAT(0.010f, v); });
    check(&INA228::INA228::readPower, value, [](float v) { TEST_ASSERT_EQUAL_FLOAT(1.0f, v); });
    Measurement measurement{};
    check(&INA228::INA228::readMeasurement, measurement, [](const Measurement& m) {
      TEST_ASSERT_EQUAL_FLOAT(0.010f, m.shuntVoltageV);
      TEST_ASSERT_EQUAL_FLOAT(1.0f, m.currentA);
      TEST_ASSERT_EQUAL_FLOAT(1.0f, m.powerW);
    });
    IntegerSample integer{};
    check(&INA228::INA228::readIntegerSample, integer, [](const IntegerSample& m) {
      TEST_ASSERT_EQUAL_INT32(10000, m.shuntMicrovolts);
      TEST_ASSERT_EQUAL_INT32(1000, m.currentMilliamps);
      TEST_ASSERT_EQUAL_UINT32(1000, m.powerMilliwatts);
    });
  }
}

// SLYS021A 7.3.4. Shutdown writes do not clear a pending conversion flag.
void test_pre_shutdown_cnvrf_cannot_confirm_replay() {
  for (Mode mode : {Mode::CONT_ALL, Mode::SHUTDOWN}) {
    for (bool arrivesAgain : {false, true}) {
      FakeBus bus;
      INA228::INA228 dev;
      Config cfg = makeScaleConfig(bus);
      cfg.mode = mode;
      cfg.adcRange = AdcRange::MV_40_96;
      loadDefaultConversion(bus);
      TEST_ASSERT_TRUE(dev.bind(cfg).ok());
      uint32_t id = 0;
      TEST_ASSERT_TRUE(dev.startInitialize(1, id).ok());
      TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
      TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
      if (arrivesAgain) bus.diagAlrt |= cmd::DIAG_CNVRF;
      TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
      TEST_ASSERT_EQUAL(arrivesAgain, (bus.diagAlrt & cmd::DIAG_CNVRF) != 0);
      TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
      JobResult result{};
      TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
      TEST_ASSERT_EQUAL_UINT16(14, result.job.transfersCompleted);
      TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
      checkReplayPending(dev, bus);
      checkReplayConversion(dev, bus, cfg);
    }
  }
}

void test_interrupted_replay_requires_conversion_after_recovery() {
  const uint8_t writes[] = {cmd::REG_ADC_CONFIG, cmd::REG_CONFIG, cmd::REG_DIAG_ALRT,
                            cmd::REG_SHUNT_TEMPCO, cmd::REG_SHUNT_CAL, cmd::REG_ADC_CONFIG};
  for (unsigned index = 0; index <= 6; ++index) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeScaleConfig(bus);
    cfg.mode = Mode::SHUTDOWN;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    checkReplayConversion(dev, bus, cfg);
    TEST_ASSERT_TRUE(dev.setMode(Mode::SHUTDOWN).ok());
    resetWriteTracking(bus);
    if (index < 6) {
      queueNthWriteFailure(bus, writes[index], index == 5 ? 2 : 1);
      TEST_ASSERT_TRUE(dev.recover().is(Err::I2C_ERROR));
      TEST_ASSERT_EQUAL_UINT32(index + 1, bus.writeAttemptCount);
    } else {
      uint32_t id = 0;
      TEST_ASSERT_TRUE(dev.startReinitialize(1, id).ok());
      TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 6).inProgress());
      TEST_ASSERT_EQUAL_UINT32(3, bus.writeAttemptCount);
      TEST_ASSERT_TRUE(dev.cancelJob().is(Err::CANCELLED));
      JobResult result{};
      TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
      TEST_ASSERT_TRUE(result.job.state == JobState::CANCELLED);
    }
    TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::RESYNC_REQUIRED);
    TEST_ASSERT_TRUE(dev.recover().ok());
    checkReplayPending(dev, bus);
    checkReplayConversion(dev, bus, cfg);
  }
}

void test_first_sample_stays_stale_and_shunt_trigger_leaves_power_pending() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeScaleConfig(bus);
  cfg.mode = Mode::SHUTDOWN;
  cfg.adcRange = AdcRange::MV_40_96;
  loadWideConversion(bus);
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  RawSample held{};
  TEST_ASSERT_TRUE(dev.readRawSample(held).ok());
  TEST_ASSERT_TRUE(held.scaleStale);
  TEST_ASSERT_EQUAL_INT32(32000, held.vshunt);
  bus.reg24[cmd::REG_VSHUNT] = 0x1F4000U;
  confirmTrigger(dev, bus, Mode::TRIG_SHUNT);
  float value = 0;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.010f, value);
  TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, value);
  checkStalePowerAndSamples(dev);
  checkReplayConversion(dev, bus, cfg);
  IntegerSample out{};
  out.shuntMicrovolts = -1;
  TEST_ASSERT_TRUE(dev.convertRawSample(held, out).is(Err::STALE_RESULT));
  TEST_ASSERT_EQUAL_INT32(-1, out.shuntMicrovolts);
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(2, id).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_TRUE(dev.readIntegerSample(out).ok());
  TEST_ASSERT_EQUAL_INT32(10000, out.shuntMicrovolts);
}

// SLYS021A Table 7-9. 32000 counts represent 10 mV only in the wide range.
void test_saved_scalar_and_job_samples_expire_across_sessions() {
  for (bool endFirst : {false, true}) {
    for (bool calibrationOnly : {false, true}) {
      FakeBus bus;
      bus.autoClearAccumulatorReset = true;
      INA228::INA228 dev;
      Config cfg = makeScaleConfig(bus);
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      confirmContinuous(dev, bus);
      bus.reg24[cmd::REG_VSHUNT] = 0x07D000U;
      bus.reg24[cmd::REG_CURRENT] = 0x400000U;
      RawSample scalar{};
      TEST_ASSERT_TRUE(dev.readRawSample(scalar).ok());
      IntegerSample out{};
      TEST_ASSERT_TRUE(dev.convertRawSample(scalar, out).ok());
      TEST_ASSERT_EQUAL_INT32(10000, out.shuntMicrovolts);
      TEST_ASSERT_EQUAL_INT32(1000, out.currentMilliamps);

      uint32_t id = 0;
      TEST_ASSERT_TRUE(dev.startInstantaneousSample(1, id).ok());
      TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
      bus.nowMs += 4;
      bus.diagAlrt |= cmd::DIAG_CNVRF;
      TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
      JobResult result{};
      TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
      TEST_ASSERT_TRUE(result.hasInstantaneousSample);
      TEST_ASSERT_EQUAL_INT32(10000, result.instantaneousSample.values.shuntMicrovolts);
      const RawSample& job = result.instantaneousSample.raw;
      const RawSample* saved[] = {&scalar, &job};
      TEST_ASSERT_EQUAL_UINT32(1, scalar.configurationGeneration);
      TEST_ASSERT_EQUAL_UINT32(1, job.configurationGeneration);

      if (calibrationOnly) {
        cfg.maxExpectedCurrentA = 1.0f;
      } else {
        cfg.adcRange = AdcRange::MV_40_96;
        TEST_ASSERT_TRUE(dev.setAdcRange(cfg.adcRange).ok());
        bus.reg24[cmd::REG_VSHUNT] = 0x1F4000U;
        bus.nowMs += 4;
        bus.diagAlrt |= cmd::DIAG_CNVRF;
        bool ready = false;
        TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
        TEST_ASSERT_TRUE(ready);
        TEST_ASSERT_TRUE(dev.readIntegerSample(out).ok());
        TEST_ASSERT_EQUAL_INT32(10000, out.shuntMicrovolts);
      }
      TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
      if (endFirst) dev.end();
      else TEST_ASSERT_TRUE(dev.bind(cfg).ok());
      out.shuntMicrovolts = -1;
      for (const RawSample* held : saved) {
        TEST_ASSERT_TRUE(dev.convertRawSample(*held, out).is(Err::NOT_INITIALIZED));
        TEST_ASSERT_EQUAL_INT32(-1, out.shuntMicrovolts);
      }
      if (endFirst) {
        TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      } else {
        (void)initializeCooperativeDevice(dev, bus);
      }
      confirmContinuous(dev, bus);
      for (const RawSample* held : saved) {
        TEST_ASSERT_TRUE(dev.convertRawSample(*held, out).is(Err::STALE_RESULT));
        TEST_ASSERT_EQUAL_INT32(-1, out.shuntMicrovolts);
      }
      JobSnapshot snapshot{};
      TEST_ASSERT_TRUE(dev.getJobState(snapshot).ok());
      TEST_ASSERT_EQUAL_UINT32(calibrationOnly ? 1 : 2, snapshot.startConfigurationGeneration);
      TEST_ASSERT_EQUAL_UINT32(calibrationOnly ? 2 : 3, snapshot.configurationGeneration);
      double total = 0;
      TEST_ASSERT_TRUE(dev.readEnergy(total).is(Err::ACCUMULATION_INVALID));
      TEST_ASSERT_TRUE(dev.readCharge(total).is(Err::ACCUMULATION_INVALID));
      bus.reg24[cmd::REG_VSHUNT] = calibrationOnly ? 0x03E800U : 0x1F4000U;
      bus.nowMs += 4;
      bus.diagAlrt |= cmd::DIAG_CNVRF;
      RawSample fresh{};
      TEST_ASSERT_TRUE(dev.readRawSample(fresh).ok());
      TEST_ASSERT_TRUE(dev.convertRawSample(fresh, out).ok());
      TEST_ASSERT_EQUAL_INT32(calibrationOnly ? 5000 : 10000, out.shuntMicrovolts);
      TEST_ASSERT_EQUAL_INT32(calibrationOnly ? 500 : 1000, out.currentMilliamps);
    }
  }
}

static void captureValidSample(INA228::INA228& dev, FakeBus& bus, RawSample& held) {
  TEST_ASSERT_TRUE(dev.begin(makeScaleConfig(bus)).ok());
  loadWideConversion(bus);
  confirmContinuous(dev, bus);
  TEST_ASSERT_TRUE(dev.readRawSample(held).ok());
  TEST_ASSERT_FALSE(held.scaleStale);
  TEST_ASSERT_NOT_EQUAL(0, held.configurationGeneration);
  IntegerSample out{};
  TEST_ASSERT_TRUE(dev.convertRawSample(held, out).ok());
  TEST_ASSERT_EQUAL_INT32(10000, out.shuntMicrovolts);
  TEST_ASSERT_EQUAL_UINT32(1000, out.busMillivolts);
  TEST_ASSERT_EQUAL_INT32(1000, out.currentMilliamps);
  TEST_ASSERT_EQUAL_UINT32(1000, out.powerMilliwatts);
}

static void checkExpiredSample(INA228::INA228& dev, FakeBus& bus, const RawSample& held,
                               bool doubledLsb) {
  // Replacement counts for 5 mV on 10 mOhm and a 2 V bus.
  bus.reg24[cmd::REG_VSHUNT] = 0x03E800U;
  bus.reg24[cmd::REG_VBUS] = 0x028000U;
  bus.reg24[cmd::REG_CURRENT] = doubledLsb ? 0x100000U : 0x200000U;
  bus.reg24[cmd::REG_POWER] = doubledLsb ? 40960U : 81920U;
  confirmContinuous(dev, bus);
  IntegerSample out{1, 2, 3, 4, 5, true, 6};
  unsigned char saved[sizeof(out)];
  std::memcpy(saved, &out, sizeof(out));
  TEST_ASSERT_TRUE(dev.convertRawSample(held, out).is(Err::STALE_RESULT));
  TEST_ASSERT_EQUAL_MEMORY(saved, &out, sizeof(out));
  RawSample fresh{};
  TEST_ASSERT_TRUE(dev.readRawSample(fresh).ok());
  TEST_ASSERT_FALSE(fresh.scaleStale);
  TEST_ASSERT_EQUAL_UINT32(held.configurationGeneration + 1, fresh.configurationGeneration);
  TEST_ASSERT_TRUE(dev.convertRawSample(fresh, out).ok());
  TEST_ASSERT_EQUAL_INT32(5000, out.shuntMicrovolts);
  TEST_ASSERT_EQUAL_UINT32(2000, out.busMillivolts);
  TEST_ASSERT_EQUAL_INT32(500, out.currentMilliamps);
  TEST_ASSERT_EQUAL_UINT32(1000, out.powerMilliwatts);
}

void test_saved_sample_expires_on_changed_calibration() {
  FakeBus bus;
  INA228::INA228 dev;
  RawSample held{};
  captureValidSample(dev, bus, held);
  TEST_ASSERT_TRUE(dev.setCalibration(0.010f, 4.0f).ok());
  checkExpiredSample(dev, bus, held, true);
}

void test_saved_sample_expires_on_software_reset() {
  FakeBus bus;
  INA228::INA228 dev;
  RawSample held{};
  captureValidSample(dev, bus, held);
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startReset(1, id).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_TRUE(result.job.status.ok());
  checkExpiredSample(dev, bus, held, false);
}

void test_saved_sample_expires_on_recovery() {
  FakeBus bus;
  INA228::INA228 dev;
  RawSample held{};
  captureValidSample(dev, bus, held);
  TEST_ASSERT_TRUE(dev.recover().ok());
  checkExpiredSample(dev, bus, held, false);
}

// SLYS021A sections 7.3.4 and 7.4.2, Tables 7-5 through 7-7.
static void checkResetWithDefaultConversion(Mode mode, bool narrow, bool failWrite) {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeScaleConfig(bus);
  if (narrow) cfg.adcRange = AdcRange::MV_40_96;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmTrigger(dev, bus, Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(dev.setMode(mode).ok());
  IntegerSample integer{};
  TEST_ASSERT_TRUE(dev.readIntegerSample(integer).ok());

  resetWriteTracking(bus);
  if (failWrite) {
    bus.applyThenFailWriteReg = cmd::REG_CONFIG;
    bus.applyThenFailWriteMatch = 1;
    bus.writeError = Status::Error(Err::I2C_TIMEOUT, "reset timeout");
  }
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startReset(2, id).ok());
  const Status written = dev.pollJob(bus.nowMs, 1);
  TEST_ASSERT_TRUE(failWrite ? written.is(Err::I2C_TIMEOUT) : written.inProgress());
  TEST_ASSERT_EQUAL_HEX16(0x8000, bus.lastWrite16);
  TEST_ASSERT_EQUAL_HEX16(0xFB68, bus.reg16[cmd::REG_ADC_CONFIG]);
  TEST_ASSERT_EQUAL_HEX16(0x1000, bus.reg16[cmd::REG_SHUNT_CAL]);
  // The default continuous conversion can finish before the owner resumes.
  bus.reg24[cmd::REG_VSHUNT] = 0x07D000U;
  bus.reg24[cmd::REG_CURRENT] = 0x400000U;
  bus.reg24[cmd::REG_POWER] = 81920U;
  bus.reg24[cmd::REG_VBUS] = 0x014000U;
  bus.reg16[cmd::REG_DIETEMP] = 0x0C80;
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  bus.nowMs += 10;
  if (!failWrite) TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  if (failWrite) {
    TEST_ASSERT_TRUE(result.job.effect == JobEffect::INDETERMINATE);
    TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::RESYNC_REQUIRED);
    TEST_ASSERT_TRUE(dev.recover().ok());
  }
  TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
  TEST_ASSERT_EQUAL_UINT16(narrow ? 2000 : 500, bus.reg16[cmd::REG_SHUNT_CAL]);
  float value = -1.0f;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, value);
  TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, value);
  checkStalePowerAndSamples(dev);
  TEST_ASSERT_TRUE(dev.readBusVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, value);
  TEST_ASSERT_TRUE(dev.readTemperature(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(25.0f, value);

  bus.reg24[cmd::REG_VSHUNT] = narrow ? 0x0FA000U : 0x03E800U;
  bus.reg24[cmd::REG_CURRENT] = 0x200000U;
  if (mode != Mode::CONT_SHUNT) bus.reg24[cmd::REG_POWER] = 40960U;
  if (mode == Mode::SHUTDOWN) {
    confirmTrigger(dev, bus, Mode::TRIG_ALL);
  } else {
    bool ready = true;
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
    TEST_ASSERT_FALSE(ready);
    bus.nowMs += 4;
    bus.diagAlrt |= cmd::DIAG_CNVRF;
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
    TEST_ASSERT_TRUE(ready);
  }
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.005f, value);
  TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.5f, value);
  if (mode == Mode::CONT_SHUNT) {
    checkStalePowerAndSamples(dev);
    bus.reg24[cmd::REG_POWER] = 40960U;
    confirmTrigger(dev, bus, Mode::TRIG_ALL);
  }
  TEST_ASSERT_TRUE(dev.readPower(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.5f, value);
  TEST_ASSERT_TRUE(dev.readIntegerSample(integer).ok());
  TEST_ASSERT_EQUAL_INT32(5000, integer.shuntMicrovolts);
  TEST_ASSERT_EQUAL_INT32(500, integer.currentMilliamps);
  TEST_ASSERT_EQUAL_UINT32(500, integer.powerMilliwatts);
  Measurement measurement{};
  TEST_ASSERT_TRUE(dev.readMeasurement(measurement).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.005f, measurement.shuntVoltageV);
  TEST_ASSERT_EQUAL_FLOAT(0.5f, measurement.currentA);
  TEST_ASSERT_EQUAL_FLOAT(0.5f, measurement.powerW);
}

void test_reset_requires_new_counts_after_replay() {
  for (bool narrow : {true, false}) {
    for (Mode mode : {Mode::SHUTDOWN, Mode::CONT_ALL, Mode::CONT_SHUNT}) {
      checkResetWithDefaultConversion(mode, narrow, false);
    }
  }
}

void test_applied_reset_timeout_requires_new_counts_after_recovery() {
  checkResetWithDefaultConversion(Mode::SHUTDOWN, true, true);
}

void test_range_change_requires_each_channel_to_be_replaced() {
  for (bool narrow : {true, false}) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeScaleConfig(bus);
    cfg.adcRange = narrow ? AdcRange::MV_163_84 : AdcRange::MV_40_96;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    confirmContinuous(dev, bus);
    bus.reg24[cmd::REG_VSHUNT] = narrow ? 0x07D000U : 0xF83000U;
    bus.reg24[cmd::REG_VBUS] = 0x014000U;
    bus.reg16[cmd::REG_DIETEMP] = 0x0C80;
    float value = 0;
    TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
    TEST_ASSERT_EQUAL_FLOAT(narrow ? 0.010f : -0.0025f, value);
    bus.diagAlrt |= cmd::DIAG_CNVRF;
    TEST_ASSERT_TRUE(dev.setMode(Mode::SHUTDOWN).ok());
    resetWriteTracking(bus);
    TEST_ASSERT_TRUE(dev.setAdcRange(narrow ? AdcRange::MV_40_96 : AdcRange::MV_163_84).ok());
    TEST_ASSERT_EQUAL_UINT8(0, bus.writeMatchCount[cmd::REG_ADC_CONFIG]);
    TEST_ASSERT_BITS_HIGH(cmd::DIAG_CNVRF, bus.diagAlrt);

    for (bool busOnly : {false, true}) {
      if (busOnly) confirmTrigger(dev, bus, Mode::TRIG_BUS);
      value = -9.0f;
      TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
      TEST_ASSERT_EQUAL_FLOAT(-9.0f, value);
      TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
      TEST_ASSERT_EQUAL_FLOAT(-9.0f, value);
      checkStalePowerAndSamples(dev);
      TEST_ASSERT_TRUE(dev.readBusVoltage(value).ok());
      TEST_ASSERT_EQUAL_FLOAT(1.0f, value);
      TEST_ASSERT_TRUE(dev.readTemperature(value).ok());
      TEST_ASSERT_EQUAL_FLOAT(25.0f, value);
      RawSample raw{};
      TEST_ASSERT_TRUE(dev.readRawSample(raw).ok());
      TEST_ASSERT_EQUAL_INT32(narrow ? 32000 : -32000, raw.vshunt);
    }

    bus.reg24[cmd::REG_VSHUNT] = narrow ? 0x0FA000U : 0xFC1800U;
    bus.reg24[cmd::REG_CURRENT] = narrow ? 0x200000U : 0xE00000U;
    confirmTrigger(dev, bus, Mode::TRIG_SHUNT);
    TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
    TEST_ASSERT_EQUAL_FLOAT(narrow ? 0.005f : -0.005f, value);
    TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
    TEST_ASSERT_EQUAL_FLOAT(narrow ? 0.5f : -0.5f, value);
    checkStalePowerAndSamples(dev);

    bus.reg24[cmd::REG_POWER] = 40960U;
    confirmTrigger(dev, bus, Mode::TRIG_ALL);
    TEST_ASSERT_TRUE(dev.readPower(value).ok());
    TEST_ASSERT_EQUAL_FLOAT(0.5f, value);
    IntegerSample integer{};
    TEST_ASSERT_TRUE(dev.readIntegerSample(integer).ok());
    TEST_ASSERT_EQUAL_INT32(narrow ? 5000 : -5000, integer.shuntMicrovolts);
    TEST_ASSERT_EQUAL_UINT32(500, integer.powerMilliwatts);
    Measurement measurement{};
    TEST_ASSERT_TRUE(dev.readMeasurement(measurement).ok());
    TEST_ASSERT_EQUAL_FLOAT(narrow ? 0.5f : -0.5f, measurement.currentA);
  }
}

void test_legacy_calibration_rejects_retained_current_and_power() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeScaleConfig(bus);
  cfg.shuntResistanceOhm = 0.0162f;
  cfg.maxExpectedCurrentA = 10.0f;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  confirmContinuous(dev, bus);
  TEST_ASSERT_EQUAL_UINT16(4050, bus.reg16[cmd::REG_SHUNT_CAL]);
  bus.reg24[cmd::REG_CURRENT] = 0x200000U;
  bus.reg24[cmd::REG_VSHUNT] = 0x1FA400U;
  float value = 0;
  TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(2.5f, value);
  TEST_ASSERT_TRUE(dev.setMode(Mode::SHUTDOWN).ok());
  resetWriteTracking(bus);
  TEST_ASSERT_TRUE(dev.setCalibration(0.0162f, 5.0f).ok());
  TEST_ASSERT_EQUAL_UINT32(1, bus.writeAttemptCount);
  TEST_ASSERT_EQUAL_UINT16(2025, bus.reg16[cmd::REG_SHUNT_CAL]);
  TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(2.5f, value);
  checkStalePowerAndSamples(dev);
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.0405f, value);
  bus.reg24[cmd::REG_CURRENT] = 0x400000U;
  bus.reg24[cmd::REG_POWER] = 81920U;
  confirmTrigger(dev, bus, Mode::TRIG_ALL);
  TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(2.5f, value);
  TEST_ASSERT_TRUE(dev.setMode(Mode::CONT_ALL).ok());
  RawSample held{};
  TEST_ASSERT_TRUE(dev.readRawSample(held).ok());
  resetWriteTracking(bus);
  TEST_ASSERT_TRUE(dev.setCalibration(0.0162f, 5.0f).ok());
  TEST_ASSERT_EQUAL_UINT32(1, bus.writeAttemptCount);
  IntegerSample converted{};
  TEST_ASSERT_TRUE(dev.convertRawSample(held, converted).ok());
  TEST_ASSERT_EQUAL_INT32(2500, converted.currentMilliamps);
  TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(2.5f, value);
  TEST_ASSERT_TRUE(dev.readPower(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(2.5f, value);
}

void test_continuous_range_restart_and_freshness_without_clock() {
  for (bool viaPoll : {true, false}) {
    FakeBus bus;
    bus.autoClearAccumulatorReset = true;
    INA228::INA228 dev;
    Config cfg = makeScaleConfig(bus);
    cfg.nowMs = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    confirmContinuous(dev, bus);
    const uint16_t adc = bus.reg16[cmd::REG_ADC_CONFIG];
    bus.diagAlrt |= cmd::DIAG_CNVRF;
    clearTransferHistory(bus);
    TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
    TEST_ASSERT_EQUAL_UINT32(3, bus.transferHistoryCount);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_CONFIG, bus.transferHistory[0].reg);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_SHUNT_CAL, bus.transferHistory[1].reg);
    TEST_ASSERT_EQUAL_HEX8(cmd::REG_ADC_CONFIG, bus.transferHistory[2].reg);
    TEST_ASSERT_EQUAL_HEX16(adc, bus.lastWrite16);
    TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
    clearReadHistory(bus);
    bool ready = true;
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(0, 1, ready).ok());
    TEST_ASSERT_FALSE(ready);
    float value = -1.0f;
    TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
    TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
    checkStalePowerAndSamples(dev);
    TEST_ASSERT_EQUAL_UINT32(6, bus.readHistoryCount);
    TEST_ASSERT_EQUAL_UINT8(6, bus.readMatchCount[cmd::REG_DIAG_ALRT]);
    TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
    clearReadHistory(bus);
    bus.diagAlrt |= cmd::DIAG_CNVRF;
    if (viaPoll) {
      TEST_ASSERT_TRUE(dev.pollMeasurementReady(0, 1, ready).ok());
      TEST_ASSERT_TRUE(ready);
    }
    TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
    TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(0, 1, ready).ok());
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_EQUAL_UINT32(3, bus.readHistoryCount);
    TEST_ASSERT_EQUAL_UINT8(1, bus.readMatchCount[cmd::REG_DIAG_ALRT]);
    double total = -1;
    TEST_ASSERT_TRUE(dev.readEnergy(total).ok());
    TEST_ASSERT_TRUE(dev.readCharge(total).ok());
    resetWriteTracking(bus);
    TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
    TEST_ASSERT_EQUAL_UINT32(2, bus.writeAttemptCount);
    TEST_ASSERT_TRUE(dev.readPower(value).ok());
  }
}

void test_scale_setters_restart_only_active_shunt_conversions() {
  for (bool range : {false, true}) {
    for (Mode mode : {Mode::TRIG_ALL, Mode::TRIG_BUS, Mode::CONT_BUS, Mode::CONT_SHUNT}) {
      FakeBus bus;
      INA228::INA228 dev;
      TEST_ASSERT_TRUE(dev.begin(makeScaleConfig(bus)).ok());
      confirmContinuous(dev, bus);
      const bool pending = mode == Mode::TRIG_ALL || mode == Mode::TRIG_BUS;
      const bool restart = mode == Mode::TRIG_ALL || mode == Mode::CONT_SHUNT;
      const Status started = dev.setMode(mode);
      TEST_ASSERT_TRUE(pending ? started.inProgress() : started.ok());
      const uint16_t adc = bus.reg16[cmd::REG_ADC_CONFIG];
      // The one-shot finished, but nobody has read CNVRF yet.
      bus.nowMs += mode == Mode::TRIG_ALL ? 4 : 3;
      resetWriteTracking(bus);
      bus.diagAlrt |= cmd::DIAG_CNVRF;
      TEST_ASSERT_TRUE((range ? dev.setAdcRange(AdcRange::MV_40_96)
                              : dev.setCalibration(0.010f, 1.0f)).ok());
      TEST_ASSERT_EQUAL_UINT8(restart ? 1 : 0, bus.writeMatchCount[cmd::REG_ADC_CONFIG]);
      TEST_ASSERT_EQUAL_HEX16(adc, bus.reg16[cmd::REG_ADC_CONFIG]);
      TEST_ASSERT_EQUAL(!restart, (bus.diagAlrt & cmd::DIAG_CNVRF) != 0);
      clearReadHistory(bus);
      bool ready = false;
      TEST_ASSERT_TRUE(dev.pollMeasurementReady(++bus.nowMs, 1, ready).ok());
      TEST_ASSERT_EQUAL(!restart, ready);
      TEST_ASSERT_EQUAL_UINT32(mode == Mode::CONT_SHUNT || mode == Mode::TRIG_BUS,
                               bus.readHistoryCount);
      if (mode == Mode::TRIG_ALL) {
        float current = -1;
        TEST_ASSERT_TRUE(dev.readCurrent(current).is(Err::MEASUREMENT_NOT_READY));
        TEST_ASSERT_EQUAL_FLOAT(-1, current);
      }
      bus.nowMs += 3;
      bus.diagAlrt |= cmd::DIAG_CNVRF;
      TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
      TEST_ASSERT_TRUE(ready);
      float value = 0;
      const Status current = dev.readCurrent(value);
      TEST_ASSERT_TRUE(restart ? current.ok() : current.is(Err::MEASUREMENT_NOT_READY));
      if (mode == Mode::CONT_SHUNT) {
        clearReadHistory(bus);
        TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
        TEST_ASSERT_TRUE(ready);
        TEST_ASSERT_EQUAL_UINT32(0, bus.readHistoryCount);
        checkStalePowerAndSamples(dev);
      }
      if (mode == Mode::TRIG_ALL) {
        // A confirmed trigger stays idle.
        resetWriteTracking(bus);
        TEST_ASSERT_TRUE((range ? dev.setAdcRange(AdcRange::MV_163_84)
                                : dev.setCalibration(0.010f, 2.0f)).ok());
        TEST_ASSERT_EQUAL_UINT8(0, bus.writeMatchCount[cmd::REG_ADC_CONFIG]);
        TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));

        // Change the scale just before the original trigger would finish.
        TEST_ASSERT_TRUE(dev.triggerConversion(mode).inProgress());
        bus.nowMs += 3;
        TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
        resetWriteTracking(bus);
        TEST_ASSERT_TRUE((range ? dev.setAdcRange(AdcRange::MV_40_96)
                                : dev.setCalibration(0.010f, 1.0f)).ok());
        TEST_ASSERT_EQUAL_UINT8(1, bus.writeMatchCount[cmd::REG_ADC_CONFIG]);
        TEST_ASSERT_EQUAL_HEX16(adc, bus.lastWrite16);
        clearReadHistory(bus);
        TEST_ASSERT_TRUE(dev.pollMeasurementReady(++bus.nowMs, 1, ready).ok());
        TEST_ASSERT_FALSE(ready);
        TEST_ASSERT_EQUAL_UINT32(0, bus.readHistoryCount);
        bus.nowMs += 3;
        TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
        TEST_ASSERT_FALSE(ready);
        TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
        bus.diagAlrt |= cmd::DIAG_CNVRF;
        TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
        TEST_ASSERT_TRUE(ready);
        TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
      }
    }
  }
}

// Rewriting SHUNT_CAL ends accumulation even when the scale is unchanged.
void test_identical_calibration_preserves_samples_but_ends_epoch() {
  FakeBus bus;
  bus.autoClearAccumulatorReset = true;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeScaleConfig(bus)).ok());
  confirmContinuous(dev, bus);
  TEST_ASSERT_TRUE(dev.resetAccumulators().ok());
  double total = 0;
  TEST_ASSERT_TRUE(dev.readEnergy(total).ok());
  TEST_ASSERT_TRUE(dev.readCharge(total).ok());
  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_FALSE(settings.thresholdsDirty);
  bus.reg24[cmd::REG_VSHUNT] = 0x03E800U;
  bus.reg24[cmd::REG_CURRENT] = 0x200000U;
  bus.reg24[cmd::REG_POWER] = 40960U;
  RawSample held{};
  TEST_ASSERT_TRUE(dev.readRawSample(held).ok());
  TEST_ASSERT_EQUAL_UINT32(1, held.configurationGeneration);

  resetWriteTracking(bus);
  TEST_ASSERT_TRUE(dev.setCalibration(0.010f, 2.0f).ok());
  TEST_ASSERT_EQUAL_UINT32(1, bus.writeAttemptCount);
  TEST_ASSERT_EQUAL_UINT8(1, bus.writeMatchCount[cmd::REG_SHUNT_CAL]);
  TEST_ASSERT_EQUAL_HEX16(500, bus.lastWrite16);
  TEST_ASSERT_EQUAL_UINT8(0, bus.writeMatchCount[cmd::REG_ADC_CONFIG]);
  IntegerSample converted{};
  TEST_ASSERT_TRUE(dev.convertRawSample(held, converted).ok());
  TEST_ASSERT_EQUAL_INT32(500, converted.currentMilliamps);
  TEST_ASSERT_TRUE(dev.readIntegerSample(converted).ok());
  TEST_ASSERT_EQUAL_UINT32(500, converted.powerMilliwatts);
  Measurement measurement{};
  TEST_ASSERT_TRUE(dev.readMeasurement(measurement).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.005f, measurement.shuntVoltageV);
  TEST_ASSERT_EQUAL_FLOAT(0.5f, measurement.currentA);
  TEST_ASSERT_EQUAL_FLOAT(0.5f, measurement.powerW);
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.thresholdsDirty);
  TEST_ASSERT_TRUE(dev.readEnergy(total).is(Err::ACCUMULATION_INVALID));
  TEST_ASSERT_TRUE(dev.readCharge(total).is(Err::ACCUMULATION_INVALID));
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(3, id).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_EQUAL_UINT32(held.configurationGeneration, result.job.startConfigurationGeneration);
  TEST_ASSERT_EQUAL_UINT32(held.configurationGeneration, result.job.configurationGeneration);
}

// SLYS021A Table 7-16. Reading DIAG_ALRT consumes CNVRF but leaves MATHOF.
void test_scale_refresh_precedes_math_overflow() {
  for (Mode mode : {Mode::SHUTDOWN, Mode::CONT_ALL}) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeScaleConfig(bus);
    cfg.mode = mode;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    if (mode == Mode::SHUTDOWN) {
      confirmTrigger(dev, bus, Mode::TRIG_ALL);
      TEST_ASSERT_TRUE(dev.setMode(mode).ok());
    } else {
      confirmContinuous(dev, bus);
    }
    TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
    bus.diagAlrt |= cmd::DIAG_MATHOF;
    for (bool refreshed : {false, true}) {
      if (refreshed) {
        if (mode == Mode::SHUTDOWN) {
          TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
        }
        bus.nowMs += 4;
        bus.diagAlrt |= cmd::DIAG_CNVRF | cmd::DIAG_MATHOF;
        bool ready = false;
        TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
        TEST_ASSERT_TRUE(ready);
        TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
      }
      const Err expected = refreshed ? Err::MATH_OVERFLOW : Err::MEASUREMENT_NOT_READY;
      const bool readsDiag = refreshed || mode == Mode::CONT_ALL;
      clearReadHistory(bus);
      auto checkDiag = [&]() {
        TEST_ASSERT_EQUAL_UINT32(readsDiag ? 1 : 0, bus.readHistoryCount);
        TEST_ASSERT_EQUAL_UINT8(readsDiag ? 1 : 0, bus.readMatchCount[cmd::REG_DIAG_ALRT]);
        DiagAlertSnapshot snapshot{};
        TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
        TEST_ASSERT_EQUAL(readsDiag, snapshot.diag.mathOF);
        TEST_ASSERT_BITS_HIGH(cmd::DIAG_MATHOF, bus.diagAlrt);
        clearReadHistory(bus);
      };
      float value = -1;
      TEST_ASSERT_TRUE(dev.readCurrent(value).is(expected));
      TEST_ASSERT_EQUAL_FLOAT(-1, value);
      checkDiag();
      TEST_ASSERT_TRUE(dev.readPower(value).is(expected));
      TEST_ASSERT_EQUAL_FLOAT(-1, value);
      checkDiag();
      IntegerSample integer{};
      integer.currentMilliamps = -2;
      TEST_ASSERT_TRUE(dev.readIntegerSample(integer).is(expected));
      TEST_ASSERT_EQUAL_INT32(-2, integer.currentMilliamps);
      checkDiag();
      Measurement measurement{};
      measurement.powerW = -3;
      TEST_ASSERT_TRUE(dev.readMeasurement(measurement).is(expected));
      TEST_ASSERT_EQUAL_FLOAT(-3, measurement.powerW);
      checkDiag();
      RawSample staged{};
      staged.diagAlertValid = true;
      staged.diagAlertRaw = 0x0201;
      TEST_ASSERT_TRUE(dev.convertRawSample(staged, integer).is(expected));
      TEST_ASSERT_EQUAL_INT32(-2, integer.currentMilliamps);
      TEST_ASSERT_EQUAL_UINT32(0, bus.readHistoryCount);
    }
  }
}

// Consuming CNVRF ends the wait, even when it cannot establish the scale.
void test_dirty_diag_completes_trigger_without_releasing_scale() {
  for (bool hook : {false, true}) {
    FakeBus bus;
    INA228::INA228 dev;
    Config cfg = makeScaleConfig(bus);
    if (!hook) cfg.nowMs = nullptr;
    TEST_ASSERT_TRUE(dev.begin(cfg).ok());
    confirmContinuous(dev, bus);
    TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
    queueWriteFailure(bus, cmd::REG_SHUNT_CAL);
    TEST_ASSERT_TRUE(dev.setCalibration(0.010f, 1.0f).is(Err::I2C_ERROR));
    TEST_ASSERT_EQUAL_UINT16(500, bus.reg16[cmd::REG_SHUNT_CAL]);
    SettingsSnapshot settings{};
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.triggeredConversionPending);
    bus.nowMs += 4;
    bus.diagAlrt |= cmd::DIAG_CNVRF;
    uint16_t diag = 0;
    TEST_ASSERT_TRUE(dev.readDiagAlertRaw(diag).ok());
    TEST_ASSERT_BITS_HIGH(cmd::DIAG_CNVRF, diag);
    TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
    DiagAlertSnapshot snapshot{};
    TEST_ASSERT_TRUE(dev.getDiagAlertSnapshot(snapshot).ok());
    TEST_ASSERT_BITS_HIGH(cmd::DIAG_CNVRF, snapshot.raw);
    TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::RESYNC_REQUIRED);
    TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
    TEST_ASSERT_FALSE(settings.triggeredConversionPending);
    TEST_ASSERT_EQUAL_UINT32(0, settings.triggeredConversionStartMs);
    bool ready = true;
    clearTransferHistory(bus);
    TEST_ASSERT_TRUE(dev.isConversionReady(ready).is(Err::HARDWARE_STATE_UNKNOWN));
    TEST_ASSERT_FALSE(ready);
    TEST_ASSERT_TRUE(dev.pollConversionReady(bus.nowMs, ready).is(Err::HARDWARE_STATE_UNKNOWN));
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).is(Err::HARDWARE_STATE_UNKNOWN));
    TEST_ASSERT_EQUAL_UINT32(0, bus.transferHistoryCount);
    TEST_ASSERT_TRUE(dev.recover().ok());
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
    TEST_ASSERT_FALSE(ready);
    // Conversion of staged counts checks the scale independently of the trigger wait.
    IntegerSample out{};
    TEST_ASSERT_TRUE(dev.convertRawSample(RawSample{}, out).is(Err::MEASUREMENT_NOT_READY));
    float value = -1;
    TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
    checkStalePowerAndSamples(dev);
    bus.nowMs += 4;
    bus.diagAlrt |= cmd::DIAG_CNVRF;
    TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
    TEST_ASSERT_TRUE(ready);
    TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
    TEST_ASSERT_TRUE(dev.readPower(value).ok());
    TEST_ASSERT_TRUE(dev.convertRawSample(RawSample{}, out).ok());
  }
}

// A successful verification read can consume CNVRF before a later timeout.
void test_verify_timeout_after_first_diag_keeps_confirmed_trigger_ready() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeScaleConfig(bus)).ok());
  TEST_ASSERT_TRUE(dev.setMode(Mode::SHUTDOWN).ok());
  TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
  TEST_ASSERT_TRUE(dev.triggerConversion(Mode::TRIG_ALL).inProgress());
  bus.nowMs += 4;
  bus.reg24[cmd::REG_VSHUNT] = 0x0FA000U;
  bus.reg24[cmd::REG_CURRENT] = 0x200000U;
  bus.reg24[cmd::REG_POWER] = 40960U;
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  clearReadHistory(bus);
  bus.readError = Status::Error(Err::I2C_TIMEOUT, "second verification DIAG timeout");
  queueNthReadFailure(bus, cmd::REG_DIAG_ALRT, 2);
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startVerifyConfiguration(4, id).ok());
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).is(Err::I2C_TIMEOUT));
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_TRUE(result.job.status.is(Err::I2C_TIMEOUT));
  TEST_ASSERT_EQUAL_UINT8(2, bus.readMatchCount[cmd::REG_DIAG_ALRT]);
  TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_FALSE(settings.triggeredConversionPending);
  clearTransferHistory(bus);
  bool ready = false;
  TEST_ASSERT_TRUE(dev.pollMeasurementReady(bus.nowMs, 1, ready).ok());
  TEST_ASSERT_TRUE(ready);
  TEST_ASSERT_EQUAL_UINT32(0, bus.transferHistoryCount);
  TEST_ASSERT_TRUE(dev.pollConversionReady(bus.nowMs, ready).ok());
  TEST_ASSERT_FALSE(ready);
  TEST_ASSERT_EQUAL_UINT32(1, bus.transferHistoryCount);
  IntegerSample out{};
  TEST_ASSERT_TRUE(dev.readIntegerSample(out).ok());
  TEST_ASSERT_EQUAL_INT32(5000, out.shuntMicrovolts);
  TEST_ASSERT_EQUAL_INT32(500, out.currentMilliamps);
  TEST_ASSERT_EQUAL_UINT32(500, out.powerMilliwatts);
}

void test_scale_setter_failures_require_recovery_and_fresh_conversion() {
  struct Failure { bool range; uint8_t reg; };
  const Failure failures[] = {
      {true, cmd::REG_CONFIG}, {true, cmd::REG_SHUNT_CAL}, {true, cmd::REG_ADC_CONFIG},
      {false, cmd::REG_SHUNT_CAL}, {false, cmd::REG_ADC_CONFIG}};
  for (const Failure& failure : failures) {
    for (bool applied : {true, false}) {
      for (Mode mode : {Mode::CONT_ALL, Mode::SHUTDOWN}) {
        if (mode == Mode::SHUTDOWN && failure.reg == cmd::REG_ADC_CONFIG) continue;
        FakeBus bus;
        INA228::INA228 dev;
        Config cfg = makeScaleConfig(bus);
        cfg.mode = mode;
        TEST_ASSERT_TRUE(dev.begin(cfg).ok());
        if (mode == Mode::SHUTDOWN) {
          confirmTrigger(dev, bus, Mode::TRIG_ALL);
          TEST_ASSERT_TRUE(dev.setMode(mode).ok());
        } else {
          confirmContinuous(dev, bus);
        }
        const float lsb = dev.currentLsb();
        resetWriteTracking(bus);
        bus.writeError = Status::Error(Err::I2C_TIMEOUT, "scale write timeout", -76);
        if (applied) {
          bus.applyThenFailWriteReg = failure.reg;
          bus.applyThenFailWriteMatch = 1;
        } else {
          queueWriteFailure(bus, failure.reg);
        }
        const Status st = failure.range ? dev.setAdcRange(AdcRange::MV_40_96)
                                        : dev.setCalibration(0.010f, 1.0f);
        TEST_ASSERT_TRUE(st.is(Err::I2C_TIMEOUT));
        TEST_ASSERT_EQUAL_INT32(-76, st.detail);
        TEST_ASSERT_TRUE(dev.hardwareState() == HardwareState::RESYNC_REQUIRED);
        TEST_ASSERT_TRUE(dev.getConfig().adcRange == AdcRange::MV_163_84);
        TEST_ASSERT_EQUAL_FLOAT(2.0f, dev.getConfig().maxExpectedCurrentA);
        TEST_ASSERT_EQUAL_FLOAT(lsb, dev.currentLsb());
        SettingsSnapshot settings{};
        TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
        TEST_ASSERT_EQUAL_UINT16(500, settings.shuntCal);
        TEST_ASSERT_TRUE((settings.dirtyRegisterMask & (1ULL << failure.reg)) != 0);
        if (failure.reg == cmd::REG_ADC_CONFIG) {
          TEST_ASSERT_EQUAL_UINT64(failure.range ? 7 : 6, settings.dirtyRegisterMask);
        }
        bus.diagAlrt |= cmd::DIAG_CNVRF;
        TEST_ASSERT_TRUE(dev.recover().ok());
        TEST_ASSERT_EQUAL_UINT16(500, bus.reg16[cmd::REG_SHUNT_CAL]);
        TEST_ASSERT_BITS_LOW(cmd::CONFIG_ADCRANGE, bus.reg16[cmd::REG_CONFIG]);
        float value = -1;
        TEST_ASSERT_TRUE(dev.readCurrent(value).is(Err::MEASUREMENT_NOT_READY));
        if (!failure.range) {
          // Replay also gated the shunt. Replace only that channel and current.
          TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
          checkStalePowerAndSamples(dev);
          confirmTrigger(dev, bus, Mode::TRIG_SHUNT);
          TEST_ASSERT_TRUE(dev.setMode(mode).ok());
        }
        const Status shunt = dev.readShuntVoltage(value);
        TEST_ASSERT_TRUE(failure.range ? shunt.is(Err::MEASUREMENT_NOT_READY) : shunt.ok());
        checkStalePowerAndSamples(dev);
        if (mode == Mode::SHUTDOWN) {
          confirmTrigger(dev, bus, Mode::TRIG_ALL);
        } else {
          bus.diagAlrt |= cmd::DIAG_CNVRF;
        }
        TEST_ASSERT_TRUE(dev.readCurrent(value).ok());
        TEST_ASSERT_TRUE(dev.readPower(value).ok());
      }
    }
  }
}

void test_scale_staleness_survives_rebind_and_clears_on_sample_job() {
  FakeBus bus;
  INA228::INA228 dev;
  Config cfg = makeScaleConfig(bus);
  cfg.mode = Mode::SHUTDOWN;
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
  cfg = dev.getConfig();
  dev.end();
  TEST_ASSERT_TRUE(dev.begin(cfg).ok());
  float value = -1;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
  uint32_t id = 0;
  TEST_ASSERT_TRUE(dev.startInstantaneousSample(12, id).ok());
  TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 3).inProgress());
  bus.nowMs += 4;
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  bus.reg24[cmd::REG_VSHUNT] = 0x07D000U;
  TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
  JobResult result{};
  TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
  TEST_ASSERT_TRUE(result.hasInstantaneousSample);
  TEST_ASSERT_EQUAL_INT32(2500, result.instantaneousSample.values.shuntMicrovolts);
  TEST_ASSERT_NOT_EQUAL(0, result.instantaneousSample.raw.configurationGeneration);
  TEST_ASSERT_EQUAL_UINT32(result.job.configurationGeneration,
                           result.instantaneousSample.raw.configurationGeneration);
  TEST_ASSERT_FALSE(result.instantaneousSample.raw.scaleStale);
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.0025f, value);
  TEST_ASSERT_TRUE(dev.readPower(value).ok());
}

void test_raw_sample_scale_at_first_count_survives_later_cnvrf() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeScaleConfig(bus)).ok());
  confirmContinuous(dev, bus);
  RawSample before{}, during{}, after{}, staged{};
  bus.reg24[cmd::REG_VSHUNT] = 0x07D000U;
  TEST_ASSERT_TRUE(dev.readRawSample(before).ok());
  TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
  IntegerSample converted{};
  converted.shuntMicrovolts = -1;
  TEST_ASSERT_TRUE(dev.convertRawSample(before, converted).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_TRUE(dev.convertRawSample(staged, converted).is(Err::MEASUREMENT_NOT_READY));
  bus.diagAlrt |= cmd::DIAG_CNVRF;  // readRawSample checks DIAG after the five counts.
  TEST_ASSERT_TRUE(dev.readRawSample(during).ok());
  TEST_ASSERT_TRUE(dev.readRawSample(after).ok());
  TEST_ASSERT_NOT_EQUAL(0, before.configurationGeneration);
  TEST_ASSERT_NOT_EQUAL(before.configurationGeneration, during.configurationGeneration);
  TEST_ASSERT_EQUAL_UINT32(during.configurationGeneration, after.configurationGeneration);
  TEST_ASSERT_FALSE(before.scaleStale);
  TEST_ASSERT_TRUE(during.scaleStale);
  TEST_ASSERT_FALSE(after.scaleStale);
  TEST_ASSERT_TRUE(dev.convertRawSample(before, converted).is(Err::STALE_RESULT));
  TEST_ASSERT_TRUE(dev.convertRawSample(during, converted).is(Err::STALE_RESULT));
  TEST_ASSERT_EQUAL_INT32(-1, converted.shuntMicrovolts);
  TEST_ASSERT_TRUE(dev.convertRawSample(after, converted).ok());
  TEST_ASSERT_EQUAL_INT32(2500, converted.shuntMicrovolts);
  TEST_ASSERT_TRUE(dev.convertRawSample(staged, converted).ok());
}

void test_only_post_restart_diag_can_confirm_scale_during_initialization() {
  for (JobKind kind : {JobKind::INITIALIZE, JobKind::REINITIALIZE, JobKind::RESET}) {
    for (Mode mode : {Mode::CONT_ALL, Mode::TRIG_ALL, Mode::SHUTDOWN}) {
      FakeBus bus;
      INA228::INA228 dev;
      Config cfg = makeScaleConfig(bus);
      cfg.mode = mode;
      TEST_ASSERT_TRUE(dev.begin(cfg).ok());
      TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
      cfg = dev.getConfig();
      uint32_t id = 0;
      if (kind == JobKind::INITIALIZE) {
        TEST_ASSERT_TRUE(dev.bind(cfg).ok());
        TEST_ASSERT_TRUE(dev.startInitialize(0, id).ok());
      } else if (kind == JobKind::REINITIALIZE) {
        TEST_ASSERT_TRUE(dev.invalidateHardwareState(Status::Ok()).ok());
        TEST_ASSERT_TRUE(dev.startReinitialize(0, id).ok());
      } else {
        TEST_ASSERT_TRUE(dev.startReset(0, id).ok());
        TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
        bus.nowMs += 10;
        TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 1).inProgress());
      }
      TEST_ASSERT_TRUE(dev.pollJob(bus.nowMs, 9).inProgress());
      bus.nowMs += 4;
      bus.diagAlrt |= cmd::DIAG_CNVRF;
      TEST_ASSERT_TRUE(pollCooperativeToTerminal(dev, bus).ok());
      JobResult result{};
      TEST_ASSERT_TRUE(dev.takeJobResult(id, result).ok());
      TEST_ASSERT_BITS_LOW(cmd::DIAG_CNVRF, bus.diagAlrt);
      float value = 0;
      if (mode == Mode::SHUTDOWN) {
        TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
      } else {
        TEST_ASSERT_TRUE(dev.readPower(value).ok());
      }
    }
  }
}

void test_uncalibrated_adc_range_change_updates_plan_full_scale() {
  FakeBus bus;
  INA228::INA228 dev;
  TEST_ASSERT_TRUE(dev.begin(makeConfig(bus)).ok());
  confirmContinuous(dev, bus);

  CalibrationPlan plan{};
  TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
  TEST_ASSERT_EQUAL_UINT32(163840u, plan.shuntFullScaleMicrovolts);

  TEST_ASSERT_TRUE(dev.setAdcRange(AdcRange::MV_40_96).ok());
  TEST_ASSERT_TRUE(dev.getCalibrationPlan(plan).ok());
  TEST_ASSERT_EQUAL_UINT32(40960u, plan.shuntFullScaleMicrovolts);

  SettingsSnapshot settings{};
  TEST_ASSERT_TRUE(dev.getSettings(settings).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AdcRange::MV_40_96),
                          static_cast<uint8_t>(settings.adcRange));
  float value = -1;
  bus.reg24[cmd::REG_VSHUNT] = 0x07D000U;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).is(Err::MEASUREMENT_NOT_READY));
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, value);
  bus.diagAlrt |= cmd::DIAG_CNVRF;
  TEST_ASSERT_TRUE(dev.readShuntVoltage(value).ok());
  TEST_ASSERT_EQUAL_FLOAT(0.0025f, value);
}

// ===========================================================================
// Entry point
// ===========================================================================

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_example_bus_clear_releases_lines_and_bounds_stuck_clock);
  RUN_TEST(test_status_ok);
  RUN_TEST(test_status_error);
  RUN_TEST(test_status_in_progress);
  RUN_TEST(test_status_is_and_bool_conversion);
  RUN_TEST(test_err_name_contract_and_append_values);
  RUN_TEST(test_config_defaults);
  RUN_TEST(test_get_settings_before_begin_is_cache_only_uninitialized_snapshot);
  RUN_TEST(test_driver_state_alias_matches_state);
  RUN_TEST(test_get_settings_is_bus_silent_and_does_not_consume_diag);
  RUN_TEST(test_begin_rejects_missing_callbacks);
  RUN_TEST(test_begin_success_sets_ready_without_health_counts);
  RUN_TEST(test_configured_i2c_address_reaches_transport_callbacks);
  RUN_TEST(test_begin_rejects_invalid_address);
  RUN_TEST(test_begin_rejects_zero_timeout);
  RUN_TEST(test_begin_rejects_invalid_adc_range);
  RUN_TEST(test_begin_rejects_identity_and_memstat_mismatch_without_writes);
  RUN_TEST(test_begin_normalizes_offline_threshold_on_stored_copy);
  RUN_TEST(test_begin_programs_tempco_even_when_tempcomp_disabled);
  RUN_TEST(test_begin_rejects_non_finite_calibration);
  RUN_TEST(test_end_returns_to_uninit);
  RUN_TEST(test_missing_now_ms_uses_zero_for_health_timestamps);
  RUN_TEST(test_begin_without_now_ms_keeps_zero_health_timestamp);
  RUN_TEST(test_probe_failure_does_not_update_health);
  RUN_TEST(test_probe_preserves_transport_errors_without_health_tracking);
  RUN_TEST(test_recover_failure_updates_health_once);
  RUN_TEST(test_recover_replay_failures_mark_dirty_for_each_write_position);
  RUN_TEST(test_example_transport_applies_read_timeout_to_supplied_bus);
  RUN_TEST(test_example_transport_maps_wire_errors_and_applies_callback_timeout);
  RUN_TEST(test_example_transport_validates_params_and_handles_write_read);
  RUN_TEST(test_conversion_time_estimate);
  RUN_TEST(test_conversion_time_with_averaging);
  RUN_TEST(test_shutdown_conversion_time_ignores_configured_delay);
  RUN_TEST(test_conversion_time_defaults_and_maximum);
  RUN_TEST(test_conversion_time_table_vectors);
  RUN_TEST(test_config_register_encoding_vectors);
  RUN_TEST(test_conversion_ready_clears_completed_trigger_state);
  RUN_TEST(test_triggered_conversion_gates_reads_until_cnvrf);
  RUN_TEST(test_tick_timestamp_completes_trigger_without_now_hook);
  RUN_TEST(test_tick_deadline_is_wraparound_safe);
  RUN_TEST(test_tick_is_bus_silent_without_a_pending_trigger);
  RUN_TEST(test_configured_trigger_uses_hooked_post_write_origin_for_initialize_and_reinitialize);
  RUN_TEST(test_configured_trigger_without_hook_anchors_after_successful_terminal);
  RUN_TEST(test_hookless_internal_sync_jobs_do_not_consume_trigger_origin);
  RUN_TEST(test_hookless_configured_trigger_deferral_lifetime_is_bounded);
  RUN_TEST(test_write_duration_injection_is_consumed_only_by_success);
  RUN_TEST(test_ambiguous_adc_writes_invalidate_pending_trigger_timing);
  RUN_TEST(test_raw_conversion_invalidators_clear_pending_trigger_timing);
  RUN_TEST(test_legacy_range_change_uses_validated_calibration_plan_at_boundary);
  RUN_TEST(test_public_diag_read_consuming_cnvrf_does_not_strand_pending_trigger);
  RUN_TEST(test_tick_preserves_diag_alert_evidence_when_polling_cnvrf);
  RUN_TEST(test_readiness_path_preserves_diag_alert_evidence_for_measurement_gate);
  RUN_TEST(test_alert_config_setters_do_not_read_live_diag_alrt);
  RUN_TEST(test_alert_config_write_failure_preserves_cache_and_marks_diag_dirty);
  RUN_TEST(test_public_read_diag_alert_is_destructive_and_preserved);
  RUN_TEST(test_public_read_diag_alert_raw_is_destructive);
  RUN_TEST(test_read_bus_voltage_requires_init);
  RUN_TEST(test_read_bus_voltage_zero_on_default);
  RUN_TEST(test_uncalibrated_current_power_energy_charge_fail_without_i2c);
  RUN_TEST(test_diag_alert_surfaces_and_preserves_accumulator_overflow_flags);
  RUN_TEST(test_read_raw_sample_uses_unsigned_vbus_and_energy);
  RUN_TEST(test_raw_accumulators_require_calibration_even_after_verified_reset);
  RUN_TEST(test_read_integer_sample_uses_fixed_units_without_accumulators);
  RUN_TEST(test_convert_raw_sample_uses_fixed_units_without_i2c);
  RUN_TEST(test_integer_sample_requires_calibration_and_preserves_output);
  RUN_TEST(test_convert_raw_sample_reports_math_overflow_evidence);
  RUN_TEST(test_repeated_current_math_overflow_clears_after_accumulator_reset);
  RUN_TEST(test_20bit_edge_vectors_and_low_nibble_masking);
  RUN_TEST(test_temperature_negative_and_positive_vectors);
  RUN_TEST(test_read_raw_sample_failures_leave_output_unchanged);
  RUN_TEST(test_poll_measurement_ready_delay_gate_and_diag_budget);
  RUN_TEST(test_signed_raw_register_vectors_sign_extend);
  RUN_TEST(test_datasheet_table_8_4_measurement_vectors_and_negative_shunt);
  RUN_TEST(test_invalid_begin_calibration_configs_do_not_touch_i2c);
  RUN_TEST(test_set_calibration_invalid_params_do_not_touch_i2c_or_cache);
  RUN_TEST(test_set_calibration_write_failure_preserves_committed_scale);
  RUN_TEST(test_begin_uncalibrated_writes_shunt_cal_zero);
  RUN_TEST(test_cached_static_config_write_failures_mark_dirty_registers);
  RUN_TEST(test_threshold_setters_encode_exact_register_vectors);
  RUN_TEST(test_threshold_write_failures_preserve_registers);
  RUN_TEST(test_invalid_threshold_values_do_not_touch_bus);
  RUN_TEST(test_read_manufacturer_id);
  RUN_TEST(test_read_device_id);
  RUN_TEST(test_public_register_access_helpers);
  RUN_TEST(test_raw_software_reset_marks_every_reset_register_dirty);
  RUN_TEST(test_raw_accumulator_register_read_does_not_pre_preserve_diag_alert);
  RUN_TEST(test_public_register_access_preserves_transport_errors);
  RUN_TEST(test_register_access_after_end_does_not_touch_bus);

  RUN_TEST(test_sample_preflight_failure_preserves_epoch_unless_configuration_disproved);
  RUN_TEST(test_latched_offline_blocks_runtime_jobs_until_verified_recovery);
  RUN_TEST(test_legacy_calibration_rejects_insufficient_current_register_range);
  RUN_TEST(test_diagnostic_acknowledgement_clears_matching_snapshot_evidence);
  RUN_TEST(test_unknown_job_limits_reject_without_modifying_output);
  RUN_TEST(test_callback_validation_errors_are_tracked_for_reads_and_writes);
  RUN_TEST(test_legacy_sample_step_does_not_adopt_owner_job);
  RUN_TEST(test_cooperative_bind_is_zero_i2c_and_validates_contract);
  RUN_TEST(test_cooperative_job_limits_are_exact_and_retry_free);
  RUN_TEST(test_instantaneous_sample_wait_includes_bounded_device_timing_margin);
  RUN_TEST(test_legacy_calibration_accepts_well_formed_bindings_and_rejects_real_shortfall);
  RUN_TEST(test_fixed_calibration_plans_cover_tunnelmonitor_profile_and_strict_limits);
  RUN_TEST(test_fixed_calibration_capacity_uses_programmed_scale_before_rounding);
  RUN_TEST(test_fixed_calibration_preserves_exact_shunt_cal_in_both_ranges);
  RUN_TEST(test_fixed_calibration_shortfall_requires_opt_in_before_binding);
  RUN_TEST(test_settings_follow_fixed_calibration_warnings_after_range_change);
  RUN_TEST(test_fixed_range_shortfall_preserves_plan_and_accumulator_epoch);
  RUN_TEST(test_identity_parser_splits_die_and_revision_strictly);
  RUN_TEST(test_cooperative_initialize_budget_order_forwarding_and_alert_determinism);
  RUN_TEST(test_initialize_failure_injection_covers_every_transfer_stage);
  RUN_TEST(test_initialize_readback_mismatch_and_ambiguous_effects_are_observable);
  RUN_TEST(test_initialize_semantic_identity_and_memstat_failures_are_terminal);
  RUN_TEST(test_reinitialize_identity_commit_cancel_and_invalidation_are_atomic);
  RUN_TEST(test_reinitialize_semantic_failures_revoke_verified_identity);
  RUN_TEST(test_verify_configuration_failure_injection_covers_every_transfer_stage);
  RUN_TEST(test_verify_configuration_is_read_only_bounded_and_generation_stable);
  RUN_TEST(test_verify_configuration_distinguishes_inconclusive_transport_from_disproof);
  RUN_TEST(test_verify_configuration_diag_failure_keeps_trigger_until_completion);
  RUN_TEST(test_job_identity_exactly_once_and_rebinding_do_not_leak_context);
  RUN_TEST(test_cancel_and_timeout_are_bus_silent_with_precise_effects);
  RUN_TEST(test_triggered_sample_sequence_wait_budget_and_atomic_result);
  RUN_TEST(test_triggered_sample_wait_is_uint32_wrap_safe);
  RUN_TEST(test_triggered_sample_without_hook_anchors_on_later_bus_silent_poll);
  RUN_TEST(test_hookless_wait_deferral_is_cleared_by_cancel_and_timeout);
  RUN_TEST(test_hookless_positive_budget_anchor_is_bus_silent);
  RUN_TEST(test_sample_diagnostic_failures_restore_adc_and_preserve_correlated_evidence);
  RUN_TEST(test_sample_failure_injection_covers_every_transfer_stage_without_retry);
  RUN_TEST(test_active_job_excludes_other_hardware_apis_but_allows_cache_access);
  RUN_TEST(test_invalidate_and_configuration_guard_require_verified_reappearance);
  RUN_TEST(test_diagnostic_event_acknowledgement_and_caller_timestamps_are_deterministic);
  RUN_TEST(test_measurement_reports_live_overflow_before_first_accumulator_reset);
  RUN_TEST(test_accumulator_overflow_survives_raw_reads_in_either_order);
  RUN_TEST(test_accumulator_overflow_is_independent_of_acknowledgement_and_history);
  RUN_TEST(test_accumulator_overflow_captured_during_configuration_verification);
  RUN_TEST(test_accumulator_overflow_survives_destructive_transfer_failure);
  RUN_TEST(test_accumulator_overflow_preserves_transport_math_and_mode_precedence);
  RUN_TEST(test_stuck_accumulator_reset_preserves_wrap_evidence_and_requires_resync);
  RUN_TEST(test_accumulator_overflow_reset_timeout_requires_recovery_and_new_epoch);
  RUN_TEST(test_accumulator_epoch_requires_verified_reset_after_each_generation);
  RUN_TEST(test_accumulator_reset_clears_obsolete_snapshot_evidence);
  RUN_TEST(test_accumulator_reset_cancel_and_ambiguous_write_require_resync);
  RUN_TEST(test_reset_and_accumulator_failure_injection_cover_every_transfer_stage);
  RUN_TEST(test_reset_job_wait_and_zero_budget_are_wrap_safe_and_bus_silent);
  RUN_TEST(test_reset_wait_origin_is_post_write_with_and_without_hook);
  RUN_TEST(test_revision_policy_and_declared_alert_defaults_are_verified);
  RUN_TEST(test_retained_configuration_setters_preserve_success_and_failure_contracts);
  RUN_TEST(test_retained_reset_and_replay_wrappers_are_bounded_or_restricted);
  RUN_TEST(test_verified_reinitialization_clears_failure_streak_after_invalidation);
  RUN_TEST(test_latched_offline_policy_remains_explicit_legacy_opt_in);
  RUN_TEST(test_offline_precedes_stale_shunt_voltage);
  RUN_TEST(test_offline_precedes_stale_current);
  RUN_TEST(test_offline_precedes_stale_power);
  RUN_TEST(test_offline_precedes_stale_measurement);
  RUN_TEST(test_offline_precedes_stale_integer_sample);
  RUN_TEST(test_passive_health_never_suppresses_owner_requested_transport);
  RUN_TEST(test_wait_origin_newer_than_caller_timestamp_does_not_skip_wait);
  RUN_TEST(test_reset_marks_thresholds_dirty_and_reports_full_dirty_register_set);
  RUN_TEST(test_invalidate_preserves_dirty_evidence_and_bind_clears_advisories);
  RUN_TEST(test_shutdown_replay_rejects_retained_counts_across_sessions);
  RUN_TEST(test_power_on_and_recovery_reject_default_counts);
  RUN_TEST(test_each_continuous_read_confirms_first_conversion_without_polling);
  RUN_TEST(test_pre_shutdown_cnvrf_cannot_confirm_replay);
  RUN_TEST(test_interrupted_replay_requires_conversion_after_recovery);
  RUN_TEST(test_first_sample_stays_stale_and_shunt_trigger_leaves_power_pending);
  RUN_TEST(test_saved_scalar_and_job_samples_expire_across_sessions);
  RUN_TEST(test_saved_sample_expires_on_changed_calibration);
  RUN_TEST(test_saved_sample_expires_on_software_reset);
  RUN_TEST(test_saved_sample_expires_on_recovery);
  RUN_TEST(test_reset_requires_new_counts_after_replay);
  RUN_TEST(test_applied_reset_timeout_requires_new_counts_after_recovery);
  RUN_TEST(test_range_change_requires_each_channel_to_be_replaced);
  RUN_TEST(test_legacy_calibration_rejects_retained_current_and_power);
  RUN_TEST(test_continuous_range_restart_and_freshness_without_clock);
  RUN_TEST(test_scale_setters_restart_only_active_shunt_conversions);
  RUN_TEST(test_identical_calibration_preserves_samples_but_ends_epoch);
  RUN_TEST(test_scale_refresh_precedes_math_overflow);
  RUN_TEST(test_dirty_diag_completes_trigger_without_releasing_scale);
  RUN_TEST(test_verify_timeout_after_first_diag_keeps_confirmed_trigger_ready);
  RUN_TEST(test_scale_setter_failures_require_recovery_and_fresh_conversion);
  RUN_TEST(test_scale_staleness_survives_rebind_and_clears_on_sample_job);
  RUN_TEST(test_raw_sample_scale_at_first_count_survives_later_cnvrf);
  RUN_TEST(test_only_post_restart_diag_can_confirm_scale_during_initialization);
  RUN_TEST(test_uncalibrated_adc_range_change_updates_plan_full_scale);
  return UNITY_END();
}
