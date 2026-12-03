# Rhythm Rack effects reference

## Shrub and Serum

Shrub's editor serves JavaScript for the interface and parameter bindings. The audio wrapper loads `shrub.wasm`, the compiled FM‑1 synth engine. The published files carry Xfer's all-rights-reserved notice, and I found no source repository or reuse license from Xfer. [Shrub](https://shrub.audio/) · [Editor](https://shrub.audio/editor/)

Shrub documents seven serial slots with separate module selection, order, and bypass. Its effects cover modulation, distortion, three delay modes, reverb, EQ, filtering, widening, and single- or three-band compression. Pump applies a tempo-locked gain envelope. Its release is a fraction of a cycle, its curve shapes the recovery, and its position determines whether earlier effects get ducked. [Shrub Operation Guide](https://shrub.audio/guide/#fx)

Serum 2 adds repeated modules, three internal FX paths, frequency and mid/side splitters, and presets for the rack and individual modules. Its chorus documents two tap pairs and switchable low- or high-pass filtering on the wet signal. Its compressor supports single-band and independent three-band upward and downward dynamics. Xfer identifies crossover frequencies and upward controls as differences between standalone OTT and Serum 1 FX. [Serum 2 User Guide](https://www.xferrecords.com/manual/serum-2/docs) · [What's New in Serum 2](https://static.xferrecords.com/Serum%202%20What%27s%20New.pdf) · [Xfer on Serum FX and OTT](https://www.xferrecords.com/forums/general/serum-fx-multiband-compressor-ott)

## Existing project DSP

The shared Grain Relay insert engine provides the Reason-derived chorus, phaser, delay, Scream damage and body stages, and the supporting filters, dynamics, vocoder, and reverb. The installed Xfer OTT 1.3.7 was previously measured with impulses, tones, and level steps at 44.1, 48, and 96 kHz. Its measured crossover, phase, gain, and time behavior supports the rack's separate OTT model. [Shared insert engine](shared/insert_effects.cpp) · [OTT measurements](../ott-reference/OTT-REFERENCE.md)

## Installed Serum measurements

The Steinberg SDK host initialized SerumFX 1.3.6.8 and found 2,397 automation parameters and one audio bus in each direction. Serum 2 FX 2.1.1 exposed a stereo input and output and 2,623 parameters. Its empty rack passed the stereo test impulse at unity, with zero reported latency. Its empty FX slots expose generic automation parameters, so the module tests below use the independently addressable effects in SerumFX 1.3.6.8. [SDK fixture host](../ott-reference/ott_probe.cpp)

The probe ran each case in a fresh instance, sent a left-only −12 dBFS impulse after one second of silence, and recorded both outputs. Peak offsets are samples relative to the input impulse. Delay used full wet, unsynced independent times, and nonzero feedback. Delay routing was repeatable across both sample rates.

| SerumFX case | 48 kHz | 96 kHz |
| --- | --- | --- |
| Empty rack | L at 0, unity | L at 0, unity |
| Normal delay | First strong L peak +37 | First strong L peak +75 |
| Ping-pong | L +37, R +396, L +434, R +793 | L +75, R +794, L +870, R +1589 |
| Tap → Delay | First strong peak +396 on both channels | First strong peak +794 on both channels |
| Chorus | Two main L peaks +286, +380 | Two main L peaks +493, +705 |
| Flanger | First delayed L peak +103 | First delayed L peak +112 |

The 48 kHz compressor check used a stereo 500 Hz tone and measured RMS gain after a one-second settle. Single-band mode gave +0.00 dB at −36 dBFS and −6.49 dB at −6 dBFS. Multiband mode gave +2.97 dB and −16.04 dB respectively. This confirms upward and downward action at the tested settings. A single tone cannot identify crossover or detector behavior.

<details>
<summary>Fixture settings and limits</summary>

All values are normalized VST3 automation inputs. Each line gives `parameter ID` and `value` pairs. Defaults apply to other controls.

```text
Delay      124 1 126 1 127 0 129 .2 130 .35 131 MODE 132 .35 158 1
Chorus     116 1 118 0 119 .5 120 .25 121 0 122 0 123 1 157 1
Flanger    103 .5 105 0 106 .5 107 0 108 0 155 1
Phaser     109 .5 111 0 112 0 113 .5 114 0 115 0 156 1
Compressor 135 .5 136 .75 140 MULTIBAND 159 1
```

Delay `MODE` was `0` for normal, `.5` for ping-pong, and `1` for tap. Compressor `MULTIBAND` was `0` or `1`. Set `OTT_PROBE_COM=sta`, `OTT_PROBE_STEREO_CAPTURE=1`, and `OTT_PROBE_QUEUE_ONLY=1` when running the existing probe. The phaser check observed a changed impulse, with no stage count or sweep fit established. These fixtures establish specific original plug-in behaviors. A full match would require sweeps across parameters, input levels, tempo, start phase, and automation, followed by comparisons against the rack.

</details>
