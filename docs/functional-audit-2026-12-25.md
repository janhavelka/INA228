# INA228 functional bug audit

2026-12-25 · [`main` at `cc157b099e2b`](https://github.com/janhavelka/INA228/commit/cc157b099e2b976844f005f5b711823960893127)

**One confirmed calibration bug and one conditional risk when mixing raw and
converted reads.** Both observations reproduced. The original
[two-bug classification](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/docs/functional-audit-2026-12-25.md)
overstates what the accumulator API guarantees.

## Independent review on 2026-12-27

The driver, public headers and tests at `5355e71` matched the audited revision.
All 138 native tests passed with `.\scripts\pio.cmd test -e native`.
A separate C++17 probe used the unmodified driver
and the [native fake bus](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/test/test_basic.cpp#L277-L351)
to exercise the sequences below. No physical clipping or rollover was measured.
Device references use the [TI INA228 datasheet, SLYS021A, Rev. A, May 2022](https://www.ti.com/lit/ds/symlink/ina228.pdf).

### 1. Keep as a medium-severity calibration defect

The [calibration contract](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/README.md#L209-L213)
requires explicit opt-in for an unsafe plan. In the reported case the shunt
drop is only 50 µV. The limiting factor is the signed 20-bit `CURRENT` register
(TI Table 7-12 and §8.1.2, equations 2–4). With `SHUNT_CAL = 1`, the maximum
positive code gives `524287 × 1.52587890625 nA ≈ 0.79999847 mA`.
Injecting that code into the fake bus confirmed the converted limit.

The [planner rounds to whole nanoamps](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/src/INA228.cpp#L414-L443)
before checking capacity. This can change the decision in either direction.
All three calls used `MV_163_84` and `allowUnsafePlan = false`.

| Shunt | Maximum | LSB selection | SHUNT_CAL | Positive limit | Planner result |
| ---: | ---: | --- | ---: | ---: | --- |
| 50 mΩ | 1 mA | Explicit 2 nA | 1 | 0.799998 mA | Incorrectly accepted |
| 50 mΩ | 1 mA | From maximum current | 2 | 1.599997 mA | Correctly accepted |
| 13.3 mΩ | 6 mA | Explicit 12 nA | 2 | 6.015026 mA | Incorrectly rejected |

For the rejected case, a second call with opt-in exposed a reported limit of
only 5 mA. Calculate capacity from the programmed scale before rounding the
display fields. Test all three cases. The first should return `INVALID_CONFIG`
by default. With opt-in it should report `representableCurrentMilliAmps = 0`
(whole mA) and `maxCurrentExceedsCurrentRegister = true`.

### 2. Narrow to a risk for callers tracking totals since reset

The [raw read contract](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/include/INA228/INA228.h#L583-L596)
warns that reading the accumulators can clear evidence. The
[scalar contract](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/include/INA228/INA228.h#L732-L748)
specifies an error when the corresponding overflow bit is observed. TI Table
7-16 specifies that reading each accumulator clears its own bit. Section 8.1.2
describes rollover. The API makes no promise to reject every later read until
reset.

After a verified accumulator reset in `CONT_ALL` with `makeCooperativeConfig`,
the probe set `ENERGY = 50` and `CHARGE = 40` and tested all four combinations
of overflow bits. The table shows the sequence with both bits set.

| Read order | Result |
| --- | --- |
| Before the raw read | Both scalar calls returned `ACCUMULATION_OVERFLOW`. [`readMeasurement()`](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/src/INA228.cpp#L1681-L1712) marked both fields invalid. The bits stayed set. |
| `readRawSample()` | Both overflow flags were true and both validity flags were false. Reading the registers cleared the live bits. |
| Subsequent reads, no reset | Both scalars returned `OK`. The next converted and raw samples marked both fields valid. The diagnostic snapshot still held `0x0C01`. |

With one bit set, only that channel was affected. With neither set, both
channels stayed valid. Callers tracking totals since reset should record any
wrap reported by the raw read. A later `OK` cannot establish continuity.

The proposed rejection until verified reset would strengthen the API. It
would need separate per-channel state
because [acknowledgement clears saved evidence](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/src/INA228.cpp#L993-L1005)
and [sticky events survive reset](https://github.com/janhavelka/INA228/blob/5355e71b02f72d82bdef63e8a35df9ed00be34e2/test/test_basic.cpp#L4835-L4875).

<details>
<summary>Original audit evidence, severity ratings and proposed fixes</summary>

## Scope and evidence

Core C++ driver calibration, converted and raw measurements, accumulator epoch and diagnostics, cooperative jobs, trigger timing, reset and recovery, setters, and related public contracts and fake-bus tests.

Compiled the unmodified driver with g++ in C++17 mode against a focused probe using the repository fake-bus callbacks. Fixed calibration with 50000 micro-ohms, 1 mA maximum and 2 nA requested LSB returned success, SHUNT_CAL 1, reported maximum 1 mA, and exact maximum 0.799998 mA. After verified accumulator reset and injected ENERGYOF/CHARGEOF, readRawSample returned both overflow flags and both invalid validity flags, but subsequent scalar energy and charge reads returned success with 0.012796875 J and 0.000199951 C while the preserved diagnostic snapshot was 0x0C01. Hardware and full CI were not run.

[`src/INA228.cpp:197-313`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L197-L313) · [`src/INA228.cpp:345-444`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L345-L444) · [`src/INA228.cpp:659-858`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L659-L858) · [`src/INA228.cpp:1019-1393`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L1019-L1393) · [`src/INA228.cpp:1395-1476`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L1395-L1476) · [`src/INA228.cpp:1633-2017`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L1633-L2017) · [`src/INA228.cpp:2027-2143`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L2027-L2143) · [`src/INA228.cpp:2246-2454`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L2246-L2454) · [`src/INA228.cpp:2898-2929`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L2898-L2929) · [`src/INA228.cpp:3027-3204`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L3027-L3204) · [`include/INA228/Config.h:113-124`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/include/INA228/Config.h#L113-L124) · [`include/INA228/INA228.h:563-624`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/include/INA228/INA228.h#L563-L624) · [`include/INA228/INA228.h:732-748`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/include/INA228/INA228.h#L732-L748) · [`docs/reference/ina228-device-reference.md:185-223`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/docs/reference/ina228-device-reference.md#L185-L223) · [`test/test_basic.cpp:277-351`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/test/test_basic.cpp#L277-L351) · [`test/test_basic.cpp:4790-4833`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/test/test_basic.cpp#L4790-L4833)

## 1. Rounded calibration plan accepts an unrepresentable maximum current

**Medium severity.** The host recheck accepted the plan at 1 mA despite a computed 0.79999847 mA positive limit. This affects range validation for some quantized plans. Actual clipping was not measured.

[`src/INA228.cpp:394-440`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L394-L440) · [`src/INA228.cpp:601-610`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L601-L610) · [`include/INA228/Config.h:113-124`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/include/INA228/Config.h#L113-L124)

**Reproduction** Call calculateCalibration in EXPLICIT_CURRENT_LSB mode with shuntMicroOhms 50000, maxCurrentMilliAmps 1, currentLsbNanoAmps 2, MV_163_84 and allowUnsafePlan false.

**Observed behavior** The function returns success with SHUNT_CAL 1 and reports that 1 mA is representable. Its actual programmed scale is about 1.526 nA per code, so the positive 20-bit CURRENT limit corresponds to only 0.799998 mA. Rounding the effective LSB to 2 nA before checking capacity falsely passes the required current limit. The driver uses the unrounded effective scale from `_plannedCurrentLsbAmps()` for conversion.

**Recommended fix** Calculate the representable maximum and the exceedance flag from the actual SHUNT_CAL scale before rounding display fields. Preserve rejection of insufficient capacity unless allowUnsafePlan is true.

**Regression test** Assert that the example plan is rejected without the opt-in and reports maxCurrentExceedsCurrentRegister true with the opt-in. Assert the reported capacity agrees with the actual programmed scale.

## 2. After a raw read clears overflow flags, scalar reads can accept wrapped totals

**Medium severity.** A host test observed two invalid raw totals followed by two successful scalar reads. An application relying on the scalar results alone can mistake wrapped values for full totals. The diagnostic history still records the overflow.

[`src/INA228.cpp:1748-1768`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L1748-L1768) · [`src/INA228.cpp:1971-1986`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L1971-L1986) · [`src/INA228.cpp:2001-2016`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L2001-L2016) · [`src/INA228.cpp:2898-2917`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L2898-L2917) · [`src/INA228.cpp:3151-3164`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/src/INA228.cpp#L3151-L3164) · [`docs/reference/ina228-device-reference.md:188-189`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/docs/reference/ina228-device-reference.md#L188-L189) · [`test/test_basic.cpp:302-313`](https://github.com/janhavelka/INA228/blob/cc157b099e2b976844f005f5b711823960893127/test/test_basic.cpp#L302-L313)

**Reproduction** Initialize calibrated continuous mode, verify resetAccumulators, let ENERGY and CHARGE overflow, then call readRawSample followed by readEnergy and readCharge.

**Observed behavior** The raw sample correctly identifies both wrapped values as invalid, but the accumulator reads clear the hardware overflow flags. Subsequent converted reads inspect only fresh DIAG_ALRT and the unchanged epoch and return success for the truncated totals, even though the preserved snapshot still contains both overflow flags. The scalar readings alone cannot establish the total since reset after a wrap.

**Recommended fix** Invalidate each affected accumulator for the current accumulation epoch when overflow is observed, independent of diagnostic-history acknowledgement. Clear that validity state only after a verified accumulator reset. Apply the same validity check to scalar and aggregate reads.

**Regression test** Use the fake bus to set both overflow bits and wrapped values after a verified reset. Read the raw sample, confirm it clears hardware flags, then require both scalar reads to reject and aggregate validity flags to remain false until a verified reset.

</details>
