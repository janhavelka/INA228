# INA228 Documentation

The root `README.md` remains the main user-facing guide; public API details come
from Doxygen comments in `include/INA228/`. This directory contains integration
guidance, vendor reference material, and dated validation/release evidence.

## Integration

- [ESP-IDF integration](integration/esp-idf.md) - native ESP-IDF component,
  example, build commands, and adapter boundary.

## Reference

- [CLI and HIL reference](CLI.md) - shared Arduino/ESP-IDF commands, parsing
  rules, destructive operations, framing, verdicts, and provenance gates.
- [INA228 device reference](reference/ina228-device-reference.md) - compact
  register, scaling, timing, alert, and reset notes used by the driver.
- [Application notes](reference/application-notes.md) - concise relevance notes
  for retained TI application-note PDFs.
- `reference/vendor/` - vendor PDFs retained as source material.

## Validation

- [Validation status](validation/validation-status.md) - current evidence level
  and claim policy.
- [Functional audit review](functional-audit-2026-12-25.md) - calibration range
  checks and the effect of raw reads on accumulator overflow reporting.
- [Hardware evidence summary](validation/hardware-evidence.md) - dated HIL runs
  and why each one is partial evidence only.
- [Hardware validation procedure](validation/hardware-validation-procedure.md)
  - repeatable hardware/HIL procedure and required evidence.
- [Release checklist](validation/release-checklist.md) - version, CI, package,
  documentation, and tag gates.

`validation/hardware/` is the location the validation procedure writes new
per-run reports to. Generated reports and raw serial transcripts are not
committed; [hardware-evidence.md](validation/hardware-evidence.md) keeps the
durable summary of each run instead.

Generated Doxygen output belongs in `docs/doxygen/` and should not be committed.
