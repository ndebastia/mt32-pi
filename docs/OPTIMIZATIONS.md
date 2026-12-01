# pim-32 on Raspberry Pi 3A+ with a MiSTer HAT

This document records the changes made in this fork, why they were made, and how
to verify them. It is deliberately separate from `README.md`, which describes the
upstream feature set.

## Target configuration

- Raspberry Pi 3 Model A+ (BCM2837B0, 4x Cortex-A53 at 1.4 GHz, 512 MiB, Wi-Fi/BT,
  one USB 2.0 port, no Ethernet).
- MiSTer HAT: I2S audio back to the MiSTer, I2C control at address 0x45, GPIO UART
  MIDI at 31250 baud.
- I2C OLED (SSD1306/SH1106), USB MIDI device, Wi-Fi with FTP and RTP/UDP MIDI.
- Powered from the MiSTer user port unless a dedicated supply is used.

The base is **pim-32 v0.18.0** (`macroexp/mt32-pi`), the community continuation of
`dwhinham/mt32-pi`: Circle 51.1.1, newlib 4.5.0, Munt 2.8.3, FluidSynth 2.6.1,
inih r62 and Arm GNU Toolchain 15.2.rel1. The four applicable robustness fixes
from `metaneutrons/mt32-pi` were cherry-picked with attribution.

## Real-time model

| Stage | Budget |
| --- | --- |
| One MIDI byte at 31250 baud | 320 us |
| Three-byte MIDI message | 960 us |
| Audio chunk (256 frames at 48 kHz) | 5.33 ms |
| One-chunk queue + I2S DMA + MiSTer mixing | about 6-8 ms end to end |
| Target | zero underruns, p99 <= 10 ms, bounded jitter |

Rules kept from pim-32:

- MIDI input is interrupt-driven (UART FIQ, USB IRQ) or drained from a ring buffer.
- The audio core renders the synth; MIDI and SysEx are handed to it under a lock
  that is never held across SD/USB I/O.
- SoundFont loading builds a detached synth and swaps it at a render boundary.
- Power, UI and logging work stays off the note path or is constant-time.

## Resource and power optimizations

| Change | Where | Effect |
| --- | --- | --- |
| Sleep audio, main and UI cores with WFE | `src/mt32pi.cpp` (`WaitForEvent`, `SendEvent`) | No core spins at 100 %. The audio core has no timer: the DMA callback is the exact wake and the main core sends a 1 ms event as a floor. The main core waits ~0.43 ms per tick; the UI core stays at 600 µs. Build option `WFE_SLEEP` (default 1 since 2026-11-30, see the build-options section) allows A/B testing. |
| Event-driven audio refill | `CMT32Pi::SoundNeedDataHandler`, `m_bAudioDataNeeded` | The DMA callback wakes the audio core with `SendEvent()` when the queue needs data; the core waits in WFE instead of polling. |
| Firmware throttle polling rate-limited | `src/power.cpp` (`ThrottledStatusInterval`) | The `PROPTAG_GET_THROTTLED` mailbox call runs every 4 s on Pi 3/4 (1 s on Pi 5 for the fan) instead of every main-loop iteration. |
| USB plug-and-play rate-limited | `src/mt32pi.cpp` (`m_nLastUSBUpdateTime`) | The USB tree walk runs at most four times per second, not at spin rate. Hotplug detection stays below 250 ms. |
| OLED page-differential updates | `src/lcd/drivers/ssd1306.cpp` (`WriteFrameBuffer`) | A static screen generates no I2C traffic; a one-line change sends one 8-pixel page (129 bytes) instead of the whole 1 KiB frame. |
| LCD refresh lowered to 31.25 Hz | `src/mt32pi.cpp` (`LCDUpdatePeriodMillis`) | Halves UI redraw work and I2C bus contention with the 20 Hz MiSTer poll. |
| Power-save sequencing | `src/power.cpp`, `src/mt32pi.cpp` | Audio is stopped and the display blanked before the CPU clock is lowered. The clock returns to maximum on the first MIDI/USB/control/MiSTer activity. |
| Larger kernel stacks | `Makefile` (`KERNEL_STACK_SIZE=0x30000`) | 192 KiB per core instead of 128 KiB, leaving margin around Munt's ~98 KiB render frame. |
| FTP write amplification removed | `src/net/ftpworker.cpp` (`Store`) | `f_sync()` no longer runs after every received chunk; `f_close()` flushes at the end of the transfer. |
| Network MIDI parsed on the main task | `src/mt32pi.cpp` (`OnAppleMIDIDataReceived`, `OnUDPMIDIDataReceived`, `UpdateMIDI`) | The synth and UI are no longer touched from network tasks; ingress is drained by the main loop. |
| Config parser bounded | `src/config.cpp` | 24 KiB maximum file read on the heap (the shipped files are ~18 KiB), no VLA, every integer option has a documented range, IP parsing is strict. |

The firmware still locks `core_freq=250` for I2C stability; that trade-off is kept
because the MiSTer control channel and OLED share the bus. `dtoverlay=disable-bt`
is set in the Pi 3 section of `config.txt`. `hdmi_blanking` is deliberately not
set: on some firmware revisions it also parks the display PLL that feeds the I2S
bit clock, and the power it saves is not worth a silent audio output.

## Power telemetry

The Pi has no on-board power sensor, so `mt32pi-status.txt` (served read-only by
the FTP server) exposes both software proxies and, optionally, an INA219:

- build version, `wfe=on/off`, PLLD rate and whether the audio device started;
- CPU clock, temperature and the raw `PROPTAG_GET_THROTTLED` word;
- power-save/audio-active flags, audio queue fill, render/sleep counts, dropped
  chunks and the MIDI message counter;
- bus voltage, current and power from an INA219 at `ina219_address` with
  `ina219_shunt_milliohms` (default 0x40 / 100 mOhm).

Set `power_monitor = on` in `[system]` to enable the firmware clock/temperature
samples and probe the INA219; without the chip the first four groups still work.
The probing and sampling run on the UI core (and the firmware reads on the main
loop only when the option is on), so the default note path is unchanged. Poll it
from a PC with `scripts/dev/power-log.py <ip>`, which writes a CSV time series.

## Eco profile

`sdcard/profiles/mister-3a/config.txt` caps the Pi 3A+ at 1.2 GHz with
`arm_freq=1200` (a down-clock; no `over_voltage` needed). Validate it with a dense
FluidSynth passage while polling `mt32pi-status.txt`: `audio_dropped` must stay 0
and `audio_queue_percent` must remain stable. If chunks are dropped, remove the
line or lower `[fluidsynth] polyphony`. Hardware validation of this profile is
still pending on the maintainer's Pi 3A+.

## Security hardening

- FTP is **off by default** in `config.def`; the MiSTer 3A+ profile in
  `sdcard/profiles/mister-3a/` enables it explicitly. Change
  `ftp_username`/`ftp_password` from the defaults.
- FTP command termination no longer indexes `nReceiveBytes - 2`; CR/LF is stripped
  safely and a one-byte command cannot write before the buffer.
- FTP paths are checked component by component; `..` is rejected before any
  fatfs call. `CWD` uses the same check.
- FTP `PORT` (active mode) only accepts the control connection's peer address and
  ports >= 1024, closing the SSRF/FTP-bounce path.
- Custom SysEx commands (`F0 7D ...`: reboot, synth/ROM/SoundFont switches) are
  rejected when they arrive through UDP or RTP-MIDI. Local GPIO/UART/USB MIDI can
  still use them.
- The release updater verifies `SHA256SUMS` when the release provides it and
  refuses to install a mismatched archive. CI now attaches `SHA256SUMS`.
- The panic handler has bounded waits, checked string searches, a 512-byte stack
  buffer and a hardware-watchdog reboot instead of a two-minute busy loop.
- The hardware watchdog is armed after initialization and re-armed every 5 s from
  the main loop (15 s timeout).
- Asserts that performed real work (`fluid_synth_write_*`, `m_pSynth->open`) were
  replaced by checked calls with explicit error handling and a safe fallback.

## MiSTer integration

- The 3-byte I2C status structure is validated: unknown synth values are
  ignored, and ROM sets 0-4 are accepted (S270; upstream cores drive 0-2 and
  display 3 as `Unknown`, the Minimig fork drives 0-4 — a compatible
  superset). The enum's `any`/`all` are selection strategies on this side, not
  wire values.
- Changes must be seen twice in a row before being applied, so a single noisy read
  cannot switch a synth or a ROM set. The `Mute` command is acted on immediately
  (reset hanging notes must not wait).
- A transient I2C read error no longer silences all notes: three consecutive
  failures trigger `AllSoundOff`, then the bus is left alone for 500 ms (10
  polls). Config writes are debounced the same way: one unacknowledged write is
  retried on the next poll, and only three in a row declare the link dead. A
  write to an absent slave still fails immediately.
- First contact records the state just reported to the core as the last system
  state, so the first subsequent poll handles a real OSD request instead of
  spending one poll re-synchronising.
- `Mute` no longer re-sends `AllSoundOff` on every poll; the last MiSTer status is
  recorded after handling it.
- The 20 Hz poll and the OSD response time (<= 100 ms) are unchanged; the control
  path is on the UI core and does not touch the MIDI/audio path.
- The SoundFont index is read by the UI core and written by the core that
  switches SoundFonts. It is a single `__atomic_load_n`/`__atomic_store_n` pair
  (no lock, no yield), which is also what lets the host TSan build keep the
  read.
- The OLED differential update reduces contention with the 20 Hz MiSTer read.
  With `mister = on` the whole frame is sent instead (see below), and a display
  type that cannot provide whole frames (SH1106, HD44780) only gets a boot
  warning, because its page writes cannot be reassembled by the core.
- `mister = on` now only WARNS: it no longer rewrites the audio layout
  (the `i2s_shift8` option is retired, S303 moved the packing into the code),
  and it reports at boot when `output_device` is not `i2s`, `i2c_baud_rate`
  is above 100 kHz, or the display cannot provide whole frames.
- The boot I2C inventory probes with an address-only write instead of a
  one-byte read, so it never reads `0x3c` while the core snoops that address.

## MiSTer link: measured behaviour

Everything below was read from `mt32pi-status.txt` on a Pi 3A+ with a MiSTer HAT, ao486 (June 2026 build).
It is the reference for diagnosing a link that "does not work".

| Status fields | Meaning |
| --- | --- |
| `i2c_probe_3c` positive, `i2c_probe_45` = -2 | The display answered but the read at `0x45` failed; check the bus and FPGA |
| `mister_failed_read_result=3`, `mister_failed_status=0x00,0xfe,0xfe` | Three bytes were read but rejected as an invalid status |
| `mister_status=0xa1,0x00,0x00`, `mister_active=yes` | The latest snapshot reports MT-32 mode, ROM set 0 and SoundFont 0; check `mister_read_errors` for intermittent failures |
| `midi_messages` growing | MIDI reached the Pi; this counter includes network and other inputs, not only the user-port UART |

When MiSTer control is enabled, `i2c_probe_45` now reports the result of its
latest three-byte control read instead of sending a separate one-byte read.
On 2026-12-01 an I2C RTL bench reproduced corruption of the next read after a
one-byte probe (`0a fe fe`); the field trace captured `00 fe fe` at roughly one
error per second. After deploying the removal, the same setup recorded zero
read errors over 973 seconds while the noise persisted. This does not establish
the cause of the I2S noise. The `mister_failed_*` fields retain the last rejected
read even after a subsequent successful read.

**I2C clock: use 100 kHz on this link, not 400 kHz.** At 400 kHz the MiSTer slave does answer, but a large
fraction of reads come back as `0x00` or `0xfe` and the on-screen display mirror is visibly corrupted. At
100 kHz the same hardware returns `0xa1` reliably. `i2c_baud_rate` is reported in the status file, so the
value really in force is never in doubt. The MiSTer 3A+ profile now sets 100000 and the firmware warns at
boot when `mister = on` with a higher clock.

**The display mirror needs whole frames.** `sys/mt32pi.sv` rebuilds its 128x64 copy of the Pi's display from a
single burst: a control byte whose bits [7:6] are `01`, then 1024 bytes indexed by a counter that restarts on
every I2C transaction. Page-addressed updates therefore land at the wrong offsets and re-strobe the overlay on
top of the running core, which is why `ssd1306.cpp` sends the full frame while `mister = on`. The frame-level
diff is kept, so a static screen still costs no traffic. Only the SSD1306 128x64 layout can be reassembled;
SH1106 and character displays still control the synth but get a boot warning that the mirror will not match.

**The mirror is rate-limited, because one frame is expensive.** A full frame is 1025 bytes: 1025 x 9 bits at the
100 kHz this link needs is **~92 ms of blocking bus time**, while the UI redraws every `LCDUpdatePeriodMillis`
= 32 ms. An animated screen (the channel level bars) therefore asked for a frame every 32 ms and could never be
served: the bus stayed busy, the `0x45` control link that shares it collected read errors
(`mister_read_errors`), and the unit could become unstable. `WriteFrameBuffer()` now emits at most one full
frame every `MisterMirrorIntervalMillis` = 200 ms (~46% of the bus at worst, ~5 fps), keeps the pending drawing
so nothing is lost, and still bypasses the limit for forced updates. A static screen remains free.

**The I2S receiver keeps 16 bits per slot.** `i2s_proc` in `sys/mt32pi.sv` counts bit clocks within a
word-select half and stops after 16 (`~i2s_cnt[4]`), so the first 16 bits of the 32-bit slot are the whole
sample. **Le pré-décalage `i2s_shift8` est RETIRÉ le 2026-11-27 : il était FAUX.** Il supposait qu'il
fallait justifier à gauche l'échantillon pour que le FPGA lise les bons bits. Deux faits le réfutent :
`dwhinham/mt32-pi` n'a **jamais** eu cette option, ni dans `v0.18.0` ni dans `main` — c'était une
invention de ce fork, jamais validée sur matériel ; et la mesure finale est sans appel, audio muet sous
**ao486 comme sous Minimig** avec ce build alors que l'image d'origine fonctionne sur le même matériel.
Le chemin d'échantillons est donc revenu **à l'identique de l'amont** : `FloatBuffer[i] *
Sample24BitMax` avec `Format = SoundFormatSigned24_32`. Ce que le RTL établit reste vrai (la capture
de 16 bits par créneau) ; ce qui était faux, c'est la conclusion qu'on en tirait sur l'alignement.

S309 (2026-12-01) adds an opt-in MiSTer FIO trace: 65,536 samples of the seven raw User Port inputs at
`CLK_AUDIO` (about 2.67 ms), plus one frozen `mt32_i2s_l/r` and `WS_PIN` snapshot at the end. Main writes the
binary and five-byte metadata to `/tmp/mt32_trace.bin` and `/tmp/mt32_trace.meta` after an explicit
`/tmp/mt32_trace.request`; task `80d_VALIDATE: MT32 I2S trace capture (MiSTer)` transfers them to
`artifacts/`. This proves pin activity and the selected WS candidate, but it is not a continuous audio
recording, an analogue measurement, or per-sample readback across a musical phrase.

Field replay on 2026-12-01 with SW0 ON produced notes over audible hiss/crackle at the phrase end. The Pi
reported `midi_messages=25`, `audio_renders=1875` per 5-second status interval, `audio_dropped=0`, and
`audio_stalls=0`; `audio_peak_permille=17` was read after the phrase had decayed. These values exclude a
MIDI delivery failure or reported DMA underrun, but do not establish digital sample integrity. The old
`dbg_mt32_bclk_pin` field was actually the selected WS pin code (3 = USER_IN[2], 7 = USER_IN[6]), not BCLK;
its historic interpretation as an observed clock pin was invalid. S309 gives the documented WS candidate
an 8192-cycle acquisition priority, then permits fallback, and renames the field `WS_PIN`. The I2S bench
passes both the false-candidate-first case and fallback wiring. Hardware sound after deploying the rebuilt
RBF remains **unverified**; `audio_peak_permille` alone cannot distinguish a clean note from overlaid noise.

Diagnosis order that actually discriminates:

1. `i2c_probe_45` — if negative, nothing is wired or the FPGA is not running the module; stop there.
2. `mister_status` — if the bytes are not `0xa0`/`0xa1`/`0xa2` in the first byte, lower the I2C clock.
3. `midi_messages` while a game plays — if it stays 0, the `D-` conductor does not reach the Pi.
4. `audio_peak_permille` — proves Munt rendered; it says nothing about delivery to the MiSTer.
5. `output_device = pwm` plus headphones on the Pi's jack — proves the whole Pi-side chain, since it bypasses
   the I2S link entirely.

## The I2S bit clock stops with PLLD (measured 2026-11-28)

The link produced no sound at all while every other sign of life was normal:

```
audio_active=yes  audio_queue_percent=100  audio_renders=1875  audio_sleeps=37255847
audio_dropped=0   midi_messages=8101       mister_status=0xa1,0x00,0x00
```

In the then-current diagnostic ABI, `dbg_mt32_bclk_pin` was 0 and `dbg_mt32_sample` was 0. That field reported
the fastest measured input; this is evidence that no fast input was detected, not proof that every User Port
line was static. Circle's `CI2SSoundBaseDevice` selects PLLD as the PCM clock source once, in its constructor,
and never re-arms it. The VideoCore firmware parks PLLD when it decides that
no HDMI display is attached, and `CM_PCMCTL` keeps selecting a stopped PLL: BCLK disappears, the PCM transmit
FIFO never drains, and the DMA stays blocked on a chunk that can never complete.  Nothing in Circle reports it,
and `IsActive()` still says the device is running — which is exactly the signature above.

Two changes, one preventive and one curative:

- `sdcard/config.txt` sets `hdmi_force_hotplug=1`, so the firmware always believes a display is attached and
  never parks the display PLL.  `hdmi_blanking` stays unset for the same reason.
- `CMT32Pi::AudioTask()` times a queue that stays full (`AudioStallTimeoutMillis` = 250 ms, about 47 chunks)
  and asks the main task to run `CheckAudioStall()`, which un-parks PLLD, cycles `CM_PCMCTL` and clears the
  transmit FIFO so the blocked chunk completes.  One attempt per episode, at most one log line per 30 s;
  `audio_stalls` and `audio_recoveries` count every event.  The device is never destroyed: the DMA channel is
  blocked, not failed, so Circle's state machine is still `StateRunning` and its destructor asserts.

The status file carries the raw registers (`pcm_ctl`, `pcm_cs`, `pcm_mode`, `plld_ctl`, `dma_active`,
`dma_error`) and the DMA callback count (`audio_need_data`), so the next capture says whether the clock, the
peripheral or the DMA stopped.

**The sample packing was not the cause of that silence.**  A right-justified 24-in-32 word does reach the core
about 48 dB down — it keeps the first 16 bits of the slot — and that had to be fixed as well, but the
`i2s_shift8` experiment was measured on a build whose clock had already stopped, so its verdict was worthless.
**S303 is REVOKED (2026-11-29).** The duplicated-16-bit packing it introduced
is not what the original image emits, and the original image works on the same
cable with a stock ao486 core. The emission is therefore byte-identical to
upstream again: `s32 = round(f * (2^23 - 1))`, a 24-bit word right-justified in
the 32-bit slot, sent verbatim (same write/HW SoundFormat => memcpy). The
Minimig bench no longer asserts a private window model; it instantiates the
stock receiver and requires bit-identical output (A2).

## Network supervision (measured 2026-11-28)

"The Pi lost the link again" covered four different failures that look identical
from a remote `ping`, so `UpdateNetwork()` now samples three independent
witnesses every main-loop pass and publishes all of them:

| Field | Source | Meaning when `no` |
|---|---|---|
| `net_device_link` | `CNetDevice::IsLinkUp()` | the radio association is gone (CYW43455) |
| `net_wlan_connected` | `wpa_supplicant_is_connected()` | associated but the WPA handshake is not up |
| `net_dhcp_bound` | `CNetSubSystem::IsRunning()` | no lease, i.e. no usable address |

plus `net_ready` (all three), `net_ip`, `net_drops`, `net_recoveries`,
`net_down_s` (accumulated), `net_down_now_s` (current outage) and `uptime_s`.
The uptime is the discriminator between a dropped link and a Pi that actually
rebooted (watchdog, brown-out): a link drop leaves `uptime_s` climbing.

Nothing is torn down when the link drops. Circle sockets are bound to a port,
not to an address, so they listen again as soon as a lease returns, and none of
the services can be cancelled safely: a task blocked in `CSocket::Accept()`
waits on a synchronisation event that `Close()` never sets, so deleting a
listener from the supervisor would leave that task holding a freed object. The
supervisor therefore measures instead of restarting.

### Self-healing a link that does not come back (2026-11-28, second round)

Measuring was not enough: the field complaint is "the Wi-Fi falls and I have to
power-cycle the Pi", and nothing in the software ever reset the radio. There is
also no *safe* way to do it in-process — `CBcm4343Device::Initialize()` does
reload the firmware, but `CNetDeviceLayer::Process()` keeps calling
`SendFrame()`/`ReceiveFrame()` on the same object from the net task, and
`CNetSubSystem` cannot be destroyed at all because `CNetTask` holds a raw
pointer to it and loops for ever. **The only remedy that resets the WLAN chip is
a restart of the SoC**, so that is what the supervisor now does, by itself:

- `src/net/supervisor.cpp` holds the policy and no I/O: one down edge, one
  timer, one action. It is driven from `UpdateNetwork()` and unit-tested on the
  host (`tests/host/tests/test_net_supervisor.cpp`).
- An outage that lasts `NetRestartAfterSeconds` (60 s) **after the link has
  been up at least once in this boot** ends the main loop, and `CKernel::Run()`
  always returns `ShutdownReboot`, so the Pi restarts on the same path as the
  SysEx reboot command.
- A network that has *never* been up is not restarted: the access point may
  simply be absent, and restarting there would loop for ever. The counters stay
  at zero and the LCD shows no address, which is the honest report.
- Before restarting, `SD:mt32-net-restart.txt` is written with the reason, the
  uptime and the measured outage. `LoadNetworkRestartMarker()` reads it at the
  next boot and `mt32pi-status.txt` publishes it as `net_last_restart=`
  (with `net_restart_after_s=` for the threshold), so a Pi that rebooted itself
  is never mistaken for a power cut.

Two accounting bugs were fixed in the same pass, both of them "ticks treated as
seconds" (Circle's `CTimer::GetTicks()` counts `HZ` = 100 per second):
`net_down_s` accumulated per-sample tick deltas into a field named seconds
(100x too large, and it charged the boot delay), and the disconnection notice
used a 300-tick interval, so the "one every five minutes" it promised was one
every three seconds. The outage is now derived from the down edge
(`(now - edge) / HZ`), which is exact and survives the 32-bit wrap, and the
notice interval is written in milliseconds.

**Fault injection, so this is measured and not argued.** Dropping the
association on demand is the only way to prove the path on hardware: put a
number of seconds in `SD:mt32-net-drop.txt` and the next boot forces
`CBcm4343Device::Control("disassoc 1")` after that delay, then rewrites the file
to `done`. If `wpa_supplicant` re-associates and DHCP rebinds, the Pi keeps
running and `net_recoveries` climbs; if it does not, the Pi restarts itself
after 60 s and the next status read carries the marker.

Measured on 2026-11-29 with that hook: the forced disassociation **blocked the
main task**, so the supervisor's own 60 s timer never ran — the 15 s hardware
watchdog restarted the SoC instead (`net_last_restart=none`,
`throttled=0x00050000` on the next boot). Two conclusions: the hardware
watchdog is the real net for a wedged `Control()`/`wlcmdint()` path, and the
fault-injection file must be treated as a destructive test hook, not as a
routine switch.

### First boot without a network (reported 2026-11-29)

The field symptom is not only a link that falls: the Pi often boots with **no
network at all** and only a second reboot brings it up. That case never hangs,
so the watchdog is silent, and the outage policy above deliberately ignores a
network that was never up (an absent access point must not loop). It is
therefore handled by its own, bounded, boot-level retry:

- `boot uptime_s=… link=… wlan=… dhcp=… thr=…` plus `retries=N` go to
  `SD:mt32-net-boot.txt` at `t≈20 s`. This is the only evidence that survives a
  boot whose network never comes up, since such a boot cannot serve its own
  status file; the next boot reads the file and publishes the line as
  `net_prev_boot=` (with `net_boot_retries=`), which names the layer that
  failed — radio, WPA handshake, or lease.
- No link at `t=40 s` ⇒ one restart, `NetBootRetriesMax` = 3 consecutive
  retries, then the boot is left alone. The counter is persisted in the same
  file and cleared after 60 s of a link that stays up, so unrelated power
  cycles do not exhaust the budget.
- Both restarts write `SD:mt32-net-restart.txt` with the reason
  (`boot-no-link` or `wlan-lost`), which the next boot publishes as
  `net_last_restart=`.

**FTP availability bug (same date).** `CFTPDaemon` allowed a single worker
(`MaxConnections = 1`) and answered `421 Maximum number of connections
reached` to every further connection. A worker that has accepted a PASV/EPSV
data connection waits in `CSocket::Accept()` with **no timeout**
(`CTCPConnection::Accept()` does `m_Event.Clear(); m_Event.Wait();` in
`TCPStateListen`), so a client that requested the data port and then vanished —
an interrupted upload, a killed `curl`, a lost Wi-Fi packet — left its worker
blocked for good and wedged the whole service until reboot. Observed twice from
the deploy script, which then reported `curl: (7) Failed to connect ... port 21`.
The slot count is now 4, so a stuck transfer can no longer deny service, while
healthy workers still release their slot within `SocketTimeout` (20 s).

## Web GUI

**Not included in this iteration.** The existing forks with a web UI (`rtzor`,
`ckeisc`) add an HTTP/WebSocket/REST stack and a second control surface, which is
a large attack surface and extra CPU/network work on a 3A+. The security-first
profile keeps the network services to FTP, RTP-MIDI and UDP MIDI, all opt-in.

A read-only status page is a possible next step: a small HTTP server on the main
task serving synth/ROM/SoundFont, temperature, throttle status and counters, with
no write endpoints and no WebSocket. It should be a separate, opt-in build option.
Until then, `mt32pi-status.txt` provides the same read-only diagnostics over the
existing FTP service.

## Verification

```sh
make BOARD=pi3-64
cmake -S tests/host -B build-host-tsan -G Ninja -DPIM32_SANITIZE=thread
cmake --build build-host-tsan
ctest --test-dir build-host-tsan --output-on-failure
# same with -DPIM32_SANITIZE=address;undefined
PIM32_MT32_ROMS=/path/to/roms ctest --test-dir build-host-asan -L roms
```

Status on this branch:

- `make BOARD=pi3-64`: passes (kernel8.img built).
- Host suites: 22 tests registered (see `tests/host/README.md`); the three
  documented bugs (`test_midiparser_tunerequest`, `test_config_ip_defaults`,
  `test_midimonitor_note127`) are expected failures until fixed, the race
  tests expect TSan reports, four ROM tests need `PIM32_MT32_ROMS`.
- Hardware, measured 2026-11-28/29 on the Pi 3A+: the synthesizer renders
  under MiSTer Menu, Minimig and **ao486 stock** (game music: `midi_messages`
  growing, `audio_peak_permille` 205-262‰, `audio_dropped=0`,
  `audio_stalls=0`), PWM output audible on the Pi jack. The I²S capture is a
  core-side matter: see `docs/MISTER-PROTOCOL.md` (wire contract and cable
  variants).
- The 1.2 GHz eco clock is still not A/B-validated on hardware.

## Build options and profiles

- `WFE_SLEEP=1` (default since 2026-11-30) makes idle cores sleep. The 2026-11-28 build had it off because the audio
  core seemed never to be woken by the DMA: the need-data callback fires once per boot in practice, and the 4 us
  event stream turned WFE into a ~150 k wake-ups/s spin. The audio core now has no timer of its own; the DMA
  callback is the exact wake and the main core sends a `SendEvent()` floor every 1 ms, so a lost callback can never
  leave it asleep. The main core uses a ~0.43 ms generic-timer tick and the UI core keeps 600 us. The pass criteria
  are a dense MIDI stream with `audio_dropped`/`audio_stalls` = 0 and `throttled` = 0; the 2026-11-30 kernel is
  deployed and awaiting that power-cycle measurement. If it fails, restore `/SD/kernel8-before-wfe.img`.
- `dma_error` only reports channels this firmware has seen active. Unallocated channel 15 reads a stale `ERROR` bit
  (0x8000) on the Pi 3A+ while the sound device runs on channel 11, so the raw mask was unusable as a diagnostic.
- `HDMI_CONSOLE=1` sends the log to HDMI; it conflicts with `hdmi_blanking=2`,
  so comment that line out in `config.txt` when using it.
- The `sdcard/profiles/mister-3a/mt32-pi.cfg` profile is the one applied to the
  maintainer's card: I2S audio, `mister = on`, SSD1306 128x64 OLED, USB MIDI
  enabled, Wi-Fi + FTP + RTP/UDP MIDI enabled, FluidSynth polyphony 128. The
  repository's default `sdcard/mt32-pi.cfg` stays generic. For a minimal card,
  set `usb = off`, `mode = off`, `ftp = off`; this saves radio/USB power and
  removes the network attack surface.

## Known limitations

- Hardware power measurement needs an INA219 (or a USB power meter); the
  software proxies alone cannot be converted to watts. The driver, status fields
  and CSV poller are in place for when the shunt is fitted.
- The 1.2 GHz eco profile is implemented in the MiSTer profile but still needs a
  dense FluidSynth soak test on the Pi 3A+.
- `core_freq=250` is required for stable I2C with the current firmware; do not
  remove it without checking the OLED and MiSTer control channel.
- The MiSTer protocol remains a 3-byte structure for compatibility. The change
  map for a versioned/CRC extension is in `docs/MISTER-PROTOCOL.md`; it needs
  matching RTL changes in every core that carries `sys/mt32pi.sv`.
