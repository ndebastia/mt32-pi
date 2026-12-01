//
// status.h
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

#ifndef _status_h
#define _status_h

#include <circle/types.h>

#include "threadsafety.h"

// The whole status text is handed to the FTP daemon in one buffer. A text that
// grows past that buffer is truncated silently: the missing keys then look like
// a kernel from an older build rather than like an overflow. The size lives
// here once, the FTP daemon sizes its transfer buffer from it, and a host test
// asserts that a fully populated status still fits.
constexpr size_t SystemStatusMaxSize = 1536;

// A small read-only snapshot of the running build and power state. It is
// updated from the main/UI tasks and served as a virtual file by the FTP
// server, so a headless Pi can be inspected from the network without a serial
// console. The lock is only held while copying fields: no I/O happens inside.
class CSystemStatus
{
public:
	CSystemStatus();

	void SetBuild(const char* pVersion, bool bWFESleep, unsigned nPLLDRate, bool bAudioStarted);
	void SetConfig(const char* pOutputDevice, const char* pLCDType, bool bMisterEnabled,
		       unsigned nSampleRate, unsigned nChunkSize, unsigned nI2CBaudRate);
	void SetI2CBus(const char* pDevices);
	void SetRuntime(unsigned nClockRate, unsigned nTemperature, u32 nThrottledStatus,
			bool bPowerSaving, bool bAudioActive, unsigned nAudioQueuePercent,
			unsigned nAudioRenderCalls, unsigned nAudioSleepCalls, unsigned nAudioDropped,
			unsigned nMIDIMessages, unsigned nAudioPeakPermille);
	void SetMister(bool bActive, u8 nSynth, u8 nROMSet, u8 nSoundFontIndex,
		       unsigned nReadErrors, unsigned nWrites);
	void SetMisterResults(int nReadResult, int nWriteResult);
	void SetMisterReadFailure(int nReadResult, u8 nSynth, u8 nROMSet, u8 nSoundFontIndex);
	void SetI2CProbe(int nResultLCD, int nResultMister);
	void SetPower(bool bPresent, unsigned nBusMillivolts, int nCurrentMilliamps,
		      int nPowerMilliwatts);

        // Network supervision. A headless Pi that "loses the link" can be a lost
        // association, a lost WPA handshake, a lost DHCP lease, or a reboot, and
        // those have nothing in common but the symptom. These fields name the
        // failing layer and give the uptime that separates a drop from a reboot.
        void SetNetwork(bool bReady, const char* pIPAddress, bool bDeviceLink,
                        bool bWlanConnected, bool bDhcpBound, unsigned nDrops,
                        unsigned nRecoveries, unsigned nDownSeconds,
                        unsigned nDownNowSeconds, unsigned nUptimeSeconds);

        // Why the supervisor is about to restart the SoC, and why it restarted it
        // last time. The marker survives the restart on the SD card, so a Pi that
        // rebooted on its own is never anonymous.
        void SetNetworkSupervisor(unsigned nRestartAfterSeconds, const char* pLastRestart,
                                  unsigned nBootRetries, const char* pPrevBoot);

	// Audio path health: DMA callback count, stalls and recoveries, plus the raw
	// PCM/PLLD/DMA registers. A silent I2S device with a full queue has no other
	// witness, and these say whether the bit clock is still being generated.
	void SetAudioFaults(unsigned nNeedDataCalls, unsigned nStalls, unsigned nRecoveries,
			    unsigned nPcmCtl, unsigned nPcmCs, unsigned nPcmMode,
			    unsigned nPllDCtl, unsigned nDmaActive, unsigned nDmaError,
			    unsigned nGpioSel1);

	// Observed under-voltage/throttling episodes (0->1 of the "now" bits).
	// The sticky "has occurred" bits cannot distinguish a boot-time burst from
	// a permanent sag; these counters can.
	void SetPowerEvents(unsigned nUnderVoltageEvents, unsigned nThrottleEvents);

	size_t Format(char* pBuffer, size_t nSize);

private:
	CAnnotatedSpinLock m_Lock;

	char m_Version[64] GUARDED_BY(m_Lock);
	bool m_bWFESleep GUARDED_BY(m_Lock);
	unsigned m_nPLLDRate GUARDED_BY(m_Lock);
	bool m_bAudioStarted GUARDED_BY(m_Lock);

	// Configuration actually in force, and the devices found on the I2C bus at
	// boot. The LCD and the MiSTer link share that bus, so this says whether a
	// silent link is a wiring problem or a protocol problem.
	char m_OutputDevice[16] GUARDED_BY(m_Lock);
	char m_LCDType[24] GUARDED_BY(m_Lock);
	bool m_bMisterEnabled GUARDED_BY(m_Lock);
	unsigned m_nSampleRate GUARDED_BY(m_Lock);
	unsigned m_nChunkSize GUARDED_BY(m_Lock);
	unsigned m_nI2CBaudRate GUARDED_BY(m_Lock);
	char m_I2CDevices[96] GUARDED_BY(m_Lock);

	unsigned m_nClockRate GUARDED_BY(m_Lock);
	unsigned m_nTemperature GUARDED_BY(m_Lock);
	u32 m_nThrottledStatus GUARDED_BY(m_Lock);
	unsigned m_nUnderVoltageEvents GUARDED_BY(m_Lock);
	unsigned m_nThrottleEvents GUARDED_BY(m_Lock);
	bool m_bPowerSaving GUARDED_BY(m_Lock);
	bool m_bAudioActive GUARDED_BY(m_Lock);
	unsigned m_nAudioQueuePercent GUARDED_BY(m_Lock);
	unsigned m_nAudioRenderCalls GUARDED_BY(m_Lock);
	unsigned m_nAudioSleepCalls GUARDED_BY(m_Lock);
	unsigned m_nAudioDropped GUARDED_BY(m_Lock);
	unsigned m_nMIDIMessages GUARDED_BY(m_Lock);
	unsigned m_nAudioPeakPermille GUARDED_BY(m_Lock);

	// Last three-byte status the MiSTer actually returned, plus link counters.
	// A rejected read leaves 0xff in every byte, which is what an unwired or
	// powered-down MiSTer side looks like.
	bool m_bMisterActive GUARDED_BY(m_Lock);
	u8 m_nMisterSynth GUARDED_BY(m_Lock);
	u8 m_nMisterROMSet GUARDED_BY(m_Lock);
	u8 m_nMisterSoundFontIndex GUARDED_BY(m_Lock);
	unsigned m_nMisterReadErrors GUARDED_BY(m_Lock);
	unsigned m_nMisterWrites GUARDED_BY(m_Lock);
	int m_nMisterReadResult GUARDED_BY(m_Lock);
	int m_nMisterWriteResult GUARDED_BY(m_Lock);
	int m_nMisterFailedReadResult GUARDED_BY(m_Lock);
	u8 m_nMisterFailedSynth GUARDED_BY(m_Lock);
	u8 m_nMisterFailedROMSet GUARDED_BY(m_Lock);
	u8 m_nMisterFailedSoundFontIndex GUARDED_BY(m_Lock);

	// Raw Circle result codes of a 1-byte read of the display (0x3c) and of the
	// MiSTer slave (0x45). Negative means "not acknowledged".
	int m_nProbeLCD GUARDED_BY(m_Lock);
	int m_nProbeMister GUARDED_BY(m_Lock);

	bool m_bPowerPresent GUARDED_BY(m_Lock);
	unsigned m_nBusMillivolts GUARDED_BY(m_Lock);
	int m_nCurrentMilliamps GUARDED_BY(m_Lock);
	int m_nPowerMilliwatts GUARDED_BY(m_Lock);

	unsigned m_nAudioNeedDataCalls GUARDED_BY(m_Lock);
	unsigned m_nAudioStalls GUARDED_BY(m_Lock);
	unsigned m_nAudioRecoveries GUARDED_BY(m_Lock);
	unsigned m_nPcmCtl GUARDED_BY(m_Lock);
	unsigned m_nPcmCs GUARDED_BY(m_Lock);
	unsigned m_nPcmMode GUARDED_BY(m_Lock);
	unsigned m_nPllDCtl GUARDED_BY(m_Lock);
	unsigned m_nDmaActive GUARDED_BY(m_Lock);
	unsigned m_nDmaError GUARDED_BY(m_Lock);
	unsigned m_nGpioSel1 GUARDED_BY(m_Lock);

        // Network supervision snapshot. See SetNetwork().
        bool m_bNetReady GUARDED_BY(m_Lock);
        char m_NetIPAddress[24] GUARDED_BY(m_Lock);
        bool m_bNetDeviceLink GUARDED_BY(m_Lock);
        bool m_bNetWlanConnected GUARDED_BY(m_Lock);
        bool m_bNetDhcpBound GUARDED_BY(m_Lock);
        unsigned m_nNetDrops GUARDED_BY(m_Lock);
        unsigned m_nNetRecoveries GUARDED_BY(m_Lock);
        unsigned m_nNetDownSeconds GUARDED_BY(m_Lock);
        unsigned m_nNetDownNowSeconds GUARDED_BY(m_Lock);
        unsigned m_nUptimeSeconds GUARDED_BY(m_Lock);
        unsigned m_nNetRestartAfterSeconds GUARDED_BY(m_Lock);
        char m_NetLastRestart[64] GUARDED_BY(m_Lock);
        unsigned m_nNetBootRetries GUARDED_BY(m_Lock);
        char m_NetPrevBoot[80] GUARDED_BY(m_Lock);
};

CSystemStatus* SystemStatus();

#endif
