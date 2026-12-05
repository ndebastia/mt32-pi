# MiSTer ↔ mt32-pi control protocol

This note records where the 3-byte control structure lives in pim-32, MiSTer
Main and the FPGA cores, and what a versioned/CRC-capable extension would have
to touch. It is a change map, not a change: the current wire format is unchanged
so existing MiSTer cores keep working.

## Current wire format

The Raspberry Pi is the I²C master; the MiSTer FPGA core is the slave at 7-bit
address `0x45`.

| Direction | Bytes | Meaning |
| --- | --- | --- |
| Pi → FPGA | 1 | `mode`: `0xA0` mute, `0xA1` MT-32/Munt, `0xA2` SoundFont |
| Pi → FPGA | 1 | MT-32 ROM-set index |
| Pi → FPGA | 1 | SoundFont list index, `0xFF` = none |
| FPGA → Pi | 1 | requested mode: `0xA0` reset/mute, `0xA1` MT-32, `0xA2` SoundFont |
| FPGA → Pi | 1 | requested MT-32 ROM set |
| FPGA → Pi | 1 | requested SoundFont index |

There is no length, version, sequence number or checksum. The Pi polls the
three read bytes at 20 Hz and writes the three configuration bytes back after a
change.

## I²S audio wire contract (frozen 2026-11-29)

The Pi's I²S output is the *compatibility surface*: every MiSTer core
(Minimig, ao486, Atari ST, X68000, the Menu) decodes it with its own copy of
`sys/mt32pi.sv`, most of which are stock upstream. These properties are
frozen, and `minimig/tb/missfloppy_mt32_audio_tb.v` proves them on every run
(side-by-side against the verbatim upstream receiver, A2 — the bench asserts bit-identical
output, it no longer encodes a private window model: the frame model in simulation is
approximate, the real wire is the authority):

| Property | Value | Why it is frozen |
| --- | --- | --- |
| Slot width | 32 bit clocks per channel | `CI2SSoundBaseDevice` CHANLEN = 32; the stock receiver counts 16 bits then freezes |
| Frame delay | Philips 1-bit delay (CH1POS = 1) | the stock receiver publishes one clock late; the delay bit is what makes that publication land on the sample |
| Sample word | upstream emission, byte for byte: `s32 = f * (2^23 - 1)`, a 24-bit sample right-justified in the 32-bit FIFO word, sent verbatim (same write/HW format => memcpy) | Circle runs 24-bit PCM channels (`TXC_A` CHxWEX=1, CHxWID=0) and sends the 24 LOW bits of each FIFO word, so the wire carries the sample MSB first and the core keeps its top 16 bits. Any repacking breaks this: a `<< 8` makes the PCM send the sample's low 16 bits, which every core plays as loud static at every velocity (measured 2026-12-04) |
| Word Select | `WS = 0` selects the left channel; the transition happens in the bit before the new word | verified end to end by the bench |
| Bit clock | ~3.072 MHz (48 kHz × 64), derived from PLLD | a queue that stays full 250 ms is treated as a stopped clock: the watchdog cycles `CM_PCMCTL` (`audio_stalls`, `audio_recoveries`) |
| Data pins | BCLK = GPIO18, WS = GPIO19, DATA = GPIO21 (PCM ALT0) | Circle's I2S device sets the mux |
| I²C | 100 kHz, address `0x45` | 400 kHz acknowledges but returns corrupted reads (the core drives SDA late after SCL falls) |
| OLED mirror | whole 1025-byte frames written at 400 kHz (~23 ms), at most one per 50 ms, never a read of `0x3C` while `mister = on`; a refused fast frame falls back to the link rate and 200 ms for good | a frame is a pure write, which the core captures exactly at 400 kHz (RTL bench `missfloppy_mt32_userport_tb`, phase 11, Pi BSC timing); the slave needs ≥ 120 ns of SDA hold after SCL falls at ANY speed, so 400 kHz writes carry the same margin as the proven 100 kHz link. Page-sized writes re-strobe the overlay; a read would race the FPGA driving SDA |

Consequence for cable variants: the stock receiver only models two wirings
(clock on `[4]` → WS `[2]` / DATA `[5]`; clock on `[6]` → WS `[5]` / DATA
`[2]`). Any other harness must be re-wired to one of them: since S327
(2026-12-04) the Minimig fork runs the upstream receiver too (plus S307, zero
output when the bit clock stops), so every core, stock or fork, decodes the
same two wirings bit-identically. The RTL bench `missfloppy_mt32_audio_tb`
enforces that against a verbatim copy of the upstream receiver.

## pim-32 side

| File | Lines | Role |
| --- | --- | --- |
| `include/control/misterstatus.h` | 30-44 | `TMisterSynth` values and the packed 3-byte `TMisterStatus` |
| `src/control/mister.cpp` | 30 | `MisterI2CAddress = 0x45` |
| `src/control/mister.cpp` | 81-261 | `Update()`: poll, validate, debounce and apply MiSTer requests |
| `src/control/mister.cpp` | 59-78 | `IsValidStatus()`: mode byte, ROM-set range (0-4, S270) and SoundFont `0xFF` |
| `src/control/mister.cpp` | 264-289 | `WriteConfigToMister()`: write the 3-byte reply, retried on failure |
| `include/control/mister.h` | 63-85 | last/pending status, read and write error counters and backoff |
| `include/mt32pi.h` | 183-184 | `CMisterControl` and the poll interval member |

`IsValidStatus()` is the only validation today: it checks the mode byte and the
ROM-set/SoundFont bytes. A corrupted I²C transfer can still produce a plausible
mode value, which is what a CRC would catch. The Pi accepts ROM sets 0..4
(S270): upstream cores drive two bits (0..2, with 3 displayed as `Unknown`),
the Minimig fork drives three bits and uses 0..4. Accepting the wider range is
a compatible superset — an upstream core never sends a value it cannot display.

## MiSTer Main side

The main binary does not speak the 3-byte protocol directly. It reads the
core's OSD mask and writes the core's extended configuration, and the FPGA core
translates those to/from the I²C slave.

| File | Lines | Role |
| --- | --- | --- |
| `main/menu.cpp` | 5913-6018 | `MENU_MT32PI_MAIN1`: displays `Use MT32-pi`, `Show Info`, default/current config |
| `main/menu.cpp` | 5980 | reads `UIO_GET_OSDMASK`; bits 1-4 are the current synth/ROM/SoundFont |
| `main/menu.cpp` | 6023-6100 | `MENU_MT32PI_MAIN2`: edits `tos_get_extctrl()` / `minimig_get_extcfg()` |
| `main/user_io.h` | 128 | `UIO_GET_OSDMASK` definition (`0x2E`) |
| `main/support/minimig/minimig_config.cpp` | 1280-1300 | `minimig_set_extcfg()` / `minimig_get_extcfg()` |
| `main/support/st/st_tos.cpp` | 80-90 | `tos_get_extctrl()` / `tos_set_extctrl()` |

If a version/CRC is added, these are the places to surface it in the OSD, for
example by using currently unused `UIO_GET_OSDMASK` bits for `PROTO_VERSION` and
`CRC_ERROR`. That keeps the menu usable with old cores, which read those bits as
zero.

## FPGA core side

Every core that supports mt32-pi carries its own copy of the same module:

- `sys/mt32pi.sv` in `MiSTer-devel/ao486_MiSTer`
- `sys/mt32pi.sv` in `MiSTer-devel/Minimig-AGA_MiSTer`
- `sys/mt32pi.sv` in `MiSTer-devel/AtariST_MiSTer`
- the same module in the X68000 core

The relevant block is `i2c_slave` (around lines 156-255 in the current ao486
copy):

| Lines | Role |
| --- | --- |
| 148-154 | `sda_out`, LCD buffer, `mode_req`, `rom_req` |
| 183-190 | I²C start: reset `bcnt`, `ack`, direction |
| 213-227 | address match on `0x45` (and `0x3c` for the LCD) |
| 229-240 | write path: `bcnt == 1/2/3` stores mode/ROM/SoundFont; `bcnt == 3` toggles `mt32_newmode` |
| 241 | `bcnt` increment |
| 246-250 | read path: drives `mode_req`, `rom_req`, `mt32_sf_req` bits |
| 214-217 | address match also sets `mt32_available` |

The core also derives `mt32_available`, `mt32_use`/`mt32_mute` and the OSD mask
bits in its top level (`ao486.sv`, `Minimig.sv`, `AtariST.sv`); those are what
Main reads through `UIO_GET_OSDMASK`.

### What the RTL actually does (checked against `sys/mt32pi.sv`)

These details are what `tests/host/support/misterbus.*` simulates:

- **ROM set:** `rom_req = {6'd0, mt32_rom_req}` is two bits. Main cycles the OSD
  value through 0-2 and displays 3 as `Unknown`; 3 is therefore not a request
  the Pi can satisfy.
- **Reset:** a completed read of the third status byte clears `reset_r`. The Pi's
  write-back refreshes Main's display; the next poll already sees the requested
  mode again.
- **Writes:** `bcnt` restarts at every transaction; bytes 1-3 are mode, ROM set
  and SoundFont, and the third byte toggles `mt32_newmode`.
- **OLED snoop:** the first byte of a `0x3c` transaction is a control byte. Only
  when its bits [7:6] are `01` do the following bytes count, and they are stored
  at `lcd_data[bcnt[9:0]-2]`. At STOP, `lcd_sz <= ~bcnt[9]`. A 1025-byte
  transaction (control `0x40` + 1024 bytes) is the only shape that rebuilds a
  128x64 mirror; page-sized writes overwrite the start of the mirror and
  re-strobe the overlay.
- **I2S:** `i2s_proc` counts bit clocks within a word-select half and stops after
  16 (`~i2s_cnt[4]`). The PCM sends the 24-bit sample MSB first one bit clock
  after the WS edge, so these 16 bits are the top 16 bits of the sample. The
  Minimig fork runs this receiver unchanged plus one safety (S307: output
  forced to zero after ~2.7 ms without a bit clock, instead of holding the
  last sample as a DC offset); on both standard wirings it is bit-identical to
  the stock receiver, which `missfloppy_mt32_audio_tb` enforces.

## Backward-compatible extension proposal

Keep bytes 1-3 exactly as they are. Add optional bytes only after them, so an
old core and an old Pi still interoperate:

1. **Write path (Pi → FPGA)**, after the existing third byte:
   - byte 4: protocol version (`1`)
   - byte 5: CRC-8/ATM over bytes 1-4 (poly `0x07`, init `0x00`)
   - New cores validate the CRC and ignore the write on mismatch, keeping the
     previous configuration. Old cores already ignore `bcnt > 3`.
2. **Read path (FPGA → Pi)**:
   - byte 4: protocol version
   - byte 5: capabilities (`bit 0` = CRC supported)
   - byte 6: CRC-8 over bytes 1-5
   - Old cores leave `sda_out` high for `bcnt > 3`, so the Pi reads `0xFF` and
     falls back to the current 3-byte behaviour. No probing or timing change is
     needed on the note path.
3. **Main/OSD**: use two spare `UIO_GET_OSDMASK` bits for `PROTO_VERSION` and
   `CRC_ERROR`; display them only when non-zero. No change to the existing
   `Use MT32-pi`/`Current Config` fields is required.

The Pi-side addition is confined to `TMisterStatus`, `CMisterControl::Update()`
and `WriteConfigToMister()`. The FPGA addition is confined to the `i2c_slave`
block and the OSD-mask wiring in each core. Because the I²C read/write happens
on the UI core at 20 Hz (not in the audio render path), extending it does not
affect note timing.

## The other signals on the same connector

`sys/mt32pi.sv` documents the user-port pin map, and it is worth knowing when a
link half-works:

| Pin | USB name | Signal |
| --- | --- | --- |
| 0 | D+ | I2C SDA (also the MiSTer's MIDI input when no pi is present) |
| 1 | D− | MIDI out, from the core to the Pi |
| 2 | TX− | I2S word select |
| 3 | GND_d | I2C SCL |
| 4 | RX+ | I2S bit clock |
| 5 | RX− | I2S data |
| 6 | TX+ | unused |

### QMTech Cyclone V SoC KFB: the J12 header (S326, 2026-12-04)

The QMTech board keeps the DE10-Nano balls, so the stock `sys.tcl` applies, but
its Arduino nets leave on the 2x20 header J12 in a different order. A harness
moved from the DE10-Nano Arduino header must land as follows (QMTech schematic
page 5; `USER_IO` → ball from `sys/sys.tcl`):

| `USER_IO` | Arduino net | Ball | J12 pin |
| --- | --- | --- | --- |
| 0 | IO15 | AG11 | 13 |
| 1 | IO14 | AH9 | 3 |
| 2 | IO13 | AH12 | 1 |
| 3 | IO12 | AH11 | 2 |
| 4 | IO11 | AG16 | 21 |
| 5 | IO10 | AF15 | 20 |
| 6 | IO8 | AF17 | 23 |
| — | IO9 (`SD_SPI_CS`) | AE15 | 22 |
| — | IO1 (`SDRAM_DQMH`) | AF13 | 18 |
| — | GND | — | 12 or 30 |

Each net label in the schematic sits ABOVE its trace: read it one row
down, or the right column shifts by one pin (an S326 misreading moved IO10
to J12-18 = `SDRAM_DQMH` for one session; reverted). The harness table above
is the one the operator wired first, and it is correct.

Field outcome (2026-12-04, S327): this wiring works. WS was missing on
`USER_IN[5]` only because the USB3 cable sat in the wrong port; on the right
port the core locks on the standard orientation (clock on `[6]`, WS on `[5]`,
DATA on `[2]`) and the stock ao486 core plays too. The remaining static came
from a left-shifted sample word in the Pi firmware (see *Sample word*), not from the wiring or the
core. The Minimig fork therefore runs the upstream receiver again; its pin
election, probes and capture window (S278–S326) are removed.

Consequences:

- The control link uses `D+` and `GND_d`, so a working I2C link says nothing about the three I2S conductors.
- The MIDI path uses `D−` alone. If `midi_messages` grows in `mt32pi-status.txt`, the Pi is receiving the
  core's MIDI even when no audio arrives.
- The core detects the cable orientation (`crossed`) by measuring which of pins 4 and 6 carries the bit
  clock; a cable that carries neither leaves the receiver without a clock and therefore without audio.
- The module also answers I2C address `0x3c`, the display's address, to snoop the Pi's OLED traffic into
  `lcd_data[]` and draw a mirror on screen. Two consequences: the mirror must be written as one full frame
  (see `docs/OPTIMIZATIONS.md`), and nothing may read `0x3c` while the core is listening, because both the
  real display and the FPGA would drive SDA. The boot inventory therefore probes with an address-only write
  and the 1 Hz status probe skips `0x3c` while `mister = on`.
- 100 kHz is the reliable I2C clock on this link; 400 kHz produces acknowledged-but-corrupted reads.
