//
// mirror.h
//
// mt32-pi - A baremetal MIDI synthesizer for Raspberry Pi
//
// This file is part of mt32-pi.
//
// mt32-pi is free software: you can redistribute it and/or modify it under the
// terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//
// mt32-pi is distributed in the hope that it will be useful, but WITHOUT ANY
// WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
// details.
//
// You should have received a copy of the GNU General Public License along with
// mt32-pi. If not, see <http://www.gnu.org/licenses/>.
//

#ifndef _lcd_mirror_h
#define _lcd_mirror_h

// Full-frame cadence of the MiSTer OLED mirror.
//
// The core rebuilds its on-screen mirror only from ONE whole frame: 1025 bytes,
// i.e. 1025 x 9 / f(SCL) of blocking I2C, while the UI redraws every 32 ms. An
// animated screen (level bars) sent at the UI rate would hold the bus and starve
// the 0x45 control link that shares it (`mister_read_errors`).
//
// A frame is a pure write, which the core captures exactly at 400 kHz (its
// reads are what fail at that speed), and the SSD1306 accepts 400 kHz: ~23 ms
// per frame instead of ~92 ms at the 100 kHz link rate. One frame per 50 ms
// therefore costs the same worst-case bus share (~46%) as one per 200 ms at
// 100 kHz, for ~20 fps instead of ~5. The clock goes back to the link rate
// right after the frame, on the same core (UI task) as every other I2C
// transaction, so no 0x45 read can fall inside the fast window. Audio runs on
// another core and does not use this bus.
//
// If a fast frame is refused, the driver drops to the link rate and the slow
// cadence for good. `mt32pi-status.txt` publishes the interval
// (`mirror_interval_ms`), which also proves which kernel runs on the card.
static constexpr unsigned MisterMirrorIntervalMillis      = 50;
static constexpr unsigned MisterMirrorI2CBaudRate         = 400000;
static constexpr unsigned MisterMirrorSlowIntervalMillis  = 200;

#endif
