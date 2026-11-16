# Working on pim-32

pim-32 is a community continuation of [dwhinham/mt32-pi](https://github.com/dwhinham/mt32-pi): a bare-metal MT-32 (Munt) and SoundFont (FluidSynth) synth for Raspberry Pi, built on the [Circle](https://github.com/rsta2/circle) framework via circle-stdlib. It is not Linux. "Updating the base" means updating Circle.

**Start every session by reading the punchlist's "Current state / handoff" section:** https://claude.ai/artifact/QZmVguavkG1sY6nDBfaEXs. It says what's released, what's open, and what to do next. Update that section before you finish, and tick or add punchlist items as work completes or new tasks turn up.

## Design rule: note timing comes first

pim-32 is a sound module. No change may add delay or non-determinism to the delivery of note data: the path from MIDI input (serial, USB, RTP/UDP) through the main loop to the synth and the audio core's render must keep its timing. Power, heat, UI and convenience work must stay off that path or keep it constant-time; for example, the Pi 5 audio core may sleep between checks only with a wake-up far below a sample period (4.7 µs). Say in the PR how a change on that path affects timing. Never hold a lock across anything that can yield to the scheduler (with `NO_BUSY_WAIT`, SD card and USB I/O yield).

## Layout

- `src/`, `include/`: mt32-pi itself. `src/synth/mt32synth.cpp` wraps Munt, `src/synth/soundfontsynth.cpp` wraps FluidSynth, `src/mt32pi.cpp` holds the audio, MIDI and UI tasks (one per core).
- `external/`: submodules. `circle-stdlib` (v21, Circle Step 51.1.1, newlib 4.5.0), `munt` (libmt32emu 2.8.3), `fluidsynth` (2.6.1, built with its `embedded` OS abstraction; `make submodules` also fetches its `gcem` submodule), `inih` (r62).

  These pins must match what this file and `docs/OPTIMIZATIONS.md` state. The `munt` submodule once sat at
  2.8.2 while both documents said 2.8.3, so a release was built from a version nobody had validated (2.8.3 also
  carries the `parseSysex` heap-overflow fix). Compare `git submodule status` with the list above before tagging,
  and after bumping a submodule rebuild its library from scratch (`rm -rf build-munt`) — `make` does not notice
  source changes inside `external/`.
- `patches/`: local patches applied to submodules by the `Makefile` (`APPLY_PATCH`) and reversed by `make mrproper` (`REVERSE_PATCH`). Patch names carry the submodule version they apply to. Circle needs none since Step 51.1.1: unused USB drivers are left out with `EXCLUDE_USB_*` defines in the `Makefile`.
- `Config.mk`, `Kernel.mk`, `Makefile`: build. `BOARD` is one of `pi2`, `pi3`, `pi3-64` (default; also Pi Zero 2 W), `pi4`, `pi4-64`, `pi5-64`. Pi 5-only code is under `#if RASPPI >= 5` so the other boards' kernels stay unchanged.
- `sdcard/`: files shipped on the SD card (`config.txt`, `mt32-pi.cfg`).
- `scripts/`: user-facing updater/installer (Python, linted in CI). `scripts/dev/munt-ab/`: Munt A/B render and partial-report tools. `scripts/dev/compiler-ab/`: renders Munt and FluidSynth built with two toolchains under QEMU and compares them (see each README).
- `BUILDING.md`: local build setup, including the toolchain download.

## Build

```sh
make BOARD=pi3-64            # kernel8.img; HDMI_CONSOLE=1 shows the log on HDMI
make mrproper                # reverse patches, clean everything (do this before switching branches,
                             # with the old branch still checked out)
```

- **Toolchain: Arm GNU Toolchain 15.2.rel1** (`aarch64-none-elf` and `arm-none-eabi`), as Circle 51.1.1 recommends. Releases up to 0.16.1 used 11.3.rel1 because GCC 15 builds on Circle 45 caused boot failures (ROMs not found, synth init failing), "sync" exception crashes and silent SysEx-uploaded timbres on a Pi Zero 2 W. Phase 4.5 moved to 15.2 after a hardware soak test; if those symptoms come back, compare against an 11.3.rel1 build of the same commit first.
- Munt is built with `-Ofast`. Offline renders show this is bit-for-bit close to `-O2` for Munt 2.7.0 and 2.8.3.
- Each core's stack is 128 KB (`KERNEL_STACK_SIZE`), with no guard. Munt's `doRenderAndConvertStreams` frame is ~98 KB on the audio core, so keep large buffers off that stack.

## MiSTer link (Pi 3A+ HAT)

The Pi is the I²C master; the FPGA core is a slave at `0x45` and also snoops `0x3c` to mirror the Pi's OLED on
screen. Pin map and change points are in `docs/MISTER-PROTOCOL.md`.

- **`i2c_baud_rate = 100000` on this link.** At 400 kHz the slave does acknowledge, but a large share of reads
  come back as `0x00`/`0xfe`, so `IsValidStatus()` rejects every payload, the link never becomes active and the
  screen mirror is visibly corrupted. 100 kHz returns `0xa1` reliably.
- **Write whole OLED frames while `mister = on`.** The core rebuilds its mirror from one burst and indexes it
  with a counter that restarts on every transaction, so page-addressed updates land at the wrong offsets and
  re-strobe the overlay over the running core. Never read `0x3c` while the core is listening: it decodes that
  address itself, and both ends would drive SDA.
- **`[audio] i2s_shift8`** left-justifies the sample in the 32-bit I²S word because the core latches the first
  16 bits of each slot. It is opt-in and its effect is **unconfirmed on hardware**; do not claim it as the fix
  for a silent link without evidence from a working one.
- **Diagnose from `mt32pi-status.txt`, not from guesses:** `i2c_probe_45` (is the FPGA answering at all — a
  negative result means nothing is wired or the module is not running), `mister_status` (is the payload valid),
  `midi_messages` (is the `D-` conductor alive), `audio_peak_permille` (did Munt render), `audio_dropped` (is the
  queue starving), and `output_device = pwm` plus headphones on the jack (does the Pi's own audio chain work —
  this is what separates a firmware fault from a transport fault).
- The card can be updated over the network: the FTP server accepts `STOR`, so
  `curl -T kernel8.img -u user:pass ftp://<ip>/SD/kernel8.img` works, and re-downloading the file to compare
  SHA-256 proves the transfer. The maintainer's `mt32-pi.cfg` has CRLF line endings — strip them before editing
  with `sed` and restore them afterwards, or the edit silently does nothing.
- `mt32-pi-nuked` (evaluated 2026-11) adds Nuked-SC55 and Nuked-MT32 backends, but targets the Raspberry Pi 4
  and pins an older dependency set than this branch. Nothing in it is worth cherry-picking for the Pi 3A+.

## Git and GitHub

- Branch from `main`, one pull request per change; one dependency upgrade per commit.
- **Submodules:** after checking out or rebasing, run `git submodule update`. Never `git commit -a` or `git add .` while a submodule is checked out at another branch's version; stage files by name and check `git show --stat HEAD` before pushing. (This once slipped a Munt bump into a changelog commit.)
- **Pull requests:** create and merge them with the REST API (`gh api repos/macroexp/mt32-pi/pulls ...`, `gh api -X PUT .../pulls/N/merge`). GraphQL (`gh pr create`) is blocked from Claude sessions. CI status: `gh api repos/macroexp/mt32-pi/commits/<sha>/check-runs` (the Actions API is blocked).
- **Releases:** Claude sessions can't push tags or create releases. Date the version in `CHANGELOG.md` (`## [X.Y.Z] - YYYY-MM-DD` plus the compare link at the bottom) in its own PR, then the maintainer publishes a release from `main` with tag `vX.Y.Z` in the GitHub UI. CI builds the tag, extracts that version's CHANGELOG section as the notes and attaches `pim-32-X.Y.Z.zip`.
- Version tags must sort above upstream's v0.13.1 for the updater. The device still reports itself as `mt32-pi` (boot log, FTP banner) because the updater parses that.

## CI

`.github/workflows/ci.yml`: lint (black, isort, flake8, shellcheck), builds for pi2, pi3-64, pi4-64, pi5-64 (packaged) plus pi3, pi4 (build check only), host tests under ThreadSanitizer and ASan/UBSan (`host-tests-tsan`, `host-tests-asan-ubsan`), Clang thread-safety analysis (`thread-safety`), and a package job that fetches GeneralUser GS v2.0.3 (pinned by commit and SHA-256). Actions are pinned to tagged versions.

## Testing

- **Hardware (maintainer):** Pi Zero 2 W and Pi 5 (8 or 16 GB), each with a ClumsyMIDI HAT (I²S DAC, SSD1306 I²C OLED, GPIO MIDI), simple buttons, HDMI monitor with speakers (also for `HDMI_CONSOLE=1` builds), Ethernet and USB MIDI adapters. No rotary encoder, Pisound or MiSTer. `mt32-pi.cfg`: I²S, chunk_size 256, Wi-Fi on, RTP and UDP MIDI on, USB off, rom_set old (MT-32 v1.x ROM), verbose on. MIDI comes from Cakewalk on a PC. The maintainer has SD cards with stock 0.13.1 for comparison and can record audio.
- **Host tests:** `tests/host/` builds pim-32's own sources (including `mt32pi.cpp`) natively against a fake Circle and runs them under ThreadSanitizer and ASan/UBSan, in CI and locally (see `tests/host/README.md`; Munt tests need `PIM32_MT32_ROMS`). Known races and bugs are registered as expected failures; a fix PR flips its test's expectation in the same PR. Lock-guarded state is annotated for Clang's thread-safety analysis (`include/threadsafety.h`; empty under GCC): annotate new shared state, and a race fix removes its `NO_THREAD_SAFETY_ANALYSIS` exemption. The host build uses `RASPPI=3`, so Pi 5-only code (`#if RASPPI >= 5`) is checked on hardware only.
- **Regression test:** Laura Bow 2 (Sierra). Send the setup `AMONRA.SYX`, then play `LB2MT.MID`. Part 5 (MIDI ch 6) uses the uploaded timbre M09 "BanjoLB2"; measures 164-188 are a good dense/sparse stretch. These files are Sierra's and aren't in the repo; ask the maintainer to attach them.
- **Munt changes:** run `scripts/dev/munt-ab/run.sh` (renders old vs new with the maintainer's ROMs; `--report`, `--solo`, `--sysex`).
- **Toolchain changes:** run `scripts/dev/compiler-ab/run.sh` (needs `qemu-system-aarch64`; `--sf2` for FluidSynth, `--control`/`--pcm`/`--sysex`/`--midi` for Munt, `--until` and `--solo` to cut long files). For v0.17.0, GCC 11.3 and 15.2 renders of the whole Laura Bow 2 soundtrack differed by at most -120 dBFS.
- **Debug kernels:** branch `debug-midi-log` (never merge it) adds `MIDI_DEBUG_CHANNEL=N` logging, timbre checksums and PCM checksums. Its heavy HDMI logging disturbs audio and causes audible distortion, so never judge sound quality on a debug kernel.
- Always hand the maintainer builds that differ from a known-good build in exactly one respect, and state what that respect is.

## Licence

GPLv3. Keep copyright notices; every binary release ships with its source.
