# Tape 90: notes for Claude

## What this is
A cassette effect for Akai's standalone MPCs, mainly the **MPC Sample**,
where it runs as a Knob FX. It is a VST 2.4-ABI plugin built with inMusic's
MIT-licensed [MPC Plugin Builder SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk).
Describe it only as "a cassette effect" (README, comments, commit messages).

Signal chain (mono treatment: both channels get identical processing and
share one Wear process):
input → fixed tone (resonant HP 22 Hz + low shelf, 10 kHz peak, one-pole
17.3 kHz) → Tone filters → Drive pre-gain → atan → Drive post-gain → Wear
(dry blended with a one-pole low-pass whose cutoff is moved by a clocked
random process) → Level.

## Files
- `src/Tape90.cpp`: all the DSP and the plugin definition.
- `plugin.json`: name, vendor, uid, version, Knob FX mapping (`knobs`,
  `shiftKnobs`, by parameter **index**).
- `ui.json`: screen layout for the touchscreen MPCs.
- `README.md`, `LICENSE` (MIT), `THIRD_PARTY_NOTICES.md` (the SDK's MIT
  notice; it must ship with every binary release).
- `build/`, `dist/`: build output and release zips, git-ignored.

## Build and test
Run from the SDK's folder. Always pass `--zig` with a pinned Zig: without it
the SDK's `build.py` runs an unpinned `pip install ziglang`.

```
python3 tools/build.py path/to/tape90 --zig /path/to/zig            # MPC (arm32+arm64) + native test build
python3 tools/build.py path/to/tape90 --target desktop --zig ...    # macOS VST2: build/desktop/Tape 90.vst
.sdk-tools/host_sim path/to/tape90/build/native/tape-90.dylib test --sr 44100   # also --sr 48000
```

- `build.py` must report `0 errors, 0 warnings`. `host_sim test` must PASS
  with **0 warnings** at both 44.1 and 48 kHz. The MPC runs at 44.1 kHz.
- Check sound changes by rendering test signals through the native build
  and listening. Say when a change hasn't been heard yet.

## Rules that must not break
- **Identity:** vendor `uniqid` and uid `XwHj` must match between
  `plugin.json` and the code, and never change: the MPC and saved projects
  identify the plugin by them.
- **Parameters:** order and ids are fixed and saved in projects:
  0 `level` (dB), 1 `tone` (0..100), 2 `wear` (0..100), 3 `drive` (0..100),
  4 `peakmeter`, 5 `satmeter` (read-only meters, 0..1). The Knob FX
  mapping refers to these indices. Never reorder; only append.
- **Meters** (`updateMeters()`, `formatValue()`): measured on the audio
  thread, shared through atomics, shown as value text. About 4 times a
  second, only when the shown text changes, the plugin sets the meter
  parameter and calls `notifyHostParameterChanged()`. The DSP must never
  read the meter parameters.
- **Parameter 0 nudge:** the MPC host sets parameter 0 to 1.0 or 0.0 and
  straight back on every prepare. That's why it is Level, and why Level is
  held for 50 ms after `reset()`.
- **Resets** (a double press on Stop makes the MPC suspend and resume, so
  the framework calls `prepare()`/`reset()`): filter states are cleared,
  the input fades in over 5 ms, and the Wear process restarts clear. Nothing
  may boost the first audio after a reset.
- **No latency, no oversampling** (the saturator's aliasing is part of the
  intended sound).
- **Audio thread:** no allocation, locks, logging or file access in
  `process()`. The host processes **in place** (inputs and outputs share
  memory): read a frame's inputs before writing its outputs. Handle any
  block size up to the announced maximum.
- **Design constants** (fixed tone, `kToneDef`, `kPreDb`/`kPostDb`,
  `kWearDef`) set the plugin's character. If you change one, say so and why.
- **Version:** bump both `plugin.json` `"version"` and `info.version`
  (1.1.0 = 1100) together.
- **Public repo hygiene:** no other manufacturers' product names,
  trademarks, code, firmware, audio or data in files, comments or commit
  messages.

## Releases
1. Bump the version (both places), build all targets, run `host_sim` at
   44.1 and 48 kHz.
2. Annotated tag `vX.Y.Z`: what changed, the SDK and Zig versions, and the
   SHA-256 of `VST/tape-90-arm64.so`.
3. Zips (no macOS `._*` metadata; use `ditto --norsrc --noextattr`):
   - `Tape90-X.Y.Z-MPC.zip`: the `uniqid - VST - Tape 90/` build folder
     plus README, LICENSE, THIRD_PARTY_NOTICES.md;
   - `Tape90-X.Y.Z-macOS-VST2.zip`: `Tape 90.vst` plus the same three
     files. It is ad-hoc signed, not notarized: release notes should
     mention `xattr -dr com.apple.quarantine`.
4. GitHub release from the tag, with both zips.

## Installing on an MPC Sample
Firmware 1.4.0+, with **Dev Enhancements (Beta)** and **Custom Plug-In
Support** on in MIDI Config. In SD Card Access mode, copy the build folder
into `VST2 Plugins` at the top of the card, remove macOS `._*` files from
it, eject, then leave SD Card Access mode and re-add the effect. Never use
the SDK's network tools (`mpc_remote.py`, `mpc_firmware.py`) for the MPC
Sample; it installs through the card only.

## How the knobs map
- Tone has design points at 0, 25, 50, 75 and 100 (`kToneDef`, `updateTone()`):
  the two-pole high-pass frequency and Q are interpolated linearly, other
  frequencies in log, gains in dB.
- Drive has design points at 0, 25, 50, 75 and 100 (`driveGains()`), gains
  in dB, linearly.
- Wear has design points at 1.67, 5, 8.33, 16.7, 25, 50, 75 and 100
  (`kWearDef`, `updateWear()`): the blend, the ceiling (log) and the dip
  process. Below the first point the blend fades to 0.
