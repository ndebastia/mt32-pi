//
// misterbus.cpp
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

// Simulation of the MiSTer side of the link; see misterbus.h for the mapping
// to sys/mt32pi.sv.

#include "misterbus.h"

#include <cstring>

namespace pim32
{
	namespace
	{
		// Circle returns -2 when a slave does not acknowledge its address.
		constexpr int NAK = -2;
	}

	void CMisterBusModel::SetPresent(bool bPresent)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		m_bPresent = bPresent;
	}

	void CMisterBusModel::SetFloating(bool bFloating)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		m_bFloating = bFloating;
	}

	void CMisterBusModel::SetRequestedMode(u8 nMode)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		m_nRequestedMode = nMode;
	}

	void CMisterBusModel::SetRejectWrites(bool bReject)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		m_bRejectWrites = bReject;
	}

	void CMisterBusModel::SetRequestedROMSet(u8 nROMSet)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		m_nRequestedROMSet = nROMSet & 0x07;
	}

	void CMisterBusModel::SetRequestedSoundFont(u8 nIndex)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		m_nRequestedSoundFont = nIndex;
	}

	void CMisterBusModel::SetReset(bool bReset)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		m_bReset = bReset;
	}

	u8 CMisterBusModel::WrittenMode() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_nWrittenMode;
	}

	u8 CMisterBusModel::WrittenROMSet() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_nWrittenROMSet;
	}

	u8 CMisterBusModel::WrittenSoundFont() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_nWrittenSoundFont;
	}

	unsigned CMisterBusModel::ModeWrites() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_nModeWrites;
	}

	std::array<u8, CMisterBusModel::MirrorSize> CMisterBusModel::Mirror() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_Mirror;
	}

	unsigned CMisterBusModel::MirrorUpdates() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_nMirrorUpdates;
	}

	size_t CMisterBusModel::LastMirrorDataBytes() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_nLastMirrorDataBytes;
	}

	bool CMisterBusModel::MirrorIsFullFrame() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_bMirrorIsFullFrame;
	}

	bool CMisterBusModel::MirrorIs64Rows() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_bMirrorIs64Rows;
	}

	std::vector<CMisterBusModel::TTransaction> CMisterBusModel::Transactions() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_Transactions;
	}

	std::vector<u8> CMisterBusModel::LastWrite(u8 nAddress) const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);

		for (auto It = m_Transactions.rbegin(); It != m_Transactions.rend(); ++It)
			if (It->Address == nAddress)
				return It->Data;

		return {};
	}

	unsigned CMisterBusModel::ReadCount(u8 nAddress) const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return nAddress == DisplayAddress ? m_nReads3C : nAddress == MisterAddress ? m_nReads45 : 0;
	}

	unsigned CMisterBusModel::WriteCount(u8 nAddress) const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return nAddress == DisplayAddress ? m_nWrites3C : nAddress == MisterAddress ? m_nWrites45 : 0;
	}

	bool CMisterBusModel::IllegalDisplayRead() const
	{
		std::lock_guard<std::mutex> Guard(m_Lock);
		return m_bIllegalDisplayRead;
	}

	void CMisterBusModel::RecordTransaction(u8 nAddress, const u8* pData, unsigned nCount)
	{
		TTransaction Transaction;
		Transaction.Address = nAddress;
		if (pData && nCount)
			Transaction.Data.assign(pData, pData + nCount);
		m_Transactions.push_back(std::move(Transaction));
	}

	int CMisterBusModel::Read(u8 ucAddress, void* pBuffer, unsigned nCount)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);

		if (!m_bPresent)
			return NAK;

		u8* const pBytes = static_cast<u8*>(pBuffer);
		if (!pBytes || nCount == 0)
			return NAK;

		if (ucAddress == MisterAddress)
		{
			++m_nReads45;

			// mode_req = reset_r ? 0xA0 : mt32_mode_req ? 0xA2 : 0xA1;
			// rom_req  = {6'd0, mt32_rom_req};  sf_req = mt32_sf_req.
			// Bits past the third byte stay high (sda_out is released).
			for (unsigned i = 0; i < nCount; ++i)
			{
				if (m_bFloating || i > 2)
					pBytes[i] = 0xFF;
				else if (i == 0)
					pBytes[i] = m_bReset ? 0xA0 : (m_nRequestedMode == 0xA2 ? 0xA2 : 0xA1);
				else if (i == 1)
					pBytes[i] = m_nRequestedROMSet & 0x07;
				else
					pBytes[i] = m_nRequestedSoundFont;
			}

			// The third byte of a read clears the core's reset request.
			if (nCount >= 3)
				m_bReset = false;

			return static_cast<int>(nCount);
		}

		if (ucAddress == DisplayAddress)
		{
			// The core acknowledges 0x3c but does not drive data on a read
			// (the read path is gated by ~disp). With a real OLED on the same
			// address this is a two-driver bus, so the Pi must never read it.
			++m_nReads3C;
			m_bIllegalDisplayRead = true;
			return NAK;
		}

		return NAK;
	}

	int CMisterBusModel::Write(u8 ucAddress, const void* pBuffer, unsigned nCount)
	{
		std::lock_guard<std::mutex> Guard(m_Lock);

		if (!m_bPresent || m_bRejectWrites)
			return NAK;

		const u8* const pBytes = static_cast<const u8*>(pBuffer);

		if (ucAddress == MisterAddress)
		{
			++m_nWrites45;
			RecordTransaction(ucAddress, pBytes, nCount);

			// bcnt restarts at zero on the address match: byte 1 is the mode,
			// 2 the ROM set, 3 the SoundFont; the third byte latches the new
			// configuration and toggles mt32_newmode.
			for (unsigned i = 0; i < nCount && i < 3; ++i)
			{
				if (i == 0)
					m_nWrittenMode = pBytes[i];
				else if (i == 1)
					m_nWrittenROMSet = pBytes[i];
				else
					m_nWrittenSoundFont = pBytes[i];
			}

			if (nCount >= 3)
				++m_nModeWrites;

			return static_cast<int>(nCount);
		}

		if (ucAddress == DisplayAddress)
		{
			++m_nWrites3C;
			RecordTransaction(ucAddress, pBytes, nCount);

			// i2c_slave: bcnt starts at 0 at the address match. At bcnt == 1
			// the byte is the control byte; dispdata is only set when its bits
			// [7:6] are 01. Every later byte lands at lcd_data[bcnt - 2].
			bool bDispData = false;
			for (unsigned i = 0; i < nCount; ++i)
			{
				const unsigned nBcnt = i + 1;
				if (nBcnt == 1)
					bDispData = (pBytes[i] & 0xC0) == 0x40;
				else if (bDispData)
					m_Mirror[(nBcnt - 2) & (MirrorSize - 1)] = pBytes[i];
			}

			// STOP: lcd_sz <= ~bcnt[9]; the update strobe toggles when a frame
			// was received. bcnt has advanced once per data byte past the
			// address.
			if (bDispData)
			{
				const unsigned nBcntAfter = nCount + 1;
				m_bMirrorIs64Rows = ((nBcntAfter >> 9) & 1) == 0;
				m_nLastMirrorDataBytes = nCount > 0 ? nCount - 1 : 0;
				m_bMirrorIsFullFrame = m_nLastMirrorDataBytes >= MirrorSize;
				++m_nMirrorUpdates;
			}

			return static_cast<int>(nCount);
		}

		return NAK;
	}

	int CMisterBusModel::WriteReadRepeatedStart(u8 ucAddress, const void* pWriteBuffer, unsigned nWriteCount,
						    void* pReadBuffer, unsigned nReadCount)
	{
		(void) ucAddress;
		(void) pWriteBuffer;
		(void) nWriteCount;
		(void) pReadBuffer;
		(void) nReadCount;
		return NAK;
	}
}
