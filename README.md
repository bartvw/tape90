# Tape 90

A cassette effect for the Akai MPC Sample (as a Knob FX) and the other
standalone MPCs: tone shaping, tape saturation, and the dull, wandering
top end of a worn tape.

| Knob | Parameter | Range |
|---|---|---|
| 1 | Tone | 0..100. 0 is full range. Turning it up cuts the lows with a resonant high-pass (about 180 Hz at 50); above 50 the highs go too, ending in a narrow, mid-range "small speaker" sound at 100. |
| 2 | Wear | 0..100. The tape's top end gets duller and starts to drop out and come back at random, a few times a second. 0 is off. |
| 3 | Drive | 0..100. Tape saturation: smooth, odd-harmonic distortion that rounds off peaks. Even at 0 loud input saturates a little; the knob also adds up to about 9 dB of gain to quiet input. |
| SHIFT + 1 | Level | -24..+12 dB output level. |
| SHIFT + 2 | Peak | Meter (read-only): the output peak in dB, or `CLIP` for 2 s after the output goes over full scale. |
| SHIFT + 3 | Sat | Meter (read-only): how much the saturator is squashing the signal right now, e.g. `-3dB`. |

The two meters update about 4 times a second while you hold SHIFT. Turning
their knobs does nothing; the plugin sets them.

There is a fixed tone even with every knob at 0: a slight lift (about
+2 dB), a bump in the deep bass around 22 Hz with a cut below it, and a
gentle presence lift around 10 kHz.

No latency. Silence in gives silence out (there's no hiss).

## Install on an MPC Sample
Needs firmware 1.4.0 or later.
1. In **MIDI Config**, turn on **Dev Enhancements (Beta)** and **Custom
   Plug-In Support**.
2. Enter **SD Card Access** mode and copy the folder
   `uniqid - VST - Tape 90` into a folder named `VST2 Plugins` at the top
   of the microSD card.
3. Eject the card on the computer, then leave SD Card Access mode.
   **Tape 90** is at the bottom of the FX Select list.

## Build
With the [MPC Plugin Builder SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk)
(tested with SDK 1.1 and Zig 0.17.1), run from the SDK's folder:

```
python3 tools/build.py path/to/tape90
```

The MPC version is written to `build/uniqid - VST - Tape 90/` in this
folder. Add `--target desktop` for a macOS VST2 bundle
(`build/desktop/Tape 90.vst`) to try in a desktop host.

## How it works
Both channels get the same processing.

1. **Fixed tone:** a resonant high-pass at 22 Hz with a low shelf (a
   "head bump"), a broad +3.7 dB peak at 10 kHz and a gentle roll-off at
   the very top.
2. **Tone:** a resonant two-pole high-pass whose corner rises with the
   knob (181 Hz, Q 1.4 at 50; 343 Hz at 100). Above 50 a steep high-shelf
   cut (down to -32 dB from 4.8 kHz at 100) fades in.
3. **Drive:** a gain into an arctangent saturator and a gain after it.
   The knob raises the first (0 to +18 dB) and lowers the second, so the
   distortion grows much faster than the level. No oversampling: the
   aliasing of a plain saturator is part of the sound.
4. **Wear:** a one-pole low-pass after the saturator. Its cutoff sits at
   a ceiling (about 5.8 kHz at Wear 50) and, on a clock of a few tens of
   milliseconds, randomly drops two octaves or so and glides back: a
   two-state random process whose rate, ceiling and timing change with
   the knob.

## Disclaimer
This is an independent project. It is not affiliated with, endorsed by or
sponsored by Akai Professional or inMusic. All product names and
trademarks belong to their owners. "VST" is a trademark of Steinberg Media
Technologies GmbH.

## License
MIT; see [LICENSE](LICENSE). The compiled plugin includes the MPC Plugin
Builder SDK's framework, which is MIT-licensed by inMusic Brands, Inc.; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
