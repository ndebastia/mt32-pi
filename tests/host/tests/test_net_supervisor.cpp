//
// test_net_supervisor.cpp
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
// A PARTICULAR PURPOSE. See the GNU General Public License for more
// details.
//
// You should have received a copy of the GNU General Public License along with
// mt32-pi. If not, see <http://www.gnu.org/licenses/>.
//
// The restart policy: a Wi-Fi link that comes back by itself must not cost a
// restart, and a link that never comes back must not leave the box needing a
// power cycle. Ticks are Circle's HZ units, so the seconds/ticks conversion is
// part of what is pinned here (the previous accounting added ticks to a field
// named "seconds", which is a 100x error waiting for a field report).
//

#include "check.h"

#include "net/supervisor.h"

namespace
{
        constexpr unsigned HZ = 100;
        constexpr unsigned RestartAfter = 60;
        constexpr unsigned BootRetryAfter = 40;
        constexpr unsigned BootRetriesMax = 3;

        TNetSupervisorState MakeState(unsigned nBootRetriesLeft = BootRetriesMax)
        {
                TNetSupervisorState State;
                NetSupervisorInit(&State, RestartAfter, BootRetryAfter, nBootRetriesLeft);
                return State;
        }
}

TEST(SupervisorWaitsForTheRetryWindow)
{
        // 59 s of outage is inside the window a WPA re-association and a DHCP
        // rebind need: no restart may be requested before it closes.
        TNetSupervisorState State = MakeState();

        CHECK(NetSupervisorUpdate(&State, true, 0, HZ) == TNetSupervisorAction::None);

        TNetSupervisorAction Action = TNetSupervisorAction::None;
        for (unsigned nSecond = 1; nSecond <= 60; ++nSecond)
        {
                Action = NetSupervisorUpdate(&State, false, nSecond * HZ, HZ);
                CHECK(Action == TNetSupervisorAction::None);
        }

        CHECK(State.nDrops == 1);
        CHECK(State.nDownSeconds == 59);
        CHECK(State.bRestartIssued == false);
}

TEST(SupervisorRestartsOnceAfterTheWindow)
{
        TNetSupervisorState State = MakeState();
        NetSupervisorUpdate(&State, true, 0, HZ);
        NetSupervisorUpdate(&State, false, 1 * HZ, HZ);

        CHECK(NetSupervisorUpdate(&State, false, 61 * HZ, HZ) == TNetSupervisorAction::Restart);
        CHECK(State.nDownSeconds == 60); // (61 s - 1 s) of outage

        // The request is latched: the caller needs a moment to persist the reason
        // and stop the audio, and a second sample must not ask again.
        CHECK(NetSupervisorUpdate(&State, false, 62 * HZ, HZ) == TNetSupervisorAction::None);
        CHECK(NetSupervisorUpdate(&State, false, 600 * HZ, HZ) == TNetSupervisorAction::None);
}

TEST(SupervisorNeverRestartsANetworkThatWasNeverUp)
{
        // Boot with the access point switched off, after the boot retries have been
        // spent. Restarting further would loop for ever, and the user already sees
        // "no address" on the display.
        TNetSupervisorState State = MakeState(0);

        for (unsigned nSecond = 0; nSecond <= 900; ++nSecond)
                CHECK(NetSupervisorUpdate(&State, false, nSecond * HZ, HZ) == TNetSupervisorAction::None);

        CHECK(State.nDrops == 0);
        CHECK(State.nRecoveries == 0);
        CHECK(State.nDownSeconds == 0);
        CHECK(State.bSeenUp == false);
}

TEST(SupervisorRetriesABootThatHasNoLink)
{
        // The field failure: the first boot has no network and a second reboot fixes
        // it. Retry once, from the boot timer, and latch the request.
        TNetSupervisorState State = MakeState();

        for (unsigned nSecond = 0; nSecond < BootRetryAfter; ++nSecond)
                CHECK(NetSupervisorUpdate(&State, false, nSecond * HZ, HZ) == TNetSupervisorAction::None);

        CHECK(NetSupervisorUpdate(&State, false, BootRetryAfter * HZ, HZ)
              == TNetSupervisorAction::Restart);

        // One request per boot, whatever the caller does with it afterwards.
        CHECK(NetSupervisorUpdate(&State, false, (BootRetryAfter + 1) * HZ, HZ)
              == TNetSupervisorAction::None);
        CHECK(NetSupervisorUpdate(&State, false, 600 * HZ, HZ) == TNetSupervisorAction::None);

        // A boot retry is not an outage: the drop and outage counters must stay at
        // zero or the next reader would attribute it to a link that had been up.
        CHECK(State.nDrops == 0);
        CHECK(State.nDownSeconds == 0);
}

TEST(SupervisorStopsRetryingABootAfterTheCap)
{
        // Three restarts that all ended in the same place mean the access point is
        // not there; the fourth boot waits quietly instead of rebooting again.
        TNetSupervisorState State = MakeState(0);
        CHECK(NetSupervisorUpdate(&State, false, 600 * HZ, HZ) == TNetSupervisorAction::None);

        State = MakeState(1);
        CHECK(NetSupervisorUpdate(&State, false, BootRetryAfter * HZ, HZ)
              == TNetSupervisorAction::Restart);
}

TEST(SupervisorBootRetryNeverFiresOnceALinkWasUp)
{
        // A network that was up and then fell is handled by the outage timer, not by
        // the boot timer: the two windows must not overlap.
        TNetSupervisorState State = MakeState();
        NetSupervisorUpdate(&State, true, 5 * HZ, HZ);
        NetSupervisorUpdate(&State, false, 6 * HZ, HZ);

        CHECK(NetSupervisorUpdate(&State, false, BootRetryAfter * HZ, HZ)
              == TNetSupervisorAction::None);
        CHECK(State.bBootRetryIssued == false);
        CHECK(State.nDrops == 1);
}

TEST(SupervisorBootRetryIsDisabledByAZeroDelay)
{
        TNetSupervisorState State;
        NetSupervisorInit(&State, RestartAfter, 0, BootRetriesMax);

        for (unsigned nSecond = 0; nSecond <= 600; ++nSecond)
                CHECK(NetSupervisorUpdate(&State, false, nSecond * HZ, HZ) == TNetSupervisorAction::None);
}

TEST(SupervisorDoesNotCountTheFirstLeaseAsARecovery)
{
        TNetSupervisorState State = MakeState();

        CHECK(NetSupervisorUpdate(&State, false, 0, HZ) == TNetSupervisorAction::None);
        CHECK(NetSupervisorUpdate(&State, true, 3 * HZ, HZ) == TNetSupervisorAction::None);

        CHECK(State.nDrops == 0);
        CHECK(State.nRecoveries == 0);
        CHECK(State.bSeenUp == true);
        CHECK(State.nDownSeconds == 0);
}

TEST(SupervisorCountsADropAndItsRecovery)
{
        TNetSupervisorState State = MakeState();
        NetSupervisorUpdate(&State, true, 10 * HZ, HZ);
        NetSupervisorUpdate(&State, false, 11 * HZ, HZ);
        NetSupervisorUpdate(&State, false, 30 * HZ, HZ);

        CHECK(State.nDrops == 1);
        CHECK(State.nDownSeconds == 19);

        CHECK(NetSupervisorUpdate(&State, true, 31 * HZ, HZ) == TNetSupervisorAction::None);

        CHECK(State.nRecoveries == 1);
        CHECK(State.nDownSeconds == 0);
        CHECK(State.nDownSinceTick == 0);
}

TEST(SupervisorRewindsItsWindowAfterARecovery)
{
        // A link that flaps every 50 s never reaches the threshold: the window is
        // measured from the latest edge, not accumulated across outages.
        TNetSupervisorState State = MakeState();
        NetSupervisorUpdate(&State, true, 0, HZ);

        for (unsigned nRound = 0; nRound < 5; ++nRound)
        {
                const unsigned nBase = (nRound * 100) * HZ;

                for (unsigned nSecond = 1; nSecond <= 50; ++nSecond)
                        CHECK(NetSupervisorUpdate(&State, false, nBase + nSecond * HZ, HZ)
                              == TNetSupervisorAction::None);

                CHECK(NetSupervisorUpdate(&State, true, nBase + 70 * HZ, HZ)
                      == TNetSupervisorAction::None);
        }

        CHECK(State.nDrops == 5);
        CHECK(State.nRecoveries == 5);
        CHECK(State.bRestartIssued == false);
}

TEST(SupervisorRestartsAgainAfterALaterOutage)
{
        // The request is per outage: after a recovery it must be able to fire again,
        // otherwise the second field drop would need a power cycle again.
        TNetSupervisorState State = MakeState();
        NetSupervisorUpdate(&State, true, 0, HZ);
        NetSupervisorUpdate(&State, false, 1 * HZ, HZ);
        CHECK(NetSupervisorUpdate(&State, false, 100 * HZ, HZ) == TNetSupervisorAction::Restart);

        NetSupervisorUpdate(&State, true, 200 * HZ, HZ);
        NetSupervisorUpdate(&State, false, 201 * HZ, HZ);

        CHECK(NetSupervisorUpdate(&State, false, 300 * HZ, HZ) == TNetSupervisorAction::Restart);
        CHECK(State.nDrops == 2);
        CHECK(State.nRecoveries == 1);
}

TEST(SupervisorTreatsTickZeroAsARealEdge)
{
        // CTimer::GetTicks() can legitimately read 0. An edge timestamped 0 must
        // still time the outage: the previous sentinel (0 = "not down") computed
        // 0 - 1 in unsigned arithmetic and asked for a restart immediately.
        TNetSupervisorState State = MakeState();
        NetSupervisorUpdate(&State, true, 0, HZ);
        CHECK(NetSupervisorUpdate(&State, false, 0, HZ) == TNetSupervisorAction::None);

        CHECK(State.nDrops == 1);
        CHECK(State.bDown == true);
        CHECK(State.nDownSeconds == 0);
        CHECK(NetSupervisorUpdate(&State, false, 30 * HZ, HZ) == TNetSupervisorAction::None);
        CHECK(State.nDownSeconds == 30);
        CHECK(NetSupervisorUpdate(&State, false, 60 * HZ, HZ) == TNetSupervisorAction::Restart);
}

TEST(SupervisorSurvivesATickCounterWrap)
{
        // Unsigned subtraction across the 32-bit wrap stays correct for an outage
        // shorter than 2^32 ticks (497 days at 100 Hz), which is the only case the
        // hardware can produce.
        TNetSupervisorState State = MakeState();
        const unsigned nStart = 0xFFFFFFFFu - 10 * HZ; // the edge is 10 s before the wrap

        NetSupervisorUpdate(&State, true, nStart, HZ);
        NetSupervisorUpdate(&State, false, nStart + 1, HZ);

        CHECK(NetSupervisorUpdate(&State, false, 20 * HZ, HZ) == TNetSupervisorAction::None);
        CHECK(NetSupervisorUpdate(&State, false, 50 * HZ, HZ) == TNetSupervisorAction::Restart);
}

TEST(SupervisorRejectsAZeroTickRate)
{
        // A caller that forgets HZ must not divide by zero (undefined behaviour on
        // the Pi, and a hard failure under UBSan on the host).
        TNetSupervisorState State = MakeState();
        NetSupervisorUpdate(&State, true, 0, 0);
        NetSupervisorUpdate(&State, false, 1, 0);

        CHECK(NetSupervisorUpdate(&State, false, 1000, 0) == TNetSupervisorAction::Restart);
        CHECK(State.nDownSeconds == 999);
}
