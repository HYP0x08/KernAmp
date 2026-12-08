#pragma once

#include <cstdint>

#include "registers.h"
#include "types.h"

namespace dsp56k
{
	class DSP;

	class JitDspMode
	{
	public:
		static constexpr uint32_t Uninitialized = 0xffffffff;

		//                                                   SR_CP1 | SR_CP0 | SR_RM | SR_SM | SR_CE | SR_EMA | SR_SA | SR_FV | SR_LF | SR_DM | SR_SC | __SR_12 | SR_S1 | SR_S0 | SR_I1 | SR_I0;
		// SR_EMA is now RELEVANT (removed from this ignore-list): it changes what
		// calcAddressingMode() below computes for every M register (DSP56720RM.txt Ch.5,
		// Extended Modulo Addressing), so a block compiled under one EMA state must be
		// invalidated/recompiled if EMA changes, exactly like the addressing-mode-affecting bits
		// already handled here. Previously ignored because calcAddressingMode() was EMA-unaware
		// (a real bug on its own, fixed alongside this -- see DSP::set_m() in dsp.cpp for the
		// matching interpreter-side fix and the full root-cause trace).
		static constexpr uint32_t SrModeChangeIgnoreBits   = SR_CP1 | SR_CP0                 | SR_CE                   | SR_FV | SR_LF | SR_DM |         __SR_12                 | SR_I1 | SR_I0;
		static constexpr uint32_t SrModeChangeRelevantBits = (~SrModeChangeIgnoreBits) & 0xffff00;

		void initialize(const DSP& _dsp);
		auto get() const { return m_mode; }
		AddressingMode getAddressingMode(uint32_t _aguIndex) const;

		bool operator > (const JitDspMode& _m) const		{ return m_mode > _m.m_mode; }
		bool operator < (const JitDspMode& _m) const		{ return m_mode < _m.m_mode; }
		bool operator == (const JitDspMode& _m) const		{ return m_mode == _m.m_mode; }
		bool operator != (const JitDspMode& _m) const		{ return m_mode != _m.m_mode; }

		// _ema=false reproduces the exact legacy 16-bit classification this always used before
		// (still exercised by the existing static_asserts in jitdspmode.cpp). _ema=true applies
		// the real DSP56720RM.txt Ch.5 24-bit classification instead, matching DSP::set_m()'s
		// EMA-aware branch in dsp.cpp.
		static AddressingMode calcAddressingMode(const TReg24& _m, bool _ema = false);

		uint32_t getSR() const;
		uint32_t testSR(SRBit _bit) const;

	private:
		uint32_t m_mode = Uninitialized;
	};
}
