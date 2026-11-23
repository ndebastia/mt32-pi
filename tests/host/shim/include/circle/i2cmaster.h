//
// i2cmaster.h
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

// Fake Circle: I2C master backed by an optional test-controlled slave model.
//
// Without a model, writes succeed and reads return zeros, as before. A test
// installs a CI2CDeviceModel with SetI2CDeviceModel() to simulate real
// hardware (tests/host/support/misterbus.* models a MiSTer FPGA core). The
// hook lives in the shim so the product sources stay free of test code.
#ifndef _circle_i2cmaster_h
#define _circle_i2cmaster_h

#include <circle/types.h>
#include <cstring>

class CI2CDeviceModel
{
public:
	virtual ~CI2CDeviceModel() {}

	// Complete transactions, as Circle's CI2CMaster exposes them. A return
	// value < 0 means the address (or a byte) was not acknowledged.
	virtual int Read(u8 ucAddress, void* pBuffer, unsigned nCount) = 0;
	virtual int Write(u8 ucAddress, const void* pBuffer, unsigned nCount) = 0;
	virtual int WriteReadRepeatedStart(u8 ucAddress, const void* pWriteBuffer, unsigned nWriteCount,
					   void* pReadBuffer, unsigned nReadCount) = 0;
};

inline CI2CDeviceModel*& I2CDeviceModelSlot()
{
	static CI2CDeviceModel* pModel = nullptr;
	return pModel;
}

inline void SetI2CDeviceModel(CI2CDeviceModel* pModel)
{
	I2CDeviceModelSlot() = pModel;
}

class CI2CMaster
{
public:
	CI2CMaster(unsigned nDevice = 1, boolean bFastMode = FALSE, unsigned nConfig = 0) {}
	boolean Initialize() { return TRUE; }

	// Records the clock so a test can assert what was configured.
	void SetClock(unsigned nClockSpeed) { m_nClockSpeed = nClockSpeed; }
	unsigned GetClock() const { return m_nClockSpeed; }

	int Read(u8 ucAddress, void* pBuffer, unsigned nCount)
	{
		if (CI2CDeviceModel* const pModel = I2CDeviceModelSlot())
			return pModel->Read(ucAddress, pBuffer, nCount);

		memset(pBuffer, 0, nCount);
		return static_cast<int>(nCount);
	}
	int Write(u8 ucAddress, const void* pBuffer, unsigned nCount)
	{
		if (CI2CDeviceModel* const pModel = I2CDeviceModelSlot())
			return pModel->Write(ucAddress, pBuffer, nCount);

		return static_cast<int>(nCount);
	}

	int WriteReadRepeatedStart(u8 ucAddress, const void* pWriteBuffer, unsigned nWriteCount,
				   void* pReadBuffer, unsigned nReadCount)
	{
		if (CI2CDeviceModel* const pModel = I2CDeviceModelSlot())
			return pModel->WriteReadRepeatedStart(ucAddress, pWriteBuffer, nWriteCount,
							      pReadBuffer, nReadCount);

		memset(pReadBuffer, 0, nReadCount);
		return static_cast<int>(nReadCount);
	}

private:
	unsigned m_nClockSpeed = 0;
};

#endif
