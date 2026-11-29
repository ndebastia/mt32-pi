//
// test_system_mister.cpp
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

// Whole-system MiSTer simulation: the real CMT32Pi on the fake Circle, with
// the FPGA model on the I2C bus. Checks the control handshake, the SSD1306
// whole-frame mirror, the left-justified I2S layout the core latches, the
// reset-hanging-notes path and an OSD SoundFont switch.

#include "check.h"
#include "fixture.h"
#include "misterbus.h"
#include "system.h"

#include <circle/sound/soundbasedevice.h>

#include <algorithm>
#include <vector>

#include "config.h"

using namespace pim32;

TEST(SystemMisterEndToEnd)
{
	CFixture Fixture;
	Fixture.Config.ControlMister = true;
	Fixture.Config.LCDType = CConfig::TLCDType::SSD1306I2C;
	Fixture.Config.LCDWidth = 128;
	Fixture.Config.LCDHeight = 64;
	Fixture.Config.SystemUSB = false;
	Fixture.Config.NetworkMode = CConfig::TNetworkMode::Off;
	Fixture.Config.SystemDefaultSynth = CConfig::TSystemDefaultSynth::SoundFont;
	Fixture.Config.ControlSwitchTimeout = 0;
	// AllSoundOff must leave real silence: a reverb or chorus tail would keep
	// the peak non-zero (and is not what this test is about).
	Fixture.Config.FluidSynthDefaultReverbActive = false;
	Fixture.Config.FluidSynthDefaultChorusActive = false;

	CMisterBusModel Bus;
	SetI2CDeviceModel(&Bus);
	Bus.SetPresent(true);
	Bus.SetRequestedMode(0xA2);
	Bus.SetRequestedROMSet(0);
	Bus.SetRequestedSoundFont(0);

	CSystem System;
	CHECK(System.Start());

	// The UI core polls the core every 50 ms and writes the Pi's config back.
	CHECK(WaitFor([&Bus] { return Bus.ModeWrites() > 0; }, 5000));
	CHECK_EQ(Bus.WrittenMode(), 0xA2);
	CHECK_EQ(Bus.WrittenSoundFont(), 0x00);

	// Play a note; the SoundFont test tone is a looped waveform.
	System.Send({0x90, 60, 100});
	CHECK(System.WaitForMIDIRead());
	CHECK(System.WaitForAudio(5));
	// One more chunk after the wait guarantees a fresh peak: TakeAudioPeak()
	// resets the accumulator, and under TSan the audio core renders slowly.
	CHECK(System.WaitForAudio(1));
	CHECK(System.TakeAudioPeak() > 0);

	std::vector<u8> Chunk(4096);
	const size_t nBytes = CSoundBaseDevice::GetLast()->CopyLastWrite(Chunk.data(), Chunk.size());
	CHECK(nBytes >= 8);
	CHECK_EQ(nBytes % 8, 0u);

	// The emitted word must be the UPSTREAM one, verbatim: a 24-bit sample
	// right-justified in the 32-bit slot, sign-extended above bit 23.
	// S303 (duplicated 16-bit halves) and S306 (publish-on-change) were
	// revoked 2026-11-29: the original image works with stock MiSTer cores
	// (ao486 included) on this cable, so any repacking is a compatibility
	// risk.  Do not re-add a "top 16 bits carry the signal" assertion here:
	// the capture window belongs to the core, and the Minimig bench gates
	// it bit-identically against the stock receiver (A2).
	s32 nMaxWord = 0;
	for (size_t i = 0; i + 4 <= nBytes; i += 4)
	{
		const u32 nPacked = static_cast<u32>(Chunk[i])
		                  | (static_cast<u32>(Chunk[i + 1]) << 8)
		                  | (static_cast<u32>(Chunk[i + 2]) << 16)
		                  | (static_cast<u32>(Chunk[i + 3]) << 24);
		const s32 nRaw = static_cast<s32>(nPacked);
		const s32 n24  = static_cast<s32>(nPacked << 8) >> 8;  // low 24 bits, sign-extended
		CHECK_EQ(nRaw >> 24, n24 >> 23);      // top byte = sign extension
		const s32 nAbs = n24 < 0 ? -n24 : n24;
		if (nAbs > nMaxWord)
			nMaxWord = nAbs;
	}
	CHECK(nMaxWord > 1000);

	// The OLED mirror is fed whole frames and never read. The first frame after
	// boot is sent immediately and can still be blank, so wait for real content.
	CHECK(WaitFor([&Bus] {
		const auto M = Bus.Mirror();
		return std::any_of(M.begin(), M.end(), [](u8 nByte) { return nByte != 0; });
	}, 5000));
	CHECK(Bus.MirrorIsFullFrame());
	CHECK(Bus.MirrorIs64Rows());
	CHECK_EQ(Bus.ReadCount(CMisterBusModel::DisplayAddress), 0u);
	CHECK(!Bus.IllegalDisplayRead());

	const auto Mirror = Bus.Mirror();
	CHECK(std::any_of(Mirror.begin(), Mirror.end(), [](u8 nByte) { return nByte != 0; }));

	// "Reset Hanging Notes" from the OSD: the note must stop even though its
	// note-off is never sent. Wait for the config write that follows the mute
	// request, then for enough fresh chunks that the silence is real.
	CHECK(System.WaitForAudio(1));
	CHECK(System.TakeAudioPeak() > 0);

	const unsigned nModeWritesBefore = Bus.ModeWrites();
	Bus.SetReset(true);
	CHECK(WaitFor([&Bus, nModeWritesBefore] { return Bus.ModeWrites() > nModeWritesBefore; }, 5000));

	bool bSilent = false;
	for (unsigned i = 0; i < 200 && !bSilent; ++i)
	{
		// Give core 0 time to process the AllSoundOff event and the audio
		// core time to render fresh (silent) chunks; a chunk count alone is
		// too fast under ASan, where rendering is much quicker.
		SleepMillis(10);
		bSilent = System.TakeAudioPeak() == 0;
	}
	CHECK(bSilent);

	// The link recovers (the core clears its reset request on the first read)
	// and a SoundFont switch from the OSD still reaches the synth. The Pi
	// acknowledges the request with one write; the second write reports the
	// index it now really runs, which is after SwitchSoundFont() completed.
	const unsigned nModeWritesBeforeSwitch = Bus.ModeWrites();
	Bus.SetRequestedSoundFont(1);
	CHECK(WaitFor([&Bus, nModeWritesBeforeSwitch] {
		return Bus.ModeWrites() >= nModeWritesBeforeSwitch + 2;
	}, 5000));
	CHECK_EQ(Bus.WrittenSoundFont(), 0x01);

	System.Send({0x90, 64, 100});
	CHECK(System.WaitForMIDIRead());
	CHECK(System.WaitForAudio(5));
	CHECK(System.WaitForAudio(1));
	CHECK(System.TakeAudioPeak() > 0);
	System.Send({0x80, 64, 0});

	// The control link kept reading throughout
	CHECK(Bus.ReadCount(CMisterBusModel::MisterAddress) > 0);

	// The model outlives the cores: Finish() exits without stopping them.
	System.Finish();
}
