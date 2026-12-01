//
// test_mister_control.cpp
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

// CMisterControl against a simulated FPGA core: first contact, debounce,
// mute/reset, floating bus, link loss, write failures and backoff.

#include "check.h"
#include "misterbus.h"

#include <circle/i2cmaster.h>

#include "control/mister.h"
#include "event.h"

using namespace pim32;

namespace
{
	struct TLink
	{
		CMisterBusModel Bus;
		CI2CMaster I2C;
		TEventQueue Events;
		CMisterControl Control;

		TLink()
			: Control(&I2C, Events)
		{
			SetI2CDeviceModel(&Bus);
			Bus.SetPresent(true);
		}

		~TLink()
		{
			SetI2CDeviceModel(nullptr);
		}

		// A clean MT-32 core at ROM set 0, no SoundFont.
		void Connect(TMisterStatus& System)
		{
			Bus.SetRequestedMode(0xA1);
			Bus.SetRequestedROMSet(0);
			Bus.SetRequestedSoundFont(0xFF);
			System = {TMisterSynth::MT32, 0, 0xFF};
			Control.Update(System);
		}

		bool TakeEvent(TEvent& Out)
		{
			return Events.Dequeue(Out);
		}

		void DrainEvents()
		{
			TEvent Event;
			while (Events.Dequeue(Event))
				;
		}

		unsigned CountEvents(TEventType Type)
		{
			unsigned nCount = 0;
			TEvent Event;
			while (Events.Dequeue(Event))
				if (Event.Type == Type)
					++nCount;
			return nCount;
		}
	};

	constexpr auto MisterAddress = CMisterBusModel::MisterAddress;
}

TEST(MisterFirstContactWritesConfigBack)
{
	TLink Link;
	TMisterStatus System;
	Link.Connect(System);

	CHECK(Link.Control.IsActive());
	CHECK_EQ(Link.Control.GetReadErrors(), 0u);
	CHECK_EQ(Link.Control.GetWrites(), 1u);
	CHECK_EQ(Link.Control.GetLastReadResult(), 3);

	const auto Write = Link.Bus.LastWrite(MisterAddress);
	CHECK_EQ(Write.size(), 3u);
	if (Write.size() == 3)
	{
		CHECK_EQ(Write[0], 0xA1);
		CHECK_EQ(Write[1], 0x00);
		CHECK_EQ(Write[2], 0xFF);
	}

	// mt32_newmode toggles once per three-byte write
	CHECK_EQ(Link.Bus.ModeWrites(), 1u);

	// First contact also shows the MiSTer logo, once.
	TEvent Event;
	CHECK(Link.TakeEvent(Event));
	CHECK(Event.Type == TEventType::DisplayImage);
	CHECK(Event.DisplayImage.Image == TImage::MisterLogo);
	CHECK(!Link.TakeEvent(Event));
}

TEST(MisterChangeNeedsTwoReadsAndSwitchesSynth)
{
	TLink Link;
	TMisterStatus System;
	Link.Connect(System);
	Link.DrainEvents();

	// The core's OSD is switched to SoundFont
	Link.Bus.SetRequestedMode(0xA2);

	// One read is not enough
	Link.Control.Update(System);
	TEvent Event;
	CHECK(!Link.TakeEvent(Event));
	CHECK_EQ(Link.Bus.WrittenMode(), 0xA1);

	// The second identical read applies it and writes it back
	Link.Control.Update(System);
	CHECK(Link.TakeEvent(Event));
	CHECK(Event.Type == TEventType::SwitchSynth);
	CHECK(Event.SwitchSynth.Synth == TSynth::SoundFont);
	CHECK_EQ(Link.Bus.WrittenMode(), 0xA2);

	CHECK(!Link.TakeEvent(Event));
}

TEST(MisterNoiseDoesNotSwitch)
{
	TLink Link;
	TMisterStatus System;
	Link.Connect(System);
	Link.DrainEvents();

	// Alternate two plausible statuses; no change may ever be applied.
	for (unsigned i = 0; i < 20; ++i)
	{
		Link.Bus.SetRequestedMode((i & 1) ? 0xA1 : 0xA2);
		Link.Control.Update(System);
	}

	TEvent Event;
	CHECK(!Link.TakeEvent(Event));
	CHECK_EQ(Link.Bus.WrittenMode(), 0xA1);
}

TEST(MisterFloatingBusIsRejected)
{
	TLink Link;
	TMisterStatus System = {TMisterSynth::MT32, 0, 0xFF};

	Link.Bus.SetFloating(true);
	Link.Control.Update(System);
	CHECK(!Link.Control.IsActive());

	// Three rejected reads declare the link dead, not active
	Link.Control.Update(System);
	Link.Control.Update(System);
	CHECK(!Link.Control.IsActive());
	CHECK_EQ(Link.Control.GetReadErrors(), 3u);
	// The slave acknowledged the read; the bytes were the problem, not wiring.
	CHECK_EQ(Link.Control.GetLastReadResult(), 3);
	CHECK_EQ(Link.Control.GetLastFailedReadResult(), 3);
	CHECK_EQ(static_cast<u8>(Link.Control.GetLastFailedReadStatus().Synth), 0xFFu);
	// The 1 Hz announce write must carry the Pi's own state, never a status
	// byte read off a floating bus.
	CHECK_EQ(Link.Bus.WrittenROMSet(), 0u);
	CHECK(Link.Bus.WrittenMode() == 0xA1 || Link.Bus.WrittenMode() == 0xA2);

	// The backoff must leave the bus alone for ten polls
	const unsigned nReads = Link.Bus.ReadCount(MisterAddress);
	for (unsigned i = 0; i < 10; ++i)
		Link.Control.Update(System);
	CHECK_EQ(Link.Bus.ReadCount(MisterAddress), nReads);
}

TEST(MisterFailedReadIsPreservedAfterRecovery)
{
	TLink Link;
	TMisterStatus System;
	Link.Connect(System);
	Link.Bus.SetFloating(true);
	Link.Control.Update(System);
	Link.Bus.SetFloating(false);
	Link.Control.Update(System);
	CHECK_EQ(Link.Control.GetLastReadResult(), 3);
	CHECK_EQ(Link.Control.GetLastFailedReadResult(), 3);
	CHECK_EQ(static_cast<u8>(Link.Control.GetLastFailedReadStatus().Synth), 0xFFu);
}

TEST(MisterUndefinedROMSetIsRejected)
{
	TLink Link;
	TMisterStatus System = {TMisterSynth::MT32, 0, 0xFF};

	// S270: the core drives three bits, so MT32Old, MT32New, CM32L, Any and All
	// (0..4) are all legal wire values, and 3 must be accepted rather than
	// turned into three bus errors that back the link off.
	Link.Bus.SetRequestedROMSet(3);
	Link.Control.Update(System);
	CHECK(Link.Control.IsActive());
	CHECK_EQ(Link.Bus.WrittenROMSet(), 3u);

	// 0xFF ("no ROM set") and anything above All stay rejected.
	TLink Undefined;
	TMisterStatus UndefinedSystem = {TMisterSynth::MT32, 0, 0xFF};
	Undefined.Bus.SetRequestedROMSet(0xFF);
	Undefined.Control.Update(UndefinedSystem);
	CHECK(!Undefined.Control.IsActive());
}

TEST(MisterMuteResetsOnceAndTheNextReadClearsIt)
{
	TLink Link;
	TMisterStatus System;
	Link.Connect(System);
	Link.DrainEvents();

	// "Reset Hanging Notes": the core holds 0xA0 until a read completes.
	Link.Bus.SetReset(true);
	Link.Control.Update(System);

	TEvent Event;
	CHECK(Link.TakeEvent(Event));
	CHECK(Event.Type == TEventType::AllSoundOff);

	// That read cleared reset_r on the core, so the next poll sees the
	// requested mode again and re-syncs without another AllSoundOff.
	const unsigned nWrites = Link.Bus.WriteCount(MisterAddress);
	Link.Control.Update(System);
	Link.Control.Update(System);

	CHECK_EQ(Link.CountEvents(TEventType::AllSoundOff), 0u);
	CHECK(Link.Control.IsActive());
	CHECK(Link.Bus.WriteCount(MisterAddress) >= nWrites);
}

TEST(MisterLinkLossDebouncesAndSoundsOffOnce)
{
	TLink Link;
	TMisterStatus System;
	Link.Connect(System);

	Link.Bus.SetPresent(false);

	// Two failed reads must not silence anything
	Link.Control.Update(System);
	Link.Control.Update(System);
	CHECK(Link.Control.IsActive());
	CHECK_EQ(Link.Control.GetReadErrors(), 2u);

	// The third declares the link dead
	Link.Control.Update(System);
	CHECK(!Link.Control.IsActive());
	CHECK_EQ(Link.CountEvents(TEventType::AllSoundOff), 1u);

	// No further AllSoundOff while it stays down
	Link.Control.Update(System);
	CHECK_EQ(Link.CountEvents(TEventType::AllSoundOff), 0u);
}

TEST(MisterWriteFailureNeedsThreeAttempts)
{
	TLink Link;
	TMisterStatus System;
	Link.Connect(System);
	CHECK_EQ(Link.Control.GetWrites(), 1u);

	// The Pi itself changes synth: the write direction fails while reads
	// keep working. A single NAK must not be treated as a dead link.
	Link.Bus.SetRejectWrites(true);
	const TMisterStatus NewSystem = {TMisterSynth::SoundFont, 0, 0};

	Link.Control.Update(NewSystem);
	CHECK(Link.Control.IsActive());
	Link.Control.Update(NewSystem);
	CHECK(Link.Control.IsActive());
	CHECK_EQ(Link.CountEvents(TEventType::AllSoundOff), 0u);

	Link.Control.Update(NewSystem);
	CHECK(!Link.Control.IsActive());
	CHECK_EQ(Link.CountEvents(TEventType::AllSoundOff), 1u);
}

TEST(MisterSoundFontIndexFFIsIgnored)
{
	TLink Link;
	TMisterStatus System = {TMisterSynth::MT32, 0, 0xFF};

	Link.Bus.SetRequestedMode(0xA2);
	Link.Bus.SetRequestedROMSet(0);
	Link.Bus.SetRequestedSoundFont(0);
	System = {TMisterSynth::SoundFont, 0, 0};
	Link.Control.Update(System);
	CHECK(Link.Control.IsActive());
	Link.DrainEvents();

	// 0xFF means "no SoundFont" (e.g. the core is in MT-32 mode); it must
	// not be passed to the synth as an index.
	Link.Bus.SetRequestedSoundFont(0xFF);
	Link.Control.Update(System);
	Link.Control.Update(System);

	TEvent Event;
	bool bSoundFontSwitch = false;
	while (Link.TakeEvent(Event))
		if (Event.Type == TEventType::SwitchSoundFont)
			bSoundFontSwitch = true;

	CHECK(!bSoundFontSwitch);
	CHECK_EQ(Link.Bus.WrittenSoundFont(), 0xFF);
}
