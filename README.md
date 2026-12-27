# pikocore

[![build](https://github.com/schollz/pikocore/actions/workflows/build.yml/badge.svg)](https://github.com/schollz/pikocore/actions/workflows/build.yml)

pikocore is a hackable, open-source, lo-fi music mangler based on the Raspberry Pi Pico.

![img](https://user-images.githubusercontent.com/6550035/276962341-4c0065e4-f0cf-4315-9de2-e26aa2ebe1e7.jpg)

read more here: https://pikocore.com

## diy

- [Website](https://pikocore.com)
- [Schematic](https://infinitedigits.co/img/pikocore_schematic.png)
- [Bom](https://infinitedigits.co/wares/pikocore/#bom)
- [Source code](https://github.com/schollz/pikocore)
- [Firmware](https://infinitedigits.co/wares/pikocore/#firmware)
- [Instructions for uploading firmware](https://infinitedigits.co/wares/pikocore/#update)
- [Video demonstration](https://www.youtube.com/watch?v=mKPq1Chm9Tg)
- [Video DIY guide](https://www.youtube.com/watch?v=VG0q74ASlLQ)

## usage

### PikoBeats Core

The Core candidate is a PCM16, eight-track sequencer, not the original
pikocore loop player. Build D32 with:

```fish
devenv shell -- bash -lc 'cmake -S . -B build -G Ninja -DPIKO_CLEAN_AUDIO=ON -DPIKO_FIR_2X=ON -DPIKO_USB_MIDI_OUT=OFF -DPIKO_USB_CONTROL=OFF -DPIKO_AUDIO_RENDER_GUARD_FRAMES=32 && cmake --build build'
```

Run this in the repository root. The program-only `build/pikocore.uf2` leaves
the sample bank and saved Extended sessions intact.

| Hold | PRG | A | B |
|---|---|---|---|
| Track 1–8 | Sample | Pattern (resets phase) | 16-step rotation |
| SHIFT alone | Tempo 50–305 BPM | Selected track pitch ½×–2× | Selected track level |
| SHIFT + track 1 | Master | — | — |
| SHIFT + track 2 | Clock source | — | — |

Clock source: PRG left selects internal tempo with automatic analog Sync IN;
right selects GPIO MIDI clock. This is separate from optional USB-MIDI OUT.
Sample and pattern selectors use equal-width zones, first at the left stop,
last at the right stop, without wrapping. PRG selects only slots in the
current bank. If a smaller bank no longer contains a track's assigned slot,
that track is silent and its LED does not flash; hold the track and move PRG
to assign an available sample. Assignment numbers are otherwise preserved.

B has 16 equal-width positions: rotate the selected pattern by 0–15 whole
sixteenth-note steps. It does not restart the transport or accumulate turns.
Symmetric patterns can sound identical at several positions; positions are
not deduplicated. Changing A resets the rotation to zero.

Core has no effect pages, double-SHIFT pages, session pickers or settings
writes. Unassigned SHIFT chords do nothing. Settings are RAM-only and return
to defaults on reboot. Existing saved sessions are not erased or loaded.
After losing external clock for more than two seconds, old voices are cleared;
the first returning pulse starts the pattern at its first step.

The loader uses PCM16 v3 at 22,050 Hz. Its bundled legacy firmware downloads
are **not** Core D32 images. See `CORE_AUDIO.md` for verified images, timing
measurements and remaining hardware acceptance limits.

### prerequisites

First install Go and then install pre-reqs:

```
make prereqs
```

This will install `clang-format`, `cmake`, the pico toolchain, `gcc`, `python`, and other useful packages.

### build

```
SAMPLE_RATE=31000 make
```

The audio is taken from the `audio2h/demo` folder. You can edit the `Makefile` to choose a different folder. The max sample rate is 31khz, but if that doesn't work, try reducing it.

If you are using a 2mb pico, then you should do `make build2` (the default is 16mb).

Then upload the `build/pikocore.uf2` to your pico.

### customization

The clean Core build (`PIKO_CLEAN_AUDIO=ON`) uses USB CDC (`2e8a:4001`)
by default. Set `PIKO_USB_MIDI_OUT=ON` to send track hits as MIDI notes
(`2e8a:4009`, also used by legacy). The loader accepts both IDs. Clock
input on the physical Sync jack is independent of USB-MIDI. See
`CORE_AUDIO.md` for build profiles, measurements and limitations.

On stock pikocore v2.4 the RGB LED mixes knob A (red) and knob B (blue).
PikoBeats initializes the WS2812 on GPIO23 when `WS2812_ENABLED=1` but
does not send it a color. The eight track LEDs are separate.

If you want to use MIDI instead of clock in (requires [itty bitty midi](https://ittybittymidi.com)) then set `MIDI_IN_ENABLED=1` in the `target_compile_definitions.cmake` file.

If you have a V2 PCB layout where the Function A and Function B knobs are swapped, set `PCB_V2_LAYOUT=1` in the `target_compile_definitions.cmake` file.

## dev

You can open a minicom terminal by running `make debug` after switching on `DEBUG_X` flags in `main.cpp`.

Easing functions generated with: https://editor.p5js.org/schollz/sketches/l5F_ZWjZM
