//
// supervisor.cpp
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

#include <net/supervisor.h>

void NetSupervisorInit (TNetSupervisorState *pState, unsigned nRestartAfterSeconds,
			unsigned nBootRetryAfterSeconds, unsigned nBootRetriesLeft)
{
	pState->bUp = false;
	pState->bSeenUp = false;
	pState->bRestartIssued = false;
	pState->bDown = false;
	pState->bBootRetryIssued = false;
	pState->nDrops = 0;
	pState->nRecoveries = 0;
	pState->nDownSeconds = 0;
	pState->nDownSinceTick = 0;
	pState->nLastTick = 0;
	pState->nRestartAfterSeconds = nRestartAfterSeconds;
	pState->nBootRetryAfterSeconds = nBootRetryAfterSeconds;
	pState->nBootRetriesLeft = nBootRetriesLeft;
}

TNetSupervisorAction NetSupervisorUpdate (TNetSupervisorState *pState, bool bUp,
					  unsigned nNowTick, unsigned nTicksPerSecond)
{
	if (nTicksPerSecond == 0)
		nTicksPerSecond = 1;

	const bool bWasUp = pState->bUp;
	pState->bUp = bUp;

	if (bUp)
	{
		pState->bSeenUp = true;

		// Only a real down -> up transition is a recovery; the first successful
		// sample after boot is not, or the counter would claim a repair that
		// never happened.
		if (!bWasUp && pState->bDown)
			++pState->nRecoveries;

		pState->bDown = false;
		pState->nDownSinceTick = 0;
		pState->nDownSeconds = 0;
		pState->bRestartIssued = false;

		return TNetSupervisorAction::None;
	}

	// A network that has never been up is not an outage of a working link: the
	// access point may simply be absent. It is retried a bounded number of times
	// instead, because the field failure is "the first boot has no network and a
	// second reboot fixes it", and then left alone: an absent access point must
	// not cost an endless restart loop.
	if (!pState->bSeenUp)
	{
		pState->bDown = false;
		pState->nDownSinceTick = 0;
		pState->nDownSeconds = 0;

		if (   pState->nBootRetryAfterSeconds != 0
		    && pState->nBootRetriesLeft != 0
		    && !pState->bBootRetryIssued
		    && (nNowTick / nTicksPerSecond) >= pState->nBootRetryAfterSeconds)
		{
			pState->bBootRetryIssued = true;

			return TNetSupervisorAction::Restart;
		}

		return TNetSupervisorAction::None;
	}

	if (bWasUp)
	{
		++pState->nDrops;

		// Tick 0 is a legal timestamp, so the edge is a flag plus the tick it
		// happened at, never a sentinel value in the tick itself.
		pState->bDown = true;
		pState->nDownSinceTick = nNowTick;
	}
	else if (!pState->bDown)
	{
		pState->bDown = true;
		pState->nDownSinceTick = nNowTick;
	}

	// Derived from the edge, not accumulated per sample: the difference of two
	// tick counts is exact, an accumulation of per-sample deltas loses the
	// remainder and used to report 100x the real outage (ticks vs seconds).
	pState->nDownSeconds = (nNowTick - pState->nDownSinceTick) / nTicksPerSecond;

	if (!pState->bRestartIssued && pState->nDownSeconds >= pState->nRestartAfterSeconds)
	{
		pState->bRestartIssued = true;

		return TNetSupervisorAction::Restart;
	}

	return TNetSupervisorAction::None;
}
