#include "jitdspmode.h"

#include <cstdio>
#include <cstdlib>

#include "dsp.h"

namespace dsp56k
{
	constexpr uint32_t g_aguShift = 1;

	void JitDspMode::initialize(const DSP& _dsp)
	{
		m_mode = 0;

		const bool ema = (_dsp.regs().sr.toWord() & SR_EMA) != 0;

		for(size_t i=0; i<8; ++i)
		{
			const auto m = calcAddressingMode(_dsp.regs().m[i], ema);

			m_mode |= static_cast<uint32_t>(m) << (i << g_aguShift);
		}

		// JITMODEWATCH -- env-gated diagnostic (JIT-side EMA fix). Prints
		// the live SR/EMA bit plus M6's raw value and computed AddressingMode every time a fresh
		// JitDspMode is computed, so the actual sequence of mode recomputations around the DLY
		// stomp's descriptor reload (P:~0x53bc) can be inspected empirically instead of inferred
		// from static disassembly.
		static const bool s_modeWatch = getenv("JITMODEWATCH") != nullptr;   // read once: getenv is slow on Windows
		if (s_modeWatch)
		{
			fprintf(stderr, "JITMODEWATCH pc=%06x SR=%06x EMA=%d m6=%06x mode6=%d\n",
				_dsp.getPC().toWord(), _dsp.regs().sr.toWord() & 0xffffff, ema ? 1 : 0,
				_dsp.regs().m[6].toWord(), static_cast<int>(getAddressingMode(6)));
		}

		// only the upper 16 bits of the SR are used, the 8 LSBs (CCR) are ignored
		auto sr = _dsp.regs().sr.toWord() & 0xffff00;

		// furthermore, ignore SR bits that the code doesn't depend on or evaluates at runtime
		sr &= SrModeChangeRelevantBits;

		m_mode |= sr << 8;
	}

	AddressingMode JitDspMode::getAddressingMode(const uint32_t _aguIndex) const
	{
		return static_cast<AddressingMode>((m_mode >> (_aguIndex << g_aguShift)) & 0x3);
	}

	uint32_t JitDspMode::getSR() const
	{
		return (m_mode >> 8) & 0xffff00;
	}

	uint32_t JitDspMode::testSR(const SRBit _bit) const
	{
		const auto sr = getSR();
		return sr & (1<<_bit);
	}

	namespace
	{
		// Legacy (EMA=0) 16-bit classification -- unchanged from before, still the only path
		// exercised by the static_asserts below.
		constexpr AddressingMode calcAddressingMode(const uint32_t _m24)
		{
			const uint16_t m16 = _m24 & 0xffff;

			// Compute a 2-bit index directly, matching our enum values
		    uint32_t index = ((static_cast<uint16_t>(m16 + 1) <= 1) << 1) | (m16 >> 15);

		    const auto mode = static_cast<AddressingMode>(index);
			return mode;
		}

		static_assert(calcAddressingMode(0x0000) == AddressingMode::Bitreverse);
		static_assert(calcAddressingMode(0x0001) == AddressingMode::Modulo);
		static_assert(calcAddressingMode(0x7fff) == AddressingMode::Modulo);
		static_assert(calcAddressingMode(0x8000) == AddressingMode::MultiWrapModulo);
		static_assert(calcAddressingMode(0x8001) == AddressingMode::MultiWrapModulo);
		static_assert(calcAddressingMode(0xfffe) == AddressingMode::MultiWrapModulo);
		static_assert(calcAddressingMode(0xffff) == AddressingMode::Linear);

		// EMA=1 (Extended Modulo Addressing, DSP56720RM.txt Ch.5): the modulo range is a full
		// 24 bits, and multiple-wrap-around is signalled by bit23 set / bit22 clear -- NOT by
		// "value > 0x7fff" as under the legacy/EMA=0 rule above. Mirrors DSP::set_m()'s EMA-aware
		// branch in dsp.cpp exactly (a real ~64K-word delay buffer, M=0x00FFFC, was
		// being misclassified as multiple-wrap-around by the legacy-only version of this
		// function, deriving an invalid non-power-of-two mask and freezing the buffer's write
		// pointer forever).
		constexpr AddressingMode calcAddressingModeEma(const uint32_t _m24)
		{
			if (_m24 == 0xffffff)
				return AddressingMode::Linear;
			if (_m24 == 0)
				return AddressingMode::Bitreverse;
			if ((_m24 & 0x800000) && !(_m24 & 0x400000))
				return AddressingMode::MultiWrapModulo;
			return AddressingMode::Modulo;
		}

		static_assert(calcAddressingModeEma(0x000000) == AddressingMode::Bitreverse);
		static_assert(calcAddressingModeEma(0x00fffc) == AddressingMode::Modulo);		// the ~64K-word buffer case
		static_assert(calcAddressingModeEma(0x7fffff) == AddressingMode::Modulo);
		static_assert(calcAddressingModeEma(0x800000) == AddressingMode::MultiWrapModulo);
		static_assert(calcAddressingModeEma(0xbfffff) == AddressingMode::MultiWrapModulo);
		static_assert(calcAddressingModeEma(0xc00000) == AddressingMode::Modulo);		// bit22 set too -> not multi-wrap
		static_assert(calcAddressingModeEma(0xffffff) == AddressingMode::Linear);
	}

	AddressingMode JitDspMode::calcAddressingMode(const TReg24& _m, const bool _ema)
	{
		return _ema ? dsp56k::calcAddressingModeEma(_m.toWord()) : dsp56k::calcAddressingMode(_m.toWord());
	}
}
