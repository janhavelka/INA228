/// @file Wire.h
/// @brief Minimal Wire stub for native testing
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstddef>

class TwoWire {
public:
  // arduino-esp32's TwoWire::begin(sda, scl) returns bool; match it so the
  // example transport's error handling compiles the same way under test.
  uint32_t _beginCalls = 0;
  uint32_t _beginFrequency = 0;
  uint32_t _clockCalls = 0;
  bool begin(int sda = -1, int scl = -1, uint32_t frequency = 0) { (void)sda; (void)scl; ++_beginCalls; _beginFrequency = frequency; return _beginResult; }
  bool setClock(uint32_t freq) { (void)freq; ++_clockCalls; return true; }
  void setTimeOut(uint32_t timeoutMs) { _timeoutMs = timeoutMs; }
  uint32_t getTimeOut() const { return _timeoutMs; }

  void beginTransmission(uint8_t) {
    _txLen = 0;
    ++_beginTransmissionCalls;
  }
  size_t write(const uint8_t*, size_t len) {
    if (_writeOverrideEnabled) len = std::min(len, _writeOverride);
    const size_t written = std::min(len, TX_CAPACITY - _txLen);
    _txLen += written;
    return written;
  }
  uint8_t endTransmission(bool stop = true) {
    (void)stop;
    _lastEndTransmissionTxLen = _txLen;
    ++_endTransmissionCalls;
    if (_queuedEndTransmissionIndex < _queuedEndTransmissionCount) {
      return _queuedEndTransmissionResults[_queuedEndTransmissionIndex++];
    }
    return _endTransmissionResult;
  }

  size_t requestFrom(uint8_t, size_t len) {
    _rxRemaining = _requestFromOverrideEnabled ? _requestFromOverride : len;
    return _rxRemaining;
  }
  int available() const { return static_cast<int>(_rxRemaining); }
  int read() {
    if (_rxRemaining == 0) return -1;
    --_rxRemaining;
    return 0;
  }

  void _setEndTransmissionResult(uint8_t result) { _endTransmissionResult = result; }
  void _queueEndTransmissionResult(uint8_t result) {
    if (_queuedEndTransmissionCount < sizeof(_queuedEndTransmissionResults)) {
      _queuedEndTransmissionResults[_queuedEndTransmissionCount++] = result;
    }
  }
  void _clearEndTransmissionResult() {
    _endTransmissionResult = 0;
    _queuedEndTransmissionCount = 0;
    _queuedEndTransmissionIndex = 0;
  }
  void _setBeginResult(bool result) { _beginResult = result; }
  void _setWriteResult(size_t result) {
    _writeOverrideEnabled = true;
    _writeOverride = result;
  }
  void _clearWriteOverride() { _writeOverrideEnabled = false; }
  void _resetTransmissionObservations() {
    _beginTransmissionCalls = 0;
    _endTransmissionCalls = 0;
    _lastEndTransmissionTxLen = 0;
  }
  size_t _beginTransmissionCallCount() const { return _beginTransmissionCalls; }
  size_t _endTransmissionCallCount() const { return _endTransmissionCalls; }
  size_t _lastEndTransmissionLength() const { return _lastEndTransmissionTxLen; }
  void _setRequestFromResult(size_t len) {
    _requestFromOverrideEnabled = true;
    _requestFromOverride = len;
  }
  void _clearRequestFromOverride() { _requestFromOverrideEnabled = false; }

private:
  static constexpr size_t TX_CAPACITY = 64;
  size_t _txLen = 0;
  size_t _rxRemaining = 0;
  uint32_t _timeoutMs = 0;
  uint8_t _endTransmissionResult = 0;
  uint8_t _queuedEndTransmissionResults[8] = {};
  size_t _queuedEndTransmissionCount = 0;
  size_t _queuedEndTransmissionIndex = 0;
  bool _requestFromOverrideEnabled = false;
  size_t _requestFromOverride = 0;
  bool _beginResult = true;
  bool _writeOverrideEnabled = false;
  size_t _writeOverride = 0;
  size_t _beginTransmissionCalls = 0;
  size_t _endTransmissionCalls = 0;
  size_t _lastEndTransmissionTxLen = 0;
};

extern TwoWire Wire;
