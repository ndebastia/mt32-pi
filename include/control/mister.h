//
// mister.h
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

#ifndef _mister_h
#define _mister_h

#include <circle/i2cmaster.h>
#include <circle/types.h>

#include "event.h"
#include "misterstatus.h"
#include "synth/synth.h"

class CMisterControl
{
public:
	CMisterControl(CI2CMaster* pI2CMaster, TEventQueue& EventQueue);

	void Update(const TMisterStatus& SystemStatus);

	// Diagnostics: what the link actually saw. IsActive() is only true after a
	// valid status has been read, so it separates "no MiSTer on the bus" from
	// "MiSTer talking but asking for the wrong thing".
	bool IsActive() const { return bMisterActive; }
	const TMisterStatus& GetLastReadStatus() const { return m_LastReadStatus; }
	unsigned GetReadErrors() const { return m_nReadErrors; }
	unsigned GetWrites() const { return m_nWrites; }

	// Raw Circle return codes. Read() returns the byte count on success and a
	// negative value when the slave does not acknowledge, so this separates
	// "nothing on the bus" from "slave acknowledged but drove 0xFF".
	int GetLastReadResult() const { return m_nLastReadResult; }
	int GetLastWriteResult() const { return m_nLastWriteResult; }
	int GetLastFailedReadResult() const { return m_nLastFailedReadResult; }
	const TMisterStatus& GetLastFailedReadStatus() const { return m_LastFailedReadStatus; }

private:
	bool WriteConfigToMister(const TMisterStatus& NewStatus);
	void ResetState();
	void ApplyConfig(const TMisterStatus& NewStatus, const TMisterStatus& SystemStatus);
	void EnqueueDisplayImageEvent();
	void EnqueueAllSoundOffEvent();

	CI2CMaster* m_pI2CMaster;
	TEventQueue* m_pEventQueue;

	bool bMisterActive;
	TMisterStatus m_LastSystemStatus;
	TMisterStatus m_LastMisterStatus;
	TMisterStatus m_LastReadStatus;
	unsigned m_nReadErrors;
	unsigned m_nWrites;
	int m_nLastReadResult;
	int m_nLastWriteResult;
	int m_nLastFailedReadResult;
	TMisterStatus m_LastFailedReadStatus;

	// A single noisy I2C read must not change the synth. Changes must be seen
	// twice in a row before they are applied, and read errors are debounced so
	// that a transient bus glitch does not silence all notes. Writes are
	// debounced the same way: a read that still succeeds proves the link is
	// alive, so one unacknowledged config write must be retried, not treated as
	// a dead link.
	TMisterStatus m_PendingStatus;
	unsigned int m_nPendingCount;
	unsigned int m_nConsecutiveErrors;
	unsigned int m_nConsecutiveWriteErrors;
	unsigned int m_nBackoffPolls;

	// The logo is shown on the transition to active. On a noisy bus that
	// transition can repeat every few hundred milliseconds, which floods the
	// display with the same image; rate-limit it.
	bool m_bLogoShown;
	unsigned m_nLogoTicks;
};

#endif
