#pragma once

#include <cstdio>
#include <cstdlib>

#include "error.h"
#include "types.h"
#include "utils.h"

namespace dsp56k
{
	class AGU
	{
	public:
		static TWord calcModuloMask(TWord m)
		{
//			const auto zeroBits = countZeroBitsReversed(m);
//			const int testRes = (1<<((sizeof(m)*CHAR_BIT)-zeroBits))-1;

			m |= m >> 1;
			m |= m >> 2;
			m |= m >> 4;
			m |= m >> 8;
			m |= m >> 16;	// needed for the full 24-bit EMA modulo range (values with the
							// highest set bit above position 15) -- without this step the mask
							// for such a value is missing its low byte, e.g. calcModuloMask(0x800000)
							// previously came out as 0xffff00 instead of the correct 0xffffff.
							// Values that only ever need bits 0-15 (the pre-EMA
							// range) are unaffected, since m>>16 is already 0 for them.

//			assert(m == testRes);
			return m;
		}

		template<bool add>
		static void updateAddressRegister( TWord& r, TWord n, TWord m, TWord moduloMask, int32_t modulo )
		{
			// AGUWATCH=<lo_frame>:<hi_frame>:<addr_lo>:<addr_hi> -- interpreter-only, env-gated
			// diagnostic added while chasing a DLY audio artifact.
			// The 3-level manual trace found every examined stage "correct on paper"; the
			// top hypothesis after that was a structural addressing bug (circular-buffer wraparound or
			// a stride/interleave error), not an arithmetic one. SETMWATCH already confirmed the
			// EMA-aware M-register CLASSIFICATION is correct; this instruments the actual per-step
			// address computation that classification feeds into, at the real R/N/M values captured
			// during the confirmed burst windows (~264490-264530, ~284050-284900), so the modulo
			// arithmetic can be hand-verified against DSP56720RM.txt Ch.5 instead of trusted from a
			// source read. Filters on the PRE-update address falling in [addr_lo,addr_hi) -- covers
			// both the level-1 writer (Y:0x7b0000+) and the level-3 stride-2 interpolator
			// (Y:~0x7e71b0-0x7e81b0) by choosing the address range per run. Silent no-op unless set.
			// Only the interpreter reaches this function -- the JIT emits its own inline AGU codegen
			// (jitops_agu*.cpp) and never calls this, matching this project's established pattern that
			// WRWATCH/RDHIST-class diagnostics are interpreter-only.
			extern uint64_t g_dspFrameCount;
			extern TWord g_lastExecPC;
			static const char* awEnv = getenv("AGUWATCH");
			static uint64_t awLo = 0, awHi = 0;
			static TWord awAddrLo = 0, awAddrHi = 0xffffff;
			static bool awParsed = false;
			if (awEnv && !awParsed)
			{
				awParsed = true;
				char* end = nullptr;
				awLo = strtoull(awEnv, &end, 10);
				awHi = (end && *end == ':') ? strtoull(end + 1, &end, 10) : awLo;
				if (end && *end == ':')
				{
					awAddrLo = static_cast<TWord>(strtoul(end + 1, &end, 16));
					if (end && *end == ':')
						awAddrHi = static_cast<TWord>(strtoul(end + 1, nullptr, 16));
				}
			}
			const TWord awRBefore = r;
			const bool awHit = awEnv && g_dspFrameCount >= awLo && g_dspFrameCount <= awHi &&
				awRBefore >= awAddrLo && awRBefore < awAddrHi;
			if (awHit)
			{
				fprintf(stderr,
					"AGUWATCH frame=%llu pc=%06x add=%d r_pre=%06x n=%06x m=%06x mask=%06x modulo=%d",
					(unsigned long long)g_dspFrameCount, g_lastExecPC, add ? 1 : 0,
					awRBefore, n, m, moduloMask, modulo);
			}

			// Multiple-wrap-around must be checked BEFORE the moduloMask==0 gate below (found via
			// bisection, 2026-08-28): a degenerate
			// multiple-wrap-around descriptor (e.g. legacy M=$8000, classified mask = M & $3fff
			// = 0 -- a genuine, real-hardware-confirmed "1-word buffer, pointer always reads back
			// the same address" case) was previously falling through the `if (moduloMask)` gate
			// straight into the BIT-REVERSE branch below, since moduloMask==0 is indistinguishable
			// from "no modulo configured" using that check alone. `modulo==-1` is the dedicated
			// multiple-wrap-around sentinel set_m() already provides for exactly this purpose --
			// checking it first, independent of whether the resulting mask happens to be zero,
			// fixes real hardware's observed frozen-pointer behavior for this case without
			// touching the ordinary modulo/bit-reverse split below at all.
			if (modulo == -1)	// Multiple-wrap-around.
			{
				auto temp = r & moduloMask;
				r ^= temp;
				if constexpr (add)
					temp += n;
				else
					temp -= n;
				temp &= moduloMask;
				r |= temp;
				if (awHit)
					fprintf(stderr, " mode=wrap r_post=%06x\n", r);
				return;
			}

			// linear addressing (set_m gives it mask $ffffff and modulo 0) needs none of the bounds below. The mask
			// alone does not tell, a modulo M with bits above 15 set gets mask $ffffff as well
			if (moduloMask == 0xffffff && !modulo)
			{
				if constexpr (add)
					r += n;
				else
					r -= n;
				r &= 0x00ffffff;
				return;
			}

			// modulo or linear addressing
			if (moduloMask)
			{
				n = signextend<int, 24>(n);

				const auto lowerBound = r & ~moduloMask;
				const auto upperBound = lowerBound + m;

				if constexpr(add)
					r += n;
				else
					r -= n;

				modulo = n & moduloMask ? modulo : 0;

				// signed, as in the JIT: a buffer at address zero goes below it, and unsigned that reads as a huge address
				if(static_cast<int32_t>(r) < static_cast<int32_t>(lowerBound))
					r += modulo;
				if(static_cast<int32_t>(r) > static_cast<int32_t>(upperBound))
					r -= modulo;
				/*
				if constexpr(add)
				{
					r += n;
					n &= moduloMask;
					r -= n;
				}
				else
				{
					r -= n;
					n &= moduloMask;
					r += n;
				}

				// If (rOffset<0) then bit 31 of rOffset is set. Shift it down 31 places to get -1. Otherwise you have 0.
				// and this value with modulo to get either modulo or zero. Add to rOffset.
				// If (moduloTest-rOffset<0) (rOffset>moduloTest) (i.e. rOffset exceeds moduloTest), do the same trick.
				if constexpr(add)
				{
					const int32_t p				= (r & moduloMask) + n;
					const int32_t mt			= static_cast<int32_t>(m) - p;
					r += n;
					r += (p>>31) & modulo;
					r -= (mt>>31) & modulo;
				}
				else
				{
					const int32_t p				= (r & moduloMask) - n;
					const int32_t mt			= static_cast<int32_t>(m) - p;
					r -= n;
					r += (p>>31) & modulo;
					r -= (mt>>31) & modulo;
				}
*/			}
			else	// bit-reverse mode
			{
//				const auto or = r;
//				const auto on = n;

				r = bitreverse24(r);
				n = bitreverse24(n);
//				LOG("BitReverse r=" << HEX(or) << ", n=" << HEX(on) << ", rr=" << HEX(r) << ", rn=" << HEX(n) << ", resRev=" << HEX(r+n) << ", res=" << HEX(bitreverse24(r+n)));
				if constexpr(add)
					r += n;
				else
					r -= n;
				r = bitreverse24(r);
			}

			r &= 0x00ffffff;

			if (awHit)
				fprintf(stderr, " mode=%s r_post=%06x\n", moduloMask ? "modulo" : "bitrev", r);
		}
	};
};
