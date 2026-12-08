#pragma once

#include "dma.h"
#include "esai.h"
#include "esaiclock.h"
#include "dax.h"
#include "shi.h"
#include "essi.h"
#include "gpio.h"
#include "hdi08.h"
#include "opcodetypes.h"
#include "timers.h"
#include "types.h"
#include <array>
#include <atomic>
#include <deque>

namespace dsp56k
{
	class Disassembler;

	enum class PeripheralType
	{
		PeripheralsNop,
		Peripherals56303,
		Peripherals56362,
		Peripherals56367
	};

	enum XIO
	{
		XIO_Reserved_High_First		= 0xffff80,							// 24 bit mode - SC bit clear
		XIO_Reserved_High_First_16	= XIO_Reserved_High_First & 0xffff,	// 16 bit mode - SC bit set

		XIO_Reserved_High_Last		= 0xffffff,

		// DMA
		// DSP56720/DSP56721 extend the DSP563xx family's 6 DMA channels to 8 (DSP56720RM.txt
		// §5.6: "up to 8 DMA channels can be supported"). Channels 6/7 sit at LOWER addresses
		// than channel 5's block, immediately below it in the memory map.
		XIO_DCR7				= 0xffffd0,	// DMA 7 Control Register
		XIO_DCO7,							// DMA 7 Counter
		XIO_DDR7,							// DMA 7 Destination Address Register
		XIO_DSR7,							// DMA 7 Source Address Register

		XIO_DCR6,							// DMA 6 Control Register
		XIO_DCO6,							// DMA 6 Counter
		XIO_DDR6,							// DMA 6 Destination Address Register
		XIO_DSR6,							// DMA 6 Source Address Register

		XIO_DCR5				= 0xffffd8,	// DMA 5 Control Register
		XIO_DCO5,							// DMA 5 Counter
		XIO_DDR5,							// DMA 5 Destination Address Register
		XIO_DSR5,							// DMA 5 Source Address Register

		XIO_DCR4,							// DMA 4 Control Register
		XIO_DCO4,							// DMA 4 Counter
		XIO_DDR4,							// DMA 4 Destination Address Register
		XIO_DSR4,							// DMA 4 Source Address Register

		XIO_DCR3,							// DMA 3 Control Register
		XIO_DCO3,							// DMA 3 Counter
		XIO_DDR3,							// DMA 3 Destination Address Register
		XIO_DSR3,							// DMA 3 Source Address Register

		XIO_DCR2,							// DMA 2 Control Register
		XIO_DCO2,							// DMA 2 Counter
		XIO_DDR2,							// DMA 2 Destination Address Register
		XIO_DSR2,							// DMA 2 Source Address Register

		XIO_DCR1,							// DMA 1 Control Register
		XIO_DCO1,							// DMA 1 Counter
		XIO_DDR1,							// DMA 1 Destination Address Register
		XIO_DSR1,							// DMA 1 Source Address Register

		XIO_DCR0,							// DMA 0 Control Register
		XIO_DCO0,							// DMA 0 Counter
		XIO_DDR0,							// DMA 0 Destination Address Register
		XIO_DSR0,							// DMA 0 Source Address Register

		XIO_DOR3,							// DMA Offset Register 3
		XIO_DOR2,							// DMA Offset Register 2 
		XIO_DOR1,							// DMA Offset Register 1
		XIO_DOR0,							// DMA Offset Register 0

		XIO_DSTR,							// DMA Status Register

		XIO_IDR,							// ID Register

		XIO_AAR3,							// Address Attribute Register 3
		XIO_AAR2,							// Address Attribute Register 2
		// X:$FFFFF8 was the generic DSP56362 family's AAR1 (Address Attribute Register 1). On
		// the DSP56720/56721 it's real DMAS (DMA Stall Register), per DSP56720RM.txt Table 6-1
		// (Ch.3's Table 3-10 independently confirms X-space) -- Table 6-2 on the same PDF page
		// mislabels it "Y:$FFFFF8", an apparent erratum in the manual itself, contradicted by
		// both X-space tables. §6.2.2: 24-bit R/W stall-cycle threshold (0 = interrupt disabled);
		// the associated DMA Stall NMI requires modeling real internal-memory-contention stall
		// cycles to ever fire, which this project's flat-memory model doesn't simulate (same
		// established non-goal as the Shared Bus Arbiter, Ch.15) -- so this is R/W storage only,
		// never a real interrupt source here.
		XIO_DMAS,							// DMA Stall Register (DMAS)
		XIO_AAR0,							// Address Attribute Register 0

		// X:$FFFFFA/$FFFFFB were generic DSP56362 "DRAM Control"/"Bus Control" registers
		// (XIO_DCR/XIO_BCR). On the DSP56720/56721 those two addresses are, per
		// DSP56720RM.txt Ch.5.5 (Table 3-10, Figures 5-3/5-4): a SECOND interrupt-priority
		// register pair, IPR-P1 and IPR-C1, added because the PIC was enhanced to support
		// more DMA/peripheral interrupts than the original IPR-P/IPR-C pair can encode.
		// IPR-C1 carries only DMA channel 6/7's 2-bit IPL fields (bits 0-1, 2-3); IPR-P1
		// carries only the "Always-ON" interrupt's 2-bit IPL field (bits 22-23). All other
		// bits in both registers are reserved. See isInterruptMasked()/g_iprFields (dsp.cpp).
		XIO_IPRP1,						// Interrupt Priority Register Peripheral 1 (DSP56720RM.txt Fig. 5-4)
		XIO_IPRC1,						// Interrupt Priority Register Core 1 (DSP56720RM.txt Fig. 5-3) -- DMA ch6/ch7 IPL
		XIO_OGDB,							// OnCE GDB Register

		XIO_PCTL,							// PLL Control Register

		XIO_IPRP,							// Interrupt Priority Register Peripheral
		XIO_IPRC = XIO_Reserved_High_Last	// Interrupt Priority Register Core
	};

	class IPeripherals
	{
	public:
		static constexpr uint32_t MaxDelayCycles = 16384;

		explicit IPeripherals(const PeripheralType _t) : m_type(_t)
		{
		}
		virtual ~IPeripherals() = default;

		virtual void setDSP(DSP* _dsp)
		{
			m_dsp = _dsp;
		}

		DSP& getDSP() const		{ return *m_dsp; }
		bool hasDSP() const		{ return m_dsp != nullptr; }

		virtual TWord read(TWord _addr, Instruction _inst) = 0;
		virtual const TWord* readAsPtr(TWord _addr, Instruction _inst) = 0;
		virtual void write(TWord _addr, TWord _value) = 0;
		virtual void reset() = 0;
		virtual void setSymbols(Disassembler& _disasm) const = 0;
		virtual void terminate() = 0;

		void setDelayCycles(uint32_t _delayCycles) noexcept;

		void resetDelayCycles(const uint64_t _instructionCount, const uint32_t _delayCycles) noexcept
		{
			m_targetClock.store(_instructionCount + _delayCycles, std::memory_order_relaxed);
		}

		auto getTargetClock() const { return m_targetClock.load(std::memory_order_relaxed); }

		// the trampoline inlines the "is a peripheral due" test into its exec loop and needs the address of
		// the counter. A relaxed load of an aligned 64 bit atomic is a plain load, which is what it emits.
		const uint64_t* getTargetClockPtr() const { return reinterpret_cast<const uint64_t*>(&m_targetClock); }

		auto getType() const { return m_type; }

	private:
		DSP* m_dsp = nullptr;
		// advisory pacing hint, read cross-thread by DSP exec
		std::atomic<uint64_t> m_targetClock{0};
		PeripheralType m_type;
	};

	class PeripheralsNop final : public IPeripherals
	{
	public:
		PeripheralsNop() : IPeripherals(PeripheralType::PeripheralsNop) {}
		uint32_t exec() noexcept { return MaxDelayCycles; }

	private:
		TWord read(TWord _addr, Instruction _inst) override { return 0; }
		const TWord* readAsPtr(TWord _addr, Instruction _inst) override { return nullptr; }
		void write(TWord _addr, TWord _value) override {}
		void reset() override {}
		void setSymbols(Disassembler& _disasm) const override {}
		void terminate() override {}
	};

	class Peripherals56303 final : public IPeripherals
	{
		// _____________________________________________________________________________
		// members
		//
		std::array<TWord, XIO_Reserved_High_Last - XIO_Reserved_High_First + 1>	m_mem;

		// _____________________________________________________________________________
		// implementation
		//
	public:
		Peripherals56303();
		
		TWord read(TWord _addr, Instruction _inst) override;
		const TWord* readAsPtr(TWord _addr, Instruction _inst) override;
		void write(TWord _addr, TWord _val) override;

		uint32_t exec() noexcept;
		void reset() override;

		void setDSP(DSP* _dsp) override
		{
			IPeripherals::setDSP(_dsp);

			m_timers.setDSP(_dsp);
			m_essiClock.setDSP(_dsp);
			m_essi0.setDSP(_dsp);
			m_essi1.setDSP(_dsp);
		}

		Dma& getDMA()					{ return m_dma; }
		auto& getEssiClock()			{ return m_essiClock; }
		Essi& getEssi0()				{ return m_essi0; }
		Essi& getEssi1()				{ return m_essi1; }
		HDI08& getHI08()				{ return m_hi08; }
		const Timers& getTimers() const	{ return m_timers; }

		void setSymbols(Disassembler& _disasm) const override;

		void terminate() override;

	private:
		Dma m_dma;
		EssiClock m_essiClock;
		Essi m_essi0;
		Essi m_essi1;
		HDI08 m_hi08;
		Timers m_timers;
	};

	class Peripherals56367;

	class Peripherals56362 final : public IPeripherals
	{
		// _____________________________________________________________________________
		// members
		//
		std::array<TWord, XIO_Reserved_High_Last - XIO_Reserved_High_First + 1>	m_mem;

		// _____________________________________________________________________________
		// implementation
		//
	public:
		Peripherals56362(Peripherals56367* _peripherals56367 = nullptr);
		
		TWord read(TWord _addr, Instruction _inst) override;
		const TWord* readAsPtr(TWord _addr, Instruction _inst) override;
		void write(TWord _addr, TWord _val) override;

		uint32_t exec() noexcept;
		void reset() override;

		EsaiClock& getEsaiClock()		{ return m_esaiClock; }
		Esai& getEsai()					{ return m_esai; }
		HDI08& getHDI08()				{ return m_hdi08; }
		SHI& getSHI()					{ return m_shi; }
		DAX& getDAX()					{ return m_dax; }
		Dma& getDMA()					{ return m_dma; }
		EsaiPortC& getPortC()			{ return m_portC; }
		const Timers& getTimers() const	{ return m_timers; }
		Timers& getTimers()				{ return m_timers; }

		// SHI (Serial Host Interface) receive FIFO — the Kemper host<->DSP command/data channel.
		// Read $FFFF94 (HRX) pops this; $FFFF91 (HCSR) reports HRNE(bit17) when non-empty.
		void pushSHI(TWord _w)			{ m_shiRx.push_back(_w); }
		size_t shiRxCount() const		{ return m_shiRx.size(); }
		// Drop any residual word(s) without the firmware reading them (e.g. the boot-ROM
		// stream's trailing pad word, which is boot-protocol framing, not payload the
		// post-boot engine code should ever see).
		void clearSHI()					{ m_shiRx.clear(); }

		void setSymbols(Disassembler& _disasm) const override;

		void terminate() override;

		void disableTimers(const bool _disable)
		{
			m_disableTimers = _disable;
		}

		// the derivative number the ID register reports, used by firmware to tell the members of the
		// DSP56300 family apart. $362 unless a board is populated with a different derivative
		void setDeviceId(const TWord _id)
		{
			m_deviceId = _id;
		}

		void setDSP(DSP* _dsp) override;

		// XIO_IDR (X:$FFFFF5) is documented for the DSP56720/DSP56721 (DSP56720RM.txt Table 6-1,
		// "CIM" module) as CHIDR, a fixed hardwired Chip ID register whose value differs by core:
		// 0x000720 on Core-0, 0x010720 on Core-1 (bit 16 is the only difference -- Core1's own
		// boot bootstrap self-identifies by testing it). This class was originally written for
		// the generic DSP56362 and hardcodes that chip's ID (0x362) here by default; left
		// unchanged to avoid perturbing the existing corpus-gate baseline for single-core (Core0)
		// use, where nothing has ever been observed depending on the exact value. Dual-core
		// callers must call this explicitly for both cores.
		void setChipId(TWord _id)		{ m_chipId = _id; m_deviceId = _id; }

		// Called with the peripherals, from inside DSP execution, for board logic that changes pins over time (a
		// chip on a timer input that turns ready, for example). Returns the instructions until it wants to run again
		using ExecCallback = std::function<uint32_t()>;
		void setExecCallback(ExecCallback&& _cb) { m_execCallback = std::move(_cb); }

	private:
		ExecCallback m_execCallback;
		Dma m_dma;
		EsaiClock m_esaiClock;
		Esai m_esai;
		HDI08 m_hdi08;
		SHI m_shi;
		DAX m_dax;
		Timers m_timers;
		EsaiPortC m_portC;
		bool m_disableTimers;
		std::deque<TWord> m_shiRx;	// SHI host->DSP receive FIFO
		TWord m_chipId = 0x362;		// see setChipId()
		TWord m_deviceId;
		Peripherals56367* m_peripherals56367 = nullptr;	// the second ESAI of a 56367, if the board has one

	public:
		Peripherals56367* getPeripherals56367() const { return m_peripherals56367; }
	};

	class Peripherals56367 final : public IPeripherals
	{
	public:
		Peripherals56367();

		TWord read(TWord _addr, Instruction _inst) override;
		const TWord* readAsPtr(TWord _addr, Instruction _inst) override { return nullptr; }
		void write(TWord _addr, TWord _val) override;

		uint32_t exec() noexcept { return MaxDelayCycles; }

		void reset() override;

		Esai& getEsai() { return m_esai; }
		EsaiPortC& getPortE() { return m_portE; }	// GPIO on the ESAI_1 pins, same layout as Port C on the ESAI

		// Y I/O registers a derivative adds on top of the ones handled here. The read callback returns false
		// for an address it does not handle, which then reads back what was last written to it
		using IoRead = std::function<bool(TWord _addr, TWord& _value)>;
		using IoWrite = std::function<bool(TWord _addr, TWord _value)>;
		void setIoExtension(IoRead&& _read, IoWrite&& _write)
		{
			m_ioExtRead = std::move(_read);
			m_ioExtWrite = std::move(_write);
		}

		void setSymbols(Disassembler& _disasm) const override;

		void terminate() override;

		void setDSP(DSP* _dsp) override
		{
			IPeripherals::setDSP(_dsp);
			m_esai.setDSP(_dsp);
		}

	private:
		std::array<TWord, XIO_Reserved_High_Last - XIO_Reserved_High_First + 1> m_mem;
		Esai m_esai;
		EsaiPortC m_portE;
		IoRead m_ioExtRead;
		IoWrite m_ioExtWrite;
	};
}
