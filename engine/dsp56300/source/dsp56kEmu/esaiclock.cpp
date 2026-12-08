#include "esaiclock.h"

#include <ios>
#include <limits>

#include "dsp.h"
#include "dsp56kBase/logging.h"

#include "peripherals.h"

namespace dsp56k
{
	EsxiClock::EsxiClock(IPeripherals& _peripherals)
		: m_periph(_peripherals)
	{
	}

	uint32_t EsxiClock::exec() noexcept
	{
		if(!m_enabled)
			return std::numeric_limits<uint32_t>::max();

		// DSP::resetHW starts the counter over. The time since the last slot would come out negative, a huge unsigned
		// number, and serving every slot that is "due" by then would never end. The clock starts over with the counter
		if(*m_dspInstructionCounter < m_lastClock)
			m_lastClock = *m_dspInstructionCounter;

		auto diff = *m_dspInstructionCounter - m_lastClock;

		if(diff < m_cyclesPerSample)
			return instructionsForCycles(static_cast<uint32_t>(m_cyclesPerSample - diff));

		/*	A clock that is behind serves its slots back to back (see the end of this function), where the chip has a slot
			period between two of them. The DSP takes the request of one slot before the next one starts unless it masks
			interrupts for that long. Back to back, a few masked instructions are enough, and the request that the next
			slot raises while the previous one still waits is lost (DSP::injectInterrupt, one pending flag per source).
			Firmware that counts its slots by its interrupts falls out of step then. The Virus B runs one transmit
			interrupt per slot through a buffer of alternating left and right words, and a patch change, whose DO loop
			kept the peripherals from running for a dozen slots, swapped its channels.

			So a slot waits while the DSP has not taken a request that one of the interfaces raised less than a slot period
			ago. A request that waits for longer than that waits because the firmware masks interrupts for that long, and
			the next one joins it, as on the chip.

			The wait is one tick of this clock at most, which is a slot period only for an interface with divider 0. An
			interface with a divider has (divider + 1) ticks per slot and can still lose a request when a masked section
			in a backlog lasts longer than a tick but not a slot, see EMU-141.
		*/
		std::array<bool, MaxEsais> pending{};

		// Outside of a masked phase the DSP has taken every request by the time the peripherals run again, so the
		// interfaces only need to be asked while one waits
		const auto anyPending = m_periph.getDSP().hasPendingInterrupts();

		if(anyPending)
		{
			for(size_t i=0; i<m_esais.size(); ++i)
			{
				pending[i] = m_esais[i].esai->hasPendingInterrupts();

				if(pending[i] && *m_dspInstructionCounter - m_esais[i].requestTime < m_cyclesPerSample)
					return 0;
			}
		}

		m_lastClock += m_cyclesPerSample;

		auto advanceClock = [](Clock& _c)
		{
			if (++_c.counter > static_cast<int32_t>(_c.divider))
			{
				_c.counter = 0;
				return true;
			}
			return false;
		};

		std::array<Esxi*, MaxEsais> processTx;
		uint32_t txCount = 0;
		std::array<Esxi*, MaxEsais> processRx;
		uint32_t rxCount = 0;

		for (auto& e : m_esais)
		{
			if(e.esai->hasEnabledTransmitters() && advanceClock(e.tx))
				processTx[txCount++] = e.esai;

			if (e.esai->hasEnabledReceivers() && advanceClock(e.rx))
				processRx[rxCount++] = e.esai;
		}

		for(size_t i=0; i<txCount; ++i) processTx[i]->execTX();
		for(size_t i=0; i<rxCount; ++i) processRx[i]->execRX();

		// The time of a request that this slot raised, not of one that joined an older one. With nothing pending before,
		// whatever is pending now is new, and the time of an interface that raised nothing is never looked at
		for(size_t i=0; i<m_esais.size(); ++i)
		{
			if(!anyPending || (!pending[i] && m_esais[i].esai->hasPendingInterrupts()))
				m_esais[i].requestTime = *m_dspInstructionCounter;
		}

		if(m_tickCallback)
			m_tickCallback();

		// Behind by a whole slot or more: ask to be called again right away. One slot is still served per call,
		// so the DSP keeps its chance to run - and to refill a transmit register - between two of them.
		if(diff >= (m_cyclesPerSample<<1))
			return 0;

		const auto delay = static_cast<uint32_t>((m_cyclesPerSample << 1) - diff);

		return instructionsForCycles(delay);
	}

	/*	The DSP paces its peripherals by the instruction counter, so a clock that counts cycles has to convert its
		delay. The ratio is not fixed - regular code runs about three cycles per instruction and a loop that polls a
		peripheral register runs far more - so it is measured over the interval since the last call instead of
		assumed to be two. Assuming two returned a deadline about one and a half times too long, the DSP overran it
		by that much, and a clock that found itself a slot behind caught up at the speed of the DSP: two slots ran
		an instruction apart. Firmware that writes its transmit register right after it sees the frame sync and then
		arms a DMA channel for the rest of the frame found the frame moved on in between and sent its whole stream
		one slot late, on a few percent of boots.

		The estimate is rounded to be early rather than late, so the clock is served on the instruction its slot
		belongs to or slightly before, never after.
	*/
	uint32_t EsxiClock::instructionsForCycles(const uint32_t _cycles) noexcept
	{
		if(m_clockSource == ClockSource::Instructions)
			return _cycles;

		const auto& dsp = m_periph.getDSP();

		const auto instructions = dsp.getInstructionCounter();

		// DSP::resetHW starts both counters over. The deltas below would wrap and the ratio come out of two
		// numbers that are each nearly the whole range, which is any value at all - measured once as a full
		// cycle per instruction, which is the deadline three times too long that this conversion exists to
		// avoid. Start the measurement over with the counters. The reciprocal keeps its last measured value
		// rather than falling back to the assumption of two: the DSP runs the same code after a reset, and a
		// window later it is measured again either way.
		if(instructions < m_ratioInstructions)
		{
			m_ratioInstructions = instructions;
			m_ratioCycles = dsp.getCycles();
		}

		const auto deltaInstructions = instructions - m_ratioInstructions;

		// This runs for every slot, so the ratio is measured over a window and kept as a reciprocal: what is left
		// per call is a multiply. The window also keeps the estimate out of the noise of a single instruction.
		if(deltaInstructions >= g_ratioWindow)
		{
			const auto cycles = dsp.getCycles();
			const auto deltaCycles = cycles - m_ratioCycles;

			m_ratioInstructions = instructions;
			m_ratioCycles = cycles;

			// round the ratio up and its reciprocal down, so the estimate never claims the DSP is slower than it is
			const auto cyclesPerInstruction = std::max(static_cast<uint64_t>(1), (deltaCycles + deltaInstructions - 1) / deltaInstructions);
			m_instructionsPerCycle = static_cast<uint32_t>((1u << g_ratioShift) / cyclesPerInstruction);
		}

		return static_cast<uint32_t>((static_cast<uint64_t>(_cycles) * m_instructionsPerCycle) >> g_ratioShift);
	}

	void EsxiClock::setPCTL(const TWord _val)
	{
		if(m_pctl == _val)
			return;

		m_pctl = _val;

		updateCyclesPerSample();
	}

	void EsxiClock::setSamplerate(const uint32_t _samplerate)
	{
		if (m_samplerate == _samplerate)
			return;

		m_samplerate = _samplerate;

		updateCyclesPerSample();
	}

	void EsxiClock::setCyclesPerSample(const uint32_t _cyclesPerSample)
	{
		if(m_fixedCyclesPerSample == _cyclesPerSample)
			return;

		m_fixedCyclesPerSample = _cyclesPerSample;

		updateCyclesPerSample();
	}

	void EsxiClock::setExternalClockFrequency(const uint32_t _freq)
	{
		if(_freq == m_externalClockFrequency)
			return;

		m_externalClockFrequency = _freq;
		updateCyclesPerSample();
	}

	void EsxiClock::setDSP(const DSP* _dsp)
	{
		setClockSource(_dsp, ClockSource::Instructions);
	}

	void EsxiClock::setClockSource(const ClockSource _clockSource)
	{
		setClockSource(&m_periph.getDSP(), _clockSource);
	}

	void EsxiClock::restartClock()
	{
		m_lastClock = *m_dspInstructionCounter;
		m_periph.setDelayCycles(0);
	}

	TWord EsxiClock::getRemainingInstructionsForFrameSync() const
	{
		constexpr TWord offset = 1;

		const auto cyclesSinceWrite = getDspInstructionCounter() - getLastClock();

		if (cyclesSinceWrite >= getCyclesPerSample() - offset)
			return 0;

		const auto periphCycles = getPeripherals().getDSP().getRemainingPeripheralsCycles();

		if(periphCycles < offset)
			return 0;

		const auto diff = getCyclesPerSample() - cyclesSinceWrite - offset;

		return std::min(static_cast<uint32_t>(diff), periphCycles - offset);
	}

	void EsxiClock::setClockSource(const DSP* _dsp, const ClockSource _clockSource)
	{
		switch (_clockSource)
		{
		case ClockSource::Instructions:
			m_dspInstructionCounter = &_dsp->getInstructionCounter();
			break;
		case ClockSource::Cycles:
			m_dspInstructionCounter = &_dsp->getCycles();
			break;
		}
		m_clockSource = _clockSource;
	}

	void EsxiClock::updateCyclesPerSample()
	{
		uint32_t cyclesPerSample = m_fixedCyclesPerSample;

		if(!cyclesPerSample)
		{
			if(!m_pctl)
				return;

			// DSP56720RM.txt §7.3.3.2, Figure 7-4/Table 7-8 (confirmed against the real PDF page,
			// not just the .txt extraction): PCTL bit layout is R[4:0]=bits[20:16] (NR=R+1),
			// OD[1:0]=bits[15:14] (NO=2^OD), PEN=bit13, PSTP=bit12, DF[2:0]=bits[10:8]
			// (low-power divider, Fsys=Fout/2^DF), F[7:0]=bits[7:0] (NF=F+1). Eqn 7-3:
			// Fout = Fin*NF/(NR*NO). This previously read the wrong bit ranges entirely (pd from
			// bits[23:20], including the unrelated PLKM/reserved bits; df from bits[13:12], which
			// are actually PEN/PSTP) -- for the real hardware reset value PCTL=0x2B60C2, that gave
			// a cyclesPerSample 4x too high (8320 vs the correct 2080).
			const auto nr = ((m_pctl >> 16) & 0x1f) + 1;			// R[4:0] -> NR
			const auto no = 1u << ((m_pctl >> 14) & 0x3);			// OD[1:0] -> NO
			const auto df = 1u << ((m_pctl >> 8) & 0x7);			// DF[2:0] -> low-power divider
			const auto nf = (m_pctl & 0xff) + 1;					// F[7:0] -> NF

			// m_speedHz is Fsys (post low-power-divider system clock), matching what the LOG line
			// below reports as "current speed".
			m_speedHz = static_cast<uint64_t>(m_externalClockFrequency) * static_cast<uint64_t>(nf) / (static_cast<uint64_t>(nr) * static_cast<uint64_t>(no) * static_cast<uint64_t>(df));

			if (m_samplerate)
				cyclesPerSample = static_cast<uint32_t>((m_speedHz / m_samplerate) >> 1);	// 2 samples = 1 frame (stereo)
			else
				// No explicit samplerate configured: assume the DSP56720's standard 48kHz internal
				// rate (matches DSP56720RM.txt Table 7-9's own worked example -- PCTL=0x2B60C2 gives
				// Fsys=199.68MHz, and 199680000/(48000*2) = 2080 exactly).
				cyclesPerSample = static_cast<uint32_t>(m_speedHz / 96000ull);

			cyclesPerSample *= m_speedPercent;
			cyclesPerSample /= 100;

			const auto speedMhz = static_cast<double>(m_speedHz) / 1000000.0f * m_speedPercent / 100.0f;
			LOG("Clock speed changed to: " << speedMhz << " Mhz, EXTAL=" << m_externalClockFrequency << " Hz, PCTL=" << HEX(m_pctl) << ", nf=" << HEX(nf) << ", nr=" << HEX(nr) << ", no=" << HEX(no) << ", df=" << HEX(df) << " => cycles per sample=" << std::dec << cyclesPerSample << ", predefined samplerate=" << m_samplerate);
		}
		else
		{
			cyclesPerSample *= m_speedPercent;
			cyclesPerSample /= 100;
		}

		m_cyclesPerSample = cyclesPerSample;
		m_lastClock = *m_dspInstructionCounter;
		m_periph.setDelayCycles(0);
	}
	void EsxiClock::setEsaiDivider(Esxi* _esai, const TWord _dividerTX, const TWord _dividerRX)
	{
		bool found = false;

		for (auto& entry : m_esais)
		{
			if(entry.esai == _esai)
			{
				if(entry.tx.divider == _dividerTX && entry.rx.divider == _dividerRX)
					return;

				entry.tx.divider = _dividerTX;
				entry.rx.divider = _dividerRX;
				found = true;
				break;
			}
		}

		if(!found)
		{
			m_esais.emplace_back(EsaiEntry{ _esai, {_dividerTX}, {_dividerRX} });
		}

		if(m_periph.hasDSP())
			m_periph.setDelayCycles(0);
	}

	bool EsxiClock::setEsaiCounter(const Esxi* _esai, const int _counterTX, const int _counterRX)
	{
		for (auto& esai : m_esais)
		{
			if(esai.esai == _esai)
			{
				esai.tx.counter = _counterTX;
				esai.rx.counter = _counterRX;
				return true;
			}
		}
		return false;
	}

	bool EsxiClock::setSpeedPercent(const uint32_t _percent)
	{
		if(m_speedPercent == _percent)
			return true;

		if(_percent == 0)
			return false;

		m_speedPercent = _percent;
		updateCyclesPerSample();
		return true;
	}
	
	// ______________________
	//

	EsaiClock::EsaiClock(Peripherals56362& _peripherals) : EsxiClock(_peripherals)
	{
	}

	EssiClock::EssiClock(Peripherals56303& _peripherals) : EsxiClock(_peripherals)
	{
	}
}
