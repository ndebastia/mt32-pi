# MiSTer / Raspberry Pi 3A+ profile

Copy these two files over `config.txt` and `mt32-pi.cfg` at the root of the SD
card. They reproduce the card used for the Pi 3A+ + MiSTer HAT validation:

- I2S audio back to the MiSTer, left-justified (`i2s_shift8 = on`). The FPGA's
  I2S receiver keeps only the first 16 bits of each slot; a right-justified
  sample arrives roughly 48 dB down. The firmware also forces this layout while
  `mister = on`, but the profile states it so an A/B test with the link disabled
  stays correct.
- `mister = on`, I2C at **100000 Hz** (measured: 400 kHz acknowledges but a
  large share of reads come back as `0x00`/`0xfe`), I2C OLED 128x64 (SSD1306 at
  0x3C). The on-screen display mirror is rebuilt by the core from one
  whole-frame write; it requires `ssd1306_i2c` at 128x64, not an SH1106 or a
  character display.
- USB MIDI enabled, GPIO UART MIDI at 31250 baud.
- Wi-Fi, DHCP, RTP-MIDI, UDP MIDI and FTP enabled. **Change the FTP credentials**
  before using the card on a shared network; the profile ships the default
  `mt32-pi`/`mt32-pi`, not the private password used on the validation card.
- FluidSynth polyphony 128; GeneralUser GS v2.0.3 is index 0, the existing SC-55
  SoundFont is index 1, hence `soundfont = 1`.
- `avoid_warnings=2` is preserved from the original card because the Pi is powered
  from the MiSTer user port. Keep the Pi heatsinked; remove the line if you see
  stutters or random reboots.
- `arm_freq=1200` (1.2 GHz eco profile) is enabled in this profile. Validate it
  with a dense FluidSynth passage and the `audio_dropped` field in
  `mt32pi-status.txt`; remove the line or lower polyphony if chunks are dropped.
  The maintainer's current card leaves the line commented out for full 1.4 GHz
  audio headroom, so a card built from this profile differs in that one line.
  With an INA219, `power_monitor = on` and `power_mw` decide the trade-off.
- `power_monitor` is off by default. Set it to `on` to expose clock, temperature
  and throttle proxies in `mt32pi-status.txt`, and to probe an optional INA219 at
  `0x40` with a 100 mOhm shunt for real watts.

Do not copy the boot firmware (`bootcode.bin`, `start*.elf`, `fixup*.dat`, DTBs)
from this profile; keep the files already on the card. Do not overwrite
`wpa_supplicant.conf` unless you intend to change the Wi-Fi network.

See `docs/SD-CARD-3A-MISTER.md` for the update and rollback procedure.
