//
// mt32pi.h
//
// mt32-pi - A baremetal MIDI synthesizer for Raspberry Pi
// Copyright (C) 2020-2023 Dale Whinham <daleyo@gmail.com>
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

#ifndef _mt32pi_h
#define _mt32pi_h

#include <circle/actled.h>
#include <circle/bcm54213.h>
#include <circle/bcmrandom.h>
#include <circle/bcmwatchdog.h>
#include <circle/cputhrottle.h>
#include <circle/devicenameservice.h>
#include <circle/gpiomanager.h>
#include <circle/i2cmaster.h>
#include <circle/interrupt.h>
#include <circle/logger.h>
#include <circle/multicore.h>
#include <circle/net/netsubsystem.h>
#include <circle/sched/scheduler.h>
#include <circle/sound/soundbasedevice.h>
#include <circle/spimaster.h>
#include <circle/timer.h>
#include <circle/types.h>
#include <circle/usb/usbhcidevice.h>
#include <circle/usb/usbmassdevice.h>
#include <circle/usb/usbmidi.h>
#include <circle/usb/usbserial.h>
#include <fatfs/ff.h>
#include <wlan/bcm4343.h>
#include <wlan/hostap/wpa_supplicant/wpasupplicant.h>

#include "config.h"
#include "control/control.h"
#include "control/mister.h"
#include "event.h"
#include "lcd/ui.h"
#include "midiparser.h"
#include "net/applemidi.h"
#include "net/ftpdaemon.h"
#include "net/supervisor.h"
#include "net/udpmidi.h"
#include "pisound.h"
#include "power.h"
#include "powermonitor.h"
#include "ringbuffer.h"
#include "synth/mt32romset.h"
#include "synth/mt32synth.h"
#include "synth/soundfontsynth.h"
#include "synth/synth.h"

//#define MONITOR_TEMPERATURE

class CMT32Pi : CMultiCoreSupport, CPower, CMIDIParser, CAppleMIDIHandler, CUDPMIDIHandler
{
public:
	CMT32Pi(CI2CMaster* pI2CMaster, CSPIMaster* pSPIMaster, CInterruptSystem* pInterrupt, CGPIOManager* pGPIOManager, CSerialDevice* pSerialDevice, CUSBHCIDevice* pUSBHCI);
	virtual ~CMT32Pi() override;

	bool Initialize(bool bSerialMIDIAvailable = true);

	virtual void Run(unsigned nCore) override;

private:
	enum class TLCDLogType
	{
		Startup,
		Error,
		Warning,
		Notice,
		Spinner,
	};

	static constexpr size_t MIDIRxBufferSize = 2048;

	// CPower
	virtual bool IsReadyForPowerSavingMode() const override;
	virtual void OnEnterPowerSavingMode() override;
	virtual void OnExitPowerSavingMode() override;
	virtual void OnThrottleDetected() override;
	virtual void OnUnderVoltageDetected() override;

	// CMIDIParser
	virtual void OnShortMessage(u32 nMessage) override;
	virtual void OnSysExMessage(const u8* pData, size_t nSize) override;
	virtual void OnUnexpectedStatus() override;
	virtual void OnSysExOverflow() override;

	// CAppleMIDIHandler
	virtual void OnAppleMIDIDataReceived(const u8* pData, size_t nSize) override;
	virtual void OnAppleMIDIConnect(const CIPAddress* pIPAddress, const char* pName) override;
	virtual void OnAppleMIDIDisconnect(const CIPAddress* pIPAddress, const char* pName) override;

	// CUDPMIDIHandler
	virtual void OnUDPMIDIDataReceived(const u8* pData, size_t nSize) override;

	// Initialization
	bool InitNetwork();
	bool InitMT32Synth();
	bool InitSoundFontSynth();
	void ScanI2CBus();

	// Tasks for specific CPU cores
	void MainTask();
	void UITask();
	void AudioTask();

	// Audio stall recovery. The audio core only raises the request; the main
	// task re-arms the PCM clock, because the device lifecycle lives there.
	void CheckAudioStall();
	static void KickI2SClock();
	void ReadI2SHardwareState();

	void UpdateUSB(bool bStartup = false);
	void UpdateNetwork();
	void UpdateNetworkFaultInjection();
	void ScheduleNetworkFaultInjection();
	void LoadNetworkRestartMarker();
	void SaveNetworkRestartMarker(const char* pReason);
	void LoadNetworkBootRecord();
	void SaveNetworkBootRecord();
	void UpdateMIDI();
	void PurgeMIDIBuffers();
	size_t ReceiveSerialMIDI(u8* pOutData, size_t nSize);
	bool ParseCustomSysEx(const u8* pData, size_t nSize);

	void ProcessEventQueue();
	void ProcessButtonEvent(const TButtonEvent& Event);

	// Actions that can be triggered via events
	void SwitchSynth(TSynth Synth);
	void SwitchMT32ROMSet(TMT32ROMSet ROMSet);
	void NextMT32ROMSet();
	void SwitchSoundFont(size_t nIndex);
	void DeferSwitchSoundFont(size_t nIndex);
	void SetMasterVolume(s32 nVolume);

	const char* GetNetworkDeviceShortName() const;
	void LEDOn();
	void LCDLog(TLCDLogType Type, const char* pFormat...);

	CConfig* volatile m_pConfig;

	CTimer* m_pTimer;
	CActLED* m_pActLED;

	CI2CMaster* m_pI2CMaster;
	CSPIMaster* m_pSPIMaster;
	CInterruptSystem* m_pInterrupt;
	CGPIOManager* m_pGPIOManager;
	CSerialDevice* m_pSerial;
	CUSBHCIDevice* m_pUSBHCI;
	FATFS m_USBFileSystem;
	bool m_bUSBAvailable;

	// Networking
	CNetSubSystem* m_pNet;
	CNetDevice* m_pNetDevice;
	CBcm4343Device m_WLAN;
	CWPASupplicant m_WPASupplicant;
	bool m_bNetworkReady;
	CAppleMIDIParticipant* m_pAppleMIDIParticipant;
	CUDPMIDIReceiver* m_pUDPMIDIReceiver;
	CFTPDaemon* m_pFTPDaemon;

	// Network supervision. The Wi-Fi link drops and comes back on its own, so the
	// only way to tell a radio problem from a DHCP or service problem is to count
	// the transitions and the time spent down. Nothing is torn down on a drop:
	// Circle's sockets are not bound to an address and a task blocked in Accept()
	// cannot be cancelled, so deleting a listener from here would be a
	// use-after-free. The counters say which layer failed; the policy in
	// <net/supervisor.h> decides when waiting is no longer honest and the SoC has
	// to be restarted, because Circle has no reset path for the WLAN device.
	TNetSupervisorState m_NetSupervisor;
	bool m_bNetworkDeviceLink;
	bool m_bNetworkWlanConnected;
	bool m_bNetworkDhcpBound;
	unsigned m_nNetworkLastNotice;
	char m_NetLastRestart[64];

	// Boot record (SD:mt32-net-boot.txt). One line of witnesses written early
	// enough to survive a boot whose network never comes up, plus the number of
	// consecutive boot retries already spent. The previous boot's line is kept in
	// RAM and published by the status file, because the file itself is rewritten
	// by the boot that finally works.
	unsigned m_nNetBootRetries;
	bool m_bNetBootRecordSaved;
	char m_NetPrevBoot[80];
	bool m_bNetUpTimerRunning;
	unsigned m_nNetUpSinceTick;

	// Field fault injection: "SD:mt32-net-drop.txt" asks for one forced WLAN
	// disassociation <n> seconds after boot, which is how the restart path below
	// is proved on hardware instead of argued about.
	bool m_bNetDropPending;
	unsigned m_nNetDropTick;

	CBcmRandomNumberGenerator m_Random;

	CLCD* m_pLCD;
	unsigned m_nLCDUpdateTime;
	CUserInterface m_UserInterface;
#ifdef MONITOR_TEMPERATURE
	unsigned m_nTempUpdateTime;
#endif

	CControl* m_pControl;

	// MiSTer control interface
	CMisterControl m_MisterControl;
	unsigned m_nMisterUpdateTime;

	// Deferred SoundFont switch
	bool m_bDeferredSoundFontSwitchFlag;
	size_t m_nDeferredSoundFontSwitchIndex;
	unsigned m_nDeferredSoundFontSwitchTime;

	// Serial GPIO MIDI
	bool m_bSerialMIDIAvailable;
	bool m_bSerialMIDIEnabled;

	// USB devices
	CUSBMIDIDevice* m_pUSBMIDIDevice;
	CUSBSerialDevice* m_pUSBSerialDevice;
	CUSBBulkOnlyMassStorageDevice* volatile m_pUSBMassStorageDevice;
	unsigned m_nLastUSBUpdateTime;

	bool m_bActiveSenseFlag;
	unsigned m_nActiveSenseTime;

	volatile bool m_bRunning;
	volatile bool m_bUITaskDone;
	bool m_bLEDOn;
	unsigned m_nLEDOnTime;

	// Hardware watchdog: re-armed from the main loop. A hung main loop reboots
	// the device instead of leaving it silent until the power is cycled.
	CBcmWatchdog m_Watchdog;
	unsigned m_nLastWatchdogTime;
#if RASPPI >= 5
	unsigned int m_nLastControlPollTime;
#endif

	// Audio output
	CSoundBaseDevice* m_pSound;
	volatile bool m_bAudioDataNeeded;
	volatile bool m_bPowerSaving;

	// Audio stall watchdog. A DMA that stops consuming leaves a full queue, a
	// silent device and no error anywhere in Circle, so the queue and the raw
	// hardware state are the only witnesses and both are reported over FTP.
	volatile bool m_bAudioRestartRequested;
	volatile bool m_bAudioRestarting;
	volatile unsigned m_nAudioNeedDataCalls;
	volatile unsigned m_nAudioStalls;
	volatile unsigned m_nAudioRecoveries;
	unsigned m_nPcmCtl;
	unsigned m_nPcmCs;
	unsigned m_nPcmMode;
	unsigned m_nPllDCtl;
	unsigned m_nDmaActive;
	unsigned m_nDmaSeen;
	unsigned m_nDmaError;
	unsigned m_nGpioSel1;
	unsigned m_nAudioStallLogTime;

	// Diagnostic snapshot served as mt32pi-status.txt over FTP. Counters are
	// incremented once per audio chunk, never per sample.
	unsigned m_nStatusUpdateTime;
	unsigned m_nAudioKickTicks;
	unsigned m_nPowerUpdateTime;
	volatile unsigned m_nAudioRenderCount;
	volatile unsigned m_nAudioSleepCount;
	volatile unsigned m_nAudioDropped;
	volatile unsigned m_nMIDIMessages;
	unsigned m_nLastAudioRenderCount;
	unsigned m_nLastAudioSleepCount;
	CPowerMonitor m_PowerMonitor;

	// Devices found on the I2C bus at boot ("0x3c,0x45" or "none"). The OLED
	// and the MiSTer link share that bus, so this tells a wiring fault from a
	// protocol fault.
	char m_I2CDevices[96];
	unsigned m_nMisterStatusTime;
	unsigned m_nProbeTime;
	volatile unsigned m_nAudioPeak;

	// Extra devices
	CPisound* m_pPisound;

	// Synthesizers
	u8 m_nMasterVolume;
	CSynthBase* m_pCurrentSynth;
	CMT32Synth* m_pMT32Synth;
	CSoundFontSynth* m_pSoundFontSynth;

	// MIDI receive buffer
	CRingBuffer<u8, MIDIRxBufferSize> m_MIDIRxBuffer;

	// Network MIDI is parsed on the main task, never in the network task that
	// received it, so that the synth is only touched from one core.
	CRingBuffer<u8, MIDIRxBufferSize> m_UDPMIDIRxBuffer;
	CRingBuffer<u8, MIDIRxBufferSize> m_AppleMIDIRxBuffer;
	bool m_bParsingNetworkMIDI;

	// Event handling
	TEventQueue m_EventQueue;

	static void EventHandler(const TEvent& Event);
	static void USBMIDIDeviceRemovedHandler(CDevice* pDevice, void* pContext);
	static void USBMIDIPacketHandler(unsigned nCable, u8* pPacket, unsigned nLength);
	static void IRQMIDIReceiveHandler(const u8* pData, size_t nSize);
	static void SoundNeedDataHandler(void* pParam);

	static void PanicHandler();

	static CMT32Pi* s_pThis;
};

#endif
