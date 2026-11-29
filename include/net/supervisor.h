//
// supervisor.h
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

#ifndef _net_supervisor_h
#define _net_supervisor_h

//
// Network supervisor: the policy that decides when a lost network is given up
// on, and what to do about it.
//
// A Wi-Fi link that comes back by itself must not be "recovered" by a restart,
// and a link that never comes back must not leave the box needing a power
// cycle. Those two requirements are the whole state machine below.
//
// There is exactly one remedy available in-process, and it is not a repair:
// Circle has no reset path for the WLAN device. CBcm4343Device::Initialize()
// reloads the firmware into the chip, but CNetDeviceLayer::Process() keeps
// calling SendFrame()/ReceiveFrame() on that same object from the net task, and
// CNetSubSystem cannot be torn down either because CNetTask holds a raw pointer
// to it and runs forever. Reset therefore means "restart the SoC", which only
// the caller can do. This module reports when that moment has come; it performs
// no I/O and touches no Circle type, so the host tests can drive every edge
// with synthetic ticks.
//

enum class TNetSupervisorAction
{
	None,
	Restart,
};

struct TNetSupervisorState
{
	// Published state (read by the status file).
	bool bUp;			// last sample handed in
	bool bSeenUp;			// the network has been up at least once this boot
	bool bRestartIssued;		// a restart was already requested for this outage
	bool bDown;			// an outage is being timed (tick 0 is a legal edge)
	bool bBootRetryIssued;		// the boot retry already fired this boot
	unsigned nDrops;		// up -> down transitions
	unsigned nRecoveries;		// down -> up transitions
	unsigned nDownSeconds;		// length of the current outage, 0 while up
	unsigned nDownSinceTick;	// tick of the up -> down edge, 0 when up
	unsigned nLastTick;		// last tick handed in

	// Policy: how long an outage may last before the SoC is restarted.
	unsigned nRestartAfterSeconds;

	// Policy: a boot whose link never comes up is retried, because the field
	// failure is "first boot has no network, a second reboot fixes it". The
	// retries are counted across boots by the caller and capped, so a genuinely
	// absent access point costs a bounded number of restarts and then silence.
	unsigned nBootRetryAfterSeconds;	// 0 disables the boot retry
	unsigned nBootRetriesLeft;
};

/// \brief Reset the state to "never been up", with the given outage tolerance
/// \param nRestartAfterSeconds Outage tolerated after a link that had been up
/// \param nBootRetryAfterSeconds Boot with no link tolerated before a retry (0 = never)
/// \param nBootRetriesLeft Restarts still allowed for boot retries (persisted by the caller)
void NetSupervisorInit (TNetSupervisorState *pState, unsigned nRestartAfterSeconds,
			unsigned nBootRetryAfterSeconds, unsigned nBootRetriesLeft);

/// \brief Feed one sample
/// \param bUp TRUE when every network layer reports up (radio, supplicant, lease)
/// \param nNowTick Tick of the sample (Circle's CTimer::GetTicks() units)
/// \param nTicksPerSecond Units of nNowTick per second (Circle's HZ)
/// \return Restart when this outage has outlasted the policy, None otherwise
TNetSupervisorAction NetSupervisorUpdate (TNetSupervisorState *pState, bool bUp,
					  unsigned nNowTick, unsigned nTicksPerSecond);

#endif
