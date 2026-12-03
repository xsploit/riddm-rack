# Riddm Rack

A Windows VST3 effects rack by **SUBSECT** for riddim bass and sound design. Put it after your synth to shape the movement of a square-four, turn a sustained note into a wonk, or save an entire effects chain as a preset.

![Riddm Rack showing the Riddim Yonk 1 preset, distortion, chorus, phaser, envelopes, and an LFO](riddm-rack.png)

## What’s inside

- **Bass shaping** with positive and negative comb filters, AM filtering, waveshaping, and distortion with separate Damage, Cut, and Body sections.
- **Effects chains** with reorderable inserts, including chorus, phaser, delay, EQ, reverb, vocoder, frequency shifting, and stereo tools. Add multiple compressors with single-band and multiband modes, plus dedicated OTT and Pump processors.
- **Drag-and-drop modulation** with ten LFOs, four AHDSR envelopes, eight macros, and a 64-route matrix. Reverse a route’s depth, switch between unipolar and bipolar, or scale it with a second source.
- **MIDI and tempo** with note retriggering, Note Latch, tempo divisions, and host-anchored LFO timing. MIDI, input level, and sidechain signals can drive modulation.
- **Preset and project recall** for effect order, settings, and modulation. The editor remembers the selected tab when you close and reopen the same plug-in instance.

## Install on Windows

The **0.4.7 preview** requires a 64-bit VST3 host and the Microsoft Edge WebView2 Runtime. [Download WebView2](https://developer.microsoft.com/en-us/microsoft-edge/webview2/#download-section)

1. Open [the 0.4.7 release](https://github.com/xsploit/riddm-rack/releases/tag/v0.4.7) and download `Riddm-Rack-0.4.7-Windows.zip`.
2. Save your project and close your DAW. Extract the full ZIP and run `Install.cmd`. The installer places `Rhythm Rack.vst3` in `C:\Program Files\Common Files\VST3`.
3. In FL Studio, open **Options → Manage plugins** and scan for installed plug-ins. Add **Riddm Rack** to an effect slot on the mixer track receiving your synth. [Image-Line plug-in installation guide](https://www.image-line.com/fl-studio-learning/fl-studio-online-manual/html/basics_externalplugins.htm)

## Make a patch

1. Load **Riddim Yonk 1** from the preset picker to hear the rack in action, or enable an insert to build a chain from scratch.
2. Drag an LFO onto filter frequency or another effect control. Edit the signed depth under the control. Right-click for route options or open **Matrix** to see the full routing.
3. Use **Save** in the preset bar to keep the chain as a reusable `.vstpreset`. Save your DAW project to recall the rack in that project.

### MIDI and audio modulation

Drag a chip from **MIDI / AUX** onto a control to create a route. You can also click a chip to select it, then right-click a destination control and choose **Assign**. MIDI sources respond when your host sends notes or controller data. In FL Studio, match a **MIDI Out** channel's port to the Rack wrapper's **Input port**. **Note Latch** provides a held trigger for note-driven modulation when you are working with audio alone. [FL Studio MIDI Out setup](https://www.image-line.com/fl-studio-learning-content/fl-studio-online-manual/html/plugins/MIDI%20Out.htm)

### Presets

The installer includes **36 factory effect presets**. For the full **196-preset** bank, including the MMO series, download `SUBSECT-Riddm-Rack-Presets.zip` from the release and extract its folder into `VST3 Presets\Riddm Rack\Riddm Rack` inside your Documents folder. Click the refresh button next to the preset picker.

## Feedback

For a bug report, include your Riddm Rack version, Windows version, DAW version, and the exact steps to reproduce it. For an audio issue, include the sample rate, buffer size, and which preset or inserts you used.

## Build from source

The CMake project, C++ source, WebView editor, resources, and host tests are in this repository. [Build and engineering notes](DEVELOPMENT.md)
