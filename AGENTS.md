# AGENTS.md

Instructions for AI coding agents in this repository. `CLAUDE.md` is a thin wrapper over this file.

pim-32 is a community continuation of [dwhinham/mt32-pi](https://github.com/dwhinham/mt32-pi): a bare-metal MT-32
(Munt) and SoundFont (FluidSynth) synthesizer for Raspberry Pi, built on the [Circle](https://github.com/rsta2/circle)
framework via circle-stdlib. It is **not Linux** — no OS, no kernel threads, no standard C++ library; "updating the
base" means updating Circle. [README.md](README.md) describes the product, [BUILDING.md](BUILDING.md) the toolchain, and
[docs/OPTIMIZATIONS.md](docs/OPTIMIZATIONS.md) is the engineering record (real-time budget, every fork-specific
deviation, MiSTer findings). Prefer that document over the upstream wiki when describing behaviour.

## Rule zero: note timing comes first

This is a sound module. Nothing may add latency or non-determinism to MIDI in → synth → audio out.

- The path is MIDI input (serial, USB, RTP, UDP) → `CMT32Pi::MainTask` on core 0 → `CSynthBase::HandleMIDI*` →
  `CMT32Pi::AudioTask` on core 2 → `m_pSound->Write`.
- **Never hold a lock across anything that can yield to the scheduler.** With `NO_BUSY_WAIT`, SD-card and USB I/O
  yield; a note arriving meanwhile spins on a lock its suspended owner holds. Load files, then take the lock.
- Storage reads, allocation, string formatting and logging stay off the main loop. Existing deferrals to copy:
  `m_bDeferredSoundFontSwitchFlag`, the 250 ms USB PnP scan, the 5 s status update.
- The audio core waits in WFE with **no timer of its own**: the DMA need-data callback is the exact wake, and the
  main core sends a 1 ms event as a deterministic floor (one chunk is 5.33 ms). Do not add a per-core audio timer:
  the generic-timer event rate was what turned the previous WFE attempt into a spin. The main core uses a ~0.43 ms
  tick and the UI core keeps 600 µs; leave both.
- One audio chunk is 5.33 ms at 48 kHz / `chunk_size = 256`; the documented budget is p99 ≤ 10 ms.
- Say in the pull request how the change affects this path.

## Layout

| Path | What lives there |
|---|---|
| `src/`, `include/` | mt32-pi itself. `include/` mirrors `src/`. `mt32pi.cpp` owns the tasks, MIDI routing and event loop; `synth/mt32synth.cpp` wraps Munt; `synth/soundfontsynth.cpp` wraps FluidSynth; `lcd/ui.cpp` is the display state machine; `net/` holds AppleMIDI, UDP MIDI and FTP. |
| `external/` | Submodules: `circle-stdlib` (v21 → Circle Step 51.1.1, newlib 4.5.0), `munt` (`munt_2_8_3`, libmt32emu 2.8.3), `fluidsynth` (v2.6.1, built with `osal=embedded`), `inih` (r62). |
| `patches/` | Patches applied to submodules by the `Makefile` (`APPLY_PATCH`) and reversed by `make mrproper`. Name them after the submodule version they apply to. |
| `Config.mk` | Board matrix: `pi2`, `pi3`, `pi3-64` (default, also Pi Zero 2 W), `pi4`, `pi4-64`, `pi5-64`. |
| `Kernel.mk` | **Every object file, listed explicitly.** A new `.cpp` that is not added here silently never builds. |
| `sdcard/` | Shipped card contents: `config.txt`, `mt32-pi.cfg`, `profiles/`. |
| `scripts/` | Python/shell user tools (linted in CI) and `scripts/dev/` A/B harnesses. |
| `tests/host/` | Host test suite — see [tests/host/README.md](tests/host/README.md). |

## Build

```sh
make submodules                    # first time, and after changing a submodule pointer
make -j"$(nproc)" BOARD=pi3-64     # default board -> kernel8.img
make -j"$(nproc)" BOARD=pi5-64 HDMI_CONSOLE=1    # log on HDMI
make mrproper                      # reverse patches, wipe build-munt/build-fluidsynth and kernel objects
```

- Run `make mrproper` **with the old branch still checked out** before switching branches or boards.
- Toolchain: **Arm GNU Toolchain 15.2.rel1** (`aarch64-none-elf`, `arm-none-eabi`). Do not downgrade silently:
  releases up to 0.16.1 used 11.3.rel1 because GCC 15 on Circle 45 caused boot failures, "sync" exception crashes
  and silent SysEx-uploaded timbres on a Pi Zero 2 W. If those symptoms reappear, compare with an 11.3.rel1 build
  of the same commit before blaming the code.
- `make` does not notice source changes inside `external/`: after bumping a submodule, delete its build tree
  (`rm -rf build-munt`, `rm -rf build-fluidsynth`) and rebuild from scratch.
- Kernels are registered in Circle's `Config.mk` by the top-level `Makefile`: `ARM_ALLOW_MULTI_CORE`,
  `KERNEL_STACK_SIZE=0x30000` (192 KiB per core, **no guard**), `NO_CALIBRATE_DELAY`, `NO_BUSY_WAIT`,
  `USE_PWM_AUDIO_ON_ZERO`, `EXCLUDE_USB_*`. Munt's `doRenderAndConvertStreams` frame is ~98 KB on core 2, so keep
  large buffers off that stack.
- Munt and FluidSynth are built `-Ofast`. Offline renders show Munt 2.8.3 is bit-for-bit close to `-O2`; do not
  change optimisation flags without an A/B render.
- Build output (`*.img`, `*.elf`, `*.map`, `*.lst`, `build-*`) is gitignored; `sdcard/` contents are too, except
  `*.cfg`, `*.txt` and `profiles/`.

## Test

- **Host tests** build the real `src/` against a fake Circle and run under sanitizers. Full recipe in
  [tests/host/README.md](tests/host/README.md); the short form:

  ```sh
  cmake -S tests/host -B build-host-tsan -G Ninja -DPIM32_SANITIZE=thread
  cmake --build build-host-tsan && ctest --test-dir build-host-tsan --output-on-failure
  ```

  Known races and bugs are registered as **expected failures**; a fix flips its own expectation in the same PR.
- **Regression MIDI**: Laura Bow 2 (`AMONRA.SYX` setup, then `LB2MT.MID`). Part 5 / MIDI channel 6 plays the
  uploaded timbre M09 "BanjoLB2" from measure 164; measures 164-188 are a good dense/sparse stretch. The files are
  Sierra's and are not in the repo — ask the maintainer to attach them.
- **Munt changes**: `scripts/dev/munt-ab/run.sh` renders old vs new with the maintainer's ROMs
  (`--report`, `--solo`, `--sysex`). See [its README](scripts/dev/munt-ab/README.md).
- **Toolchain changes**: `scripts/dev/compiler-ab/run.sh` (needs `qemu-system-aarch64`) renders with two
  toolchains and compares. GCC 11.3 vs 15.2 differed by at most -120 dBFS on the Laura Bow 2 soundtrack.
- **Hardware testing is the maintainer's** (Pi Zero 2 W, Pi 5, ClumsyMIDI HAT, HDMI monitor, Ethernet, USB MIDI).
  Hand over builds that differ from a known-good build in exactly one respect, and say what that respect is.
- Branch `debug-midi-log` (never merge) adds MIDI/timbre/PCM logging; its HDMI logging disturbs audio, so never
  judge sound quality from a debug kernel.

## Conventions

- Circle style C++: `C` classes, `T` types/unions, `m_` members, `p` pointers, `n`/`b` prefixes, PascalCase
  constants as `static constexpr` (no `k` prefix, no SCREAMING_CASE). Tabs, per `.editorconfig`.
- **No exceptions, no RTTI, no STL** (Circle compiles `-fno-exceptions -fno-rtti`). Use `CString`, `TOptional`,
  `Utility::` helpers, C-style casts. `-Werror -Wextra` is on.
- Logging: `LOGMODULE("name")` per translation unit, then `LOGNOTE`/`LOGWARN`/`LOGERR`/`LOGDBG`. Nothing that can
  be called from interrupt or audio context may allocate or block.
- Every runtime setting is a line in `include/config.def`; it generates the member, the default and the INI
  dispatch. Options are read through the public member (`m_pConfig->Foo`, `CConfig::Get()->Foo`) — there is no
  getter layer. Document each new option in `sdcard/mt32-pi.cfg`.
- Shared state is annotated for Clang's thread-safety analysis (`include/threadsafety.h`, empty under GCC).
  Annotate new shared state; a race fix removes its `NO_THREAD_SAFETY_ANALYSIS` exemption.
- Pi 5-only code goes under `#if RASPPI >= 5` so other boards' kernels stay unchanged; host tests build
  `RASPPI=3`, so that code is only ever validated on hardware.
- Never edit `external/` in place as a fix. Change the submodule pointer, or add a patch under `patches/`.
- GPLv3: keep copyright notices, and every binary release ships with its source.

## Git, pull requests, releases

- Branch from `main`, one pull request per change, **one dependency upgrade per commit**.
- `pim32` (`macroexp/mt32-pi`) is the project repository. **The local remote
  names are NOT the convention**: on this checkout `origin` points at
  `dwhinham/mt32-pi` and `upstream` at `ndebastia/mt32-pi` — run `git remote -v`
  before pushing, and open PRs against `macroexp/mt32-pi`.
- Commit subjects are `Area: imperative summary`, sentence case, no Conventional-Commits prefix (the few
  `fix(scope):` messages are cherry-picks from `metaneutrons/mt32-pi`). Bodies explain cause and evidence, wrap at
  ~75 columns, and cite the PR/bug/audit id. AI commits carry a `Co-Authored-By:` trailer.
- Create and merge PRs with the REST API (`gh api repos/macroexp/mt32-pi/pulls ...`,
  `gh api -X PUT .../pulls/N/merge`); `gh pr create` (GraphQL) is blocked from Claude sessions. CI status:
  `gh api repos/macroexp/mt32-pi/commits/<sha>/check-runs`.
- **Submodules**: after checkout or rebase run `git submodule update`. Never `git commit -a` or `git add .` while
  a submodule sits at another branch's version — stage by name and check `git show --stat HEAD` before pushing.
  (This once slipped a Munt bump into a changelog commit.)
- **Verifying the pins**: `git submodule status` tags are the source of truth, not version macros inside the
  submodule (the `munt_2_8_3` tag's own CMake reports 2.8.4). `AGENTS.md`, `docs/OPTIMIZATIONS.md` and
  `CHANGELOG.md` must agree with it before a release.
- **Releases**: tag pushes and releases are the maintainer's. Date the version in `CHANGELOG.md`
  (`## [X.Y.Z] - YYYY-MM-DD` plus the compare link) in its own PR; CI builds the tag and attaches
  `pim-32-X.Y.Z.zip`. Tags must sort above upstream's `v0.13.1` for the updater, and the device keeps reporting
  itself as `mt32-pi` (boot log, FTP banner) because the updater parses that string.

## CI

`.github/workflows/ci.yml` — `lint` (black `--preview` pinned 26.10.1, isort, flake8, shellcheck over `scripts/`),
`build` (pi2, pi3-64, pi4-64, pi5-64 packaged; pi3 and pi4 build-only), `host-tests` (TSan and ASan/UBSan),
`thread-safety` (Clang `-Wthread-safety`), `package` (SD card, GeneralUser GS v2.0.3 pinned by commit and SHA-256,
release zip on tags). Actions are pinned to tags. `dependabot.yml` only tracks GitHub Actions.

## Traps that have bitten this project

- `sdcard/mt32-pi.cfg` in the wild may have CRLF line endings: strip them before editing with `sed` and restore
  them afterwards, or the edit silently does nothing.
- The MiSTer link runs at `i2c_baud_rate = 100000`. At 400 kHz the FPGA acknowledges but a large share of reads
  return `0x00`/`0xfe`, so `IsValidStatus()` rejects every payload and the mirror corrupts.
- With `mister = on`, write whole OLED frames and never read `0x3c`: the core indexes its mirror from a single
  burst and would drive SDA alongside the Pi.
- Diagnose the link from `mt32pi-status.txt` (`i2c_probe_45`, `mister_status`, `midi_messages`,
  `audio_peak_permille`, `audio_dropped`), not from guesses. The FTP server accepts `STOR`, so
  `curl -T kernel8.img -u user:pass ftp://<ip>/SD/kernel8.img` followed by a SHA-256 comparison updates a card
  without pulling the SD out.
- `m_pCurrentSynth` is a plain pointer swapped on core 0 while cores 1 and 2 read it; the switch may overlap one
  rendered chunk. Host tests C3-C7 record the resulting races — do not add new readers.
- `munt-ab-work/` and `compiler-ab-work/` are **not** gitignored.
- `docs/SD-CARD-3A-MISTER.md` is a runbook for one specific card; it sets
  **100 kHz** (the measured-reliable rate), and it does not override that.
  `docs/MISTER-PROTOCOL.md` is the change map — its version+CRC extension is
  proposed, not implemented — and since 2026-11-29 it also freezes the **I²S
  wire contract** (48 kHz, 32-bit slots, 1-bit Philips delay, signed 24-bit
  sample right-justified in the 32-bit word and sent verbatim, WS polarity,
  100 kHz, OLED whole-frame rules).
- `i2s_shift8` is **retired** (2026-11-27), and **S303's duplicated-16-bit
  packing is revoked** (2026-11-29): the I2S word must stay byte-identical to
  upstream (`s32 = round(f * (2^23 - 1))`, right-justified, sent verbatim).
  The original v0.18.0 image works with stock MiSTer cores (ao486 included)
  on this cable; any packing change is a conflict risk. S306's
  publish-on-change receiver is also revoked — the capture mechanics are the
  stock ones (S308); only the WS election and the S307 safeties (silence until
  lock, BCLK timeout) diverge. The bench instantiates the stock receiver and
  requires bit-identical output (A2).
- `mt32-pi-nuked` (evaluated 2026-11) adds Nuked-SC55 and Nuked-MT32 backends but targets the Pi 4 with an older
  dependency set; nothing in it is worth cherry-picking for the Pi 3A+.

## Before you change something

| Changing | Read first |
|---|---|
| Anything on the MIDI or audio path | [docs/OPTIMIZATIONS.md](docs/OPTIMIZATIONS.md) real-time budget |
| MiSTer / I²C / OLED mirroring | [docs/MISTER-PROTOCOL.md](docs/MISTER-PROTOCOL.md) |
| Build flags, board support, submodules | [BUILDING.md](BUILDING.md) |
| `src/` or `include/` code | [.github/instructions/cpp.instructions.md](.github/instructions/cpp.instructions.md) |
| `tests/host/` | [.github/instructions/host-tests.instructions.md](.github/instructions/host-tests.instructions.md) and [tests/host/README.md](tests/host/README.md) |
| `scripts/`, `docs/`, `CHANGELOG.md` | [.github/instructions/dev-scripts-docs.instructions.md](.github/instructions/dev-scripts-docs.instructions.md) |

## Agent tooling in this repository

- `.github/instructions/` — scoped rules loaded automatically by path: C++ (`src/`, `include/`), host tests
  (`tests/host/`), scripts and docs.
- `.github/skills/release-prep/` — the pre-release checklist plus `check-release.py`, which verifies the submodule
  pins against the documented versions and the changelog's dated heading and compare links. Run it before dating a
  version; it is read-only and exits non-zero on a discrepancy.
- `.github/prompts/midi-regression.prompt.md` — the offline Munt A/B render procedure and its reporting format.
- `.github/hooks/mt32-pi.json` — denies writes inside `external/` (bump the pointer or add a patch instead) and
  warns when a new `src/**.cpp` has no entry in `Kernel.mk`.
