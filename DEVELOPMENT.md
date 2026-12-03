# Riddm Rack 0.4.6

Riddm Rack is a Windows x64 VST3 mixer effect for processing bass and other stereo tracks. It opens with every insert bypassed.

## Using the rack

- Click the power switch beside an insert to enable or bypass it. Expand the insert to edit its controls in the signal chain. Drag the grip to change signal order. **Active only** narrows the chain to inserts currently in use.
- Malström Filter A and B each offer LP12, BP12, positive and negative comb, and AM. The separate shaper offers Sine, Saturate, Clip, Quantize, and Noise.
- **Modulation** offers ten LFOs, four AHDSR envelopes and eight macros. Use basic waves, sample-and-hold, drawn and XY shapes, or Lorenz and Rössler motion. LFOs can run free, restart on a note, or play once per note. **Host anchor** follows the DAW's beat grid for tempo-synced retriggered LFOs. **Note Latch** supplies a held note without incoming MIDI.
- Drag an LFO, envelope, macro, or performance source from the modulation deck onto an effect control. Drag the signed depth below the control or **Alt-drag** the control itself. Drag through zero to reverse direction. Click **UNI / BI** or **Shift+Alt-click** the control to choose whether modulation travels in one direction or on both sides of the base value. New routes start bipolar on centered controls and unipolar elsewhere. Right-click a control to select a route, invert its depth, bypass it, or jump to **Matrix**. The Matrix also supports auxiliary scaling and inversion. Route settings and insert order are saved with DAW project state.
- Click the ellipsis in an envelope to edit direct amount and destination, tempo sync, and its segment curves. ENV 2–4 also have starting and ending levels. A retriggered basic, drawn, or XY LFO follows the latest held note and returns to the older note’s elapsed phase when that latest note is released.
- **Bode Frequency Shifter** controls frequency shift, direction, stereo width, feedback delay, and note retriggering. **Utility** handles input polarity, mono bass, filtering, width, balance, and level. Both can move anywhere in the insert chain.
- Utility’s **Steep** response uses fourth-order Linkwitz–Riley high-pass and mono-bass side filtering and second-order Butterworth low-pass. Balance and polarity precede width. The output level applies after the measured dry/wet blend. Older projects and presets open using their saved **Legacy** behavior.
- **+ Compressor** adds an independently editable insert. Use **Copy** to duplicate its settings beside it. Drag either instance to change the signal order, or assign modulation by dropping a source on its controls. Removing an instance clears the routes to that instance.
- A Compressor can run in **Single** or **Multiband** mode. Multiband adds adjustable crossovers, below-threshold compression, and Low, Mid and High trims. The response is based on measured Serum 2 FX fixtures. The rack's wet output still caps at full scale, including makeup gain. [Compressor measurements](ui-0.4/serum2-compressor-reference.md)
- The **Vocoder Modulator** audio input accepts mono or stereo. Connect the carrier to the main stereo input and select Vocoder on the BV512. With the auxiliary input inactive, BV512 uses the main left channel as carrier and main right channel as modulator. With the auxiliary connected, 0% BV512 mix passes the stereo carrier.
- The rack supports up to eight Compressor instances alongside the 34 reorderable legacy inserts. OTT and Pump run after them in that order. OTT exposes individual low, mid, and high band controls. The rack reports 64 samples of latency. Its dry and global bypass paths preserve the input level.
- Theatre Rear uses local measured response assets for 44.1, 48, and 96 kHz. Available responses depend on sample rate.

## Grain Relay factory bank

The preset browser rescans when it opens. It reads the bundled banks and `Documents\VST3 Presets\Riddm Rack\Riddm Rack`, including folders inside that directory. Click the refresh button to rescan in the WebView editor. **Save Preset As** saves the current rack as an editable VST3 preset. Save your edits before switching presets if you want to reuse the edited chain. FL Studio project saves carry the rack's sound settings and selected preset.

The Windows package includes 36 factory presets with active effects. The preset selector restores their effect values, bypass and power modes, and original chain order. Riddm Rack applies each chain to the incoming stereo signal.

Imported Combinator rotaries use Macro 1–4, switches use Macro 5–6, and wheel mappings use MIDI mod wheel. The original ranges and stepped switches are preserved. The MM 01 presets carry their Mod A and B settings into the Sweeper and Echo, including the rotary that changes Mod B rate. Send note events to the rack for the imported modulators to restart on a note.

Use the Vocoder Modulator input for patches that need a separate carrier and modulator signal. The original oscillator and filter audio comes from the instrument, so matching its rendered sound also depends on the audio and MIDI routed to the rack.

## Installing on Windows

Copy the entire `Rhythm Rack.vst3` bundle into `C:\Program Files\Common Files\VST3`. Its bundle name and VST3 class IDs preserve project compatibility with 0.1 and 0.2. The plug-in displays as **Riddm Rack** after a scan in FL Studio's Plug-in Manager. The editor requires the Microsoft Edge WebView2 Runtime and loads its assets from the bundle. Closing the editor keeps its rendered page available while the plug-in instance is open.

## Building and testing

Build `RhythmRack` and `RhythmRackCheck` with Visual Studio 2022 and CMake 3.25 or newer. Set `VST3_SDK_DIR` to a Steinberg VST3 SDK checkout with submodules. The build finds an installed Microsoft.Web.WebView2 NuGet SDK or accepts `WEBVIEW2_SDK_DIR` pointing to an extracted package. Pass the built VST3 bundle to `RhythmRackCheck`. To verify migration from a real 0.1 bundle, pass its path as the third argument and `-` as the second.
