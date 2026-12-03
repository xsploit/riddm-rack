# Grain Relay factory effects bank

The converter reads the component chunk from each Grain Relay `.vstpreset`, converts its insert ranks to the Rack's rank spacing, copies the shared effect values, and writes a new `.vstpreset` with the Riddm Rack processor class. The source folder tree and names are preserved. Start with a verified Grain Relay release bundle so every included file already represents the corresponding synth preset.

The Rack defaults and parameter detents come from the processor and controller in the target Rack bundle. Build the small host in an x64 Visual Studio Developer PowerShell. Run this from the `work` directory, where `rhythm-rack`, `GrainRelay`, and `vst3sdk` are siblings and Rack has a Release build in `rhythm-rack/build`.

```powershell
$rack = (Resolve-Path 'rhythm-rack').Path
$sdk = (Resolve-Path 'vst3sdk').Path
$sdkLibs = @('sdk_hosting', 'sdk', 'sdk_common', 'base', 'pluginterfaces') | ForEach-Object {
    Join-Path $rack "build/lib/Release/$_.lib"
}
$transfer = (New-Item -ItemType Directory -Force -Path "$rack/factory-transfer").FullName
Set-Location -LiteralPath $transfer
cl.exe /nologo /std:c++20 /Zc:char8_t- /utf-8 /EHsc /MD /O2 /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE /DNDEBUG `
    "/I$sdk" "/I$rack/src" "/I$rack/shared" "$rack/tools/rack_preset_host.cpp" `
    "$sdk/public.sdk/source/vst/hosting/module_win32.cpp" "$sdk/public.sdk/source/common/memorystream.cpp" `
    /Fe:RackPresetHost.exe /link @sdkLibs ole32.lib shell32.lib shlwapi.lib user32.lib
```

Set `$source` to the full path of `Grain Relay.vst3/Contents/Resources/Presets` in the verified release. Run the converter and the independent host checks against the same Rack version the bank will ship with.

```powershell
$bundle = "$rack/build/VST3/Release/Rhythm Rack.vst3"
.\RackPresetHost.exe dump $bundle 'rack-defaults.bin' | Set-Content -LiteralPath 'rack-metadata.tsv' -Encoding UTF8
py -3.12 -B "$rack/tools/convert_grain_relay_presets.py" $source 'Grain Relay' --defaults 'rack-defaults.bin' `
    --metadata 'rack-metadata.tsv' --report 'transfer-report.json'
py -3.12 -B "$rack/tools/test_convert_grain_relay_presets.py" $source 'Grain Relay' 'rack-defaults.bin' 'rack-metadata.tsv'
.\RackPresetHost.exe check $bundle 'Grain Relay'
```

The report identifies bypassed chains, native macros and effect routes, imported Mod A/B CV, and synth-specific routes omitted during conversion. Host MIDI drives note-triggered phase resets. Vocoder patches use the Rack's modulator input or the main stereo split.
