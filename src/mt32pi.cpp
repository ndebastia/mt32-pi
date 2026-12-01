//
// mt32pi.cpp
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

#include <circle/gpioclock.h>
#include <circle/machineinfo.h>
#include <circle/memory.h>
#include <circle/serial.h>
#include <circle/sound/hdmisoundbasedevice.h>
#include <circle/sound/i2ssoundbasedevice.h>
#include <circle/sound/pwmsoundbasedevice.h>
#include <circle/synchronize.h>

#if !defined(PIM32_HOST_TEST) && RASPPI <= 4
// Raw clock-manager and DMA registers: the I2S bit clock is derived from PLLD,
// which the firmware can park, and nothing in Circle re-arms it or reports it.
#include <circle/bcm2835.h>
#include <circle/dmacommon.h>
#include <circle/memio.h>
#endif

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "lcd/drivers/hd44780.h"
#include "lcd/drivers/ssd1306.h"
#include "lcd/ui.h"
#include "mt32pi.h"
#include "powermonitor.h"
#include "status.h"

#define MT32_PI_NAME "mt32-pi"
LOGMODULE(MT32_PI_NAME);
const char MT32PiFullName[] = MT32_PI_NAME " " MT32_PI_VERSION;

const char WLANFirmwarePath[] = "SD:firmware/";
const char WLANConfigFile[]   = "SD:wpa_supplicant.conf";

constexpr u32 LCDUpdatePeriodMillis                = 32;
constexpr u32 MisterUpdatePeriodMillis             = 50;
constexpr u32 LEDTimeoutMillis                     = 50;
constexpr u32 ActiveSenseTimeoutMillis             = 330;

// Audio stall watchdog. One chunk is 5.33 ms at 48 kHz, so a queue that stays
// full for 250 ms means the DMA stopped consuming. Circle reports nothing in
// that case: the queue and the hardware state are the only witnesses.
constexpr u32 AudioStallTimeoutMillis              = 250;
// A fault that persists would log once per timeout. One line per half minute
// keeps the log readable while the counters still record every attempt.
constexpr u32 AudioStallLogIntervalMillis          = 30000;

// Network drops are counted on every transition, but a flapping Wi-Fi link must
// not fill the LCD with disconnection notices: at most one every five minutes.
// (The interval used to be written in ticks, i.e. it fired every 3 s.)
constexpr u32 NetworkNoticeIntervalMillis          = 300000;

// How long a lost network is tolerated before the SoC is restarted.
//
// A WPA re-association plus a DHCP rebind takes a few seconds when the radio is
// healthy, so a link that comes back on its own is never touched: measured on
// 2026-11-28, a live Pi held the link for minutes at a time and the field
// complaint is about a link that never comes back. Sixty seconds is three times
// the slowest healthy recovery, and the restart is the only remedy that
// actually resets the WLAN chip (Circle has no reset path for it).
constexpr unsigned NetRestartAfterSeconds          = 60;

// The field failure this exists for, reported 2026-11-29: "the network is not
// working on the first boot, I often have to restart a second time". Nothing
// hangs in that case, so the watchdog never fires and the outage policy above
// deliberately ignores a network that was never up. The boot itself is retried
// instead, a bounded number of times: a genuinely absent access point costs
// three restarts and then a quiet boot, not an endless loop.
constexpr unsigned NetBootRetryAfterSeconds        = 40;
constexpr unsigned NetBootRetriesMax               = 3;
// A link that stays up this long clears the retry budget, so unrelated power
// cycles weeks apart do not add up to an exhausted budget.
constexpr unsigned NetStableSeconds                = 60;
// First boot-record sample. Early enough to capture a boot that never works,
// late enough that the WLAN firmware load is over.
constexpr unsigned NetBootRecordAtSeconds          = 20;

// Field fault injection file. Dropping the association on demand is the only
// way to prove this path on hardware; see ScheduleNetworkFaultInjection().
const char NetDropTriggerFile[] = "SD:mt32-net-drop.txt";
// Written just before an automatic restart, read at the next boot, so a Pi that
// rebooted itself is never anonymous.
const char NetRestartMarkerFile[] = "SD:mt32-net-restart.txt";
// Witnesses of the boot, written once the boot is old enough to be judged, and
// the consecutive boot-retry counter. Read by the next boot and published.
const char NetBootRecordFile[] = "SD:mt32-net-boot.txt";

// CM_xxxCTL / A2W_PLLx_CTL bit fields, "BCM2835 ARM Peripherals" section 6.3.
// Kept outside the guard below so the stall report compiles on every target.
constexpr u32 CMCTL_PASSWORD  = 0x5A000000;      // bits [31:24] of every CM write
constexpr u32 CMCTL_ENAB      = 1u << 4;         // clock generator enable
constexpr u32 CMCTL_BUSY      = 1u << 7;         // clock generator busy
constexpr u32 PLLCTL_PWRDN    = 1u << 22;        // 1 = PLL powered down
constexpr u32 PLLCTL_LOCK     = 1u << 23;        // 1 = PLL locked
constexpr u32 PCM_CS_TXCLR    = 1u << 3;         // transmit FIFO clear (self-clearing)

#if !defined(PIM32_HOST_TEST) && RASPPI <= 4
// BCM2835/2711 A2W clock manager. Circle has no macro for the PCM clock or PLLD.
constexpr u32 ARM_CM_PLLDCTL  = ARM_CM_BASE + 0x50;
constexpr u32 ARM_CM_PCMCTL   = ARM_CM_BASE + 0x98;
#endif

constexpr float Sample24BitMax = (1 << 23) - 1;   // largest signed 24-bit value

// Convert a rendered sample to the word an I2S slot carries. I2S is left-justified
// by definition: the sample's MSB is the first bit after the slot edge, so a
// 24-bit sample occupies the TOP of a 32-bit slot (<< 8). A right-justified
// 24-in-32 word sends eight leading zero bits and reaches any receiver that keeps
// the head of the slot about 48 dB down — which is exactly what the MiSTer core
// does (`i2s_proc` keeps the first 16 bits of the slot). The clamp is required
// because the shifted scale reaches 2^31 at full scale and a dense mix exceeds it.
// S303 (2026-11-28) — LE MÊME ÉCHANTILLON DANS LES DEUX MOITIÉS DU MOT.
//
// `CI2SSoundBaseDevice` transmet 32 bits par créneau et le récepteur FPGA n'en
// garde que SEIZE, ceux qui suivent le front de Word Select.  Terrain du
// 2026-11-28 : le son sort mais c'est du bruit dont la PUISSANCE SUIT
// L'ENVELOPPE de la note — la signature exacte d'une fenêtre de 16 bits qui ne
// couvre pas les 16 bits de tête du mot.  Un décalage de fenêtre ne se voit
// pas à l'oreille sur un silence (tout est nul) et ne dépend pas du câblage :
// il ne restait donc que le format à corriger, et il se corrige ici.
//
/* RÉVOQUÉ — S303 (2026-11-28, révoqué le 2026-11-29).
 *
 * Le mot 16 bits dupliqué dans les deux moitiés du slot n'est pas ce qu'émet
 * l'amont, et l'image d'origine (`v0.18.0`) fonctionne sur le même câble avec
 * le même core ao486 stock (fait opérateur).  La seule émission compatible par
 * construction avec tous les récepteurs MiSTer est donc EXACTEMENT celle de
 * l'amont : `s32 = round(f * (2^23 - 1))`, mot 24 bits justifié à droite dans
 * le slot de 32 bits, envoyé VERBATIM par `CSoundBaseDevice` (même
 * `SoundFormat` en écriture qu'en matériel => memcpy, aucune conversion).
 * Toute divergence de packing est un conflit potentiel avec un récepteur
 * stock : ne pas la réintroduire sans preuve matérielle. */
static inline s32 ToSample(float f)
{
	return static_cast<s32>(f * Sample24BitMax);
}

enum class TCustomSysExCommand : u8
{
	Reboot                = 0x00,
	SwitchMT32ROMSet      = 0x01,
	SwitchSoundFont       = 0x02,
	SwitchSynth           = 0x03,
	SetMT32ReversedStereo = 0x04,
};

CMT32Pi* CMT32Pi::s_pThis = nullptr;

CMT32Pi::CMT32Pi(CI2CMaster* pI2CMaster, CSPIMaster* pSPIMaster, CInterruptSystem* pInterrupt, CGPIOManager* pGPIOManager, CSerialDevice* pSerialDevice, CUSBHCIDevice* pUSBHCI)
	: CMultiCoreSupport(CMemorySystem::Get()),
	  CMIDIParser(),

	  m_pConfig(CConfig::Get()),

	  m_pTimer(CTimer::Get()),
	  m_pActLED(CActLED::Get()),

	  m_pI2CMaster(pI2CMaster),
	  m_pSPIMaster(pSPIMaster),
	  m_pInterrupt(pInterrupt),
	  m_pGPIOManager(pGPIOManager),
	  m_pSerial(pSerialDevice),
	  m_pUSBHCI(pUSBHCI),
	  m_USBFileSystem{},
	  m_bUSBAvailable(false),

	  m_pNet(nullptr),
	  m_pNetDevice(nullptr),
	  m_WLAN(WLANFirmwarePath),
	  m_WPASupplicant(WLANConfigFile),
	  m_bNetworkReady(false),
	  m_pAppleMIDIParticipant(nullptr),
	  m_pUDPMIDIReceiver(nullptr),
	  m_pFTPDaemon(nullptr),
	  m_NetSupervisor{},
	  m_bNetworkDeviceLink(false),
	  m_bNetworkWlanConnected(false),
	  m_bNetworkDhcpBound(false),
	  m_nNetworkLastNotice(0),
	  m_NetLastRestart{'\0'},
	  m_nNetBootRetries(0),
	  m_bNetBootRecordSaved(false),
	  m_NetPrevBoot{'\0'},
	  m_bNetUpTimerRunning(false),
	  m_nNetUpSinceTick(0),
	  m_bNetDropPending(false),
	  m_nNetDropTick(0),

	  m_pLCD(nullptr),
	  m_nLCDUpdateTime(0),
#ifdef MONITOR_TEMPERATURE
	  m_nTempUpdateTime(0),
#endif

	  m_pControl(nullptr),
	  m_MisterControl(pI2CMaster, m_EventQueue),
	  m_nMisterUpdateTime(0),

	  m_bDeferredSoundFontSwitchFlag(false),
	  m_nDeferredSoundFontSwitchIndex(0),
	  m_nDeferredSoundFontSwitchTime(0),

	  m_bSerialMIDIAvailable(false),
	  m_bSerialMIDIEnabled(false),
	  m_pUSBMIDIDevice(nullptr),
	  m_pUSBSerialDevice(nullptr),
	  m_pUSBMassStorageDevice(nullptr),
	  m_nLastUSBUpdateTime(0),

	  m_bActiveSenseFlag(false),
	  m_nActiveSenseTime(0),

	  m_bRunning(true),
	  // "Done" until a UI task actually exists; Initialize() clears it just
	  // before the other cores are started. See the comment there.
	  m_bUITaskDone(true),
	  m_bLEDOn(false),
	  m_nLEDOnTime(0),
#if RASPPI >= 5
	  m_nLastControlPollTime(0),
#endif

	  m_pSound(nullptr),
	  m_bAudioDataNeeded(false),
	  m_bPowerSaving(false),
	  m_bAudioRestartRequested(false),
	  m_bAudioRestarting(false),
	  m_nAudioNeedDataCalls(0),
	  m_nAudioStalls(0),
	  m_nAudioRecoveries(0),
	  m_nPcmCtl(0),
	  m_nPcmCs(0),
	  m_nPcmMode(0),
	  m_nPllDCtl(0),
	  m_nDmaActive(0),
	  m_nDmaSeen(0),
	  m_nDmaError(0),
	  m_nGpioSel1(0),
	  m_nAudioStallLogTime(0),
	  m_nStatusUpdateTime(0),
	  m_nAudioKickTicks(0),
	  m_nPowerUpdateTime(0),
	  m_nAudioRenderCount(0),
	  m_nAudioSleepCount(0),
	  m_nAudioDropped(0),
	  m_nMIDIMessages(0),
	  m_nLastAudioRenderCount(0),
	  m_nLastAudioSleepCount(0),
	  m_PowerMonitor(),
	  m_I2CDevices{'\0'},
	  m_nMisterStatusTime(0),
	  m_nProbeTime(0),
	  m_nAudioPeak(0),
	  m_pPisound(nullptr),

	  m_nMasterVolume(100),
	  m_pCurrentSynth(nullptr),
	  m_pMT32Synth(nullptr),
	  m_pSoundFontSynth(nullptr)
{
	s_pThis = this;
	m_bParsingNetworkMIDI = false;
}

CMT32Pi::~CMT32Pi()
{
}

bool CMT32Pi::Initialize(bool bSerialMIDIAvailable)
{
	m_bSerialMIDIAvailable = bSerialMIDIAvailable;
	m_bSerialMIDIEnabled = bSerialMIDIAvailable;

	// Drain anything the boot logged so far, so the display shows only what
	// happens from here on. Read in chunks: LOGGER_BUFSIZE is 16 KiB and a
	// frame that size just to discard its contents is a lot of stack to spend
	// on a throwaway.
	char Buffer[256];
	while (CLogger::Get()->Read(Buffer, sizeof(Buffer), true) > 0)
		;

	// Inventory the I2C bus before the display is initialized. Nothing else is
	// running yet, and a probe of an address that does not answer costs nothing
	// but a failed transaction.
	ScanI2CBus();

	switch (m_pConfig->LCDType)
	{
		case CConfig::TLCDType::HD44780FourBit:
			m_pLCD = new CHD44780FourBit(m_pConfig->LCDWidth, m_pConfig->LCDHeight);
			break;

		case CConfig::TLCDType::HD44780I2C:
			m_pLCD = new CHD44780I2C(m_pI2CMaster, m_pConfig->LCDI2CLCDAddress, m_pConfig->LCDWidth, m_pConfig->LCDHeight);
			break;

		case CConfig::TLCDType::SH1106I2C:
			m_pLCD = new CSH1106(m_pI2CMaster, m_pConfig->LCDI2CLCDAddress, m_pConfig->LCDWidth, m_pConfig->LCDHeight, m_pConfig->LCDRotation);
			break;

		case CConfig::TLCDType::SSD1306I2C:
			m_pLCD = new CSSD1306(m_pI2CMaster, m_pConfig->LCDI2CLCDAddress, m_pConfig->LCDWidth, m_pConfig->LCDHeight, m_pConfig->LCDRotation, m_pConfig->LCDMirror);
			break;

		default:
			break;
	}

	CLogger::Get()->RegisterPanicHandler(PanicHandler);

	if (m_pLCD)
	{
		if (m_pLCD->Initialize())
		{
			// Splash screen
			if (m_pLCD->GetType() == CLCD::TType::Graphical && !m_pConfig->SystemVerbose)
				m_pLCD->DrawImage(TImage::MT32PiLogo, true);
			else
			{
				const u8 nOffsetX = CUserInterface::CenterMessageOffset(*m_pLCD, MT32PiFullName);
				m_pLCD->Print(MT32PiFullName, nOffsetX, 0, false, true);
			}
		}
		else
		{
			LOGWARN("LCD init failed; invalid dimensions?");
			delete m_pLCD;
			m_pLCD = nullptr;
		}
	}

	LCDLog(TLCDLogType::Startup, "I2C: %s", m_I2CDevices);

#if !defined(__aarch64__) || !defined(LEAVE_QEMU_ON_HALT)
	// The USB driver is not supported under 64-bit QEMU, so
	// the initialization must be skipped in this case, or an
	// exit happens here under 64-bit QEMU.
	LCDLog(TLCDLogType::Startup, "Init USB");
	if (m_pConfig->SystemUSB && m_pUSBHCI->Initialize())
	{
		m_bUSBAvailable = true;

		// Perform an initial Plug and Play update to initialize devices early
		UpdateUSB(true);
	}
#endif

	LCDLog(TLCDLogType::Startup, "Init Network");
	InitNetwork();

	// The supervisor is initialized even when there is no network: the policy then
	// simply never sees an up sample, and the status file reports the zero counters
	// of a build that is not supervising anything.
	LoadNetworkBootRecord();
	NetSupervisorInit(&m_NetSupervisor, NetRestartAfterSeconds, NetBootRetryAfterSeconds,
			  m_nNetBootRetries < NetBootRetriesMax ? NetBootRetriesMax - m_nNetBootRetries : 0);
	LoadNetworkRestartMarker();
	ScheduleNetworkFaultInjection();

	// Check for Blokas Pisound, but only when not using 4-bit HD44780 (GPIO pin conflict)
	if (m_pConfig->LCDType != CConfig::TLCDType::HD44780FourBit)
	{
		m_pPisound = new CPisound(m_pSPIMaster, m_pGPIOManager, m_pConfig->AudioSampleRate);
		if (m_pPisound->Initialize())
		{
			LOGWARN("Blokas Pisound detected");
			m_pPisound->RegisterMIDIReceiveHandler(IRQMIDIReceiveHandler);
			m_bSerialMIDIEnabled = false;
		}
		else
		{
			delete m_pPisound;
			m_pPisound = nullptr;
		}
	}

	// Queue size of just one chunk
	unsigned int nQueueSize = m_pConfig->AudioChunkSize;
	TSoundFormat Format = TSoundFormat::SoundFormatSigned24;

#if RASPPI >= 5
	// The Pi 5 has no headphone jack; PWM audio would need an RC filter adapter on
	// GPIO 12/13. Use I2S instead, so the shipped config (pwm) works with a DAC HAT.
	if (m_pConfig->AudioOutputDevice == CConfig::TAudioOutputDevice::PWM)
	{
		LOGWARN("PWM audio is not supported on the Raspberry Pi 5; using I2S");
		m_pConfig->AudioOutputDevice = CConfig::TAudioOutputDevice::I2S;
	}
#endif

	switch (m_pConfig->AudioOutputDevice)
	{
		case CConfig::TAudioOutputDevice::PWM:
			LCDLog(TLCDLogType::Startup, "Init audio (PWM)");
			m_pSound = new CPWMSoundBaseDevice(m_pInterrupt, m_pConfig->AudioSampleRate, m_pConfig->AudioChunkSize);
			break;

		case CConfig::TAudioOutputDevice::HDMI:
		{
			LCDLog(TLCDLogType::Startup, "Init audio (HDMI)");

			// Chunk size must be a multiple of 384
			const unsigned int nChunkSize = Utility::RoundToNearestMultiple(m_pConfig->AudioChunkSize, IEC958_SUBFRAMES_PER_BLOCK);
			nQueueSize = nChunkSize;

			m_pSound = new CHDMISoundBaseDevice(m_pInterrupt, m_pConfig->AudioSampleRate, nChunkSize);
			break;
		}

		case CConfig::TAudioOutputDevice::I2S:
		{
			LCDLog(TLCDLogType::Startup, "Init audio (I2S)");

			// Pisound provides clock
			const bool bSlave = m_pPisound != nullptr;

			// Don't probe if using Pisound
			CI2CMaster* const pI2CMaster = bSlave ? nullptr : m_pI2CMaster;

			m_pSound = new CI2SSoundBaseDevice(m_pInterrupt, m_pConfig->AudioSampleRate, m_pConfig->AudioChunkSize, bSlave, pI2CMaster);
			Format = TSoundFormat::SoundFormatSigned24_32;

			break;
		}
	}

	m_pSound->SetWriteFormat(Format);
	if (!m_pSound->AllocateQueueFrames(nQueueSize))
		LOGPANIC("Failed to allocate sound queue");

	// Wake the audio core when the DMA queue needs more data instead of making
	// it poll the queue at full speed.
	m_pSound->RegisterNeedDataCallback(SoundNeedDataHandler, this);

	LCDLog(TLCDLogType::Startup, "Init controls");
	if (m_pConfig->ControlScheme == CConfig::TControlScheme::SimpleButtons)
		m_pControl = new CControlSimpleButtons(m_EventQueue);
	else if (m_pConfig->ControlScheme == CConfig::TControlScheme::SimpleEncoder)
		m_pControl = new CControlSimpleEncoder(m_EventQueue, m_pConfig->ControlEncoderType, m_pConfig->ControlEncoderReversed);

	if (m_pControl && !m_pControl->Initialize())
	{
		LOGWARN("Control init failed");
		delete m_pControl;
		m_pControl = nullptr;
	}

	LCDLog(TLCDLogType::Startup, "Init mt32emu");
	InitMT32Synth();

	LCDLog(TLCDLogType::Startup, "Init FluidSynth");
	InitSoundFontSynth();

	// Set initial synthesizer
	if (m_pConfig->SystemDefaultSynth == CConfig::TSystemDefaultSynth::MT32)
		m_pCurrentSynth = m_pMT32Synth;
	else if (m_pConfig->SystemDefaultSynth == CConfig::TSystemDefaultSynth::SoundFont)
		m_pCurrentSynth = m_pSoundFontSynth;

	if (!m_pCurrentSynth)
	{
		LOGERR("Preferred synth failed to initialize successfully");

		// Activate any working synth
		if (m_pMT32Synth)
			m_pCurrentSynth = m_pMT32Synth;
		else if (m_pSoundFontSynth)
			m_pCurrentSynth = m_pSoundFontSynth;
		else
		{
			LOGPANIC("No synths available; ROMs/SoundFonts not found");
			return false;
		}
	}

	if (m_pPisound)
		LOGNOTE("Using Pisound MIDI interface");
	else if (m_bSerialMIDIEnabled)
		LOGNOTE("Using serial MIDI interface");

	CCPUThrottle::Get()->DumpStatus();
	SetPowerSaveTimeout(m_pConfig->SystemPowerSaveTimeout);

	if (m_pConfig->SystemPowerMonitor)
	{
		if (m_PowerMonitor.Initialize(m_pI2CMaster, true, static_cast<u8>(m_pConfig->SystemINA219Address),
					      m_pConfig->SystemINA219ShuntMilliohms))
			LCDLog(TLCDLogType::Notice, "INA219 ready");
		else
			LCDLog(TLCDLogType::Warning, "INA219 not found");
	}

	// Clear LCD
	if (m_pLCD)
		m_pLCD->Clear();

	// Show which sleep mode this kernel was built with, plus the clock the I2S
	// peripheral derives its bit clock from. Both are otherwise invisible on a
	// board that is only reachable over the network.
	const unsigned nPLLDRate = CMachineInfo::Get()->GetGPIOClockSourceRate(GPIOClockSourcePLLD);
#ifdef WFE_SLEEP
	LCDLog(TLCDLogType::Notice, "WFE:on PLLD:%uM", nPLLDRate / 1000000);
#else
	LCDLog(TLCDLogType::Notice, "WFE:off PLLD:%uM", nPLLDRate / 1000000);
#endif
	LOGNOTE("PLLD clock: %u Hz", nPLLDRate);

	// Start audio. A failure here leaves the device running but silent, so make
	// it visible instead of ignoring the result.
	const bool bAudioStarted = m_pSound->Start();
	if (!bAudioStarted)
	{
		LOGERR("Failed to start audio device");
		LCDLog(TLCDLogType::Error, "Audio start failed");
	}

#ifdef WFE_SLEEP
	SystemStatus()->SetBuild(MT32_PI_VERSION, true, nPLLDRate, bAudioStarted);
#else
	SystemStatus()->SetBuild(MT32_PI_VERSION, false, nPLLDRate, bAudioStarted);
#endif

	// Snapshot the configuration actually in force. When the MiSTer reports the
	// Pi as absent, these are the first values to check: mister = off, or an
	// output/LCD type that does not match the HAT, both look like a dead link.
	const char* pOutputName = "unknown";
	switch (m_pConfig->AudioOutputDevice)
	{
		case CConfig::TAudioOutputDevice::PWM:	pOutputName = "pwm";	break;
		case CConfig::TAudioOutputDevice::HDMI:	pOutputName = "hdmi";	break;
		case CConfig::TAudioOutputDevice::I2S:	pOutputName = "i2s";	break;
		default:					break;
	}

	const char* pLCDName = "none";
	switch (m_pConfig->LCDType)
	{
		case CConfig::TLCDType::HD44780FourBit:	pLCDName = "hd44780_4bit";	break;
		case CConfig::TLCDType::HD44780I2C:		pLCDName = "hd44780_i2c";	break;
		case CConfig::TLCDType::SH1106I2C:		pLCDName = "sh1106_i2c";	break;
		case CConfig::TLCDType::SSD1306I2C:		pLCDName = "ssd1306_i2c";	break;
		default:						break;
	}

	SystemStatus()->SetConfig(pOutputName, pLCDName, m_pConfig->ControlMister,
				  m_pConfig->AudioSampleRate, m_pConfig->AudioChunkSize,
				  static_cast<unsigned>(m_pConfig->SystemI2CBaudRate));

	// Configuration checks that otherwise only show up as "the MiSTer link does
	// not work": the control channel uses I2C at 0x45, the audio returns over
	// I2S, and the display mirror can only be rebuilt from SSD1306 whole frames.
	if (m_pConfig->ControlMister)
	{
		if (m_pConfig->AudioOutputDevice != CConfig::TAudioOutputDevice::I2S)
		{
			LOGWARN("mister = on but audio output is %s; the link carries I2S only", pOutputName);
			LCDLog(TLCDLogType::Warning, "MiSTer: use i2s out");
		}

		if (m_pConfig->SystemI2CBaudRate > 100000)
		{
			// Measured: at 400 kHz the FPGA acknowledges but returns 0x00/0xfe.
			LOGWARN("MiSTer link measured reliable at 100 kHz; i2c_baud_rate is %u",
				static_cast<unsigned>(m_pConfig->SystemI2CBaudRate));
			LCDLog(TLCDLogType::Warning, "MiSTer: i2c > 100k");
		}

		if (m_pLCD && m_pConfig->LCDType != CConfig::TLCDType::SSD1306I2C)
		{
			// The core indexes its mirror from one control byte 0x40 burst; page
			// writes (SH1106) or character displays cannot be reassembled.
			LOGWARN("MiSTer display mirror needs lcd.type = ssd1306_i2c (128x64)");
			LCDLog(TLCDLogType::Warning, "MiSTer: need SSD1306");
		}
	}

	// Arm the hardware watchdog once initialization is complete. The main loop
	// re-arms it every few seconds; a hang after this point reboots the device.
	m_Watchdog.Start(15);
	m_nLastWatchdogTime = m_pTimer->GetTicks();

	// Hand the UI task its flag before the cores that could observe it exist.
	// Everything above this point runs single-core, so a panic there must not
	// wait for a UI task that was never started; that is why the flag starts
	// out as "done". From here on a UI task does exist, and only it clears the
	// flag again. Setting it inside UITask() instead left a window in which
	// core 0 could see "done" while core 1 was still on its way into the task.
	m_bUITaskDone = false;

	// Start other cores
	if (!CMultiCoreSupport::Initialize())
	{
		m_bUITaskDone = true;
		return false;
	}

	return true;
}

void CMT32Pi::ScanI2CBus()
{
	// Probe every 7-bit address once and record what answered. The display and
	// the MiSTer link share this bus, so this separates "device not wired" from
	// "device wired but not replying on the protocol level".
	//
	// The whole bus is always scanned; Addresses[] only caps what gets REPORTED,
	// and a capped report says so. (Stopping the scan at the cap, as an earlier
	// revision did, made a busy bus look like a short one and hid every device
	// above the 16th.)
	u8 Addresses[16];
	size_t nCount = 0;
	bool bTruncated = false;

	for (u8 nAddress = 0x08; nAddress <= 0x77; ++nAddress)
	{
		/* Probe with an address-only write (zero data bytes) instead of a
		 * one-byte read. It is a legal I2C "quick command": the device ACKs
		 * its address and nothing else happens. This matters on 0x3c: the
		 * MiSTer core decodes that address itself to mirror the display and
		 * acknowledges it, so a read there would put the real OLED and the
		 * FPGA on SDA at the same time. A zero-length write asks both the
		 * same question with no data phase. */
		if (m_pI2CMaster->Write(nAddress, nullptr, 0) < 0)
			continue;

		if (nCount < sizeof(Addresses))
			Addresses[nCount++] = nAddress;
		else
			bTruncated = true;
	}

	m_I2CDevices[0] = '\0';

	if (nCount == 0)
		snprintf(m_I2CDevices, sizeof(m_I2CDevices), "none");

	size_t nOffset = 0;
	for (size_t i = 0; i < nCount; ++i)
	{
		const int nWritten = snprintf(m_I2CDevices + nOffset, sizeof(m_I2CDevices) - nOffset,
					      "%s0x%02x", i > 0 ? "," : "", static_cast<unsigned>(Addresses[i]));
		if (nWritten <= 0)
			break;

		nOffset += static_cast<size_t>(nWritten);
		if (nOffset >= sizeof(m_I2CDevices))
			break;
	}

	if (bTruncated && nOffset < sizeof(m_I2CDevices))
	{
		// Trailing marker: a capped inventory must never pass for a complete one.
		snprintf(m_I2CDevices + nOffset, sizeof(m_I2CDevices) - nOffset,
			 "%s...", nCount > 0 ? "," : "");
	}

	LOGNOTE("I2C devices: %s", m_I2CDevices);
	SystemStatus()->SetI2CBus(m_I2CDevices);
}

bool CMT32Pi::InitNetwork()
{
	assert(m_pNet == nullptr);

	TNetDeviceType NetDeviceType = NetDeviceTypeUnknown;

	if (m_pConfig->NetworkMode == CConfig::TNetworkMode::WiFi)
	{
		LOGNOTE("Initializing Wi-Fi");

		if (m_WLAN.Initialize() && m_WPASupplicant.Initialize())
			NetDeviceType = NetDeviceTypeWLAN;
		else
			LOGERR("Failed to initialize Wi-Fi");
	}
	else if (m_pConfig->NetworkMode == CConfig::TNetworkMode::Ethernet)
	{
		LOGNOTE("Initializing Ethernet");
		NetDeviceType = NetDeviceTypeEthernet;
	}

	if (NetDeviceType != NetDeviceTypeUnknown)
	{
		if (m_pConfig->NetworkDHCP)
			m_pNet = new CNetSubSystem(0, 0, 0, 0, m_pConfig->NetworkHostname, NetDeviceType);
		else
			m_pNet = new CNetSubSystem(
				m_pConfig->NetworkIPAddress.Get(),
				m_pConfig->NetworkSubnetMask.Get(),
				m_pConfig->NetworkDefaultGateway.Get(),
				m_pConfig->NetworkDNSServer.Get(),
				m_pConfig->NetworkHostname,
				NetDeviceType
			);

		if (!m_pNet->Initialize(false))
		{
			LOGERR("Failed to initialize network subsystem");
			delete m_pNet;
			m_pNet = nullptr;
		}

		m_pNetDevice = CNetDevice::GetNetDevice(NetDeviceType);
	}

	return m_pNet != nullptr;
}

bool CMT32Pi::InitMT32Synth()
{
	assert(m_pMT32Synth == nullptr);

	m_pMT32Synth = new CMT32Synth(m_pConfig->AudioSampleRate, m_pConfig->MT32EmuGain, m_pConfig->MT32EmuReverbGain, m_pConfig->MT32EmuResamplerQuality);
	if (!m_pMT32Synth->Initialize())
	{
		LOGWARN("mt32emu init failed; no ROMs present?");
		delete m_pMT32Synth;
		m_pMT32Synth = nullptr;
		return false;
	}

	// Set initial MT-32 channel assignment from config
	if (m_pConfig->MT32EmuMIDIChannels == CMT32Synth::TMIDIChannels::Alternate)
		m_pMT32Synth->SetMIDIChannels(m_pConfig->MT32EmuMIDIChannels);

	// Set MT-32 reversed stereo option from config
	m_pMT32Synth->SetReversedStereo(m_pConfig->MT32EmuReversedStereo);

	m_pMT32Synth->SetUserInterface(&m_UserInterface);

	return true;
}

bool CMT32Pi::InitSoundFontSynth()
{
	assert(m_pSoundFontSynth == nullptr);

	m_pSoundFontSynth = new CSoundFontSynth(m_pConfig->AudioSampleRate);
	if (!m_pSoundFontSynth->Initialize())
	{
		LOGWARN("FluidSynth init failed; no SoundFonts present?");
		delete m_pSoundFontSynth;
		m_pSoundFontSynth = nullptr;
		return false;
	}

	m_pSoundFontSynth->SetUserInterface(&m_UserInterface);

	return true;
}

#if defined(WFE_SLEEP) && AARCH == 64
// Turn on the generic timer's event stream for the calling core: an event every
// 2^(nBit+1) counter ticks, so a core with nothing to do can sleep in WFE
// (Circle's WaitForEvent()) instead of spinning at full speed. The counter
// frequency differs between boards (19.2 MHz on Pi 3/4, 54 MHz on Pi 5), so the
// bit is derived at runtime rather than hard-coded.
static unsigned TimerEventStreamBitForPeriod(unsigned nTargetMicros)
{
	u64 nFrequency = 0;
	asm volatile ("mrs %0, CNTFRQ_EL0" : "=r" (nFrequency));
	if (nFrequency == 0)
		nFrequency = 1000000;

	unsigned nBit = 0;
	while (nBit < 15)
	{
		const u64 nPeriodMicros = ((u64(1) << (nBit + 1)) * 1000000) / nFrequency;
		if (nPeriodMicros >= nTargetMicros)
			break;
		++nBit;
	}

	return nBit;
}

static void EnableTimerEventStream(unsigned nBit)
{
	u64 nCNTKCTL;
	asm volatile ("mrs %0, CNTKCTL_EL1" : "=r" (nCNTKCTL));
	nCNTKCTL &= ~((0xFUL << 4) | (1UL << 3));	// EVNTI, EVNTDIR
	nCNTKCTL |= (u64(nBit) << 4) | (1UL << 2);	// trigger on counter bit nBit going 0->1, EVNTEN
	asm volatile ("msr CNTKCTL_EL1, %0" :: "r" (nCNTKCTL));
	asm volatile ("isb");
}
#endif

void CMT32Pi::MainTask()
{
	CScheduler* const pScheduler = CScheduler::Get();

	LOGNOTE("Main task on Core 0 starting up");

#if defined(WFE_SLEEP) && AARCH == 64
	// MIDI, USB and UART ingress are interrupt-driven and wake WFE at once;
	// this tick only bounds the idle poll of the software paths. ~0.43 ms on
	// the 19.2 MHz generic counter stays below one MIDI byte time (320 us).
	EnableTimerEventStream(TimerEventStreamBitForPeriod(250));
#endif

	Awaken();

	while (m_bRunning)
	{
		// Process MIDI data
		UpdateMIDI();

		// Process network packets
		UpdateNetwork();

#if RASPPI >= 5
		// Circle has no CUserTimer on the Pi 5, so poll buttons/encoder from here at
		// the rate the user timer interrupt uses on older boards
		if (m_pControl)
		{
			const unsigned int nPollTicks = CTimer::GetClockTicks();
			if (nPollTicks - m_nLastControlPollTime >= CControl::PollRateMicros)
			{
				m_pControl->PollGPIOPins();
				m_nLastControlPollTime = nPollTicks;
			}
		}
#endif

		// Update controls
		if (m_pControl)
			m_pControl->Update();

		// Process events
		ProcessEventQueue();

		const unsigned int nTicks = m_pTimer->GetTicks();

#if defined(WFE_SLEEP) && AARCH == 64
		// Deterministic audio wake floor. The audio core sleeps in WFE with no
		// timer of its own: the DMA callback wakes it on the exact chunk
		// boundary, and this 1 ms event guarantees progress even if that
		// callback is lost. 1 ms << one 5.33 ms chunk.
		const unsigned nAudioKickTicks = CTimer::GetClockTicks();
		if ((nAudioKickTicks - m_nAudioKickTicks) >= 1000u)
		{
			m_nAudioKickTicks = nAudioKickTicks;
			SendEvent();
		}
#endif

		// Update activity LED
		if (m_bLEDOn && (nTicks - m_nLEDOnTime) >= MSEC2HZ(LEDTimeoutMillis))
		{
			m_pActLED->Off();
			m_bLEDOn = false;
		}

		// Check for active sensing timeout
		if (m_bActiveSenseFlag && (nTicks > m_nActiveSenseTime) && (nTicks - m_nActiveSenseTime) >= MSEC2HZ(ActiveSenseTimeoutMillis))
		{
			m_pCurrentSynth->AllSoundOff();
			m_bActiveSenseFlag = false;
			LOGNOTE("Active sense timeout - turning notes off");
		}

		// Re-arm the hardware watchdog. Five seconds leaves ample margin under the
		// 15-second timeout, including during long SoundFont loads.
		if ((nTicks - m_nLastWatchdogTime) >= MSEC2HZ(5000))
		{
			m_Watchdog.Start(15);
			m_nLastWatchdogTime = nTicks;
		}

		// Repair a stalled audio DMA. The audio core only raises the request; the
		// clock is re-armed here, on the core that owns the device lifecycle.
		if (m_bAudioRestartRequested && !m_bAudioRestarting)
			CheckAudioStall();

		// Update power management
		if (m_pCurrentSynth->IsActive())
			Awaken();

#ifdef MONITOR_TEMPERATURE
		if (nTicks - m_nTempUpdateTime >= MSEC2HZ(5000))
		{
			const unsigned int nTemp = CCPUThrottle::Get()->GetTemperature();
			LOGDBG("Temperature: %dC", nTemp);
			LCDLog(TLCDLogType::Notice, "Temp: %dC", nTemp);
			m_nTempUpdateTime = nTicks;
		}
#endif

		CPower::Update();

		// Refresh the network-visible snapshot every five seconds. The firmware
		// clock/temperature calls already happen at a similar rate in CPower.
		if ((nTicks - m_nStatusUpdateTime) >= MSEC2HZ(5000))
		{
			unsigned nQueuePercent = 0;
			if (m_pSound)
			{
				const unsigned nQueueSize = m_pSound->GetQueueSizeFrames();
				if (nQueueSize)
					nQueuePercent = (m_pSound->GetQueueFramesAvail() * 100) / nQueueSize;
			}

			const unsigned nRenderCalls = m_nAudioRenderCount;
			const unsigned nSleepCalls = m_nAudioSleepCount;
			const unsigned nPeak = m_nAudioPeak;
			m_nAudioPeak = 0;

			// The firmware clock/temperature mailbox calls are opt-in with the
			// power monitor, so the default MIDI path does not gain two extra
			// mailbox round-trips every five seconds.
			const unsigned nClockRate = m_pConfig->SystemPowerMonitor ? GetClockRate() : 0;
			const unsigned nTemperature = m_pConfig->SystemPowerMonitor ? GetTemperature() : 0;

			SystemStatus()->SetRuntime(nClockRate, nTemperature, GetThrottledStatus(),
						   IsPowerSaving(), m_pSound && m_pSound->IsActive(),
						   nQueuePercent, nRenderCalls - m_nLastAudioRenderCount,
						   nSleepCalls - m_nLastAudioSleepCount, m_nAudioDropped,
						   m_nMIDIMessages, nPeak);
			SystemStatus()->SetPowerEvents(GetUnderVoltageEvents(), GetThrottleEvents());

			// The raw I2S/DMA state is the only witness of a stopped bit clock;
			// read it on this tick so a healthy baseline is captured too.
			ReadI2SHardwareState();
			SystemStatus()->SetAudioFaults(m_nAudioNeedDataCalls, m_nAudioStalls,
							   m_nAudioRecoveries, m_nPcmCtl, m_nPcmCs,
							   m_nPcmMode, m_nPllDCtl, m_nDmaActive,
							   m_nDmaError, m_nGpioSel1);

			// Network snapshot. The address is only meaningful once DHCP has a
			// lease, so it is read here rather than cached in UpdateNetwork(),
			// which runs at spin rate.
			{
				CString NetIPString;
				if (m_pNet && m_bNetworkDhcpBound)
					m_pNet->GetConfig()->GetIPAddress()->Format(&NetIPString);

				const unsigned nDownNow = m_NetSupervisor.bDown
							  ? (nTicks - m_NetSupervisor.nDownSinceTick) / HZ : 0;

				SystemStatus()->SetNetwork(m_NetSupervisor.bUp,
							   static_cast<const char*>(NetIPString),
							   m_bNetworkDeviceLink, m_bNetworkWlanConnected,
							   m_bNetworkDhcpBound, m_NetSupervisor.nDrops,
							   m_NetSupervisor.nRecoveries, m_NetSupervisor.nDownSeconds,
							   nDownNow, CTimer::Get()->GetUptime());
				SystemStatus()->SetNetworkSupervisor(m_NetSupervisor.nRestartAfterSeconds,
								     m_NetLastRestart, m_nNetBootRetries,
								     m_NetPrevBoot);
			}

			m_nLastAudioRenderCount = nRenderCalls;
			m_nLastAudioSleepCount = nSleepCalls;
			m_nStatusUpdateTime = nTicks;
		}

		// Check for deferred SoundFont switch
		if (m_bDeferredSoundFontSwitchFlag)
		{
			// Delay switch if scrolling a long SoundFont name
			if (m_UserInterface.IsScrolling())
				m_nDeferredSoundFontSwitchTime = nTicks;
			else if ((nTicks - m_nDeferredSoundFontSwitchTime) >= static_cast<unsigned int>(m_pConfig->ControlSwitchTimeout) * HZ)
			{
				SwitchSoundFont(m_nDeferredSoundFontSwitchIndex);
				m_bDeferredSoundFontSwitchFlag = false;

				// Trigger an awaken so we don't immediately go to sleep
				Awaken();
			}
		}

		// Check for USB PnP events. The tree walk is expensive and a 250 ms
		// detection latency is irrelevant for MIDI and storage devices, so keep
		// it off the fast path.
		if ((nTicks - m_nLastUSBUpdateTime) >= MSEC2HZ(250))
		{
			UpdateUSB();
			m_nLastUSBUpdateTime = nTicks;
		}

		// Allow other tasks to run
		pScheduler->Yield();

#if defined(WFE_SLEEP) && AARCH == 64
		// Sleep until the next interrupt or timer event instead of spinning.
		// An interrupt (UART, USB, DMA, scheduler) returns immediately.
		WaitForEvent();
#endif
	}


	// Stop audio
	m_pSound->Cancel();

	// Wait for UI task to finish
	while (!m_bUITaskDone)
		;
}

void CMT32Pi::UITask()
{
	LOGNOTE("UI task on Core 1 starting up");

	const bool bMisterEnabled = m_pConfig->ControlMister;

	// Nothing for this core to do; bail out (unless an INA219 needs sampling)
	if (!(m_pLCD || bMisterEnabled || m_PowerMonitor.IsPresent()))
	{
		m_bUITaskDone = true;
		return;
	}

	// Display current MT-32 ROM version/SoundFont
	m_pCurrentSynth->ReportStatus();

#if defined(WFE_SLEEP) && AARCH == 64
	// LCD updates are 16 ms apart; a sub-millisecond wake-up keeps the display
	// responsive while letting this core sleep between updates.
	EnableTimerEventStream(TimerEventStreamBitForPeriod(600));
#endif

	while (m_bRunning)
	{
#if defined(WFE_SLEEP) && AARCH == 64
		// Updates are 16 ms apart; sleep until the next timer event.
		WaitForEvent();
#endif

		const unsigned int nTicks = CTimer::GetClockTicks();

		// Update LCD
		if (m_pLCD && (nTicks - m_nLCDUpdateTime) >= Utility::MillisToTicks(LCDUpdatePeriodMillis))
		{
			m_UserInterface.Update(*m_pLCD, *m_pCurrentSynth, nTicks);
			m_nLCDUpdateTime = nTicks;
		}

		// Poll MiSTer interface
		// Sample the optional INA219 from this core, not the MIDI/render path.
		if (m_PowerMonitor.IsPresent() &&
		    (nTicks - m_nPowerUpdateTime) >= static_cast<unsigned>(Utility::MillisToTicks(5000)))
		{
			const TPowerSample Sample = m_PowerMonitor.Sample();
			SystemStatus()->SetPower(Sample.bPresent, Sample.nBusMillivolts,
						 Sample.nCurrentMilliamps, Sample.nPowerMilliwatts);
			m_nPowerUpdateTime = nTicks;
		}

		// Probe the shared I2C bus once a second when the MiSTer interface is
		// disabled; otherwise reuse the control link's three-byte read result.
		if ((nTicks - m_nProbeTime) >= Utility::MillisToTicks(1000u))
		{
			constexpr u8 ProbeLCDAddress = 0x3C;
			constexpr u8 ProbeMisterAddress = 0x45;

			/* The MiSTer core answers 0x3c ITSELF: sys/mt32pi.sv decodes that
			 * address to mirror the Pi's display (the `disp` path).  With the
			 * link enabled the probe therefore proves nothing, and a READ of
			 * 0x3c puts the real OLED and the FPGA on SDA at the same time.
			 * Probe the display address only when no core is listening. */
			u8 ProbeByte;
			const int nLcdProbe = bMisterEnabled
				? -1
				: m_pI2CMaster->Read(ProbeLCDAddress, &ProbeByte, 1);
			const int nMisterProbe = bMisterEnabled
				? m_MisterControl.GetLastReadResult()
				: m_pI2CMaster->Read(ProbeMisterAddress, &ProbeByte, 1);
			SystemStatus()->SetI2CProbe(nLcdProbe, nMisterProbe);
			m_nProbeTime = nTicks;
		}

		// Poll MiSTer interface
		if (bMisterEnabled && (nTicks - m_nMisterUpdateTime) >= Utility::MillisToTicks(MisterUpdatePeriodMillis))
		{
			TMisterStatus Status{TMisterSynth::Unknown, 0xFF, 0xFF};

			if (m_pCurrentSynth == m_pMT32Synth)
				Status.Synth = TMisterSynth::MT32;
			else if (m_pCurrentSynth == m_pSoundFontSynth)
				Status.Synth = TMisterSynth::SoundFont;

			if (m_pMT32Synth)
				Status.MT32ROMSet = static_cast<u8>(m_pMT32Synth->GetROMSet());

			if (m_pSoundFontSynth)
				Status.SoundFontIndex = m_pSoundFontSynth->GetSoundFontIndex();

			m_MisterControl.Update(Status);

			// Mirror the link state into the network snapshot once a second. This
			// runs on the UI core and only takes the status lock briefly, nowhere
			// near the note path.
			if ((nTicks - m_nMisterStatusTime) >= Utility::MillisToTicks(1000u))
			{
				const TMisterStatus& Last = m_MisterControl.GetLastReadStatus();
				SystemStatus()->SetMister(m_MisterControl.IsActive(),
							  static_cast<u8>(Last.Synth),
							  Last.MT32ROMSet, Last.SoundFontIndex,
							  m_MisterControl.GetReadErrors(),
							  m_MisterControl.GetWrites());
				SystemStatus()->SetMisterResults(m_MisterControl.GetLastReadResult(),
								 m_MisterControl.GetLastWriteResult());
				const TMisterStatus& Failed = m_MisterControl.GetLastFailedReadStatus();
				SystemStatus()->SetMisterReadFailure(m_MisterControl.GetLastFailedReadResult(),
								     static_cast<u8>(Failed.Synth),
								     Failed.MT32ROMSet, Failed.SoundFontIndex);
				m_nMisterStatusTime = nTicks;
			}

			m_nMisterUpdateTime = nTicks;
		}
	}

	// Clear screen
	if (m_pLCD)
		m_pLCD->Clear();

	m_bUITaskDone = true;
}

// Scaling to 24 bits and then shifting left by 8 would overflow a signed 32-bit
// word above full scale, so clamp first when the left-justified layout is on.
// The I2S bit clock is derived from PLLD, which the VideoCore firmware parks as
// soon as it decides that no HDMI display is attached. CM_PCMCTL keeps selecting
// PLLD, so nothing looks wrong from the ARM side, but BCLK stops, the PCM FIFO
// never drains and the DMA stays blocked on a full queue with no error anywhere.
// Circle starts the clock once and never re-arms it, so read what the registers
// actually hold and re-arm the clock from that measurement.
void CMT32Pi::ReadI2SHardwareState()
{
#if !defined(PIM32_HOST_TEST) && RASPPI <= 4
	m_nPcmCtl = read32(ARM_CM_PCMCTL);
	m_nPllDCtl = read32(ARM_CM_PLLDCTL);
	m_nPcmCs = read32(ARM_PCM_CS_A);
	m_nPcmMode = read32(ARM_PCM_MODE_A);
	/* GPFSEL1 : fonctions des GPIO 10 a 19 sur 3 bits chacun.  GPIO 18 (BCLK)
	 * doit valoir 4 (ALT0) et GPIO 19 (WS) aussi ; toute autre valeur explique
	 * a elle seule un Pi muet sur le fil, sans accuser le cable. */
	m_nGpioSel1 = read32(ARM_GPIO_GPFSEL1);

	unsigned nActive = 0;
	unsigned nError = 0;
	for (unsigned nChannel = 0; nChannel <= 15; ++nChannel)
	{
		const u32 nCS = read32(ARM_DMACHAN_CS(nChannel));
		if (nCS & CS_ACTIVE)
			nActive |= 1u << nChannel;
		if (nCS & CS_ERROR)
			nError |= 1u << nChannel;
	}

	// Report errors only for channels this firmware has actually seen running.
	// An unallocated channel's CS register can carry a stale ERROR bit (channel
	// 15 read 0x8000 on the Pi 3A+, while the sound device ran on 11), and a
	// diagnostic that cannot be cleared is worse than no diagnostic at all.
	m_nDmaSeen |= nActive;
	m_nDmaActive = nActive;
	m_nDmaError = nError & m_nDmaSeen;
#endif
}

void CMT32Pi::KickI2SClock()
{
#if !defined(PIM32_HOST_TEST) && RASPPI <= 4
	// PLLD first: a powered-down PLL makes every divider fed from it produce
	// nothing, whatever the clock generator says.
	const u32 nPllDCtl = read32(ARM_CM_PLLDCTL);
	if (nPllDCtl & PLLCTL_PWRDN)
	{
		write32(ARM_CM_PLLDCTL, (nPllDCtl & ~PLLCTL_PWRDN) | CMCTL_PASSWORD);
		for (unsigned i = 0; i < 1000; ++i)
		{
			if (read32(ARM_CM_PLLDCTL) & PLLCTL_LOCK)
				break;
			CTimer::Get()->usDelay(1);
		}
	}

	// Then the PCM clock generator: cycle ENAB so the divider restarts from the
	// running PLL and BCLK comes back.
	const u32 nPcmCtl = read32(ARM_CM_PCMCTL);
	write32(ARM_CM_PCMCTL, (nPcmCtl & ~CMCTL_ENAB) | CMCTL_PASSWORD);
	for (unsigned i = 0; i < 1000; ++i)
	{
		if (!(read32(ARM_CM_PCMCTL) & CMCTL_BUSY))
			break;
		CTimer::Get()->usDelay(1);
	}
	write32(ARM_CM_PCMCTL, (nPcmCtl | CMCTL_ENAB) | CMCTL_PASSWORD);

	// Empty the transmit FIFO so the chunk the DMA is blocked on completes and
	// its completion interrupt carries the pipeline forward again.
	write32(ARM_PCM_CS_A, read32(ARM_PCM_CS_A) | PCM_CS_TXCLR);
#endif
}

void CMT32Pi::CheckAudioStall()
{
	m_bAudioRestarting = true;
	DataMemBarrier();

	ReadI2SHardwareState();

	const bool bPllDParked = (m_nPllDCtl & PLLCTL_PWRDN) != 0;
	const bool bClockDisabled = (m_nPcmCtl & CMCTL_ENAB) == 0;

	++m_nAudioStalls;

	// Bounded logging: the counters record every stall, the log at most one line
	// per interval while the fault persists.
	const unsigned nNow = m_pTimer->GetTicks();
	if (m_nAudioStallLogTime == 0 ||
	    (nNow - m_nAudioStallLogTime) >= MSEC2HZ(AudioStallLogIntervalMillis))
	{
		m_nAudioStallLogTime = nNow;
		LOGERR("Audio DMA stalled (queue full %u ms): plld_parked=%u clock_disabled=%u "
		       "pcm_ctl=%08x plld_ctl=%08x pcm_cs=%08x pcm_mode=%08x dma_active=%04x",
		       static_cast<unsigned>(AudioStallTimeoutMillis), bPllDParked ? 1u : 0u,
		       bClockDisabled ? 1u : 0u, m_nPcmCtl, m_nPllDCtl, m_nPcmCs, m_nPcmMode,
		       m_nDmaActive);
		LCDLog(TLCDLogType::Warning, "Audio DMA stall");
	}

	KickI2SClock();

	// No device reconstruction: Circle's DMA channel is blocked, not failed, so
	// its state machine is still Running and destroying the device asserts.
	// Re-arming the clock is what lets the pending chunk complete.
	ReadI2SHardwareState();

	m_bAudioRestartRequested = false;
	DataMemBarrier();
	m_bAudioRestarting = false;
}

void CMT32Pi::AudioTask()
{
	LOGNOTE("Audio task on Core 2 starting up");

	constexpr u8 nChannels = 2;

	// Circle's "fast path" for I2S 24-bit really expects 32-bit samples
	const bool bI2S = m_pConfig->AudioOutputDevice == CConfig::TAudioOutputDevice::I2S;
	const bool bReversedStereo = m_pConfig->AudioReversedStereo;
	const u8 nBytesPerSample = bI2S ? sizeof(s32) : (sizeof(s8) * 3);
	const u8 nBytesPerFrame = 2 * nBytesPerSample;

	const size_t nQueueSizeFrames = m_pSound->GetQueueSizeFrames();

	// Extra byte so that we can write to the 24-bit buffer with overlapping 32-bit writes (efficiency)
	float FloatBuffer[nQueueSizeFrames * nChannels];
	s8 IntBuffer[nQueueSizeFrames * nBytesPerFrame + (bI2S ? 0 : 1)];

#if defined(WFE_SLEEP) && AARCH == 64
	// The audio core has NO timer of its own. The DMA need-data callback is
	// the exact wake; the main task sends a 1 ms event as a deterministic
	// floor, so a lost callback can never leave this core asleep. Removing
	// the per-core timer also removes the generic-timer event rate from the
	// power budget and makes the wake sequence predictable.
#endif

	// Set once the queue has stayed full long enough to mean the DMA stopped
	// consuming; cleared by the next successful render.
	bool bStallArmed = false;
	unsigned nStallStart = 0;
	bool bStallReported = false;

	while (m_bRunning)
	{
		if (m_bPowerSaving)
		{
			bStallArmed = false;
			++m_nAudioSleepCount;
			m_bAudioDataNeeded = false;
			DataMemBarrier();
			WaitForEvent();
			continue;
		}

		// The main task re-arms the clock while this flag is set, so the device
		// must not be touched from here.
		if (m_bAudioRestarting)
		{
			++m_nAudioSleepCount;
			WaitForEvent();
			continue;
		}

		const size_t nFrames = nQueueSizeFrames - m_pSound->GetQueueFramesAvail();

		// Queue full: the DMA has to consume a chunk before there is room. If that
		// stops happening the device goes silent and Circle reports nothing, so
		// watch the wait and ask the main task to re-arm the I2S clock.
		if (nFrames == 0)
		{
			++m_nAudioSleepCount;
			m_bAudioDataNeeded = false;
			DataMemBarrier();

			const unsigned nNow = CTimer::GetClockTicks();
			if (!bStallArmed)
			{
				bStallArmed = true;
				nStallStart = nNow;
			}
			else if ((nNow - nStallStart) >= Utility::MillisToTicks(AudioStallTimeoutMillis))
			{
				bStallArmed = false;
				// One re-arm per stall episode: the flag is only cleared by a
				// successful render, so a persisting fault cannot log or kick
				// on every timeout.
				if (!bStallReported && !m_bAudioRestartRequested)
				{
					DataMemBarrier();
					m_bAudioRestartRequested = true;
					bStallReported = true;
					DataMemBarrier();
				}
			}

#if defined(WFE_SLEEP) && AARCH == 64
			// Sleep until the DMA callback or the next timer event.
			WaitForEvent();
#endif
			continue;
		}

		bStallArmed = false;

		if (bStallReported)
		{
			// The queue drained again, so the re-armed clock is running.
			bStallReported = false;
			++m_nAudioRecoveries;
		}

		const size_t nWriteBytes = nFrames * nBytesPerFrame;

		++m_nAudioRenderCount;
		m_pCurrentSynth->Render(FloatBuffer, nFrames);

		// Track the loudest sample actually produced, with one extra compare per
		// sample inside the conversion loop that already reads it. This is the
		// only way to tell a silent synth from a silent transport without a
		// scope: a peak of 0 means nothing was rendered, a healthy peak with no
		// sound means the I2S link (or the MiSTer) is dropping it.
		float fPeak = 0.0f;

		if (bReversedStereo)
		{
			// Convert to signed 24-bit integers with channel swap
			for (size_t i = 0; i < nFrames * nChannels; i += nChannels)
			{
				s32* const pLeftSample = reinterpret_cast<s32*>(IntBuffer + i * nBytesPerSample);
				s32* const pRightSample = reinterpret_cast<s32*>(IntBuffer + (i + 1) * nBytesPerSample);
*pLeftSample = ToSample(FloatBuffer[i + 1]);
							*pRightSample = ToSample(FloatBuffer[i]);

				const float fLeft = std::fabs(FloatBuffer[i + 1]);
				const float fRight = std::fabs(FloatBuffer[i]);
				if (fLeft > fPeak)
					fPeak = fLeft;
				if (fRight > fPeak)
					fPeak = fRight;
			}
		}
		else
		{
			// Convert to signed 24-bit integers
			for (size_t i = 0; i < nFrames * nChannels; ++i)
			{
				s32* const pSample = reinterpret_cast<s32*>(IntBuffer + i * nBytesPerSample);
				*pSample = ToSample(FloatBuffer[i]);

				const float fSample = std::fabs(FloatBuffer[i]);
				if (fSample > fPeak)
					fPeak = fSample;
			}
		}

		// Permille of full scale, held as a maximum until the status snapshot
		// reads it. Above 1000 means the mix is clipping; NaN is clamped so the
		// conversion below stays defined.
		const unsigned nPeak = fPeak < 8.0f ? static_cast<unsigned>(fPeak * 1000.0f) : 8000u;
		if (nPeak > m_nAudioPeak)
			m_nAudioPeak = nPeak;

		const int nResult = m_pSound->Write(IntBuffer, nWriteBytes);
		if (nResult != static_cast<int>(nWriteBytes))
		{
			++m_nAudioDropped;
			LOGERR("Sound data dropped");
		}
	}
}

void CMT32Pi::Run(unsigned nCore)
{
	// Assign tasks to different CPU cores
	switch (nCore)
	{
		case 0:
			return MainTask();

		case 1:
			return UITask();

		case 2:
			return AudioTask();


		default:
			break;
	}
}

bool CMT32Pi::IsReadyForPowerSavingMode() const
{
	// Wait until the audio device has actually stopped and, if a display is
	// present, until the power-saving message has been shown and the display
	// has been switched off.
	return !m_pSound->IsActive() && (!m_pLCD || m_UserInterface.IsInPowerSavingMode());
}

void CMT32Pi::OnEnterPowerSavingMode()
{
	CPower::OnEnterPowerSavingMode();
	m_bPowerSaving = true;
	DataMemBarrier();
	SendEvent();
	m_pSound->Cancel();
	m_UserInterface.EnterPowerSavingMode();
}

void CMT32Pi::OnExitPowerSavingMode()
{
	CPower::OnExitPowerSavingMode();
	m_bPowerSaving = false;
	DataMemBarrier();
	SendEvent();
	if (!m_pSound->Start())
	{
		LOGERR("Failed to restart audio device");
	}
	m_UserInterface.ExitPowerSavingMode();
}

void CMT32Pi::OnThrottleDetected()
{
	CPower::OnThrottleDetected();
	LCDLog(TLCDLogType::Warning, "CPU throttl! Chk PSU");
}

void CMT32Pi::OnUnderVoltageDetected()
{
	CPower::OnUnderVoltageDetected();
	LCDLog(TLCDLogType::Warning, "Low voltage! Chk PSU");
}

void CMT32Pi::OnShortMessage(u32 nMessage)
{
	++m_nMIDIMessages;

	// Active sensing
	if (nMessage == 0xFE)
	{
		m_bActiveSenseFlag = true;
		return;
	}

	// Flash LED for channel messages
	if ((nMessage & 0xFF) < 0xF0)
		LEDOn();

	m_pCurrentSynth->HandleMIDIShortMessage(nMessage);

	// Wake from power saving mode if necessary
	Awaken();
}

void CMT32Pi::OnSysExMessage(const u8* pData, size_t nSize)
{
	++m_nMIDIMessages;

	// Flash LED
	LEDOn();

	// If we don't consume the SysEx message, forward it to the synthesizer
	if (!ParseCustomSysEx(pData, nSize))
		m_pCurrentSynth->HandleMIDISysExMessage(pData, nSize);

	// Wake from power saving mode if necessary
	Awaken();
}

void CMT32Pi::OnUnexpectedStatus()
{
	CMIDIParser::OnUnexpectedStatus();
	if (m_pConfig->SystemVerbose)
		LCDLog(TLCDLogType::Warning, "Unexp. MIDI status!");
}

void CMT32Pi::OnSysExOverflow()
{
	CMIDIParser::OnSysExOverflow();
	LCDLog(TLCDLogType::Error, "SysEx overflow!");
}

void CMT32Pi::OnAppleMIDIConnect(const CIPAddress* pIPAddress, const char* pName)
{
	if (!m_pLCD)
		return;

	LCDLog(TLCDLogType::Notice, "%s connected!", pName);
}

void CMT32Pi::OnAppleMIDIDisconnect(const CIPAddress* pIPAddress, const char* pName)
{
	if (!m_pLCD)
		return;

	LCDLog(TLCDLogType::Notice, "%s disconnected!", pName);
}

bool CMT32Pi::ParseCustomSysEx(const u8* pData, size_t nSize)
{
	if (nSize < 4)
		return false;

	// 'Educational' manufacturer
	if (pData[1] != 0x7D)
		return false;

	// Remote-control commands (reboot, synth/ROM/SoundFont switches) are only
	// accepted from local MIDI inputs. A UDP or RTP-MIDI peer must not be able
	// to reboot the device or stall audio by switching a SoundFont.
	if (m_bParsingNetworkMIDI)
	{
		LOGWARN("Ignoring custom SysEx from network MIDI");
		return true;
	}

	const auto Command = static_cast<TCustomSysExCommand>(pData[2]);

	// Reboot (F0 7D 00 F7)
	if (nSize == 4 && Command == TCustomSysExCommand::Reboot)
	{
		LOGNOTE("Reboot command received");
		m_bRunning = false;
		return true;
	}

	if (nSize != 5)
		return false;

	const u8 nParameter = pData[3];
	switch (Command)
	{
		// Switch MT-32 ROM set (F0 7D 01 xx F7)
		case TCustomSysExCommand::SwitchMT32ROMSet:
		{
			const TMT32ROMSet NewROMSet = static_cast<TMT32ROMSet>(nParameter);
			if (NewROMSet < TMT32ROMSet::Any)
				SwitchMT32ROMSet(NewROMSet);
			return true;
		}

		// Switch SoundFont (F0 7D 02 xx F7)
		case TCustomSysExCommand::SwitchSoundFont:
			SwitchSoundFont(nParameter);
			return true;

		// Switch synthesizer (F0 7D 03 xx F7)
		case TCustomSysExCommand::SwitchSynth:
		{
			SwitchSynth(static_cast<TSynth>(nParameter));
			return true;
		}

		// Swap MT-32 stereo channels (F0 7D 04 xx F7)
		case TCustomSysExCommand::SetMT32ReversedStereo:
		{
			if (m_pMT32Synth)
				m_pMT32Synth->SetReversedStereo(nParameter);
			return true;
		}

		default:
			return false;
	}
}

void CMT32Pi::UpdateUSB(bool bStartup)
{
	if (!m_bUSBAvailable || !m_pUSBHCI->UpdatePlugAndPlay())
		return;

	Awaken();

	CUSBBulkOnlyMassStorageDevice* pUSBMassStorageDevice = static_cast<CUSBBulkOnlyMassStorageDevice*>(CDeviceNameService::Get()->GetDevice("umsd1", TRUE));

	if (!m_pUSBMassStorageDevice && pUSBMassStorageDevice)
	{
		// USB disk was attached
		LOGNOTE("USB mass storage device attached");

		if (f_mount(&m_USBFileSystem, "USB:", 1) != FR_OK)
			LOGERR("Failed to mount USB mass storage device");
		else
		{
			if (!bStartup)
			{
				LCDLog(TLCDLogType::Spinner, "MT-32 ROM rescan");
				if (m_pMT32Synth)
					m_pMT32Synth->GetROMManager().ScanROMs();
				else
					InitMT32Synth();

				LCDLog(TLCDLogType::Spinner, "SoundFont rescan");
				if (m_pSoundFontSynth)
					m_pSoundFontSynth->GetSoundFontManager().ScanSoundFonts();
				else
					InitSoundFontSynth();

				if (m_pSoundFontSynth)
					LCDLog(TLCDLogType::Notice, "%d SoundFonts avail", m_pSoundFontSynth->GetSoundFontManager().GetSoundFontCount());
			}
		}
	}
	else if (m_pUSBMassStorageDevice && !pUSBMassStorageDevice)
	{
		// USB disk was removed
		LOGNOTE("USB mass storage device removed");

		f_unmount("USB:");

		// Only need to rescan SoundFonts on storage removal; MT-32 ROMs are kept in memory
		if (m_pSoundFontSynth)
		{
			LCDLog(TLCDLogType::Spinner, "SoundFont rescan");
			m_pSoundFontSynth->GetSoundFontManager().ScanSoundFonts();
			LCDLog(TLCDLogType::Notice, "%d SoundFonts avail", m_pSoundFontSynth->GetSoundFontManager().GetSoundFontCount());
		}
	}
	m_pUSBMassStorageDevice = pUSBMassStorageDevice;

	if (!m_pUSBMIDIDevice && (m_pUSBMIDIDevice = static_cast<CUSBMIDIDevice*>(CDeviceNameService::Get()->GetDevice("umidi1", FALSE))))
	{
		m_pUSBMIDIDevice->RegisterRemovedHandler(USBMIDIDeviceRemovedHandler, &m_pUSBMIDIDevice);
		m_pUSBMIDIDevice->RegisterPacketHandler(USBMIDIPacketHandler);
		LOGNOTE("Using USB MIDI interface");
		m_bSerialMIDIEnabled = false;
	}

	if (!m_pUSBSerialDevice && (m_pUSBSerialDevice = static_cast<CUSBSerialDevice*>(CDeviceNameService::Get()->GetDevice("utty1", FALSE))))
	{
		m_pUSBSerialDevice->SetBaudRate(m_pConfig->MIDIUSBSerialBaudRate);
		m_pUSBSerialDevice->RegisterRemovedHandler(USBMIDIDeviceRemovedHandler, &m_pUSBSerialDevice);
		LOGNOTE("Using USB serial interface");
		m_bSerialMIDIEnabled = false;
	}
}

void CMT32Pi::UpdateNetwork()
{
	if (!m_pNet)
		return;

	// Three independent witnesses, because the recovery differs for each. The
	// device link is the radio association, the supplicant flag is the WPA
	// handshake, and IsRunning() only reports true once DHCP has a lease, so it
	// is the address layer. Publishing all three separately is what turns "the
	// Pi lost the network again" into a specific layer.
	m_bNetworkDhcpBound = m_pNet->IsRunning();

	m_bNetworkDeviceLink = true;
	m_bNetworkWlanConnected = true;
	if (m_pNetDevice)
	{
		if (m_pConfig->NetworkMode == CConfig::TNetworkMode::Ethernet)
			m_bNetworkDeviceLink = m_pNetDevice->IsLinkUp();
		else if (m_pConfig->NetworkMode == CConfig::TNetworkMode::WiFi)
		{
			m_bNetworkDeviceLink = m_pNetDevice->IsLinkUp();
			m_bNetworkWlanConnected = m_WPASupplicant.IsConnected();
		}
	}

	const bool bNetIsRunning = m_bNetworkDhcpBound && m_bNetworkDeviceLink
				   && m_bNetworkWlanConnected;

	const unsigned nNowTicks = CTimer::Get()->GetTicks();
	const bool bWasUp = m_NetSupervisor.bUp;

	const TNetSupervisorAction Action =
		NetSupervisorUpdate(&m_NetSupervisor, bNetIsRunning, nNowTicks, HZ);

	if (!bWasUp && m_NetSupervisor.bUp)
	{
		if (m_NetSupervisor.nRecoveries > 0)
			LOGNOTE("Network recovered");
	}
	else if (bWasUp && !m_NetSupervisor.bUp)
	{
		// One log line per drop, naming the layer that failed first: a lost
		// association and a lost lease look identical from the outside.
		LOGNOTE("Network lost (device_link=%d wlan=%d dhcp=%d)",
			m_bNetworkDeviceLink ? 1 : 0,
			m_bNetworkWlanConnected ? 1 : 0,
			m_bNetworkDhcpBound ? 1 : 0);
	}

	if (bNetIsRunning)
		UpdateNetworkFaultInjection();

	if (Action == TNetSupervisorAction::Restart)
	{
		// Two different failures use the same remedy, because it is the only one
		// that resets the WLAN device: Circle can reload its firmware but the net
		// task keeps using the object, and the net subsystem cannot be destroyed
		// because CNetTask holds a raw pointer to it.
		const bool bBootRetry = !m_NetSupervisor.bSeenUp;
		if (bBootRetry)
			++m_nNetBootRetries;

		// The markers are what make this restart readable at the next boot instead
		// of looking like a power cut.
		SaveNetworkBootRecord();
		SaveNetworkRestartMarker(bBootRetry ? "boot-no-link" : "wlan-lost");

		if (bBootRetry)
		{
			LOGNOTE("No network %u s after boot -- restarting (boot retry %u/%u)",
				CTimer::Get()->GetUptime(), m_nNetBootRetries, NetBootRetriesMax);
			LCDLog(TLCDLogType::Warning, "No net: retry %u/%u",
				m_nNetBootRetries, NetBootRetriesMax);
		}
		else
		{
			LOGNOTE("Network down for %u s -- restarting to reset the WLAN device",
				m_NetSupervisor.nDownSeconds);
			LCDLog(TLCDLogType::Warning, "Net %us: restarting",
				m_NetSupervisor.nDownSeconds);
		}

		// CKernel::Run() always returns ShutdownReboot, so leaving the main loop is
		// the cleanest restart available (same path as the SysEx reboot command).
		m_bRunning = false;
		return;
	}

	// A boot record sample is taken once the boot is old enough to judge: a boot
	// whose network never comes up cannot serve its own status file, so this line
	// is the only evidence of it that survives the retry.
	if (!m_bNetBootRecordSaved && CTimer::Get()->GetUptime() >= NetBootRecordAtSeconds)
	{
		m_bNetBootRecordSaved = true;
		SaveNetworkBootRecord();
	}

	// A link that stays up clears the boot-retry budget.
	if (!bWasUp && m_NetSupervisor.bUp)
	{
		m_bNetUpTimerRunning = true;
		m_nNetUpSinceTick = nNowTicks;
	}
	else if (bWasUp && !m_NetSupervisor.bUp)
		m_bNetUpTimerRunning = false;

	if (   m_bNetUpTimerRunning && m_nNetBootRetries != 0
	    && (nNowTicks - m_nNetUpSinceTick) >= MSEC2HZ(NetStableSeconds * 1000))
	{
		m_nNetBootRetries = 0;
		SaveNetworkBootRecord();
	}

	if (!m_bNetworkReady && bNetIsRunning)
	{
		m_bNetworkReady = true;

		CString IPString;
		m_pNet->GetConfig()->GetIPAddress()->Format(&IPString);

		LOGNOTE("Network up and running at: %s", static_cast<const char *>(IPString));
		LCDLog(TLCDLogType::Notice, "%s: %s", GetNetworkDeviceShortName(), static_cast<const char*>(IPString));

		if (m_pConfig->NetworkRTPMIDI && !m_pAppleMIDIParticipant)
		{
			m_pAppleMIDIParticipant = new CAppleMIDIParticipant(&m_Random, this);
			if (!m_pAppleMIDIParticipant->Initialize())
			{
				LOGERR("Failed to init AppleMIDI receiver");
				delete m_pAppleMIDIParticipant;
				m_pAppleMIDIParticipant = nullptr;
			}
			else
				LOGNOTE("AppleMIDI receiver initialized");
		}

		if (m_pConfig->NetworkUDPMIDI && !m_pUDPMIDIReceiver)
		{
			m_pUDPMIDIReceiver = new CUDPMIDIReceiver(this);
			if (!m_pUDPMIDIReceiver->Initialize())
			{
				LOGERR("Failed to init UDP MIDI receiver");
				delete m_pUDPMIDIReceiver;
				m_pUDPMIDIReceiver = nullptr;
			}
			else
				LOGNOTE("UDP MIDI receiver initialized");
		}

		if (m_pConfig->NetworkFTPServer && !m_pFTPDaemon)
		{
			m_pFTPDaemon = new CFTPDaemon(m_pConfig->NetworkFTPUsername, m_pConfig->NetworkFTPPassword);
			if (!m_pFTPDaemon->Initialize())
			{
				LOGERR("Failed to init FTP daemon");
				delete m_pFTPDaemon;
				m_pFTPDaemon = nullptr;
			}
			else
				LOGNOTE("FTP daemon initialized");
		}
	}
	else if (m_bNetworkReady && !bNetIsRunning)
	{
		m_bNetworkReady = false;
		LOGNOTE("Network disconnected.");

		// The services stay alive across the outage on purpose. Circle sockets
		// are not bound to an address (only to a port), so they can listen again
		// as soon as DHCP hands out a lease, and none of them can be cancelled:
		// a task blocked in CSocket::Accept() waits on a synchronisation event
		// that Close() does not set, so deleting a listener here would leave that
		// task holding a freed object. Recovery is therefore "wait for the link",
		// which the counters above make visible.
		//
		// The LCD notice is rate limited: a flapping link would otherwise fill the
		// display with nothing but disconnection lines.
		if (m_NetSupervisor.nDrops == 1
		    || (nNowTicks - m_nNetworkLastNotice) >= MSEC2HZ(NetworkNoticeIntervalMillis))
		{
			LCDLog(TLCDLogType::Notice, "%s disconnected!", GetNetworkDeviceShortName());
			m_nNetworkLastNotice = nNowTicks;
		}
	}
}

//
// Network restart forensics and fault injection.
//
// Both write one small text file on the SD card. They run from the main task at
// most once per boot, never from the audio path, and never during an outage
// (the injection is scheduled while the link is up) so the FTP daemon's own
// FatFs calls are not concurrent with them.
//

void CMT32Pi::LoadNetworkBootRecord()
{
	m_nNetBootRetries = 0;
	m_NetPrevBoot[0] = '\0';

	FIL File;
	if (f_open(&File, NetBootRecordFile, FA_READ) != FR_OK)
		return;

	char Text[192];
	UINT nRead = 0;
	if (f_read(&File, Text, sizeof(Text) - 1, &nRead) != FR_OK)
		nRead = 0;
	f_close(&File);
	Text[nRead] = '\0';

	// First line: the witnesses of the boot that has just ended. It is the only
	// trace of a boot whose network never came up, because such a boot cannot
	// serve its own status file.
	UINT nLineEnd = 0;
	while (nLineEnd < nRead && Text[nLineEnd] != '\n' && Text[nLineEnd] != '\r')
		++nLineEnd;

	for (UINT n = 0; n < nLineEnd; ++n)
		if (Text[n] < 0x20 || Text[n] > 0x7E)
			Text[n] = ' ';

	const size_t nCopy = nLineEnd < sizeof(m_NetPrevBoot) - 1 ? nLineEnd : sizeof(m_NetPrevBoot) - 1;
	strncpy(m_NetPrevBoot, Text, nCopy);
	m_NetPrevBoot[nCopy] = '\0';

	// Second line: consecutive boot retries already spent.
	const char* pRetries = strstr(Text, "retries=");
	if (pRetries)
	{
		const unsigned long nRetries = strtoul(pRetries + 8, nullptr, 10);
		if (nRetries < 1000)
			m_nNetBootRetries = static_cast<unsigned>(nRetries);
	}

	if (m_NetPrevBoot[0] != '\0' || m_nNetBootRetries != 0)
		LOGNOTE("Previous boot: %s (boot retries used: %u)",
			m_NetPrevBoot[0] != '\0' ? m_NetPrevBoot : "no record", m_nNetBootRetries);
}

void CMT32Pi::SaveNetworkBootRecord()
{
	char Text[192];
	const int nLength = snprintf(Text, sizeof(Text),
				     "boot uptime_s=%u link=%d wlan=%d dhcp=%d thr=0x%08x\nretries=%u\n",
				     CTimer::Get()->GetUptime(),
				     m_bNetworkDeviceLink ? 1 : 0,
				     m_bNetworkWlanConnected ? 1 : 0,
				     m_bNetworkDhcpBound ? 1 : 0,
				     GetThrottledStatus(), m_nNetBootRetries);
	if (nLength <= 0)
		return;

	FIL File;
	if (f_open(&File, NetBootRecordFile, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
	{
		LOGWARN("Cannot write %s", NetBootRecordFile);
		return;
	}

	UINT nWritten = 0;
	const UINT nBytes = nLength < static_cast<int>(sizeof(Text))
			    ? static_cast<UINT>(nLength) : static_cast<UINT>(sizeof(Text) - 1);
	f_write(&File, Text, nBytes, &nWritten);
	f_close(&File);
}

void CMT32Pi::LoadNetworkRestartMarker()
{
	m_NetLastRestart[0] = '\0';

	FIL File;
	if (f_open(&File, NetRestartMarkerFile, FA_READ) != FR_OK)
		return;

	char Text[sizeof(m_NetLastRestart)];
	UINT nRead = 0;
	if (f_read(&File, Text, sizeof(Text) - 1, &nRead) != FR_OK)
		nRead = 0;
	f_close(&File);
	Text[nRead] = '\0';

	// One line, printable, no trailing newline: it goes straight into the status
	// file, whose reader splits on '\n'.
	for (UINT n = 0; n < nRead; ++n)
		if (Text[n] == '\n' || Text[n] == '\r' || (Text[n] < 0x20) || Text[n] > 0x7E)
			Text[n] = ' ';

	m_NetLastRestart[0] = '\0';
	strncpy(m_NetLastRestart, Text, sizeof(m_NetLastRestart) - 1);
	m_NetLastRestart[sizeof(m_NetLastRestart) - 1] = '\0';

	size_t nEnd = strlen(m_NetLastRestart);
	while (nEnd > 0 && m_NetLastRestart[nEnd - 1] == ' ')
		m_NetLastRestart[--nEnd] = '\0';

	LOGNOTE("Last automatic restart: %s",
		m_NetLastRestart[0] != '\0' ? m_NetLastRestart : "(empty marker)");
}

void CMT32Pi::SaveNetworkRestartMarker(const char* pReason)
{
	char Text[96];
	const int nLength = snprintf(Text, sizeof(Text), "%s uptime_s=%u down_s=%u",
				     pReason ? pReason : "net-lost", CTimer::Get()->GetUptime(),
				     m_NetSupervisor.nDownSeconds);
	if (nLength <= 0)
		return;

	FIL File;
	if (f_open(&File, NetRestartMarkerFile, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
	{
		LOGWARN("Cannot write %s", NetRestartMarkerFile);
		return;
	}

	UINT nWritten = 0;
	const UINT nBytes = nLength < static_cast<int>(sizeof(Text))
			    ? static_cast<UINT>(nLength) : static_cast<UINT>(sizeof(Text) - 1);
	f_write(&File, Text, nBytes, &nWritten);
	f_close(&File);
}

void CMT32Pi::ScheduleNetworkFaultInjection()
{
	m_bNetDropPending = false;
	m_nNetDropTick = 0;

	if (!m_pNet || m_pConfig->NetworkMode != CConfig::TNetworkMode::WiFi)
		return;

	FIL File;
	if (f_open(&File, NetDropTriggerFile, FA_READ) != FR_OK)
		return;

	char Text[16];
	UINT nRead = 0;
	if (f_read(&File, Text, sizeof(Text) - 1, &nRead) != FR_OK)
		nRead = 0;
	f_close(&File);
	Text[nRead] = '\0';

	// "done" is what this function leaves behind, so a later boot stays quiet.
	if (nRead == 0 || Text[0] == 'd' || Text[0] == 'D')
		return;

	const unsigned nDelaySeconds = static_cast<unsigned>(strtoul(Text, nullptr, 10));
	if (nDelaySeconds == 0 || nDelaySeconds > 3600)
		return;

	m_nNetDropTick = CTimer::Get()->GetTicks() + nDelaySeconds * HZ;
	m_bNetDropPending = true;

	LOGNOTE("Fault injection armed: WLAN disassociation in %u s", nDelaySeconds);
	LCDLog(TLCDLogType::Warning, "Net drop in %us", nDelaySeconds);
}

void CMT32Pi::UpdateNetworkFaultInjection()
{
	if (!m_bNetDropPending)
		return;

	if (static_cast<int>(CTimer::Get()->GetTicks() - m_nNetDropTick) < 0)
		return;

	m_bNetDropPending = false;

	LOGNOTE("Fault injection: forcing a WLAN disassociation");
	if (!m_WLAN.Control("disassoc 1"))
		LOGWARN("Fault injection: the driver refused the disassociation");

	// Consume the trigger: the same card must not drop the link again after the
	// automatic restart it is about to cause.
	FIL File;
	if (f_open(&File, NetDropTriggerFile, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK)
	{
		UINT nWritten = 0;
		f_write(&File, "done", 4, &nWritten);
		f_close(&File);
	}
}

void CMT32Pi::OnAppleMIDIDataReceived(const u8* pData, size_t nSize)
{
	if (nSize == 0)
		return;

	if (m_AppleMIDIRxBuffer.Enqueue(pData, nSize) != nSize)
		LOGWARN("AppleMIDI overrun error!");
}

void CMT32Pi::OnUDPMIDIDataReceived(const u8* pData, size_t nSize)
{
	if (nSize == 0)
		return;

	if (m_UDPMIDIRxBuffer.Enqueue(pData, nSize) != nSize)
		LOGWARN("UDP MIDI overrun error!");
}

void CMT32Pi::UpdateMIDI()
{
	size_t nBytes;
	u8 Buffer[MIDIRxBufferSize];
	bool bGotMIDI = false;

	// Read MIDI messages from serial device or ring buffer
	if (m_bSerialMIDIEnabled)
		nBytes = ReceiveSerialMIDI(Buffer, sizeof(Buffer));
	else if (m_pUSBSerialDevice)
	{
		const int nResult = m_pUSBSerialDevice->Read(Buffer, sizeof(Buffer));
		nBytes = nResult > 0 ? static_cast<size_t>(nResult) : 0;
	}
	else
		nBytes = m_MIDIRxBuffer.Dequeue(Buffer, sizeof(Buffer));

	if (nBytes > 0)
	{
		ParseMIDIBytes(Buffer, nBytes);
		bGotMIDI = true;
	}

	// Drain the network ingress queues here, on the main task, so that the
	// synth and the UI are never touched from a network task.
	m_bParsingNetworkMIDI = true;
	while ((nBytes = m_UDPMIDIRxBuffer.Dequeue(Buffer, sizeof(Buffer))) > 0)
	{
		ParseMIDIBytes(Buffer, nBytes);
		bGotMIDI = true;
	}
	while ((nBytes = m_AppleMIDIRxBuffer.Dequeue(Buffer, sizeof(Buffer))) > 0)
	{
		ParseMIDIBytes(Buffer, nBytes);
		bGotMIDI = true;
	}
	m_bParsingNetworkMIDI = false;

	if (!bGotMIDI)
		return;

	// Reset the Active Sense timer
	m_nActiveSenseTime = m_pTimer->GetTicks();
}

void CMT32Pi::PurgeMIDIBuffers()
{
	size_t nBytes;
	u8 Buffer[MIDIRxBufferSize];

	// Process MIDI messages from all devices/ring buffers, but ignore note-ons
	while (m_bSerialMIDIEnabled && (nBytes = ReceiveSerialMIDI(Buffer, sizeof(Buffer))) > 0)
		ParseMIDIBytes(Buffer, nBytes, true);

	while (m_pUSBSerialDevice && (nBytes = m_pUSBSerialDevice->Read(Buffer, sizeof(Buffer))) > 0)
		ParseMIDIBytes(Buffer, nBytes, true);

	while ((nBytes = m_MIDIRxBuffer.Dequeue(Buffer, sizeof(Buffer))) > 0)
		ParseMIDIBytes(Buffer, nBytes, true);

	m_bParsingNetworkMIDI = true;
	while ((nBytes = m_UDPMIDIRxBuffer.Dequeue(Buffer, sizeof(Buffer))) > 0)
		ParseMIDIBytes(Buffer, nBytes, true);
	while ((nBytes = m_AppleMIDIRxBuffer.Dequeue(Buffer, sizeof(Buffer))) > 0)
		ParseMIDIBytes(Buffer, nBytes, true);
	m_bParsingNetworkMIDI = false;
}

size_t CMT32Pi::ReceiveSerialMIDI(u8* pOutData, size_t nSize)
{
	// Read serial MIDI data
	int nResult = m_pSerial->Read(pOutData, nSize);

	// No data
	if (nResult == 0)
		return 0;

	// Error
	if (nResult < 0)
	{
		if (m_pConfig->SystemVerbose)
		{
			const char* pErrorString;
			switch (nResult)
			{
				case -SERIAL_ERROR_BREAK:
					pErrorString = "UART break error!";
					break;

				case -SERIAL_ERROR_OVERRUN:
					pErrorString = "UART overrun error!";
					break;

				case -SERIAL_ERROR_FRAMING:
					pErrorString = "UART framing error!";
					break;

				default:
					pErrorString = "Unknown UART error!";
					break;
			}

			LOGWARN(pErrorString);
			LCDLog(TLCDLogType::Warning, pErrorString);
		}

		return 0;
	}

	// Replay received MIDI data out via the serial port ('software thru')
	if (m_pConfig->MIDIGPIOThru)
	{
		int nSendResult = m_pSerial->Write(pOutData, nResult);
		if (nSendResult != nResult)
		{
			LOGERR("received %d bytes, but only sent %d bytes", nResult, nSendResult);
			LCDLog(TLCDLogType::Error, "UART TX error!");
		}
	}

	return static_cast<size_t>(nResult);
}

void CMT32Pi::ProcessEventQueue()
{
	TEvent Buffer[EventQueueSize];
	const size_t nEvents = m_EventQueue.Dequeue(Buffer, sizeof(Buffer));

	// We got some events, wake up
	if (nEvents > 0)
		Awaken();

	for (size_t i = 0; i < nEvents; ++i)
	{
		const TEvent& Event = Buffer[i];

		switch (Event.Type)
		{
			case TEventType::Button:
				ProcessButtonEvent(Event.Button);
				break;

			case TEventType::SwitchSynth:
				SwitchSynth(Event.SwitchSynth.Synth);
				break;

			case TEventType::SwitchMT32ROMSet:
				SwitchMT32ROMSet(Event.SwitchMT32ROMSet.ROMSet);
				break;

			case TEventType::SwitchSoundFont:
				DeferSwitchSoundFont(Event.SwitchSoundFont.Index);
				break;

			case TEventType::AllSoundOff:
				if (m_pMT32Synth)
					m_pMT32Synth->AllSoundOff();
				if (m_pSoundFontSynth)
					m_pSoundFontSynth->AllSoundOff();
				break;

			case TEventType::DisplayImage:
				m_UserInterface.DisplayImage(Event.DisplayImage.Image);
				break;

			case TEventType::Encoder:
				SetMasterVolume(m_nMasterVolume + Event.Encoder.nDelta);
				break;
		}
	}
}

void CMT32Pi::ProcessButtonEvent(const TButtonEvent& Event)
{
	if (Event.Button == TButton::EncoderButton)
	{
		LCDLog(TLCDLogType::Notice, "Enc. button %s", Event.bPressed ? "PRESSED" : "RELEASED");
		return;
	}

	if (!Event.bPressed)
		return;

	if (Event.Button == TButton::Button1 && !Event.bRepeat)
	{
		// Swap synths
		if (m_pCurrentSynth == m_pMT32Synth)
			SwitchSynth(TSynth::SoundFont);
		else
			SwitchSynth(TSynth::MT32);
	}
	else if (Event.Button == TButton::Button2 && !Event.bRepeat)
	{
		if (m_pCurrentSynth == m_pMT32Synth)
			NextMT32ROMSet();
		else
		{
			// Next SoundFont
			const size_t nSoundFonts = m_pSoundFontSynth->GetSoundFontManager().GetSoundFontCount();

			if (!nSoundFonts)
				LCDLog(TLCDLogType::Error, "No SoundFonts!");
			else
			{
				size_t nNextSoundFont;
				if (m_bDeferredSoundFontSwitchFlag)
					nNextSoundFont = (m_nDeferredSoundFontSwitchIndex + 1) % nSoundFonts;
				else
				{
					// Current SoundFont was probably on a USB stick that has since been removed
					const size_t nCurrentSoundFont = m_pSoundFontSynth->GetSoundFontIndex();
					if (nCurrentSoundFont > nSoundFonts)
						nNextSoundFont = 0;
					else
						nNextSoundFont = (nCurrentSoundFont + 1) % nSoundFonts;
				}

				DeferSwitchSoundFont(nNextSoundFont);
			}
		}
	}
	else if (Event.Button == TButton::Button3)
	{
		SetMasterVolume(m_nMasterVolume - 1);
	}
	else if (Event.Button == TButton::Button4)
	{
		SetMasterVolume(m_nMasterVolume + 1);
	}
}

void CMT32Pi::SwitchSynth(TSynth NewSynth)
{
	CSynthBase* pNewSynth = nullptr;

	if (NewSynth == TSynth::MT32)
		pNewSynth = m_pMT32Synth;
	else if (NewSynth == TSynth::SoundFont)
		pNewSynth = m_pSoundFontSynth;

	if (pNewSynth == nullptr)
	{
		LCDLog(TLCDLogType::Warning, "Synth unavailable!");
		return;
	}

	if (pNewSynth == m_pCurrentSynth)
	{
		LCDLog(TLCDLogType::Warning, "Already active!");
		return;
	}

	m_pCurrentSynth->AllSoundOff();
	m_pCurrentSynth = pNewSynth;
	const char* pMode = NewSynth == TSynth::MT32 ? "MT-32 mode" : "SoundFont mode";
	LOGNOTE("Switching to %s", pMode);
	LCDLog(TLCDLogType::Notice, pMode);
}

void CMT32Pi::SwitchMT32ROMSet(TMT32ROMSet ROMSet)
{
	if (m_pMT32Synth == nullptr)
		return;

	LOGNOTE("Switching to ROM set %d", static_cast<u8>(ROMSet));
	if (m_pMT32Synth->SwitchROMSet(ROMSet) && m_pCurrentSynth == m_pMT32Synth)
		m_pMT32Synth->ReportStatus();
}

void CMT32Pi::NextMT32ROMSet()
{
	if (m_pMT32Synth == nullptr)
		return;

	LOGNOTE("Switching to next ROM set");

	if (m_pMT32Synth->NextROMSet() && m_pCurrentSynth == m_pMT32Synth)
		m_pMT32Synth->ReportStatus();
}

void CMT32Pi::SwitchSoundFont(size_t nIndex)
{
	if (m_pSoundFontSynth == nullptr)
		return;

	LOGNOTE("Switching to SoundFont %d", nIndex);
	if (m_pSoundFontSynth->SwitchSoundFont(nIndex))
	{
		// Handle any MIDI data that has been queued up while busy
		PurgeMIDIBuffers();

		if (m_pCurrentSynth == m_pSoundFontSynth)
			m_pSoundFontSynth->ReportStatus();
	}
}

void CMT32Pi::DeferSwitchSoundFont(size_t nIndex)
{
	if (m_pSoundFontSynth == nullptr)
		return;

	const char* pName = m_pSoundFontSynth->GetSoundFontManager().GetSoundFontName(nIndex);
	LCDLog(TLCDLogType::Notice, "SF %ld: %s", nIndex, pName ? pName : "- N/A -");
	m_nDeferredSoundFontSwitchIndex = nIndex;
	m_nDeferredSoundFontSwitchTime  = CTimer::Get()->GetTicks();
	m_bDeferredSoundFontSwitchFlag  = true;
}

void CMT32Pi::SetMasterVolume(s32 nVolume)
{
	m_nMasterVolume = Utility::Clamp(nVolume, 0, 100);

	if (m_pMT32Synth)
		m_pMT32Synth->SetMasterVolume(m_nMasterVolume);
	if (m_pSoundFontSynth)
		m_pSoundFontSynth->SetMasterVolume(m_nMasterVolume);

	if (m_pCurrentSynth == m_pSoundFontSynth)
		LCDLog(TLCDLogType::Notice, "Volume: %d", m_nMasterVolume);
}

void CMT32Pi::LEDOn()
{
	m_pActLED->On();
	m_nLEDOnTime = m_pTimer->GetTicks();
	m_bLEDOn = true;
}

void CMT32Pi::LCDLog(TLCDLogType Type, const char* pFormat...)
{
	if (!m_pLCD)
		return;

	char Buffer[256];

	va_list Args;
	va_start(Args, pFormat);
	vsnprintf(Buffer, sizeof(Buffer), pFormat, Args);
	va_end(Args);

	// LCD task hasn't started yet; print directly
	if (Type == TLCDLogType::Startup)
	{
		if (m_pLCD->GetType() == CLCD::TType::Graphical && !m_pConfig->SystemVerbose)
			return;

		u8 nOffsetX = CUserInterface::CenterMessageOffset(*m_pLCD, Buffer);
		m_pLCD->Print(Buffer, nOffsetX, 1, true, true);
	}

	// Let LCD task pick up the message in its next update
	else
		m_UserInterface.ShowSystemMessage(Buffer, Type == TLCDLogType::Spinner);
}

const char* CMT32Pi::GetNetworkDeviceShortName() const
{
	switch (m_pConfig->NetworkMode)
	{
		case CConfig::TNetworkMode::Ethernet:	return "Ether";
		case CConfig::TNetworkMode::WiFi:	return "WiFi";
		default:				return "None";
	}
}

void CMT32Pi::EventHandler(const TEvent& Event)
{
	assert(s_pThis != nullptr);

	// Enqueue event
	s_pThis->m_EventQueue.Enqueue(Event);
}

void CMT32Pi::USBMIDIDeviceRemovedHandler(CDevice* pDevice, void* pContext)
{
	assert(s_pThis != nullptr);

	void** pDevicePointer = reinterpret_cast<void**>(pContext);
	*pDevicePointer = nullptr;

	// Re-enable serial MIDI if not in-use by logger and no other MIDI devices available
	if (s_pThis->m_bSerialMIDIAvailable && !(s_pThis->m_pUSBMIDIDevice || s_pThis->m_pUSBSerialDevice || s_pThis->m_pPisound))
	{
		LOGNOTE("Using serial MIDI interface");
		s_pThis->m_bSerialMIDIEnabled = true;
	}
}

// The following handlers are called from interrupt context, enqueue into ring buffer for main thread
void CMT32Pi::USBMIDIPacketHandler(unsigned nCable, u8* pPacket, unsigned nLength)
{
	IRQMIDIReceiveHandler(pPacket, nLength);
}

void CMT32Pi::SoundNeedDataHandler(void* pParam)
{
	CMT32Pi* const pThis = static_cast<CMT32Pi*>(pParam);
	if (!pThis)
		return;

	pThis->m_bAudioDataNeeded = true;
	++pThis->m_nAudioNeedDataCalls;
	DataMemBarrier();
	SendEvent();
}

void CMT32Pi::IRQMIDIReceiveHandler(const u8* pData, size_t nSize)
{
	assert(s_pThis != nullptr);

	// Enqueue data into ring buffer
	if (s_pThis->m_MIDIRxBuffer.Enqueue(pData, nSize) != nSize)
	{
		static const char* pErrorString = "MIDI overrun error!";
		LOGWARN(pErrorString);
		s_pThis->LCDLog(TLCDLogType::Error, pErrorString);
	}
}

void CMT32Pi::PanicHandler()
{
	CMT32Pi* const pThis = s_pThis;
	if (!pThis)
	{
		CBcmWatchdog Watchdog;
		Watchdog.Restart();
		return;
	}

	// Stop the other cores, but do not wait forever for a task that may itself
	// be the reason we are panicking.
	pThis->m_bRunning = false;
	const unsigned int nStopStart = CTimer::GetClockTicks();
	while (!pThis->m_bUITaskDone && (CTimer::GetClockTicks() - nStopStart) < 100000)
		;

	// Extract the last complete log message. The logger buffer is 16 KiB; a
	// 512-byte window is enough for the panic line and keeps this handler safe
	// on any core's stack.
	char Buffer[512];
	const int nRead = CLogger::Get()->Read(Buffer, sizeof(Buffer) - 1, false);
	Buffer[nRead > 0 ? nRead : 0] = '\0';

	char* pMessageStart = strrchr(Buffer, '\n');
	if (pMessageStart)
		*pMessageStart = '\0';

	pMessageStart = strrchr(Buffer, '\n');
	if (pMessageStart)
		++pMessageStart;
	else
		pMessageStart = Buffer;

	// Skip past timestamp and log source, kill color control characters
	char* pColon = strstr(pMessageStart, ": ");
	if (pColon)
		pMessageStart = pColon + 2;

	char* pMessageEnd = strstr(pMessageStart, "\x1B[0m");
	if (pMessageEnd)
		*pMessageEnd = '\0';

	if (*pMessageStart == '\0')
		pMessageStart = const_cast<char*>("Unknown panic");

	// No display: log is already on the serial port, reboot immediately.
	if (!pThis->m_pLCD)
	{
		CBcmWatchdog Watchdog;
		Watchdog.Restart();
		return;
	}

	const char* pGuru = "Guru Meditation:";
	u8 nOffsetX = CUserInterface::CenterMessageOffset(*pThis->m_pLCD, pGuru);
	pThis->m_pLCD->Clear(true);
	pThis->m_pLCD->Print(pGuru, nOffsetX, 0, true, true);

	const size_t nMessageLength = strlen(pMessageStart);
	size_t nCurrentScrollOffset = 0;
	const char* pGuruFlash = pGuru;
	bool bFlash = false;

	unsigned int nTicks = CTimer::GetClockTicks();
	unsigned int nPanicStart = nTicks;
	unsigned int nFlashTime = nTicks;
	unsigned int nScrollTime = nTicks;

	const u8 nWidth = pThis->m_pLCD->Width();
	const u8 nHeight = pThis->m_pLCD->Height();

	// Keep the message on screen long enough to photograph, then reboot rather
	// than leaving a silent, unresponsive device behind.
	constexpr unsigned int PanicDisplayMillis = 5000;

	// TODO: API for getting width in pixels/characters for a string
	const bool bGraphical = pThis->m_pLCD->GetType() == CLCD::TType::Graphical;
	const size_t nCharWidth = bGraphical ? 20 : nWidth;

	while (true)
	{
		pThis->m_pLCD->Clear(false);
		nTicks = CTimer::GetClockTicks();

		if (Utility::TicksToMillis(nTicks - nFlashTime) > 1000)
		{
			bFlash = !bFlash;
			nFlashTime = nTicks;
		}

		if (nMessageLength > nCharWidth)
		{
			if (nMessageLength - nCurrentScrollOffset > nCharWidth)
			{
				const unsigned int nTimeout = nCurrentScrollOffset == 0 ? 1500 : 175;
				if (Utility::TicksToMillis(nTicks - nScrollTime) >= nTimeout)
				{
					++nCurrentScrollOffset;
					nScrollTime = nTicks;
				}
			}
			else if (Utility::TicksToMillis(nTicks - nScrollTime) >= 3000)
			{
				nCurrentScrollOffset = 0;
				nScrollTime = nTicks;
			}
		}

		if (Utility::TicksToMillis(nTicks - nPanicStart) > PanicDisplayMillis)
			break;

		if (!bGraphical)
			pGuruFlash = bFlash ? "" : pGuru;

		nOffsetX = CUserInterface::CenterMessageOffset(*pThis->m_pLCD, pGuruFlash);
		pThis->m_pLCD->Print(pGuruFlash, nOffsetX, 0, true, false);
		pThis->m_pLCD->Print(pMessageStart + nCurrentScrollOffset, 0, 1, true, false);

		if (bGraphical && bFlash)
		{
			pThis->m_pLCD->DrawFilledRect(0, 0, nWidth - 1, 1);
			pThis->m_pLCD->DrawFilledRect(0, nHeight - 1, nWidth - 1, nHeight - 2);
			pThis->m_pLCD->DrawFilledRect(0, 0, 1, nHeight - 1);
			pThis->m_pLCD->DrawFilledRect(nWidth - 1, 0, nWidth - 2, nHeight - 1);
		}

		pThis->m_pLCD->Flip();
	}

	pThis->m_pLCD->Clear(true);
	const char* pMessage = "Rebooting...";
	nOffsetX = CUserInterface::CenterMessageOffset(*pThis->m_pLCD, pMessage);
	pThis->m_pLCD->Print(pMessage, nOffsetX, 0, true, true);

	CBcmWatchdog Watchdog;
	Watchdog.Restart();
}
