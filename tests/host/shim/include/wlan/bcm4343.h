//
// bcm4343.h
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

// Fake Circle: Wi-Fi driver (host test harness)
#ifndef _wlan_bcm4343_h
#define _wlan_bcm4343_h

#include <circle/types.h>

#include <cstdarg>
#include <cstdio>

class CBcm4343Device
{
public:
        CBcm4343Device(const char* pFirmwarePath) {}

        boolean Initialize() { return FALSE; }

        // Device-specific control command ("disassoc", "join", "down", ...). The
        // host has no radio, so the shim records the last command instead of
        // performing it: that is what lets a test assert the fault-injection hook
        // asked the driver for the disassociation it was told to ask for.
        boolean Control(const char* pFormat, ...)
        {
                va_list Args;
                va_start(Args, pFormat);
                vsnprintf(s_LastControlCommand, sizeof(s_LastControlCommand), pFormat, Args);
                va_end(Args);

                return TRUE;
        }

        static const char* GetLastControlCommand() { return s_LastControlCommand; }
        static void ResetLastControlCommand() { s_LastControlCommand[0] = '\0'; }

private:
        static inline char s_LastControlCommand[64] = "";
};

#endif
