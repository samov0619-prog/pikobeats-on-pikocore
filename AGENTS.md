# Experimentation

When a hypothesis is tested and does not resolve the reported issue, revert its
code changes before starting the next hypothesis. Keep one isolated change per
A/B test so results remain deterministic.

When a tested snapshot resolves a problem or establishes a stable baseline,
commit its source, documentation, and reproducible firmware artifact promptly.

# Firmware Deployment

Build the firmware intended for hardware testing in the repository `build/`
directory, not in a temporary directory:

```bash
devenv shell -- bash -lc 'cmake -S . -B build -G Ninja && cmake --build build'
```

`picotool` requires elevated USB access in this environment. Do not attempt to
run `sudo` through the agent: provide the user the following command to execute
in their terminal, with the exact UF2 artifact that was built:

```bash
devenv shell -- bash -lc 'sudo "$(command -v picotool)" load -v -x build/pikocore.uf2'
```

Before diagnosing a hardware result, compare the installed program with the
artifact that was meant to be flashed. Ask the user to run:

```bash
devenv shell -- bash -lc 'sudo "$(command -v picotool)" save -p -t bin /tmp/pico-installed.bin && sha256sum /tmp/pico-installed.bin build/pikocore.bin'
```

Identical SHA-256 values confirm the Pico runs the current `build/` artifact;
different values mean firmware deployment must be corrected before debugging
the behavior.
