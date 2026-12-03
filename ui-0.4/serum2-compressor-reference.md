# Serum 2 FX compressor reference

These offline renders used the installed Serum 2 FX 2.1.1 VST3 effect class at 48 kHz and 120 BPM, with interleaved stereo sine waves processed in 128-sample blocks. Gain is an output/input RMS ratio over the final second of each two-second tone. The native plug-in includes a low-frequency host-path rolloff even with the module dry. The Riddm compressor models the module and has no added host-path rolloff.

The installed factory compressor presets identify module type 5 and state key `FXComp`. `kParamMultiband` selects Single (0) or Multiband (1). The native state keys used here are `kParamThresh`, `kParamRatio`, `kParamAttack`, `kParamRelease`, `kParamMakeup`, `kParamWet`, `kParamXoverLow`, `kParamXoverHi`, `kParamRatioBelow`, and `kParamGain1`. The threshold state encoding is nonlinear and varies by mode. Riddm uses a direct dB threshold.

## Static gain

Each native fixture below uses a 10 ms attack, 100 ms release, unity makeup, and 100% wet. For Single the native threshold field is 0.316227766 and ratio is 4. A fit of `60 * log10(1 - plainThreshold)` gives a physical Single threshold near −9.9 dB for that fixture. Multiband uses native threshold 0.1, a 4:1 ratio, 200 Hz and 2500 Hz crossovers, and 75% below-threshold amount. For the Multiband comparison, Riddm uses −2.75 dB. The crossover and trim fixtures use unity ratio and 0% below-threshold amount at the same crossovers.

| Fixture | Input | Native gain | Riddm gain |
| --- | --- | ---: | ---: |
| Single, 500 Hz | −36 dBFS | +0.001 dB | 0.000 dB |
| Single, 500 Hz, right input 20 dB below left | 0 dBFS left | −6.744 dB both channels | −7.216 dB both channels |
| Multiband upward, 500 Hz | −36 dBFS | +18.853 dB | +19.442 dB |
| Multiband unity, 200 Hz | −24 dBFS | −0.067 dB | −0.055 dB |
| Multiband mid trim +6 dB, 500 Hz | −24 dBFS | +5.868 dB | +5.868 dB |

With the native 75% below control, an 8 kHz input at −48/−36/−24/−12 dBFS measured +31.046/+22.231/+13.730/+5.300 dB. Gain approached +36 dB with a −60 dBFS tone. Applying the same below control in Single had no measurable effect. Per-band fields in factory presets allow additional shaping, including below-threshold expansion. Riddm implements the shared upward control, a fitted per-band threshold offset, a +36 dB cap, and independent band trims.

## Crossover and parallel blend

The native unity Multiband fixture gave the same complex response within measurement rounding at 0%, 50%, and 100% wet. For example, 200 Hz measured −0.067 dB and +176.99°, while 500 Hz measured −0.033 dB and +37.50°. The matching crossover phase allows the dry path to blend with per-band compression without adding a second phase response. Riddm models this with a sequential pair of fourth-order Linkwitz–Riley crossovers and blends in each band before summing. The second crossover processes the upper output of the first crossover.

Single uses a stereo-linked peak follower. Multiband links left and right within each band and tracks each band's dynamics independently. Riddm has no lookahead or added sample delay. Its attack, release, peak follower, and upward offsets are an approximation based on the static observations. Transient envelopes, every per-band graph edit, and the separate true-peak limiter remain outside this model.

## Reproduction

Use the existing [native probe](../test/serum2_native_probe.cpp) to dump an Init state and [fixture builder](../test/serum2_fx_fixture.py) to insert the module in MAIN. A JSON module list for the Single fixture is below. For Multiband set `kParamThresh` to 0.1 and add `kParamMultiband: 1`, `kParamXoverLow: 200`, `kParamXoverHi: 2500`, and `kParamRatioBelow: 0.75`. The 1176 Glue and MB OTT factory presets supplied the state key names. Fixture states and audio remained on the test host.

```json
[{"type":5,"FXComp":{"plainParams":{"kParamThresh":0.316227766,"kParamRatio":4,"kParamAttack":10,"kParamRelease":100,"kParamMakeup":1,"kParamWet":100}}}]
```
