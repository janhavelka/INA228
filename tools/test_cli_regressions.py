#!/usr/bin/env python3
"""Execute extracted CLI reporting/parsing code on the host; no hardware claims."""
from __future__ import annotations

import pathlib
import re
import subprocess
import tempfile
import unittest

from check_idf_example_contract import command_dispatch_block, function_block

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCES = {
    "arduino": ROOT / "examples/01_basic_bringup_cli/main.cpp",
    "idf": ROOT / "examples/esp_idf/basic/main/main.cpp",
}
QUERIES = ("convtime", "averaging", "adcrange", "cal", "tempco", "tempcomp", "delay")

PREAMBLE = r'''
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include "INA228/INA228.h"
using namespace INA228;
struct String {
  const char* value;
  String(const char* text): value(text) {}
  const char* c_str() const { return value; }
};
struct Console {
  template<class... T> void printf(const char* fmt, T... args) { std::printf(fmt, args...); }
  void println(const char* text = "") { std::puts(text); }
} Serial;
#define LOGI(...) std::printf(__VA_ARGS__)
#define LOGE(...) std::printf(__VA_ARGS__)
#define LOG_COLOR_YELLOW ""
#define LOG_COLOR_RESET ""
#define LOG_COLOR_RESULT(ok) ""
const char *COLOR_GREEN = "", *COLOR_RED = "", *COLOR_YELLOW = "", *COLOR_RESET = "";
const char* goodIfNonZeroColor(uint32_t) { return ""; }
const char* goodIfZeroColor(uint32_t) { return ""; }
const char* skipCountColor(uint32_t) { return ""; }
struct Device {
  Config cfg{};
  bool initialized = false;
  bool pending = false;
  unsigned configReads = 0;
  unsigned measurementReads = 0, rawReads = 0;
  Status measurementStatus = Status::Ok();
  Status rawStatus = Status::Ok();
  Status readMeasurement(Measurement&) { ++measurementReads; return measurementStatus; }
  Status readRawSample(RawSample&) { ++rawReads; return rawStatus; }
  Status getSettings(SettingsSnapshot& out) const {
    out.mode = cfg.mode;
    out.triggeredConversionPending = pending;
    return Status::Ok();
  }
  bool isInitialized() const { return initialized; }
  const Config& getConfig() { ++configReads; return cfg; }
  float currentLsb() const { return 0.000005f; }
} device;
Err hilCommandStatus = Err::OK;
const char* errToStr(Err err) { return errName(err); }
const char* convTimeToStr(ConvTime) { return "1052"; }
const char* avgToStr(Averaging) { return "1"; }
const char* adcRangeToStr(AdcRange) { return "163.84"; }
const char* boolStr(bool value) { return value ? "yes" : "no"; }
const char* log_bool_str(bool value) { return boolStr(value); }
'''


def host_program(source: str, platform: str) -> str:
    parts = [PREAMBLE]
    parts.append("void printStatus(const Status& st) {" + function_block(source, "printStatus") + "}")
    signature = "const String&" if platform == "arduino" else "const char*"
    parts.append(f"bool parseU32({signature} token, uint32_t& out) {{"
                 + function_block(source, "parseU32") + "}")
    parts.extend(line for line in source.splitlines()
                 if line.startswith("static constexpr uint8_t INA228_ADDR_"))
    parts.append("bool isValidIna228Address(uint8_t address) {"
                 + function_block(source, "isValidIna228Address") + "}")
    parts.append(f"bool parseAddressArg({signature} text, uint8_t& outAddress) {{"
                 + function_block(source, "parseAddressArg") + "}")
    for query in QUERIES:
        parts.append(f"void query_{query}() {{" + command_dispatch_block(source, query) + "}")

    settings = function_block(source, "printSettings")
    match = re.search(r'(?:Serial\.printf|std::printf)\("  Calibration:', settings)
    assert match is not None
    statement = settings[match.start():settings.index(";", match.start()) + 1]
    parts.append("void settingsCalibration() { SettingsSnapshot snap{}; "
                 "const Config& cfg = device.getConfig(); " + statement + "}")

    selftest = function_block(source, "runSelfTest")
    if platform == "arduino":
        reporter = selftest.split(
            'Serial.println("=== INA228 selftest', 1)[0]
        parts.append("void failingSelftest() {" + reporter
                     + 'reportCheck("injected failure", false, ""); }')
    else:
        parts.append("struct SelftestStats { unsigned pass=0, fail=0, skip=0; };")
        parts.append("void reportSelftest(SelftestStats& stats, const char* name, "
                     'bool passed, const char* note = "") {'
                     + function_block(source, "reportSelftest") + "}")
        parts.append('void failingSelftest() { SelftestStats stats; '
                     'reportSelftest(stats, "injected failure", false, ""); }')
        parts.append("void skipSelftest(SelftestStats& stats, const char* name, const char* note) {"
                     + function_block(source, "skipSelftest") + "}")
        reporter = "SelftestStats stats;"

    parts.append("const char* measurementReadyNote() {"
                 + function_block(source, "measurementReadyNote") + "}")
    parts.append("Status readMeasurementForCommand(Measurement& m) {"
                 + function_block(source, "readMeasurementForCommand") + "}")
    parts.append("void printMeasurement() {" + function_block(source, "printMeasurement") + "}")
    measurement = selftest[selftest.index("INA228::Measurement m"):selftest.index("INA228::Mode timingMode")]
    summary = selftest[selftest.rindex("\n", 0, selftest.rindex("Selftest result:")):]
    parts.append("void measurementChecks() { Status st; " + reporter + measurement + summary + "}")
    for function in ("runStress", "runStressMix"):
        body = function_block(source, function)
        preflight = body[:body.index("return;") + len("return;")]
        parts.append(f"void {function}Preflight() {{" + preflight + "std::exit(1); }")

    parts.append("int main() {")
    for query in QUERIES:
        parts.append(f"hilCommandStatus=Err::OK; device.configReads=0; query_{query}();"
                     f' std::printf("\\nQUERY {query} %d %u\\n", '
                     "hilCommandStatus == Err::NOT_INITIALIZED, device.configReads);")
    parts.append(r'''
      device.initialized=true;
      device.cfg.calibration.mode=CalibrationMode::EXPLICIT_CURRENT_LSB;
      device.cfg.calibration.shuntMicroOhms=25000;
      device.cfg.calibration.maxCurrentMilliAmps=2500;
      query_cal(); settingsCalibration();
      device.cfg.calibration.mode=CalibrationMode::NONE;
      device.cfg.shuntResistanceOhm=0.01f;
      device.cfg.maxExpectedCurrentA=3.0f;
      query_cal(); settingsCalibration();
      failingSelftest();
      std::printf("SELFTEST %d\n", hilCommandStatus != Err::OK);
      for (Mode mode : {Mode::CONT_ALL, Mode::SHUTDOWN, Mode::TRIG_ALL}) {
        device.cfg.mode = mode;
        device.measurementStatus = Status::Error(Err::MEASUREMENT_NOT_READY, "waiting");
        hilCommandStatus = Err::OK;
        measurementChecks();
        std::printf("SKIPPED %d\n", hilCommandStatus == Err::OK);
        printMeasurement();
        std::printf("READ_PENDING %d\n", hilCommandStatus == Err::MEASUREMENT_NOT_READY);
      }
      hilCommandStatus = Err::OK;
      device.measurementStatus = Status::Error(Err::I2C_TIMEOUT, "timeout");
      measurementChecks();
      std::printf("TIMEOUT %d\n", hilCommandStatus != Err::OK);
      device.measurementStatus = Status::Ok();
      measurementChecks();
      const char* invalid[] = {" -1", "\t-0", "\n-1", "", "4294967296", "2garbage"};
      for (const char* text : invalid) {
        uint32_t value=123;
        const bool accepted=parseU32(text, value);
        std::printf("PARSE_INVALID %d %u\n", accepted, value);
      }
      uint32_t value=0;
      const bool accepted=parseU32(" 0xFF", value);
      std::printf("PARSE_VALID %d %u\n", accepted, value);
      // Negative magnitudes that wrap to 0x40 with 32- or 64-bit strtoul.
      const char* addresses[] = {"0x40", "79", "0x3f", "0x50", "0x140", "64x",
                                 " -4294967232", "-18446744073709551552"};
      for (const char* text : addresses) {
        uint8_t address = 0;
        const bool ok = parseAddressArg(text, address);
        std::printf("ADDRESS %d %d\n", ok, address);
      }
      const Status waiting = Status::Error(Err::MEASUREMENT_NOT_READY, "waiting");
      device.measurementStatus = waiting;
      for (unsigned mode = 0; mode < 16; ++mode) {
        device.cfg.mode = static_cast<Mode>(mode);
        for (bool pending : {true, false}) {
          if (pending && (mode < 1 || mode > 7)) continue;
          std::printf("CASE mode %u pending %d\n", mode, pending);
          device.pending = pending;
          device.rawStatus = pending ? waiting : Status::Ok();
          device.measurementReads = device.rawReads = 0;
          hilCommandStatus = Err::OK;
          measurementChecks();
          std::printf("SELFTEST_STATUS %s\n", errName(hilCommandStatus));
          for (auto command : {printMeasurement, runStressPreflight, runStressMixPreflight}) {
            hilCommandStatus = Err::OK;
            command();
            std::printf("COMMAND_STATUS %s\n", errName(hilCommandStatus));
          }
          std::printf("READS %u %u\n", device.measurementReads, device.rawReads);
        }
      }
      for (Status aggregate : {waiting, Status::Ok()}) {
        std::printf("CASE raw timeout aggregate %s\n", errName(aggregate.code));
        device.cfg.mode = Mode::TRIG_ALL;
        device.pending = aggregate.is(Err::MEASUREMENT_NOT_READY);
        device.measurementStatus = aggregate;
        device.rawStatus = Status::Error(Err::I2C_TIMEOUT, "timeout");
        hilCommandStatus = Err::OK;
        measurementChecks();
        std::printf("SELFTEST_STATUS %s\n", errName(hilCommandStatus));
      }
    }
    ''')
    return "\n".join(parts)


class CliRegressions(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.source = {key: path.read_text(encoding="utf-8") for key, path in SOURCES.items()}
        cls.output = {}
        cls.cases = {}
        with tempfile.TemporaryDirectory(prefix="ina228-cli-") as directory:
            for platform, source in cls.source.items():
                cpp = pathlib.Path(directory) / f"{platform}.cpp"
                exe = pathlib.Path(directory) / f"{platform}.exe"
                cpp.write_text(host_program(source, platform), encoding="utf-8")
                subprocess.run(["g++", "-std=c++17", "-I", str(ROOT / "include"),
                                str(cpp), "-o", str(exe)], check=True, timeout=60)
                output = subprocess.check_output([str(exe)], text=True, timeout=10)
                cls.output[platform], *cases = output.split("CASE ")
                cls.cases[platform] = dict(case.split("\n", 1) for case in cases)

    def test_uninitialized_queries_reject_before_reading_defaults(self) -> None:
        for platform, output in self.output.items():
            for query in QUERIES:
                with self.subTest(platform=platform, query=query):
                    self.assertIn(f"QUERY {query} 1 0", output)

    def test_calibration_reports_fixed_and_legacy_units(self) -> None:
        for platform, output in self.output.items():
            with self.subTest(platform=platform):
                self.assertEqual(output.count("Rshunt=0.025000 ohm  MaxCurrent=2.500000 A"), 2)
                self.assertEqual(output.count("Rshunt=0.010000 ohm  MaxCurrent=3.000000 A"), 2)

    def test_selftest_failure_reaches_hil_status(self) -> None:
        for platform, output in self.output.items():
            with self.subTest(platform=platform):
                self.assertIn("SELFTEST 1", output)

    def test_measurement_wait_guidance_and_status(self) -> None:
        for platform, output in self.output.items():
            with self.subTest(platform=platform):
                for label in ("readMeasurement", "measurement in plausible range"):
                    self.assertEqual(output.count(f"[SKIP] {label} - "), 3)
                    self.assertIn(f"[FAIL] {label}", output)
                    self.assertIn(f"[PASS] {label}", output)
                self.assertEqual(output.count(
                    "Wait for a conversion with shunt and bus enabled, then repeat the command."), 3)
                self.assertEqual(output.count("Run trigger 7, then ready_step 1."), 6)
                self.assertEqual(output.count("SKIPPED 1"), 3)
                self.assertEqual(output.count("READ_PENDING 1"), 3)
                self.assertNotIn("readMeasurement failed", output)
                self.assertIn("TIMEOUT 1", output)

    def test_readiness_for_each_mode_and_outstanding_trigger(self) -> None:
        for platform, cases in self.cases.items():
            for mode in range(16):
                for pending in ((1, 0) if 1 <= mode <= 7 else (0,)):
                    with self.subTest(platform=platform, mode=mode, pending=pending):
                        output = cases[f"mode {mode} pending {pending}"]
                        if pending:
                            note = "Poll ready_step 1 until ready, then repeat the command."
                        elif mode in (11, 15):
                            note = "Wait for a conversion with shunt and bus enabled, then repeat the command."
                        else:
                            note = "Run trigger 7, then ready_step 1. Repeat the command when ready."
                        rows = [f"  [SKIP] readMeasurement - {note}",
                                f"  [SKIP] measurement in plausible range - {note}",
                                f"  [SKIP] readRawSample - {note}" if pending else "  [PASS] readRawSample",
                                f"Selftest result: pass={1 - pending} fail=0 skip={2 + pending}",
                                "SELFTEST_STATUS OK"]
                        self.assertEqual(output.splitlines()[:5], rows)
                        self.assertEqual(output.count(note + "\n  Status: MEASUREMENT_NOT_READY ("), 3)
                        self.assertEqual(output.count("COMMAND_STATUS MEASUREMENT_NOT_READY"), 3)
                        self.assertIn("READS 4 1", output)

    def test_selftest_raw_timeout_still_fails(self) -> None:
        for platform, cases in self.cases.items():
            for aggregate, counts in (("MEASUREMENT_NOT_READY", "pass=0 fail=1 skip=2"),
                                      ("OK", "pass=2 fail=1 skip=0")):
                with self.subTest(platform=platform, aggregate=aggregate):
                    output = cases[f"raw timeout aggregate {aggregate}"]
                    self.assertIn("  [FAIL] readRawSample - I2C_TIMEOUT\n", output)
                    self.assertIn(f"Selftest result: {counts}\n", output)
                    self.assertIn("SELFTEST_STATUS INVALID_PARAM", output)

    def test_stress_checks_one_measurement_before_loop(self) -> None:
        for platform, source in self.source.items():
            for function in ("runStress", "runStressMix"):
                with self.subTest(platform=platform, function=function):
                    body = function_block(source, function)
                    self.assertRegex(body, r"^\s*INA228::Measurement initial\{\};\s*"
                                     r"if \(!readMeasurementForCommand\(initial\).ok\(\)\) return;")
                    self.assertEqual(body.count("readMeasurementForCommand("), 1)
                    self.assertNotIn("MEASUREMENT_NOT_READY", body)

    def test_unsigned_parser_rejects_whitespace_hidden_minus(self) -> None:
        for platform, output in self.output.items():
            with self.subTest(platform=platform):
                self.assertEqual(output.count("PARSE_INVALID 0 123"), 6)
                self.assertIn("PARSE_VALID 1 255", output)

    def test_addresses_are_checked_before_narrowing(self) -> None:
        for platform, output in self.output.items():
            with self.subTest(platform=platform):
                results = [line for line in output.splitlines() if line.startswith("ADDRESS ")]
                self.assertEqual(results, ["ADDRESS 1 64", "ADDRESS 1 79"] + ["ADDRESS 0 0"] * 6)

    def test_stress_loops_allow_lower_priority_tasks_to_run(self) -> None:
        for platform, source in self.source.items():
            for function in ("runStress", "runStressMix"):
                with self.subTest(platform=platform, function=function):
                    body = function_block(source, function)
                    self.assertRegex(body, r"\b(?:delay|sleepMs)\(1\)")
                    self.assertNotRegex(body, r"\b(?:yield|taskYIELD)\(\)")

    def test_failed_arduino_bus_setup_still_prints_prompt(self) -> None:
        setup = function_block(self.source["arduino"], "setup")
        # Every early return must already have exposed the console prompt.
        for prefix in setup.split("return;")[:-1]:
            self.assertIn("printHelp();", prefix)
            self.assertIn("cli::printPrompt();", prefix)

    def test_ready_step_usage_matches_nonzero_budget(self) -> None:
        for platform, source in self.source.items():
            with self.subTest(platform=platform):
                self.assertIn("Usage: ready_step <1..255>", source)
                self.assertNotIn("Usage: ready_step <0..255>", source)

    def test_mode_locals_are_initialized(self) -> None:
        for platform, source in self.source.items():
            with self.subTest(platform=platform):
                self.assertNotRegex(source, r"\bMode\s+mode\s*;")


if __name__ == "__main__":
    unittest.main()
