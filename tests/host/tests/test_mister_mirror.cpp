//
// test_mister_mirror.cpp
//
// mt32-pi - A baremetal MIDI synthesizer for Raspberry Pi
// Copyright (C) 2026 pim-32 contributors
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

// The SSD1306 driver against a simulated MiSTer display snoop: with the link
// enabled only a whole 1024-byte frame after a 0x40 control byte can be
// reassembled by the FPGA; with the link disabled the page-differential path
// must stay in use. No read of 0x3c may ever happen.

#include "check.h"
#include "misterbus.h"

#include <circle/i2cmaster.h>

#include <cstring>
#include <vector>

#include "config.h"
#include "lcd/drivers/ssd1306.h"

using namespace pim32;

namespace
{
	// Exposes the double-buffered frame the driver is about to send.
	class CVisibleSSD1306 : public CSSD1306
	{
	public:
		CVisibleSSD1306(CI2CMaster* pI2CMaster, u8 nAddress, u8 nWidth, u8 nHeight)
			: CSSD1306(pI2CMaster, nAddress, nWidth, nHeight)
		{
		}

		const u8* CurrentFrame() const { return m_FrameBuffers[m_nCurrentFrameBuffer].FrameBuffer; }
	};
}

TEST(MisterMirrorSendsOneWholeFrame)
{
	CConfig Config;
	Config.ControlMister = true;

	CMisterBusModel Bus;
	SetI2CDeviceModel(&Bus);
	Bus.SetPresent(true);

	CI2CMaster I2C;
	CVisibleSSD1306 LCD(&I2C, CMisterBusModel::DisplayAddress, 128, 64);
	CHECK(LCD.Initialize());

	// Setup commands use control bytes 0x80/0x00, not 0x40
	CHECK_EQ(Bus.MirrorUpdates(), 0u);

	LCD.Clear(false);
	LCD.Print("MISTER", 0, 0, false, false);

	// Flip() swaps the buffers after sending, so snapshot before it.
	const std::vector<u8> Expected(LCD.CurrentFrame(), LCD.CurrentFrame() + CMisterBusModel::MirrorSize);
	LCD.Flip();

	CHECK_EQ(Bus.MirrorUpdates(), 1u);
	CHECK(Bus.MirrorIsFullFrame());
	CHECK_EQ(Bus.LastMirrorDataBytes(), CMisterBusModel::MirrorSize);
	CHECK(Bus.MirrorIs64Rows());

	const auto Mirror = Bus.Mirror();
	CHECK(memcmp(Mirror.data(), Expected.data(), CMisterBusModel::MirrorSize) == 0);

	// The image is not blank, so this is a real frame and not a zero fill.
	bool bAnyPixel = false;
	for (u8 nByte : Mirror)
		bAnyPixel |= nByte != 0;
	CHECK(bAnyPixel);

	// A static screen costs no traffic: redrawing the same content and
	// flipping again must not send anything.
	const unsigned nUpdates = Bus.MirrorUpdates();
	LCD.Clear(false);
	LCD.Print("MISTER", 0, 0, false, false);
	LCD.Flip();
	CHECK_EQ(Bus.MirrorUpdates(), nUpdates);

	// The display address is only ever written; a read would put the real
	// OLED and the FPGA on SDA together.
	CHECK_EQ(Bus.ReadCount(CMisterBusModel::DisplayAddress), 0u);
	CHECK(!Bus.IllegalDisplayRead());

	SetI2CDeviceModel(nullptr);
}

TEST(MisterDisabledKeepsPageDifferentialUpdates)
{
	CConfig Config;
	Config.ControlMister = false;

	CMisterBusModel Bus;
	SetI2CDeviceModel(&Bus);
	Bus.SetPresent(true);

	CI2CMaster I2C;
	CVisibleSSD1306 LCD(&I2C, CMisterBusModel::DisplayAddress, 128, 64);
	CHECK(LCD.Initialize());

	LCD.Clear(false);
	LCD.Print("PAGE", 0, 0, false, false);
	LCD.Flip();

	// One page per changed 8-pixel row, each prefixed by its own 0x40
	// control byte: the FPGA cannot rebuild a frame from these.
	CHECK(Bus.MirrorUpdates() > 0u);
	CHECK(!Bus.MirrorIsFullFrame());
	CHECK_EQ(Bus.LastMirrorDataBytes(), 128u);

	SetI2CDeviceModel(nullptr);
}
