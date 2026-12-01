//
// status.cpp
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

#include <cstdio>
#include <cstring>

#include "lcd/mirror.h"
#include "status.h"

CSystemStatus::CSystemStatus()
	: m_Version{'\0'},
	  m_bWFESleep(false),
	  m_nPLLDRate(0),
	  m_bAudioStarted(false),
	  m_OutputDevice{'\0'},
	  m_LCDType{'\0'},
	  m_bMisterEnabled(false),
	  m_nSampleRate(0),
	  m_nChunkSize(0),
	  m_nI2CBaudRate(0),
	  m_I2CDevices{'\0'},
	  m_nClockRate(0),
	  m_nTemperature(0),
	  m_nThrottledStatus(0),
	  m_nUnderVoltageEvents(0),
	  m_nThrottleEvents(0),
	  m_bPowerSaving(false),
	  m_bAudioActive(false),
	  m_nAudioQueuePercent(0),
	  m_nAudioRenderCalls(0),
	  m_nAudioSleepCalls(0),
	  m_nAudioDropped(0),
	  m_nMIDIMessages(0),
	  m_nAudioPeakPermille(0),
	  m_bMisterActive(false),
	  m_nMisterSynth(0xFF),
	  m_nMisterROMSet(0xFF),
	  m_nMisterSoundFontIndex(0xFF),
	  m_nMisterReadErrors(0),
	  m_nMisterWrites(0),
	  m_nMisterReadResult(-999),
	  m_nMisterWriteResult(-999),
	  m_nMisterFailedReadResult(-999),
	  m_nMisterFailedSynth(0xFF),
	  m_nMisterFailedROMSet(0xFF),
	  m_nMisterFailedSoundFontIndex(0xFF),
	  m_nProbeLCD(-999),
	  m_nProbeMister(-999),
	  m_bPowerPresent(false),
	  m_nBusMillivolts(0),
	  m_nCurrentMilliamps(0),
       m_nPowerMilliwatts(0),
       m_bNetReady(false),
       m_NetIPAddress{'\0'},
       m_bNetDeviceLink(false),
       m_bNetWlanConnected(false),
       m_bNetDhcpBound(false),
       m_nNetDrops(0),
       m_nNetRecoveries(0),
       m_nNetDownSeconds(0),
       m_nNetDownNowSeconds(0),
	   m_nUptimeSeconds(0),
	   m_nNetRestartAfterSeconds(0),
       m_NetLastRestart{"none"},
       m_nNetBootRetries(0),
       m_NetPrevBoot{"none"}
{
}

void CSystemStatus::SetBuild(const char* pVersion, bool bWFESleep, unsigned nPLLDRate, bool bAudioStarted)
{
	m_Lock.Acquire();

	strncpy(m_Version, pVersion ? pVersion : "unknown", sizeof(m_Version) - 1);
	m_Version[sizeof(m_Version) - 1] = '\0';
	m_bWFESleep = bWFESleep;
	m_nPLLDRate = nPLLDRate;
	m_bAudioStarted = bAudioStarted;

	m_Lock.Release();
}

void CSystemStatus::SetRuntime(unsigned nClockRate, unsigned nTemperature, u32 nThrottledStatus,
			       bool bPowerSaving, bool bAudioActive, unsigned nAudioQueuePercent,
			       unsigned nAudioRenderCalls, unsigned nAudioSleepCalls, unsigned nAudioDropped,
			       unsigned nMIDIMessages, unsigned nAudioPeakPermille)
{
	m_Lock.Acquire();

	m_nClockRate = nClockRate;
	m_nTemperature = nTemperature;
	m_nThrottledStatus = nThrottledStatus;
	m_bPowerSaving = bPowerSaving;
	m_bAudioActive = bAudioActive;
	m_nAudioQueuePercent = nAudioQueuePercent;
	m_nAudioRenderCalls = nAudioRenderCalls;
	m_nAudioSleepCalls = nAudioSleepCalls;
	m_nAudioDropped = nAudioDropped;
	m_nMIDIMessages = nMIDIMessages;
	m_nAudioPeakPermille = nAudioPeakPermille;

	m_Lock.Release();
}

void CSystemStatus::SetConfig(const char* pOutputDevice, const char* pLCDType, bool bMisterEnabled,
			      unsigned nSampleRate, unsigned nChunkSize, unsigned nI2CBaudRate)
{
	m_Lock.Acquire();

	strncpy(m_OutputDevice, pOutputDevice ? pOutputDevice : "unknown", sizeof(m_OutputDevice) - 1);
	m_OutputDevice[sizeof(m_OutputDevice) - 1] = '\0';
	strncpy(m_LCDType, pLCDType ? pLCDType : "none", sizeof(m_LCDType) - 1);
	m_LCDType[sizeof(m_LCDType) - 1] = '\0';
	m_bMisterEnabled = bMisterEnabled;
	m_nSampleRate = nSampleRate;
	m_nChunkSize = nChunkSize;
	m_nI2CBaudRate = nI2CBaudRate;

	m_Lock.Release();
}

void CSystemStatus::SetI2CBus(const char* pDevices)
{
	m_Lock.Acquire();

	strncpy(m_I2CDevices, pDevices ? pDevices : "unknown", sizeof(m_I2CDevices) - 1);
	m_I2CDevices[sizeof(m_I2CDevices) - 1] = '\0';

	m_Lock.Release();
}

void CSystemStatus::SetMister(bool bActive, u8 nSynth, u8 nROMSet, u8 nSoundFontIndex,
			      unsigned nReadErrors, unsigned nWrites)
{
	m_Lock.Acquire();

	m_bMisterActive = bActive;
	m_nMisterSynth = nSynth;
	m_nMisterROMSet = nROMSet;
	m_nMisterSoundFontIndex = nSoundFontIndex;
	m_nMisterReadErrors = nReadErrors;
	m_nMisterWrites = nWrites;

	m_Lock.Release();
}

void CSystemStatus::SetMisterResults(int nReadResult, int nWriteResult)
{
	m_Lock.Acquire();

	m_nMisterReadResult = nReadResult;
	m_nMisterWriteResult = nWriteResult;

	m_Lock.Release();
}

void CSystemStatus::SetMisterReadFailure(int nReadResult, u8 nSynth, u8 nROMSet, u8 nSoundFontIndex)
{
	m_Lock.Acquire();
	m_nMisterFailedReadResult = nReadResult;
	m_nMisterFailedSynth = nSynth;
	m_nMisterFailedROMSet = nROMSet;
	m_nMisterFailedSoundFontIndex = nSoundFontIndex;
	m_Lock.Release();
}

void CSystemStatus::SetPower(bool bPresent, unsigned nBusMillivolts, int nCurrentMilliamps,
			     int nPowerMilliwatts)
{
	m_Lock.Acquire();

	m_bPowerPresent = bPresent;
	m_nBusMillivolts = nBusMillivolts;
	m_nCurrentMilliamps = nCurrentMilliamps;
	m_nPowerMilliwatts = nPowerMilliwatts;

	m_Lock.Release();
}

void CSystemStatus::SetAudioFaults(unsigned nNeedDataCalls, unsigned nStalls,
				   unsigned nRecoveries, unsigned nPcmCtl, unsigned nPcmCs,
				   unsigned nPcmMode, unsigned nPllDCtl, unsigned nDmaActive,
				   unsigned nDmaError, unsigned nGpioSel1)
{
	m_Lock.Acquire();

	m_nAudioNeedDataCalls = nNeedDataCalls;
	m_nAudioStalls = nStalls;
	m_nAudioRecoveries = nRecoveries;
	m_nPcmCtl = nPcmCtl;
	m_nPcmCs = nPcmCs;
	m_nPcmMode = nPcmMode;
	m_nPllDCtl = nPllDCtl;
	m_nDmaActive = nDmaActive;
	m_nDmaError = nDmaError;
	m_nGpioSel1 = nGpioSel1;

	m_Lock.Release();
}

void CSystemStatus::SetPowerEvents(unsigned nUnderVoltageEvents, unsigned nThrottleEvents)
{
	m_Lock.Acquire();

	m_nUnderVoltageEvents = nUnderVoltageEvents;
	m_nThrottleEvents = nThrottleEvents;

	m_Lock.Release();
}

void CSystemStatus::SetI2CProbe(int nResultLCD, int nResultMister)
{
	m_Lock.Acquire();

	m_nProbeLCD = nResultLCD;
	m_nProbeMister = nResultMister;

	m_Lock.Release();
}

void CSystemStatus::SetNetwork(bool bReady, const char* pIPAddress, bool bDeviceLink,
			       bool bWlanConnected, bool bDhcpBound, unsigned nDrops,
			       unsigned nRecoveries, unsigned nDownSeconds,
			       unsigned nDownNowSeconds, unsigned nUptimeSeconds)
{
	m_Lock.Acquire();

	m_bNetReady = bReady;
	if (pIPAddress)
	{
		strncpy(m_NetIPAddress, pIPAddress, sizeof(m_NetIPAddress) - 1);
		m_NetIPAddress[sizeof(m_NetIPAddress) - 1] = '\0';
	}
	else
		m_NetIPAddress[0] = '\0';

	m_bNetDeviceLink = bDeviceLink;
	m_bNetWlanConnected = bWlanConnected;
	m_bNetDhcpBound = bDhcpBound;
	m_nNetDrops = nDrops;
	m_nNetRecoveries = nRecoveries;
	m_nNetDownSeconds = nDownSeconds;
	m_nNetDownNowSeconds = nDownNowSeconds;
	m_nUptimeSeconds = nUptimeSeconds;

	m_Lock.Release();
}

void CSystemStatus::SetNetworkSupervisor(unsigned nRestartAfterSeconds, const char* pLastRestart,
                                        unsigned nBootRetries, const char* pPrevBoot)
{
        m_Lock.Acquire();

        m_nNetRestartAfterSeconds = nRestartAfterSeconds;
        m_nNetBootRetries = nBootRetries;

        if (pLastRestart && pLastRestart[0] != '\0')
        {
                strncpy(m_NetLastRestart, pLastRestart, sizeof(m_NetLastRestart) - 1);
                m_NetLastRestart[sizeof(m_NetLastRestart) - 1] = '\0';
        }
        else
                strncpy(m_NetLastRestart, "none", sizeof(m_NetLastRestart) - 1);

        if (pPrevBoot && pPrevBoot[0] != '\0')
        {
                strncpy(m_NetPrevBoot, pPrevBoot, sizeof(m_NetPrevBoot) - 1);
                m_NetPrevBoot[sizeof(m_NetPrevBoot) - 1] = '\0';
        }
        else
                strncpy(m_NetPrevBoot, "none", sizeof(m_NetPrevBoot) - 1);

	m_Lock.Release();
}

size_t CSystemStatus::Format(char* pBuffer, size_t nSize)
{
	if (!pBuffer || nSize == 0)
		return 0;

	m_Lock.Acquire();

	const int nLength = snprintf(pBuffer, nSize,
		"mt32-pi status\n"
		"version=%s\n"
		"uptime_s=%u\n"
		"output=%s\n"
		"lcd=%s\n"
		"mister_enabled=%s\n"
		"i2c_devices=%s\n"
		"wfe=%s\n"
		"plld_hz=%u\n"
		"audio_started=%s\n"
		"sample_rate=%u\n"
		"chunk_size=%u\n"
		"i2c_baud_rate=%u\n"
		"mirror_interval_ms=%u\n"
		"clock_hz=%u\n"
		"temperature_c=%u\n"
		"throttled=0x%08x uv_now=%u cap_now=%u thr_now=%u tmp_now=%u\n"
		"uv_events=%u thr_events=%u\n"
		"power_saving=%s\n"
		"audio_active=%s\n"
		"audio_queue_percent=%u\n"
		"audio_renders=%u\n"
		"audio_sleeps=%u\n"
		"audio_dropped=%u\n"
		"audio_peak_permille=%u\n"
		"audio_need_data=%u\n"
		"audio_stalls=%u\n"
		"audio_recoveries=%u\n"
		"pcm_ctl=0x%08x\n"
		"pcm_cs=0x%08x\n"
		"pcm_mode=0x%08x\n"
		"plld_ctl=0x%08x\n"
		"dma_active=0x%04x\n"
		"dma_error=0x%04x\n"
		"gpio_sel1=0x%08x\n"
		"midi_messages=%u\n"
		"mister_active=%s\n"
		"mister_status=0x%02x,0x%02x,0x%02x\n"
		"mister_read_errors=%u\n"
		"mister_writes=%u\n"
		"mister_read_result=%d\n"
		"mister_write_result=%d\n"
		"mister_failed_read_result=%d\n"
		"mister_failed_status=0x%02x,0x%02x,0x%02x\n"
		"i2c_probe_3c=%d\n"
		"i2c_probe_45=%d\n"
		"ina219=%s\n"
		"bus_mv=%u\n"
		"current_ma=%d\n"
		"power_mw=%d\n"
		"net_ready=%s\n"
		"net_ip=%s\n"
		"net_device_link=%s\n"
		"net_wlan_connected=%s\n"
		"net_dhcp_bound=%s\n"
		"net_drops=%u\n"
		"net_recoveries=%u\n"
		"net_down_s=%u\n"
		"net_down_now_s=%u\n"
		"net_restart_after_s=%u\n"
		"net_last_restart=%s\n"
		"net_boot_retries=%u\n"
		"net_prev_boot=%s\n",
		m_Version,
		m_nUptimeSeconds,
		m_OutputDevice,
		m_LCDType,
		m_bMisterEnabled ? "on" : "off",
		m_I2CDevices,
		m_bWFESleep ? "on" : "off",
		m_nPLLDRate,
		m_bAudioStarted ? "yes" : "no",
		m_nSampleRate,
		m_nChunkSize,
		m_nI2CBaudRate,
		MisterMirrorIntervalMillis,
		m_nClockRate,
		m_nTemperature,
		m_nThrottledStatus,
		(m_nThrottledStatus >> 0) & 1u,
		(m_nThrottledStatus >> 1) & 1u,
		(m_nThrottledStatus >> 2) & 1u,
		(m_nThrottledStatus >> 3) & 1u,
		m_nUnderVoltageEvents,
		m_nThrottleEvents,
		m_bPowerSaving ? "yes" : "no",
		m_bAudioActive ? "yes" : "no",
		m_nAudioQueuePercent,
		m_nAudioRenderCalls,
		m_nAudioSleepCalls,
		m_nAudioDropped,
		m_nAudioPeakPermille,
		m_nAudioNeedDataCalls,
		m_nAudioStalls,
		m_nAudioRecoveries,
		m_nPcmCtl,
		m_nPcmCs,
		m_nPcmMode,
		m_nPllDCtl,
		m_nDmaActive,
		m_nDmaError,
		m_nGpioSel1,
		m_nMIDIMessages,
		m_bMisterActive ? "yes" : "no",
		static_cast<unsigned>(m_nMisterSynth),
		static_cast<unsigned>(m_nMisterROMSet),
		static_cast<unsigned>(m_nMisterSoundFontIndex),
		m_nMisterReadErrors,
		m_nMisterWrites,
		m_nMisterReadResult,
		m_nMisterWriteResult,
		m_nMisterFailedReadResult,
		static_cast<unsigned>(m_nMisterFailedSynth),
		static_cast<unsigned>(m_nMisterFailedROMSet),
		static_cast<unsigned>(m_nMisterFailedSoundFontIndex),
		m_nProbeLCD,
		m_nProbeMister,
		m_bPowerPresent ? "present" : "absent",
		m_nBusMillivolts,
		m_nCurrentMilliamps,
                m_nPowerMilliwatts,
                m_bNetReady ? "yes" : "no",
                m_NetIPAddress[0] != '\0' ? m_NetIPAddress : "0.0.0.0",
                m_bNetDeviceLink ? "yes" : "no",
                m_bNetWlanConnected ? "yes" : "no",
                m_bNetDhcpBound ? "yes" : "no",
                m_nNetDrops,
                m_nNetRecoveries,
                m_nNetDownSeconds,
                m_nNetDownNowSeconds,
                m_nNetRestartAfterSeconds,
		m_NetLastRestart,
		m_nNetBootRetries,
		m_NetPrevBoot);
	m_Lock.Release();

	if (nLength <= 0)
		return 0;

	const size_t nWritten = static_cast<size_t>(nLength);
	return nWritten < nSize ? nWritten : nSize - 1;
}

static CSystemStatus s_Status;

CSystemStatus* SystemStatus()
{
	return &s_Status;
}
