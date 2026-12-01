//
// test_status_network.cpp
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
// The network supervisor can only be exercised on the target, but the file that
// makes a field failure readable is plain C++: these cases pin the published
// keys so a link outage can always be attributed to a specific layer from a
// single remote read of mt32pi-status.txt.
//

#include "check.h"

#include <string>

#include "status.h"

using namespace pim32;

namespace
{
	std::string Snapshot()
	{
		char Buffer[4096];
		if (SystemStatus()->Format(Buffer, sizeof(Buffer)) == 0)
			return std::string();

		return std::string(Buffer);
	}

	bool Contains(const std::string& Haystack, const std::string& Needle)
	{
		return Haystack.find(Needle) != std::string::npos;
	}
}

TEST(NetworkStatusPublishesEveryLayer)
{
	// A link that is up in every layer: the three witnesses must all read "yes"
	// and the address must be the one DHCP handed out.
	SystemStatus()->SetNetwork(true, "10.0.0.19", true, true, true, 0, 0, 0, 0, 42);

	const std::string Text = Snapshot();
	CHECK(Contains(Text, "net_ready=yes"));
	CHECK(Contains(Text, "net_ip=10.0.0.19"));
	CHECK(Contains(Text, "net_device_link=yes"));
	CHECK(Contains(Text, "net_wlan_connected=yes"));
	CHECK(Contains(Text, "net_dhcp_bound=yes"));
	CHECK(Contains(Text, "net_drops=0"));
	CHECK(Contains(Text, "net_recoveries=0"));
	CHECK(Contains(Text, "net_down_s=0"));
	CHECK(Contains(Text, "net_down_now_s=0"));
	// Uptime separates a dropped link from a rebooted Pi (watchdog, brown-out).
	CHECK(Contains(Text, "uptime_s=42"));
}

TEST(NetworkStatusNamesTheFailedLayer)
{
	// The association is gone: device link and WPA read "no" while the lease is
	// still held, which is the signature of a radio problem and not of DHCP.
	SystemStatus()->SetNetwork(false, "10.0.0.19", false, false, true, 3, 2, 120, 15, 600);

	const std::string Text = Snapshot();
	CHECK(Contains(Text, "net_ready=no"));
	CHECK(Contains(Text, "net_device_link=no"));
	CHECK(Contains(Text, "net_wlan_connected=no"));
	CHECK(Contains(Text, "net_dhcp_bound=yes"));
	CHECK(Contains(Text, "net_drops=3"));
	CHECK(Contains(Text, "net_recoveries=2"));
	CHECK(Contains(Text, "net_down_s=120"));
	CHECK(Contains(Text, "net_down_now_s=15"));
}

TEST(NetworkStatusHandlesAMissingAddress)
{
	// DHCP lost: no address at all. The field must still be present and parsable,
	// because that is exactly the state a headless Pi cannot be reached in.
	SystemStatus()->SetNetwork(false, nullptr, true, true, false, 1, 0, 5, 5, 7);

	const std::string Text = Snapshot();
	CHECK(Contains(Text, "net_ready=no"));
	CHECK(Contains(Text, "net_ip=0.0.0.0"));
	CHECK(Contains(Text, "net_dhcp_bound=no"));
	CHECK(Contains(Text, "net_device_link=yes"));
}

TEST(NetworkStatusTruncatesALongAddress)
{
	// A malformed or over-long address must never overflow the fixed buffer.
	SystemStatus()->SetNetwork(true, "255.255.255.255.255.255.255.255", true, true, true, 0, 0, 0, 0, 1);

	const std::string Text = Snapshot();
	CHECK(Contains(Text, "net_ip=255.255.255.255.255."));
	CHECK(Contains(Text, "\nnet_device_link=yes\n"));
}

TEST(NetworkStatusNamesTheRestartPolicy)
{
	// A Pi that restarted itself must say so, and the threshold must travel with
	// the report: otherwise the next reader cannot tell a self-heal from a power
	// cut, which is exactly the confusion this whole path exists to remove.
	SystemStatus()->SetNetworkSupervisor(60, "wlan-lost uptime_s=812 down_s=64", 0,
					     "boot uptime_s=20 link=0 wlan=0 dhcp=0 thr=0x00050000");

	const std::string Text = Snapshot();
	CHECK(Contains(Text, "net_restart_after_s=60"));
	CHECK(Contains(Text, "net_last_restart=wlan-lost uptime_s=812 down_s=64"));
	// The previous boot's witnesses are the only trace of a boot whose network
	// never came up, so they must travel with the current status.
	CHECK(Contains(Text, "net_prev_boot=boot uptime_s=20 link=0 wlan=0 dhcp=0"));
	CHECK(Contains(Text, "net_boot_retries=0"));
}

TEST(NetworkStatusOmitsAMissingRestartMarker)
{
	// No marker file on the card: the field must still be present and parsable.
	SystemStatus()->SetNetworkSupervisor(60, nullptr, 0, nullptr);

	const std::string Text = Snapshot();
	CHECK(Contains(Text, "net_last_restart=none"));
	CHECK(Contains(Text, "net_prev_boot=none"));
}

TEST(NetworkStatusFitsTheTransferBuffer)
{
	// The FTP daemon transfers the status in a single buffer sized from this
	// constant. Silent truncation would drop the last keys and look like an old
	// kernel, so the worst case has to fit.
	SystemStatus()->SetNetwork(true, "255.255.255.255.255.255.255.255", true, true, true,
				   4294967295u, 4294967295u, 4294967295u, 4294967295u, 4294967295u);
	SystemStatus()->SetNetworkSupervisor(4294967295u,
					     "wlan-lost uptime_s=4294967295 down_s=4294967295",
					     4294967295u,
					     "boot uptime_s=4294967295 link=0 wlan=0 dhcp=0 thr=0xffffffff");
	SystemStatus()->SetMisterReadFailure(3, 0xFF, 0xFF, 0xFF);

	char Buffer[SystemStatusMaxSize];
	const size_t nLength = SystemStatus()->Format(Buffer, sizeof(Buffer));

	CHECK(nLength > 0);
	CHECK(nLength < sizeof(Buffer));
	CHECK(std::string(Buffer, nLength).find("mister_failed_status=0xff,0xff,0xff") != std::string::npos);
	// The last key is the one truncation would eat first.
	CHECK(std::string(Buffer, nLength).find("net_last_restart=") != std::string::npos);
}
