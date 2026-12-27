# INA228 Documentation

Start with the [driver guide](../README.md) for installation, calibration and
the cooperative API. Public API contracts are in `include/INA228/`.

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
- `reference/vendor/` contains the source PDFs in a repository checkout.
  The PlatformIO package omits them.

## Validation

- [Validation status](validation/validation-status.md) - dated software checks,
  calibration and accumulator regression evidence, and hardware limitations.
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
