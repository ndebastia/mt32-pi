---
description: "Run the offline Munt A/B render for a MIDI regression set and report exactly where the audio changes. Use when a Munt/libmt32emu bump, a resampler change or a synth change needs an audio regression check before hardware testing."
agent: "agent"
argument-hint: "ROMs directory, plus optional setup .syx and MIDI directory"
---

# MIDI regression (offline A/B)

Answer "did this change the sound?" with measurements. The harness is
[scripts/dev/munt-ab/README.md](../../scripts/dev/munt-ab/README.md); read it before the first run if anything
below is unclear.

## Inputs

- **Required:** a directory holding the maintainer's MT-32 and/or CM-32L ROM files. Never invent a path — ask.
- **Optional:** a setup SysEx sent before each file (e.g. `AMONRA.SYX`), a directory of `.mid` files (e.g. the
  Laura Bow 2 soundtrack), and a MIDI channel to solo or inspect.
- **Optional:** the two Munt refs to compare (`--old` / `--new`); defaults are `libmt32emu_2_7_0` and
  `libmt32emu_2_8_3`.

## Steps

1. State what is being compared and why (a submodule bump, a resampler change, a build-flag change).
2. Run the generated test set first — it is fast and has known expectations:

   ```sh
   scripts/dev/munt-ab/run.sh --roms <ROMS> --machine <ID>
   ```

   Use `--machine mt32_1_07` when the change concerns partial allocation: only old-gen ROMs show it.

3. Render the real material:

   ```sh
   scripts/dev/munt-ab/run.sh --roms <ROMS> --machine <ID> \
       --sysex <SETUP.SYX> --midi <MIDI_DIR>
   ```

4. When a file differs, narrow it before reporting:
   - `--solo <N>` renders one channel and prints per-second loudness, old vs new. Seconds audible in the old
     render but at least 20 dB quieter in the new one are marked `much quieter in new`.
   - `--report --channel <N>` (needs a specific machine id such as `mt32_1_07`) lists every Note On the new
     library ignored for lack of partials, every one that cut a playing note short, and each part's setup. Use it
     when notes disappear rather than change level.

## Reporting

- A table: file | `identical` or `DIFFERS` | first difference time | max sample diff | difference level (dBFS).
- Quote the harness output verbatim for every file that differs.
- Compare against the expected-results table in the README (for 2.7.0 → 2.8.3 only `partial_stealing` on old-gen
  ROMs and `timbre_sysex_held` should differ). A difference outside those expectations is a finding, not noise.
- Say plainly that this is an **offline render**. Hardware confirmation is the maintainer's job, and a debug
  kernel's HDMI logging distorts the audio, so never judge sound quality from one.

## Constraints

- `munt-ab-work/` is **not** gitignored. Never commit it; mention it if it shows up in `git status`.
- Do not change optimisation flags (`-Ofast`) or timing constants as part of a regression run — each needs its
  own A/B.
- If the harness needs a package the machine lacks (`libglib2.0-dev`, `pkg-config`, `cmake`), report the missing
  dependency instead of installing system-wide packages.
