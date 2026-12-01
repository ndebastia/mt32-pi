---
description: "C++ conventions, locking and real-time rules for mt32-pi's src/ and include/ (Circle bare-metal, no STL/exceptions)."
applyTo: "src/**/*.{cpp,h},include/**/*.{cpp,h,def}"
---

# C++ in mt32-pi

Read [AGENTS.md](../../AGENTS.md) first, especially "Rule zero: note timing comes first". This file adds the mechanics.

## Language and style

- Circle naming: `C` classes, `T` types/enums/unions, `m_` members, `s_` statics, `p` pointers, `n` numeric,
  `b` boolean, `u8/u16/u32/u64` from `<circle/types.h>`, PascalCase enum constants. Constants are
  `static constexpr` PascalCase — not `kFoo`, not `FOO_BAR` (macros excepted).
- Tabs, one class per header, guard `_name_h`, braces on their own line. `.editorconfig` is authoritative.
- **No exceptions, no RTTI, no STL.** Circle compiles `-fno-exceptions -fno-rtti`. Use `CString`, `TOptional`
  (`include/optional.h`), `Utility::` (`include/utility.h`), raw arrays, C-style casts.
- `-Werror -Wextra` is on; an unused parameter is fine (`-Wno-unused-parameter`), an unused variable is not.

## Adding a runtime setting

1. One line in `include/config.def`: `CFG(<ini name>, <type>, <Member>, <default>[, extra parser args])`. It
   generates the member declaration, the default initialisation and the `CConfig::INIHandler` dispatch (which
   forwards extra args via `__VA_OPT__`).
2. The type selects a `ParseOption()` overload in `src/config.cpp` (`bool`, `int`, `float`, `CString`, `CIPAddress`).
   For enums, add the `ENUM_*` list in the owning header plus `CONFIG_ENUM`, `CONFIG_ENUM_STRINGS` and
   `CONFIG_ENUM_PARSER` in `src/config.cpp`.
3. Read it through the public member: `m_pConfig->Foo` or `CConfig::Get()->Foo`. There is no getter layer.
4. Document it in `sdcard/mt32-pi.cfg`. If the value can be overridden at runtime (e.g. PWM on Pi 5), make sure
   `CSystemStatus` reports the value actually in force.

## Cores and tasks

| Core | Task | Owns |
|---|---|---|
| 0 | `CMT32Pi::MainTask` | MIDI ingest and parsing, network tasks, control/events, watchdog, power, status |
| 1 | `CMT32Pi::UITask` | LCD drawing, `CUserInterface::Update`, I²C probes, MiSTer control (exits early if no display) |
| 2 | `CMT32Pi::AudioTask` | `Render`, 24-bit conversion, channel swap, `m_pSound->Write` |
| 3 | — | unused |

Circle's scheduler is cooperative *per core*: a task that blocks starves its own core, and a lock held across a
yield deadlocks whoever else wants it. The audio, main and UI cores idle in `WaitForEvent()` with the ARM generic
timer event stream — `TimerEventStreamBitForPeriod(250)` on main (~0.43 ms) and `(600)` on UI. The audio core has
**no timer**: the DMA need-data callback is the exact wake, and the main core sends a `SendEvent()` floor every
1 ms. Do not add a per-core audio timer or remove the floor without a dense-MIDI measurement (`audio_dropped` and
`audio_stalls` must stay 0).

## Locking and shared state

- `CSynthBase::m_Lock` (annotated spinlock, `TASK_LEVEL`) serialises **every** synth-library call: `Render` on
  core 2, MIDI, volume, ROM/SoundFont switching and level reads on core 0. FluidSynth is built with
  `osal=embedded`, so its own mutexes are no-ops — this lock is the only protection.
- `CSoundFontSynth::Reinitialize` sets `m_pSynth = nullptr` and releases the lock while the SD card read runs.
  Keep that shape; taking the lock across the load deadlocks against an incoming RTP note.
- `CSystemStatus::m_Lock` guards the FTP snapshot, written from cores 0/1 and read by the FTP worker.
- Interrupt context (`IRQMIDIReceiveHandler`, `USBMIDIPacketHandler`, `CSoundNeedDataHandler`): enqueue into a
  `CRingBuffer`, or set a `volatile` flag, `DataMemBarrier()`, `SendEvent()`. No allocation, no formatting, no
  logging outside error paths.
- Annotate new shared state with `GUARDED_BY` / `REQUIRES` / `EXCLUDES` from `include/threadsafety.h`. CI builds the
  host harness with Clang `-Wthread-safety -Werror=thread-safety`. A `NO_THREAD_SAFETY_ANALYSIS` exemption carries
  its audit id and is deleted by the fix that resolves it.
- Known unlocked state: `m_pCurrentSynth` (swapped on core 0, read on cores 1/2) and `m_UserInterface` (written on
  core 0, updated on core 1). Do not add readers; the host tests record these as expected failures.

## Memory

- Two heaps: newlib `malloc`/Circle `operator new`, and `CZoneAllocator` — a separate arena that reserves 32 MB for
  libc and backs FluidSynth only (`fluid_alloc`/`fluid_free`). Reclaim with
  `CZoneAllocator::Get()->FreeTag(TZoneTag::FluidSynth)`.
- 192 KiB of stack per core, **no guard**. Munt's `doRenderAndConvertStreams` frame is ~98 KB on core 2, and the
  audio task also allocates VLAs sized from `m_pSound->GetQueueSizeFrames()`. Large locals on core 2 are a crash.
- `assert()` stays live in both kernel and host builds; use it for invariants, not for configuration errors.

## Sound output

Audio is signed 24-bit in 3-byte samples, written with overlapping 32-bit stores (one spare byte), and I²S uses
`SoundFormatSigned24_32`. The I2S word is EXACTLY the upstream one — `s32 = round(f * (2^23 - 1))`,
right-justified in the 32-bit slot, sent verbatim (same write/HW SoundFormat => memcpy). Do not add packing
shifts or duplications: S303 (duplicated 16-bit halves) and the S306 receiver were REVOKED in 2026-11-29
because the original image works with stock MiSTer cores on the same cable and ours did not. Read
`ToSample()` in `CMT32Pi::AudioTask` before changing any of it.

## Adding a translation unit

- Add the object to `Kernel.mk` — the list is explicit and a missing entry fails silently at runtime, not at build.
- Put the header in `include/` mirroring the `src/` tree. If the file is also compiled by the host tests, update
  `tests/host/CMakeLists.txt`.

## Logging and the screen

- `LOGMODULE("name")` once per file, then `LOGNOTE`/`LOGWARN`/`LOGERR`/`LOGDBG`. `CLogger` keeps 16 KiB.
- On-screen text goes through `CMT32Pi::LCDLog` → `CUserInterface::ShowSystemMessage` (256-byte buffer), core 0.
- Only core 1 may call `CUserInterface::Update(*m_pLCD, *m_pCurrentSynth, nTicks)` and `CSynthBase::UpdateLCD`.

## Do not

- Add `std::` types, dynamic_cast, or throw.
- Edit anything under `external/` as a fix — change the submodule pointer, or add `patches/<lib>-<version>-<what>.patch`.
- Change a timing constant (`TimerEventStreamBitForPeriod`, `CControl::PollRateMicros`, `ThrottledStatusInterval`,
  `ControlSwitchTimeout`) without measuring it on hardware and recording the measurement.
