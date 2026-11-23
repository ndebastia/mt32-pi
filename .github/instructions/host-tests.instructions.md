---
description: "How mt32-pi's host test harness works, how to add a test, and how the expected-failure registry works."
applyTo: "tests/host/**"
---

# Host tests

The suite compiles the **real** `src/` — including `mt32pi.cpp`, both synths and the managers — against a fake
Circle (`tests/host/shim/`). Everything except `kernel.cpp`, `main.cpp`, `net/*` and `pisound.cpp` is exercised,
with `RASPPI=3`, so Pi 5-only code is **not** covered here. See
[tests/host/README.md](../../tests/host/README.md) for the full recipe.

```sh
cmake -S tests/host -B build-host-tsan -G Ninja -DPIM32_SANITIZE=thread
cmake --build build-host-tsan && ctest --test-dir build-host-tsan --output-on-failure

cmake -S tests/host -B build-host-asan -G Ninja "-DPIM32_SANITIZE=address;undefined"
cmake --build build-host-asan && ctest --test-dir build-host-asan --output-on-failure

# ROM-dependent tests
PIM32_MT32_ROMS=/path/to/roms ctest --test-dir build-host-tsan -L roms --output-on-failure
```

GCC is used in CI because Ubuntu's clang package lacks a TSan runtime. `-DCMAKE_{C,CXX}_COMPILER_LAUNCHER=ccache`
helps. If a sanitizer build dies at startup, `sudo sysctl -w vm.mmap_rnd_bits=28`.

## Adding a test

1. Create `tests/<name>.cpp`; use `check.h` (`TEST(Case) { ... }`, `CHECK`, `CHECK_EQ`) and, when needed, the helpers
   in `support/`: `pim32::CFixture` (temp SD folder, generated SF2s, config, `RequireROMs()`), `pim32::CSystem`
   (whole `CMT32Pi` on the fake Circle: `Send`, `SendMIDI`, `WaitForAudio`, `TakeAudioPeak`, `Finish`), `sf2writer`.
2. Register it with one line in `CMakeLists.txt` and re-run CMake so the target exists:
   ```cmake
   pim32_test(test_foo)                                        # must pass
   pim32_test(test_bar EXPECT bug)                             # known bug: must fail
   pim32_test(test_baz EXPECT race MATCH "CMT32Synth::IsActive")  # TSan-only expectation
   pim32_test(test_roms_thing LABELS roms)                     # needs PIM32_MT32_ROMS
   ```

## Expectations are the bug list

- `pass` — must exit 0.
- `bug` — asserts correct behaviour and therefore must **fail**; cite the audit id (`# O1`, `# C4`).
- `race` — in the TSan build TSan must exit 66 with a data-race report matching `MATCH`; in every other build the
  test must pass. A clean TSan run is retried a few times before failing.
- A `roms`-labelled test must call `pim32::Skip("no ROMs")` (exit 77) when `PIM32_MT32_ROMS` is unset.

**A fix flips its own expectation in the same PR** — `race`/`bug` to `pass`, removing the exemption. Never widen a
`MATCH` regex, and never delete a registration, to make a run green. A newly discovered race is registered as
`EXPECT race` with a `MATCH` naming the involved symbols and an audit id in the comment.

## Shim rules

- The shim exists to be faithful to Circle, not convenient: spinlock→`std::mutex`, logger→stdout, timer→`std::chrono`,
  FatFs→host folders, multicore→threads 1-3. Keep those mappings honest.
- `shim/src/stubs.cpp` supplies link symbols only for classes `mt32pi.cpp` names but the harness does not run
  (network, USB, Pisound). Do not add product behaviour there.
- The fake scheduler counts yields made while a `CSpinLock` is held (audit C1). A test tripping it is a real
  deadlock risk in the kernel, not a shim bug.
- The build forces `-UNDEBUG`: `assert()` calls are meaningful and must stay.

## Writing reliable tests

- Do not sleep to synchronise. Use `CSystem::WaitForAudio`/`TakeAudioPeak` and the existing determinism helpers.
- Anything timing-dependent belongs in a `race` expectation with a precise `MATCH`, or is not a host test.
- Tests that need real ROMs or the Sierra regression files must skip cleanly — those files are not in the repo.
