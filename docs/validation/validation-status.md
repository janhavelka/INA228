# Validation status

## Software verification

These are dated results for the indicated commits. Verify the exact commit
being deployed before relying on its CI results.

| Source | Evidence |
| --- | --- |
| [`92f611c`](https://github.com/janhavelka/INA228/commit/92f611c3196698b55739a9b81c201767a2b274cf), 2026-12-27 | [All six jobs passed](https://github.com/janhavelka/INA228/actions/runs/52099436704), including 151 native tests. |
| [v3.0.4](https://github.com/janhavelka/INA228/releases/tag/v3.0.4), `0b14044`, 2026-09-12 | [Release commit CI passed](https://github.com/janhavelka/INA228/actions/runs/34691050127). |

The December run built the Arduino and native ESP-IDF v6.0.1 examples for
ESP32-S2 and ESP32-S3. It checked the CLI and driver contracts, HIL parser
and exhaustive dry run, version metadata, Doxygen, package contents, README
links and standalone C++17 compilation of the exported driver.

### Calibration and accumulator regressions

The [December 25 audit and December 27 review](https://github.com/janhavelka/INA228/blob/4199ffd02651c6c770bb348d6aa92da6587c2610/docs/functional-audit-2026-12-25.md)
document the behavior before the fixes. Native tests at `92f611c` cover
both ADC ranges, false acceptance and rejection from rounding, exact
`SHUNT_CAL` boundaries and the per-channel validity of wrapped totals.
A verified reset restores eligible totals. Reading raw counts, acknowledging
events or verifying configuration cannot restore a known wrapped total.

Native fake-bus tests exercise driver logic, transaction order, bounded transfer
budgets, failure handling, output atomicity, calibration/diagnostic contracts,
and wrap-safe timing. They do not prove electrical timing, signal integrity,
silicon behavior, scheduler integration, or measurement accuracy on hardware.

## Physical evidence

[Hardware evidence](hardware-evidence.md) preserves the dated summary of the
available low-voltage ESP32-S3 runs: the 2026-07-31 dirty-worktree migration
sweep and short shakedown, plus a 2026-08-04 clean-commit targeted suite and
dirty-worktree CLI smoke run. They had no FAIL or UNKNOWN verdicts, but all
predate the current source and omit the release gates listed below. Historical
v2 results do not validate v3.

Release-grade hardware validation is not claimed. No retained evidence covers
the current clean commit across controlled transport faults, ALERT-pin capture,
reference-instrument accuracy, controlled power cycling, both shunt ranges,
ESP32-S2 and native ESP-IDF hardware, and a clean eight-hour soak.

## Claim rules

- **Implemented** means the behavior exists in the source tree.
- **Native-tested** means host tests passed; it does not mean hardware ran.
- **Built** means the named framework/target compiled and linked.
- **CI verified** requires a successful run for the exact cited commit.
- **Historical HIL** applies only to its recorded commit, firmware, and fixture.
- **Hardware validated** requires dated, commit-linked logs with complete setup,
  procedure, expected/actual results, and equipment details.

Do not describe the library as production-ready, field-proven, 85 V safe, or
release-grade hardware validated without matching evidence. The INA228 and its
ALERT output are monitoring components, not certified safety functions.

## Remaining hardware release gates

- Run the framed exhaustive HIL suite from the final clean commit with no FAIL
  or UNKNOWN verdicts.
- Exercise removal/reappearance, NACK phases, timeouts, bus faults,
  cancellation, reset, and application-owned recovery.
- Capture ALERT behavior and controlled reset/power-cycle results.
- Complete a clean eight-hour framed soak.
- Validate the approved product calibration and external-owner integration.
- Complete high-voltage/electrical safety review and independent protection
  validation.

Use the [hardware validation procedure](hardware-validation-procedure.md) for
the required setup and evidence format.
