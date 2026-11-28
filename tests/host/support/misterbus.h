//
// misterbus.h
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

// Host-side simulation of the MiSTer side of the link.
//
// This models the `i2c_slave` block of sys/mt32pi.sv (MiSTer-devel,
// ao486_MiSTer; the same module is copied into the Minimig, AtariST and
// X68000 cores), not an idealised protocol:
//
// - the FPGA is a slave at 0x45 (3-byte synth configuration) and 0x3c (it
//   snoops every byte the Pi writes to its OLED, to mirror it on screen);
// - a read of 0x45 returns mode/ROM set/SoundFont, and completing the third
//   byte clears the core's reset request;
// - a write of 0x45 latches the three bytes and toggles mt32_newmode;
// - every 0x3c transaction starts its byte counter at zero: the first byte is
//   the display control byte, and only a control byte with bits [7:6] == 01
//   makes the following bytes frame data. The core rebuilds a 1024-byte
//   mirror from that one burst, and lcd_sz (32 vs 64 rows) is derived from the
//   final counter value, which is why only a whole-frame write reconstructs
//   the display.
//
// The I2S side is modelled by MisterI2SWord(): the receiver latches the first
// 16 bit clocks of each slot and stops (i2s_proc, `~i2s_cnt[4]`).
#ifndef _pim32_misterbus_h
#define _pim32_misterbus_h

#include <circle/i2cmaster.h>
#include <circle/types.h>

#include <array>
#include <mutex>
#include <vector>

namespace pim32
{
	// The 16-bit word the MiSTer I2S receiver keeps from a 32-bit slot.
	// The peripheral shifts a little-endian s32 MSB first, so the first
	// 16 bits are the upper half of the word.
	inline u16 MisterI2SWord(const u8* pSlot)
	{
		return static_cast<u16>((static_cast<u32>(pSlot[3]) << 8) | pSlot[2]);
	}

	class CMisterBusModel : public CI2CDeviceModel
	{
	public:
		static constexpr u8 MisterAddress  = 0x45;
		static constexpr u8 DisplayAddress = 0x3C;
		static constexpr size_t MirrorSize = 128 * 64 / 8;

		struct TTransaction
		{
			u8 Address;
			std::vector<u8> Data;
		};

		// Core-side inputs; what MiSTer Main would drive from the OSD
		void SetPresent(bool bPresent);
		void SetFloating(bool bFloating);		// ACK, but every byte reads 0xFF
		void SetRejectWrites(bool bReject);		// reads work, writes are NAKed
		void SetRequestedMode(u8 nMode);		// 0xA1 MT-32, 0xA2 SoundFont
		void SetRequestedROMSet(u8 nROMSet);		// three bits (S270); 0-4 are valid
		void SetRequestedSoundFont(u8 nIndex);
		void SetReset(bool bReset);			// "Reset Hanging Notes"

		// Core-side state after the Pi's writes
		u8 WrittenMode() const;
		u8 WrittenROMSet() const;
		u8 WrittenSoundFont() const;
		unsigned ModeWrites() const;			// mt32_newmode toggles

		// OLED mirror rebuilt the way the core does it
		std::array<u8, MirrorSize> Mirror() const;
		unsigned MirrorUpdates() const;
		size_t LastMirrorDataBytes() const;		// bytes after the control byte
		bool MirrorIsFullFrame() const;
		bool MirrorIs64Rows() const;

		// Bus observation
		std::vector<TTransaction> Transactions() const;
		std::vector<u8> LastWrite(u8 nAddress) const;
		unsigned ReadCount(u8 nAddress) const;
		unsigned WriteCount(u8 nAddress) const;
		bool IllegalDisplayRead() const;		// a read of 0x3c while listening

		// CI2CDeviceModel
		virtual int Read(u8 ucAddress, void* pBuffer, unsigned nCount) override;
		virtual int Write(u8 ucAddress, const void* pBuffer, unsigned nCount) override;
		virtual int WriteReadRepeatedStart(u8 ucAddress, const void* pWriteBuffer, unsigned nWriteCount,
						   void* pReadBuffer, unsigned nReadCount) override;

	private:
		mutable std::mutex m_Lock;

		bool m_bPresent = false;
		bool m_bFloating = false;
		bool m_bRejectWrites = false;

		u8 m_nRequestedMode = 0xA1;
		u8 m_nRequestedROMSet = 0;
		u8 m_nRequestedSoundFont = 0;
		bool m_bReset = false;

		u8 m_nWrittenMode = 0xA1;
		u8 m_nWrittenROMSet = 0;
		u8 m_nWrittenSoundFont = 0xFF;
		unsigned m_nModeWrites = 0;

		std::array<u8, MirrorSize> m_Mirror{};
		unsigned m_nMirrorUpdates = 0;
		size_t m_nLastMirrorDataBytes = 0;
		bool m_bMirrorIsFullFrame = false;
		bool m_bMirrorIs64Rows = false;
		bool m_bIllegalDisplayRead = false;

		std::vector<TTransaction> m_Transactions;
		unsigned m_nReads45 = 0;
		unsigned m_nReads3C = 0;
		unsigned m_nWrites45 = 0;
		unsigned m_nWrites3C = 0;

		void RecordTransaction(u8 nAddress, const u8* pData, unsigned nCount);
	};
}

#endif
