# Audio quality measurements on the existing board

The immediate goal is to identify the dominant audible limitations of the clean
audio path before changing it. The diagnostic kit changes **only the sample bank**:
it preserves the firmware pages of `build/pikocore.uf2` byte for byte and leaves
the settings sector out of the UF2. It replaces the existing bank; unused old
audio beyond the new bank is not erased, but is no longer referenced.

## Generate and check

Node >=22.18 is required for native TypeScript stripping. The generator uses the
production TypeScript bank builder/parser rather than another implementation.
Run from the repository root:

```fish
node --test tests/audio_quality_bank_test.mjs
devenv shell -- bash -lc 'cmake -S . -B build -G Ninja -DPIKO_CLEAN_AUDIO=ON -DPIKO_USB_MIDI_OUT=OFF -DPIKO_USB_CONTROL=OFF -DPIKO_FIR_2X=OFF -DPIKO_AUDIO_RENDER_GUARD_FRAMES=32 && cmake --build build'
node tools/audio_quality_bank.mjs
devenv shell -- picotool info -a build/pikocore-audio-tests.uf2
```

Outputs: `build/pikocore-audio-tests.{uf2,pikobank,json}`. The manifest contains
hashes of both firmware files, the bank and combined UF2. The generator targets
the project's current 16 MiB board and 512 KiB firmware reserve, not every Pico.
Keep the matching source snapshot and BIN with measurements.
The original endpoint and 11-signal UF2 files embed the pre-clock-fix
firmware (`60d052a1…`). Use the `.pikobank` alone to keep a newer program,
or regenerate the combined images with the intended build. Always compare
the selected BIN with the manifest **before** loading a combined image.

## Exact USB controls

Optional clean firmware only, default **OFF**. Build from the repository root.
Save the paired program-only artifacts before restoring the ordinary build;
archive earlier versions before reusing the same filenames.

```fish
devenv shell -- bash -lc 'cmake -S . -B build -G Ninja -DPIKO_CLEAN_AUDIO=ON -DPIKO_USB_MIDI_OUT=OFF -DPIKO_USB_CONTROL=ON -DPIKO_FIR_2X=OFF -DPIKO_AUDIO_RENDER_GUARD_FRAMES=32 && cmake --build build'
and cp build/pikocore.bin build/pikocore-control.bin
and cp build/pikocore.uf2 build/pikocore-control.uf2
and cp build/pikocore.elf build/pikocore-control.elf
and devenv shell -- bash -lc 'cmake -S . -B build -G Ninja -DPIKO_USB_CONTROL=OFF -DPIKO_USB_MIDI_OUT=OFF -DPIKO_FIR_2X=OFF && cmake --build build'
```

For an authorized deployment use `AGENTS.md` with `build/pikocore-control.uf2`
and **`build/pikocore-control.bin`**. The clock probe is a different image.
Disconnect Web Serial. On Linux use Python 3.12+ (standard library). With
multiple boards specify the physical port, e.g. `--usb-path 3-1` before `show`
or `set`. The tool prints JSON; the first element of `tracks` is track 1.

```fish
python3 tools/piko_control.py show
```

Example for an authorized one-track test on `03-response` without external
Sync: lower monitor volume, silence future triggers on all tracks, then
enable sample 0 (100 Hz) on track 1 at the startup level.

```fish
python3 tools/piko_control.py set --track all --pattern 0 --phase 0 --pitch 4096 --level 250 --master 1024 --bpm 120
and python3 tools/piko_control.py set --track 1 --sample 0 --pattern 15
```

- `--track 1`…`8` or `all` is required for track edits. `--sample` is
  zero-based within the active bank. `--pattern 0..53` resets phase as A
  does, then optional `--phase 0..63` sets the internal phase. Core's physical
  B now selects 16 whole-step rotations (internal phases 0, 4, …, 60);
  the diagnostic command retains finer resolution. Pattern 0 is empty, 15 is
  four hits, 52 is 15/16, 53 is 16/16. `--pitch 2048..8192` (4096 native),
  `--level 0..1000`. For globals alone omit `--track`: `--master 0..1024`,
  `--bpm 50..305`. A BPM edit under external sync rejects the entire edit.
- Only RAM is edited. There is no session save, button injection, ADC change,
  transport reset or voice restart. A playing voice retains its cursor. Allow
  old tails to finish and at least one full trigger interval before measuring.
  Physical controls and explicit session saves remain live. A reboot discards
  unsaved changes. Readback confirms parameters, not the analog signal.
- CDC at 115200 with DTR: `X` → `SYNC`, `?` → one `CTRL1` line with decimal
  sample count, BPM, master and eight groups of sample, pattern, phase, pitch,
  level. `!` takes eight consecutive four-digit lowercase hex values (target
  0 for all or 1..8, five track fields, BPM, master; `ffff` skips a parameter)
  and LF. The firmware validates the complete edit and returns the resulting
  `CTRL1` snapshot. The tool requires a successful query before editing, then
  verifies the response and another query. On timeout check with `show`;
  do not replay uncertain edits. `ERR` may indicate a paused stream, invalid
  request or external tempo. A missing `CTRL1` reply can mean unsupported firmware.

For the hardware A/B keep the bank, settings and audio route identical.
Compare `D` before and after the same load, including the idle client and
repeated `show`. Check underruns, lost events and minimum headroom; use the
same time from reboot when comparing cumulative maxima. This path does not
test pickup, physical buttons or endpoint reachability.

## B → D → B: output interpolation

Use the control build above with `PIKO_FIR_2X=OFF` for B and `ON` for D.
Keep `PIKO_USB_MIDI_OUT` identical for all three runs. The December captures
used CDC alone (the default, `OFF`); use `ON` for controller tests. Keep new pairs under
distinct stems; the measured `pikocore-control-pwm2` and `pikocore-control-fir2`
predate MIDI reintegration. Confirm `SR_MILLIHZ 22049071`,
`PWM_HZ 44098` and `LATENCY_FRAMES` 64/74/64 at guard 32. The input bank and
the renderer still operate at the original rate. Keep monitor volume down
for the high tones. On `03-response` use track 1 alone, pattern 2, phase 0,
pitch 4096, level 1000, master 1024, 120 BPM. Capture slots 1 (silence), 0
(100 Hz) and 2 (5 kHz). Compare relative levels of the image at 17.05 kHz,
the second harmonic and the remaining energy in 20 Hz–20 kHz. Record the
fundamental separately: the two output holds have different frequency responses.
Then compare eight voices on sample 0, pattern 53, level 31, 305 BPM. Save
stats before restoring controls. A separate 9 kHz test requires `04-high-sweep`.

## Endpoint banks for hands-on tests

Run `node tools/audio_quality_bank.mjs --pairs` from the repository root with
the clean build above. This creates five `build/pikocore-ab-*.{pikobank,uf2,json}`
kits. Use **one kit at a time**. The `.pikobank` is enough if the verified
PCM16 firmware is already installed. In the local loader use Connect → Open bank
backup → Upload → Read. Each Upload replaces the entire previous bank. The
corresponding `.uf2` combines the same code and that one bank for BOOTSEL.

| Kit suffix | PRG fully left (boot) | PRG middle | PRG fully right |
|---|---|---|---|
| `01-levels` | 1 kHz −12 dBFS | silence | 1 kHz −3 dBFS |
| `02-quiet` | 1 kHz −36 dBFS | silence | 1 kHz −60 dBFS |
| `03-response` | 100 Hz −12 dBFS | silence | 5 kHz −12 dBFS |
| `04-high-sweep` | 9 kHz −12 dBFS | silence | 4 s sweep (see timing below) |
| `05-timing` | single impulse | silence | 71.3 Hz retrigger |

Reduce monitor volume before loading: the first track starts on the **left
signal**, not silence. Use the three-slot `L`, `C`, `R` kits with Core's
equal-width PRG selector: `floor(3 * adc / 4096)`. Older firmware through
`1ebe125` needs the old four-slot kits with a duplicate `R_max`. On the new
selector those old kits start the right signal at the midpoint, not at 2/3.
Hold track 1 **without SHIFT** and move PRG from the middle to the intended
stop to release pickup. Keep A and B still. Allow at least one full trigger
interval after changing zones before measuring, since selection can change an
already playing sample. For controlled comparisons use native pitch, fixed
master and track level, and the same interface gain. Confirm `01-levels` gives
1 kHz at both stops and about 9 dB difference. Use the center for the noise
reference. The numbered 11-slot instructions below apply to the original kit.

## Signals

Names start at `00`; the loader may display its list starting at 1.
Levels below are sine **amplitude relative to PCM full scale**, not measured
analog dBFS. A sine's RMS is 3.01 dB lower before PCM rounding.

| Name prefix | Signal | Purpose |
|---|---|---|
| 00 | Digital zero, 2 s | Output background with an active silent voice |
| 01 | 1 kHz, −12 dBFS, 2 s | Reference level, harmonics and spurs |
| 02 | 1 kHz, −3 dBFS, 2 s | High-level distortion and headroom |
| 03 | 1 kHz, −36 dBFS, 2 s | Low-level linearity and PWM quantization |
| 04 | 1 kHz, −60 dBFS, 2 s | Quiet-signal behavior |
| 05 | 100 Hz, −12 dBFS, 2 s | Low-frequency roll-off |
| 06 | 5 kHz, −12 dBFS, 2 s | High-frequency response and images |
| 07 | 9 kHz, −12 dBFS, 2 s | Near-band-edge behavior |
| 08 | Log sweep 20 Hz–10 kHz, −12 dBFS, 4 s | Relative frequency response |
| 09 | One PCM frame at −12 dBFS, delayed 50 ms | Impulse response, not a sine-level test |
| 10 | 71.3 Hz, −12 dBFS, 2 s | Deliberately nonzero waveform at a 500-ms retrigger |

No normalization, dither or browser WAV decoding is used. Frequencies are nominal
at 22050 Hz; actual playback follows the board's clock. All regular tones cross
zero at exact 500-ms boundaries in the source PCM. Use native pitch: arbitrary
pitch or a different trigger interval invalidates that coherence assumption.
The low-level PCM tones already include 16-bit rounding; do not attribute every
measured harmonic exclusively to the output stage.

## Hardware procedure: first three recordings

1. If needed, back up the current bank before replacement: in the PCM16 loader,
   Connect → Read → Save bank backup. Do not select a legacy firmware download.
2. Lower monitor/speaker volume. Disconnect external Sync/MIDI. Keep the same
   cable and Focusrite Input 2 as in the previous comparison. Record the input
   mode, gain setting, USB/power arrangement, and leave them unchanged within
   this measurement run.
3. If the current clean firmware is already verified, the bank-only route is
   Connect → Open bank backup → choose `pikocore-audio-tests.pikobank` → Upload.
   Do not import it as WAV. Otherwise use the BOOTSEL procedure in
   `AGENTS.md` (USB access and firmware deployment). With this firmware the
   loader's **Boot** button requests BOOTSEL. With unprivileged access and
   one connected board, use these files for the original 11-signal test:

   ```fish
   set uf2 build/pikocore-audio-tests.uf2
   set bin build/pikocore.bin
   ```

4. Follow the load, readback, comparison and reboot steps in `AGENTS.md` with
   the selected pair of files. Both program hashes must match the manifest's
   `firmwareBinSha256`. In normal mode confirm the 11 signal names (four for
   endpoint banks) with a loader Read; the saved bank backup should match
   `bankSha256` byte for byte.
5. On a fresh boot, the source initializes native pitch, BPM 120, master maximum,
   sample level 250, and only the first track active. Its initial sample is
   `00_silence`. Do not load a session. Select the first track, then hold SHIFT
   and move only B to the middle and then fully clockwise to engage pickup and
   request maximum sample level. Leave A untouched
   so pitch remains exactly native. Do not alter master or tempo.
6. With only this track active, record `00_silence` for 5 s. Then select
   `01_1000Hz_m12dB` by holding the first track and turning only PRG.
   Confirm the actual tone in the capture; knob position alone does not establish
   the selected signal. Leave pattern and phase knobs untouched.
7. Check the −12 dBFS tone's recording peak before selecting `02`. Allow at least
   12 dB of recording headroom (target peak no higher than −12 dBFS); `02` is
   nominally 9 dB louder. If gain must change, repeat the silence and reference
   recordings at the new gain, then freeze it.
8. Record 5 s of `01`, then 5 s of `02`. Stop if the interface reports overload
   or the captured waveform approaches full scale. Do not increase monitor
   volume to evaluate the quiet tests.

The agent does not start recordings until the user requests them. A complete
WAV and correct input selection must be checked after each capture. Exclude
recorder startup padding, signal changes and retrigger boundaries from steady
sine distortion measurements.

## Next measurements and decisions

- At the same controls and interface gain, record `03`/`04`, `05`/`06`/`07`,
  then compare amplitude, harmonic energy, residual noise and discrete spurs.
  Estimate the actual fundamental frequency rather than assuming exact 1 kHz.
  Separate harmonics, output images and unrelated narrowband interference.
- Sweep `08` must play for its full 4 s: use one trigger per 16-step cycle at
  BPM 50 (4.8 s between triggers), native pitch. The default 500-ms retrigger
  measures only the start of the sweep and is not a frequency-response test. Capture at least
  15 s to obtain two complete sweeps even from an arbitrary start. Returning to the regular tests requires
  restoring their BPM/pattern; a fresh boot restores the initial configuration.
- Inspect `09` for ringing. Compare `10` under the default 500-ms retrigger:
  discontinuities here are deliberately created by resetting a nonzero waveform.
  Test smoothing separately from steady-sine output changes; do not change the
  B control's semantics as part of this exercise.
- Once the single-voice baseline is measured, test eight-voice rendering and USB
  activity separately. Deliberate mixing above full scale is expected to clip,
  not evidence of a scheduling failure. Check `UNDERRUNS`, dropped/late events
  and analog clicks together.

First establish the baseline, then change one relevant parameter per A/B test.
Possible experiments depend on evidence: PWM carrier versus available levels,
quiet-signal quantization, or smoothing a measured retrigger discontinuity.
Do not add oversampling/noise shaping merely because they might help.
Revert an unsuccessful hypothesis before testing another; retain and commit a
hardware-accepted snapshot and its reproducible artifact as required by AGENTS.md.

## Limits

The current 133 MHz / ~48 kHz PWM has 2771 static duty codes, about 11.4 bits
by code count, not a measured ENOB or 16-bit analog DAC. PCM16 preserves the
source; it does not remove this hardware limitation.

Focusrite recordings characterize the combined output/cable/input path, not
the firmware alone. Digital silence provides a background reference but does
not isolate the interface's own noise. A 48 kHz recording cannot measure the
~48 kHz PWM carrier directly, only its possible in-band effects. Absolute THD+N,
SNR and ultrasonic rejection require appropriate calibration and bandwidth.
