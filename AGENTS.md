# Experimentation

For Core measurements, consult `CORE_AUDIO.md` for the latest verified
hardware observations, open questions and local evidence paths. The working
plan is `~/Downloads/pikobeats-plan-2026-12-26.md`. Recorded device state
is historical; check the current device before acting.

When a hypothesis is tested and does not resolve the reported issue, revert its
code changes before starting the next hypothesis. Keep one isolated change per
A/B test so results remain deterministic.

When a tested snapshot resolves a problem or establishes a stable baseline,
commit its source, documentation, and reproducible firmware artifact promptly.

# USB access and firmware deployment

On the Lenovo NixOS `laptop`, use the existing device-specific access first.
`~/nix-config/hosts/laptop/default.nix` provides `70-pikocore.rules` with
`uaccess` for the active local user. See `~/nix-config/hosts/laptop/README.md`
for activation and troubleshooting. Verify live permissions after reconnecting:
editing the Nix configuration alone does not grant access.
The `U` → BOOTSEL → unprivileged load/readback → reboot → `D` cycle was
verified with `2e8a:4009` and `2e8a:4001` on this laptop on 2026-12-27. Use this path before
asking for a physical reset or user-run deployment.

- **Application mode** (CDC only `2e8a:4001`, CDC + MIDI `2e8a:4009`, product
  `pikocore` in both cases): discover the current
  `/dev/ttyACM*` and USB path, never assume `ttyACM0`. Disconnect the browser
  loader first if it owns the port. No BOOTSEL or sudo is needed for sample
  banks or audio stats. Use the existing protocol in `web/src/serial.ts` and
  `src/PikoSampleManager.cpp` at 115200 baud with DTR asserted. `D` reads
  stats without stopping audio; `R` reads the bank and pauses playback.
  `W` replaces the whole bank; `E` erases its header. For individual sample
  edits preserve the rest of the bank and confirm the resulting PCM by Read.
- **Keep USB-MIDI OUT** in the main firmware and as a PikoBeats build option.
  Clean builds default to CDC only; use `PIKO_USB_MIDI_OUT=ON` for MIDI.
  Legacy always exposes MIDI. `D` includes `MIDI_DROPPED` and `MIDI_EXPIRED`
  in clean MIDI builds. Preserve analog Sync and the separate GPIO clock input.
  See `CORE_AUDIO.md` for the tested images and MIDI timing limitations.
- **Repeatable test settings**: on firmware built with `PIKO_USB_CONTROL=ON`
  use `python3 tools/piko_control.py show` and, for requested RAM edits, `set`
  from the project root. With several boards pass `--usb-path` before the
  subcommand. See `AUDIO_QUALITY_TESTS.md` → Exact USB controls for ranges,
  verification and limitations. Prefer this to asking the user to dial in
  precise values. Verified on hardware with `pikocore-control` on 2026-12-27.
  Inform the user before audible changes, limit summed levels, capture the
  initial settings and verify restoration after a temporary test.
  Standard firmware and `pikocore-clock-probe` lack this
  option. Never infer support from the USB ID or flash a build just to probe it.
- **BOOTSEL** (`2e8a:0003`, product `RP2 Boot`): for a requested deployment
  prefer the compatible running firmware's CDC `U` command (loader **Boot**,
  `PikocoreSerial.bootloader()`). Expect `OK` then USB disconnect. Release the
  old port and check the new device on the same physical USB path. Use the
  physical BOOTSEL button during USB connection if the application cannot
  respond or lacks this command. Other RP2040 boards share the ROM identity:
  if more than one board is present, identify the intended target and pass
  its current `--bus` and `--address` to every picotool device operation.
- Access is not permission to flash, erase, replace a bank or interrupt a
  running test. Perform only requested operations. Never run sudo as the agent
  or ask for a password. If `devenv shell -- picotool info -a` cannot access
  the target, check the device, active session and ACL before falling back to
  user-run commands. Do not retry an uncertain flash write automatically.

Build the firmware intended for hardware testing in the repository `build/`
directory, not in a temporary directory:

```bash
devenv shell -- bash -lc 'cmake -S . -B build -G Ninja && cmake --build build'
```

For an authorized flash with working unprivileged access, load **without**
`-x` so the code can be checked in the same BOOTSEL session. From the project
root, for one board and the ordinary build (Fish):

```fish
set uf2 build/pikocore.uf2
set bin build/pikocore.bin
set readback (mktemp -d /tmp/opencode/pikocore-check-XXXXXX)/installed.bin
set end (python3 -c 'import os,sys; print(hex(0x10000000 + os.path.getsize(sys.argv[1])))' "$bin")
devenv shell -- picotool load -v "$uf2"
and devenv shell -- picotool save -r 0x10000000 "$end" -t bin "$readback"
and sha256sum "$readback" "$bin"
and cmp "$readback" "$bin"
and devenv shell -- picotool reboot
```

Before diagnosing hardware results, require matching installed code and the
intended BIN. Substitute the exact **paired** UF2 and BIN for experiments,
not the default BIN. A combined UF2 also replaces its bank; the program-only
readback does not verify that separate region. Check the bank with the loader
or verify all UF2 pages. Do not reuse stale dumps, device numbers or end addresses.

If elevated USB access is required, provide the following fallback for the
**user** to run with the actual artifact. Re-enter BOOTSEL for readback:

```bash
devenv shell -- bash -lc 'sudo "$(command -v picotool)" load -v -x build/pikocore.uf2'
devenv shell -- bash -lc 'sudo "$(command -v picotool)" save -p -t bin /tmp/pico-installed.bin && sha256sum /tmp/pico-installed.bin build/pikocore.bin'
```

If `save -p` cannot determine program size, use the explicit range above with
the matching BIN length. Resolve mismatches before debugging the behavior.
