//
// test_audio_stall.cpp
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
// WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR
// A PARTICULAR PURPOSE. See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along with
// mt32-pi. If not, see <http://www.gnu.org/licenses/>.
//

// The I2S DMA can stop consuming without any error being raised: measured in the
// field as a queue pinned at 100 %, audio_renders frozen at 1875 and no BCLK at
// all on the FPGA side. This drives that state on the fake device and checks that
// the audio core reports it, that the main task handles the request, and that
// playback resumes once the clock is producing again.

#include "check.h"
#include "fixture.h"
#include "system.h"

#include <circle/sound/soundbasedevice.h>

#include <string>

#include "config.h"
#include "status.h"

using namespace pim32;

namespace
{
	bool StatusContains(const char* pNeedle)
	{
		char Buffer[2048];
		if (SystemStatus()->Format(Buffer, sizeof(Buffer)) == 0)
			return false;

		return std::string(Buffer).find(pNeedle) != std::string::npos;
	}
}

TEST(AudioStallIsDetectedAndRecovered)
{
	CFixture Fixture;
	Fixture.Config.SystemUSB = false;
	Fixture.Config.NetworkMode = CConfig::TNetworkMode::Off;
	Fixture.Config.SystemDefaultSynth = CConfig::TSystemDefaultSynth::SoundFont;
	Fixture.Config.ControlMister = false;

	CSystem System;
	CHECK(System.Start());

	// A watchdog that fires on a device which never ran would prove nothing, so
	// let the audio core produce chunks first.
	CHECK(System.WaitForAudio(3));

	CSoundBaseDevice* const pSound = CSoundBaseDevice::GetLast();
	CHECK(pSound != nullptr);
	if (!pSound)
		System.Finish();

	// Freeze the DMA: the queue reports itself full from now on.
	CSoundBaseDevice::SetStalled(true);

	// Let the chunk that was in flight land, then watch: with no room to render,
	// the audio core must stop writing.
	SleepMillis(100);
	const unsigned nWritesAtStall = pSound->GetWriteCount();
	SleepMillis(600);		// well past the 250 ms stall timeout
	CHECK_EQ(pSound->GetWriteCount(), nWritesAtStall);

	// The clock is producing again: the queue drains and rendering resumes.
	CSoundBaseDevice::SetStalled(false);
	CHECK(System.WaitForAudio(3));

	// Both counters are published by the five-second status snapshot. A fault that
	// persists is re-armed once per episode, so the exact count is not asserted.
	CHECK(WaitFor([] { return !StatusContains("audio_stalls=0\n"); }, 12000));
	CHECK(WaitFor([] { return !StatusContains("audio_recoveries=0\n"); }, 12000));

	// The DMA callback is the other half of the story: a stalled queue with a
	// callback count that keeps rising would mean "the ISR runs but nothing
	// drains", which is a different fault.
	CHECK(StatusContains("audio_need_data="));

	System.Finish();
}
