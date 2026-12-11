#include "jitops.h"

#include "dsp.h"
#include "jitblock.h"
#include "jitblockruntimedata.h"
#include "jithelper.h"

#include "jitops_alu.inl"
#include "opcodecycles.h"

#include "opcodes.h"

namespace dsp56k
{
	struct OpcodeInfo;
	using TJitOpcodeFunc = void (JitOps::*)(TWord op);

	constexpr TJitOpcodeFunc g_opcodeFuncs[] =
	{
		&JitOps::op_Abs,							// Abs
		&JitOps::op_ADC,							// ADC 
		&JitOps::op_Add_SD,							// Add_SD
		&JitOps::op_Add_xx,							// Add_xx
		&JitOps::op_Add_xxxx,						// Add_xxxx 
		&JitOps::op_Addl,							// Addl 
		&JitOps::op_Addr,							// Addr 
		&JitOps::op_And_SD,							// And_SD 
		&JitOps::op_And_xx,							// And_xx 
		&JitOps::op_And_xxxx,						// And_xxxx 
		&JitOps::op_Andi,							// Andi 
		&JitOps::op_Asl_D,							// Asl_D 
		&JitOps::op_Asl_ii,							// Asl_ii 
		&JitOps::op_Asl_S1S2D,						// Asl_S1S2D 
		&JitOps::op_Asr_D,							// Asr_D 
		&JitOps::op_Asr_ii,							// Asr_ii 
		&JitOps::op_Asr_S1S2D,						// Asr_S1S2D 
		&JitOps::op_Bcc_xxxx,						// Bcc_xxxx 
		&JitOps::op_Bcc_xxx,						// Bcc_xxx 
		&JitOps::op_Bcc_Rn,							// Bcc_Rn 
		&JitOps::op_Bchg_ea,						// Bchg_ea 
		&JitOps::op_Bchg_aa,						// Bchg_aa 
		&JitOps::op_Bchg_pp,						// Bchg_pp 
		&JitOps::op_Bchg_qq,						// Bchg_qq 
		&JitOps::op_Bchg_D,							// Bchg_D 
		&JitOps::op_Bclr_ea,						// Bclr_ea 
		&JitOps::op_Bclr_aa,						// Bclr_aa 
		&JitOps::op_Bclr_pp,						// Bclr_pp 
		&JitOps::op_Bclr_qq,						// Bclr_qq 
		&JitOps::op_Bclr_D,							// Bclr_D 
		&JitOps::op_Bra_xxxx,						// Bra_xxxx 
		&JitOps::op_Bra_xxx,						// Bra_xxx 
		&JitOps::op_Bra_Rn,							// Bra_Rn 
		&JitOps::op_Brclr_ea,						// Brclr_ea 
		&JitOps::op_Brclr_aa,						// Brclr_aa 
		&JitOps::op_Brclr_pp,						// Brclr_pp 
		&JitOps::op_Brclr_qq,						// Brclr_qq 
		&JitOps::op_Brclr_S,						// Brclr_S 
		&JitOps::op_BRKcc,							// BRKcc 
		&JitOps::op_Brset_ea,						// Brset_ea 
		&JitOps::op_Brset_aa,						// Brset_aa 
		&JitOps::op_Brset_pp,						// Brset_pp 
		&JitOps::op_Brset_qq,						// Brset_qq 
		&JitOps::op_Brset_S,						// Brset_S 
		&JitOps::op_BScc_xxxx,						// BScc_xxxx 
		&JitOps::op_BScc_xxx,						// BScc_xxx 
		&JitOps::op_BScc_Rn,						// BScc_Rn 
		&JitOps::op_Bsclr_ea,						// Bsclr_ea 
		&JitOps::op_Bsclr_aa,						// Bsclr_aa 
		&JitOps::op_Bsclr_pp,						// Bsclr_pp 
		&JitOps::op_Bsclr_qq,						// Bsclr_qq 
		&JitOps::op_Bsclr_S,						// Bsclr_S 
		&JitOps::op_Bset_ea,						// Bset_ea 
		&JitOps::op_Bset_aa,						// Bset_aa 
		&JitOps::op_Bset_pp,						// Bset_pp 
		&JitOps::op_Bset_qq,						// Bset_qq 
		&JitOps::op_Bset_D,							// Bset_D 
		&JitOps::op_Bsr_xxxx,						// Bsr_xxxx 
		&JitOps::op_Bsr_xxx,						// Bsr_xxx 
		&JitOps::op_Bsr_Rn,							// Bsr_Rn 
		&JitOps::op_Bsset_ea,						// Bsset_ea 
		&JitOps::op_Bsset_aa,						// Bsset_aa 
		&JitOps::op_Bsset_pp,						// Bsset_pp 
		&JitOps::op_Bsset_qq,						// Bsset_qq 
		&JitOps::op_Bsset_S,						// Bsset_S 
		&JitOps::op_Btst_ea,						// Btst_ea 
		&JitOps::op_Btst_aa,						// Btst_aa 
		&JitOps::op_Btst_pp,						// Btst_pp 
		&JitOps::op_Btst_qq,						// Btst_qq 
		&JitOps::op_Btst_D,							// Btst_D 
		&JitOps::op_Clb,							// Clb 
		&JitOps::op_Clr,							// Clr 
		&JitOps::op_Cmp_S1S2,						// Cmp_S1S2 
		&JitOps::op_Cmp_xxS2,						// Cmp_xxS2 
		&JitOps::op_Cmp_xxxxS2,						// Cmp_xxxxS2 
		&JitOps::op_Cmpm_S1S2,						// Cmpm_S1S2 
		&JitOps::op_Cmpu_S1S2,						// Cmpu_S1S2 
		&JitOps::op_Debug,							// Debug 
		&JitOps::op_Debugcc,						// Debugcc 
		&JitOps::op_Dec,							// Dec 
		&JitOps::op_Div,							// Div 
		&JitOps::op_Dmac,							// Dmac 
		&JitOps::op_Do_ea,							// Do_ea 
		&JitOps::op_Do_aa,							// Do_aa 
		&JitOps::op_Do_xxx,							// Do_xxx 
		&JitOps::op_Do_S,							// Do_S 
		&JitOps::op_DoForever,						// DoForever 
		&JitOps::op_Dor_ea,							// Dor_ea 
		&JitOps::op_Dor_aa,							// Dor_aa 
		&JitOps::op_Dor_xxx,						// Dor_xxx 
		&JitOps::op_Dor_S,							// Dor_S 
		&JitOps::op_DorForever,						// DorForever 
		&JitOps::op_Enddo,							// Enddo 
		&JitOps::op_Eor_SD,							// Eor_SD 
		&JitOps::op_Eor_xx,							// Eor_xx 
		&JitOps::op_Eor_xxxx,						// Eor_xxxx 
		&JitOps::op_Extract_S1S2,					// Extract_S1S2 
		&JitOps::op_Extract_CoS2,					// Extract_CoS2 
		&JitOps::op_Extractu_S1S2,					// Extractu_S1S2 
		&JitOps::op_Extractu_CoS2,					// Extractu_CoS2 
		&JitOps::op_Ifcc<true>,						// Ifcc 
		&JitOps::op_Ifcc<false>,					// Ifcc_U 
		&JitOps::op_Illegal,						// Illegal 
		&JitOps::op_Inc,							// Inc 
		&JitOps::op_Insert_S1S2,					// Insert_S1S2 
		&JitOps::op_Insert_CoS2,					// Insert_CoS2 
		&JitOps::op_Jcc_xxx,						// Jcc_xxx 
		&JitOps::op_Jcc_ea,							// Jcc_ea 
		&JitOps::op_Jclr_ea,						// Jclr_ea 
		&JitOps::op_Jclr_aa,						// Jclr_aa 
		&JitOps::op_Jclr_pp,						// Jclr_pp 
		&JitOps::op_Jclr_qq,						// Jclr_qq 
		&JitOps::op_Jclr_S,							// Jclr_S 
		&JitOps::op_Jmp_ea,							// Jmp_ea 
		&JitOps::op_Jmp_xxx,						// Jmp_xxx 
		&JitOps::op_Jscc_xxx,						// Jscc_xxx 
		&JitOps::op_Jscc_ea,						// Jscc_ea 
		&JitOps::op_Jsclr_ea,						// Jsclr_ea 
		&JitOps::op_Jsclr_aa,						// Jsclr_aa 
		&JitOps::op_Jsclr_pp,						// Jsclr_pp 
		&JitOps::op_Jsclr_qq,						// Jsclr_qq 
		&JitOps::op_Jsclr_S,						// Jsclr_S 
		&JitOps::op_Jset_ea,						// Jset_ea 
		&JitOps::op_Jset_aa,						// Jset_aa 
		&JitOps::op_Jset_pp,						// Jset_pp 
		&JitOps::op_Jset_qq,						// Jset_qq 
		&JitOps::op_Jset_S,							// Jset_S 
		&JitOps::op_Jsr_ea,							// Jsr_ea 
		&JitOps::op_Jsr_xxx,						// Jsr_xxx 
		&JitOps::op_Jsset_ea,						// Jsset_ea 
		&JitOps::op_Jsset_aa,						// Jsset_aa 
		&JitOps::op_Jsset_pp,						// Jsset_pp 
		&JitOps::op_Jsset_qq,						// Jsset_qq 
		&JitOps::op_Jsset_S,						// Jsset_S 
		&JitOps::op_Lra_Rn,							// Lra_Rn 
		&JitOps::op_Lra_xxxx,						// Lra_xxxx 
		&JitOps::op_Lsl_D,							// Lsl_D 
		&JitOps::op_Lsl_ii,							// Lsl_ii 
		&JitOps::op_Lsl_SD,							// Lsl_SD 
		&JitOps::op_Lsr_D,							// Lsr_D 
		&JitOps::op_Lsr_ii,							// Lsr_ii 
		&JitOps::op_Lsr_SD,							// Lsr_SD 
		&JitOps::op_Lua_ea,							// Lua_ea 
		&JitOps::op_Lua_Rn,							// Lua_Rn 
		&JitOps::op_Mac_S1S2,						// Mac_S1S2 
		&JitOps::op_Mac_S<Mac_S, true, false>,		// Mac_S 
		&JitOps::op_Maci_xxxx,						// Maci_xxxx 
		&JitOps::op_Mpy_su<Macsu, true>,			// Macsu 
		&JitOps::op_Macr_S1S2,						// Macr_S1S2 
		&JitOps::op_Mac_S<Mac_S, true, true>,		// Macr_S 
		&JitOps::op_Macri_xxxx,						// Macri_xxxx 
		&JitOps::op_Max,							// Max 
		&JitOps::op_Maxm,							// Maxm 
		&JitOps::op_Merge,							// Merge 
		&JitOps::op_Move_Nop,						// Move_Nop 
		&JitOps::op_Move_xx,						// Move_xx 
		&JitOps::op_Mover,							// Mover 
		&JitOps::op_Move_ea,						// Move_ea 
		&JitOps::op_Movex_ea,						// Movex_ea 
		&JitOps::op_Movex_aa,						// Movex_aa 
		&JitOps::op_Movex_Rnxxxx,					// Movex_Rnxxxx 
		&JitOps::op_Movex_Rnxxx,					// Movex_Rnxxx 
		&JitOps::op_Movexr_ea,						// Movexr_ea 
		&JitOps::op_Movexr_A,						// Movexr_A 
		&JitOps::op_Movey_ea,						// Movey_ea 
		&JitOps::op_Movey_aa,						// Movey_aa 
		&JitOps::op_Movey_Rnxxxx,					// Movey_Rnxxxx 
		&JitOps::op_Movey_Rnxxx,					// Movey_Rnxxx 
		&JitOps::op_Moveyr_ea,						// Moveyr_ea 
		&JitOps::op_Moveyr_A,						// Moveyr_A 
		&JitOps::op_Movel_ea,						// Movel_ea 
		&JitOps::op_Movel_aa,						// Movel_aa 
		&JitOps::op_Movexy,							// Movexy 
		&JitOps::op_Movec_ea,						// Movec_ea 
		&JitOps::op_Movec_aa,						// Movec_aa 
		&JitOps::op_Movec_S1D2,						// Movec_S1D2 
		&JitOps::op_Movec_xx,						// Movec_xx 
		&JitOps::op_Movem_ea,						// Movem_ea 
		&JitOps::op_Movem_aa,						// Movem_aa 
		&JitOps::op_Movep_ppea,						// Movep_ppea 
		&JitOps::op_Movep_Xqqea,					// Movep_Xqqea 
		&JitOps::op_Movep_Yqqea,					// Movep_Yqqea 
		&JitOps::op_Movep_eapp,						// Movep_eapp 
		&JitOps::op_Movep_eaqq,						// Movep_eaqq 
		&JitOps::op_Movep_Spp,						// Movep_Spp 
		&JitOps::op_Movep_SXqq,						// Movep_SXqq 
		&JitOps::op_Movep_SYqq,						// Movep_SYqq 
		&JitOps::op_Mpy_S1S2D,						// Mpy_S1S2D 
		&JitOps::op_Mac_S<Mpy_SD, false, false>,	// Mpy_SD 
		&JitOps::op_Mpy_su<Mpy_su,false>,			// Mpy_su 
		&JitOps::op_Mpyi,							// Mpyi 
		&JitOps::op_Mpyr_S1S2D,						// Mpyr_S1S2D 
		&JitOps::op_Mac_S<Mpyr_SD, false, true>,	// Mpyr_SD 
		&JitOps::op_Mpyri,							// Mpyri 
		&JitOps::op_Neg,							// Neg 
		&JitOps::op_Nop,							// Nop 
		&JitOps::op_Norm,							// Norm 
		&JitOps::op_Normf,							// Normf 
		&JitOps::op_Not,							// Not 
		&JitOps::op_Or_SD,							// Or_SD 
		&JitOps::op_Or_xx,							// Or_xx 
		&JitOps::op_Or_xxxx,						// Or_xxxx 
		&JitOps::op_Ori,							// Ori 
		&JitOps::op_Pflush,							// Pflush 
		&JitOps::op_Pflushun,						// Pflushun 
		&JitOps::op_Pfree,							// Pfree 
		&JitOps::op_Plock,							// Plock 
		&JitOps::op_Plockr,							// Plockr 
		&JitOps::op_Punlock,						// Punlock 
		&JitOps::op_Punlockr,						// Punlockr 
		&JitOps::op_Rep_ea,							// Rep_ea 
		&JitOps::op_Rep_aa,							// Rep_aa 
		&JitOps::op_Rep_xxx,						// Rep_xxx 
		&JitOps::op_Rep_S,							// Rep_S 
		&JitOps::op_Reset,							// Reset 
		&JitOps::op_Rnd,							// Rnd 
		&JitOps::op_Rol,							// Rol 
		&JitOps::op_Ror,							// Ror 
		&JitOps::op_Rti,							// Rti 
		&JitOps::op_Rts,							// Rts 
		&JitOps::op_Sbc,							// Sbc 
		&JitOps::op_Stop,							// Stop 
		&JitOps::op_Sub_SD,							// Sub_SD 
		&JitOps::op_Sub_xx,							// Sub_xx 
		&JitOps::op_Sub_xxxx,						// Sub_xxxx 
		&JitOps::op_Subl,							// Subl 
		&JitOps::op_Subr,							// subr 
		&JitOps::op_Tcc_S1D1,						// Tcc_S1D1 
		&JitOps::op_Tcc_S1D1S2D2,					// Tcc_S1D1S2D2 
		&JitOps::op_Tcc_S2D2,						// Tcc_S2D2 
		&JitOps::op_Tfr,							// Tfr 
		&JitOps::op_Trap,							// Trap 
		&JitOps::op_Trapcc,							// Trapcc 
		&JitOps::op_Tst,							// Tst 
		&JitOps::op_Vsl,							// Vsl 
		&JitOps::op_Wait							// Wait 
	};

	JitOps::JitOps(JitBlock& _block, JitBlockRuntimeData& _brt, const FastInterruptMode _fastInterruptMode/* = FastInterruptMode::None*/)
	: m_block(_block)
	, m_blockRuntimeData(_brt)
	, m_opcodes(_block.dsp().opcodes())
	, m_dspRegs(_block.regs())
	, m_asm(_block.asm_())
	, m_ccrDirty(_block.regs().ccrDirtyFlags())
	, m_fastInterruptMode(_fastInterruptMode)
	{
	}

	void JitOps::emit(const TWord _pc)
	{
		TWord op;
		TWord opB;
		m_block.dsp().memory().getOpcode(_pc, op, opB);
		emit(_pc, op, opB);
	}

	void JitOps::emit(const TWord _pc, const TWord _op, const TWord _opB)
	{
		m_pcCurrentOp = _pc;
		m_opWordA = _op;
		m_opWordB = _opB;
		m_opSize = 1;

		if(!_op)
		{
			emit(Nop, 0);
			return;
		}

		if(Opcodes::isNonParallelOpcode(_op))
		{
			const auto* oi = m_opcodes.findNonParallelOpcodeInfo(_op);

			if(!oi)
			{
				m_opcodes.findNonParallelOpcodeInfo(_op);		// retry here to help debugging
				assert(0 && "illegal instruction");
			}

			emit(oi->m_instruction, _op);
			return;
		}

		const OpcodeInfo* oiAlu;
		const auto* oiMove = m_opcodes.findParallelOpcodeInfo(_op, oiAlu);

		switch (oiMove->m_instruction)
		{
		case Move_Nop:
			// Only ALU, no parallel move
			if(oiAlu)
			{
				emit(oiAlu->m_instruction, _op);
			}
			else
			{
				op_Nop(_op);
			}
			break;
		case Ifcc:
		case Ifcc_U:
			// IFcc executes the ALU instruction if the condition is met, therefore no ALU exec by us
			if(oiAlu)
			{
				emit(oiMove->m_instruction, _op);
			}
			else
			{
				op_Nop(_op);						
			}
			break;
		default:
			if(!oiAlu)
			{
				// if there is no ALU instruction, do only the move
				emit(oiMove->m_instruction, _op);
			}
			else
			{
				// call special function that simulates latch registers for alu op + parallel move
				emit(oiMove->m_instruction, oiAlu->m_instruction, _op);
			}
		}
	}

	void JitOps::emit(const Instruction _inst, const TWord _op)
	{
		m_instruction = _inst;

		getRegisters(m_writtenRegs, m_readRegs, _inst, _op);

		m_block.dspRegPool().setIsParallelOp(false);

		emitOpProlog();

		const auto& func = g_opcodeFuncs[_inst];
		(this->*func)(_op);

		emitOpEpilog();
	}

	void JitOps::emit(const Instruction _instMove, const Instruction _instAlu, const TWord _op)
	{
		m_instruction = Parallel;

		const auto& funcMove = g_opcodeFuncs[_instMove];
		const auto& funcAlu = g_opcodeFuncs[_instAlu];

		getRegisters(m_writtenRegs, m_readRegs, _instMove, _op);

		// the MOVE's own footprint, before the ALU's is merged in: it decides which
		// accumulators actually need the write latch (see JitDspRegPool::aluNeedsWriteReg)
		const auto moveRegs = m_writtenRegs | m_readRegs;

		RegisterMask written, read;
		getRegisters(written, read, _instAlu, _op);
		add(m_writtenRegs, written);
		add(m_readRegs, read);

		m_block.dspRegPool().setIsParallelOp(true, moveRegs);

		emitOpProlog();
	
		(this->*funcAlu)(_op);
		m_asm.nop();
		(this->*funcMove)(_op);

		m_block.dspRegPool().parallelOpEpilog();
		
		emitOpEpilog();
	}

	void JitOps::emitOpProlog()
	{
	}

	void JitOps::emitOpEpilog()
	{
	}

	uint32_t JitOps::calcCycles(const TWord _pc) const
	{
		TWord opA;
		TWord opB;
		m_block.dsp().memory().getOpcode(_pc, opA, opB);
		Instruction instA;
		Instruction instB;
		m_block.dsp().opcodes().getInstructionTypes(opA, instA, instB);

		return dsp56k::calcCycles(instA, instB, _pc, opA, m_block.dsp().memory().getBridgedMemoryAddress(), 1);
	}

	void JitOps::errNotImplemented(TWord op)
	{
		// Print the offending opcode before aborting so the failure can be
		// triaged from a log without a debugger attached.
		fprintf(stderr, "*** JIT errNotImplemented: opcode=$%06X\n", op);
		fflush(stderr);

		// The block advances by m_opSize, which stays 1 unless the implementation fetches the
		// extension word. For an unimplemented two word instruction that leaves the immediate to be
		// compiled as the next instruction, so skip the real length instead.
		m_opSize = m_opcodes.getOpcodeLength(op);
		assert(0 && "instruction not implemented");
	}

	/*	Open a loop. Shared by DO and DO FOREVER, which differ in exactly two ways: FOREVER does not
		load the loop counter, because it never counts, and it raises SR_FV alongside SR_LF so that
		the loop end knows never to terminate on the counter. A null _lc means forever.
	*/
	void JitOps::do_start(const DspValue* _lc, const TWord _addr)
	{
		{
			DspValue la(m_block), lc(m_block);
			m_dspRegs.getLA(la);
			m_dspRegs.getLC(lc);
			setSSHSSL(la, lc);
		}

		m_asm.mov(m_dspRegs.getLA(JitDspRegs::Write), asmjit::Imm(_addr));

		if(_lc)
		{
			if(_lc->isImmediate())
				m_asm.mov(r32(m_dspRegs.getLC(JitDspRegs::Write)), asmjit::Imm(_lc->imm24()));
			else
				m_asm.mov(r32(m_dspRegs.getLC(JitDspRegs::Write)), _lc->get());
		}

		pushPCSR();

		/*	SR_FV describes the loop that is starting, not the one it is nested in. A counted DO
			inside a DO FOREVER has to clear it, or the loop end would never terminate the inner
			loop either. A forever loop is about to set it regardless, so it has nothing to clear.
			Either way the outer loop gets its flag back from the stack in do_end.
		*/
		if(_lc)
		{
			m_asm.and_(m_dspRegs.getSR(JitDspRegs::ReadWrite), asmjit::Imm(~SR_FV));
			m_asm.or_(m_dspRegs.getSR(JitDspRegs::ReadWrite), asmjit::Imm(SR_LF));
		}
		else
		{
			m_asm.or_(m_dspRegs.getSR(JitDspRegs::ReadWrite), asmjit::Imm(SR_LF | SR_FV));
		}
	}

	void JitOps::do_execForever(const TWord _addr)
	{
		do_start(nullptr, _addr);
	}

	void JitOps::do_exec(const DspValue& _lc, TWord _addr)
	{
		auto startLoop = [&]()
		{
			do_start(&_lc, _addr);
		};

		if(_lc.isImmediate())
		{
			if (_lc.imm24())
				startLoop();
			else
				jmp(_addr + 1);
			return;
		}

		If(m_block, m_blockRuntimeData, [&](auto _toFalse)
		{
			m_asm.test_(_lc.get());
			m_asm.jz(_toFalse);
		}, startLoop
		, [&]()
		{
			jmp(_addr+1);
		});
	}

	void JitOps::do_end()
	{
		const RegGP r(m_block);
		do_end(r);
	}

	/*	A DO loop whose last instruction is a call. Hardware retires the loop at instruction
		FETCH, so by the time the call pushes its return address the next PC is already decided:
		the loop start while iterations remain, the instruction after the loop on the last one.
		Emitting that decision BEFORE the branch reproduces the hardware ordering exactly, and
		avoids having to reach underneath the call's own stack frame afterwards.
	*/
	void JitOps::emitLoopEndBeforeBranch(const bool _loopStartIsBlockStart, const bool _loopIsForever, const TWord _blockPc, const TWord _pcAfterBranch)
	{
		const auto lastIteration = m_asm.newLabel();
		const auto done = m_asm.newLabel();

		auto& pool = m_block.dspRegPool();

		// As in jumpIfLoop: nothing may be allocated inside the branches. A spill emitted on one
		// path only leaves the register pool describing a state the other path never reaches.
		const RegGP temp(m_block);

		const auto sr = r32(pool.get(PoolReg::DspSR, true, true));
		const auto la = r32(pool.get(PoolReg::DspLA, true, true));
		const auto lc = r32(pool.get(PoolReg::DspLC, true, true));

		pool.lock(PoolReg::DspSR);
		pool.lock(PoolReg::DspLA);
		pool.lock(PoolReg::DspLC);

		DSPReg pc(m_block, PoolReg::DspPC, true, true);

		m_asm.mov(r32(pc), asmjit::Imm(_pcAfterBranch));	// default: leave the loop

		jumpIfNotLoopEnd(done, sr, la, r32(temp), _pcAfterBranch);

		// a DO FOREVER has no loop counter and cannot retire here - it only ends via ENDDO or BRKcc
		if(!_loopIsForever)
		{
			m_asm.cmp(lc, asmjit::Imm(1));
			m_asm.jle(lastIteration);
			m_asm.dec(lc);
		}

		if(_loopStartIsBlockStart)
		{
			m_asm.mov(r32(pc), asmjit::Imm(_blockPc));
		}
		else
		{
			const auto ss = r64(pc);
			m_dspRegs.getSS(ss);							// note: not getSSH, that would move SP
			m_asm.shr(ss, asmjit::Imm(24));
		}
		m_asm.jmp(done);

		m_asm.bind(lastIteration);
		if(!_loopIsForever)
			do_end(temp);									// pops LA/LC, restores LF

		m_asm.bind(done);

		pool.unlock(PoolReg::DspSR);
		pool.unlock(PoolReg::DspLA);
		pool.unlock(PoolReg::DspLC);
	}

	/*	The DSP ends a loop when it fetches from LA while LF is set. Code outside the loop can run the instruction at LA as
		well, by jumping into the tail of the loop, and it ends nothing then - not even when it runs inside another loop.
	*/
	void JitOps::jumpIfNotLoopEnd(const asmjit::Label& _target, const JitReg32& _sr, const JitReg32& _la, const JitReg32& _temp, const TWord _loopEnd)
	{
		m_asm.bitTest(_sr, SRB_LF);
		m_asm.jz(_target);
#ifdef HAVE_ARM64
		m_asm.mov(_temp, asmjit::Imm(_loopEnd - 1));
		m_asm.cmp(_la, _temp);
#else
		m_asm.cmp(_la, asmjit::Imm(_loopEnd - 1));
#endif
		m_asm.jnz(_target);
	}

	void JitOps::do_end(const RegGP& r)
	{
		// restore the previous loop flags, both of them - a DO FOREVER raised SR_FV as well
		{
			constexpr auto loopFlags = SR_LF | SR_FV;

			m_dspRegs.getSS(r64(r.get()));
			m_asm.and_(r32(r), asmjit::Imm(loopFlags));
			m_asm.and_(r32(m_dspRegs.getSR(JitDspRegs::ReadWrite)), asmjit::Imm(~loopFlags));
			m_asm.or_(r32(m_dspRegs.getSR(JitDspRegs::ReadWrite)), r32(r.get()));
		}

		// decrement SP twice, restoring old loop settings
		decSP();

		{
			DspValue lc(m_block, PoolReg::DspLC, false, true);
			DspValue la(m_block, PoolReg::DspLA, false, true);

			m_dspRegs.getSS(r64(lc));

#ifdef HAVE_ARM64
			m_asm.ubfx(r64(la), r64(lc), asmjit::Imm(24), asmjit::Imm(24));
			m_asm.ubfx(r64(lc), r64(lc), asmjit::Imm(0), asmjit::Imm(24));
#else
			m_asm.ror(r64(la), r64(lc), 24);
			m_asm.and_(r32(la), asmjit::Imm(0xffffff));
			m_asm.and_(r32(lc), asmjit::Imm(0xffffff));
#endif
		}

		decSP();

		m_resultFlags |= WriteToLC | WriteToLA;

	//	LOG( "DO END: loop flag = " << sr_test(SR_LF) << " sc=" << (int)sc.var << " lc:" << std::hex << lc.var << " la:" << std::hex << la.var );
	}

	void JitOps::op_Stop(TWord op)
	{
#ifdef HAVE_ARM64
		m_block.asm_().brk(asmjit::Imm(m_pcCurrentOp & 0xffff));
#else
		m_block.asm_().int3();
#endif
	}

	void callDSPDebug(DSP* const _dsp, const TWord op)
	{
		_dsp->op_Debug(op);
	}

	void callDSPWait(DSP* const _dsp, const TWord op)
	{
		_dsp->op_Wait(op);
	}

	void JitOps::op_Debug(TWord op)
	{
		// make sure that the debugger sees all latest register values correctly
		m_block.dspRegPool().debugStoreAll();

		callDSPFunc(&callDSPDebug, op);
	}

	void JitOps::op_Debugcc(TWord op)
	{
		checkCondition<Debugcc>(op, [&]()
		{
			op_Debug(op);
		}, false);
	}

	void callNativeDebugBreak(DSP* const, const TWord)
	{
		nativeDebugBreak();
	}

	// TRAP, TRAPcc and ILLEGAL raise an interrupt on hardware. No emulated firmware relies on that, so they stop in an
	// attached debugger instead, with every register stored where it can see them, and otherwise carry on.
	void JitOps::op_Trap(TWord op)
	{
		m_block.dspRegPool().debugStoreAll();

		callDSPFunc(&callNativeDebugBreak, op);
	}

	void JitOps::op_Trapcc(TWord op)
	{
		checkCondition<Trapcc>(op, [&]()
		{
			op_Trap(op);
		}, false);
	}

	// An undefined opcode decodes as ILLEGAL too, see Opcodes::findNonParallelOpcodeInfo. Firmware has been seen to run
	// $000040 every sample, harmless on the chip as its illegal instruction vector is empty: only ILLEGAL itself stops
	// in a debugger, an undefined opcode is logged when its block is compiled
	void JitOps::op_Illegal(TWord op)
	{
		if(match(Opcodes::getOpcodeInfoAt(Illegal), op))
			op_Trap(op);
		else
			LOG("Undefined opcode " << HEX(op) << " at " << HEX(m_pcCurrentOp) << " runs as ILLEGAL");
	}

	void JitOps::op_Wait(TWord op)
	{
		// TODO use this for idle processng
		callDSPFunc(&callDSPWait, op);
		/*
#ifdef HAVE_X86_64
		m_asm.nop(ptr(r32(regDspPtr), static_cast<int32_t>(m_pcCurrentOp)));
#else
		m_asm.nop();
#endif
*/
	}

	void JitOps::op_Do_ea(TWord op)
	{
		const auto addr = absAddressExt<Do_ea>();
		DspValue lc(m_block);
		readMem<Do_ea>(lc, op);
		do_exec(lc, addr);
	}

	void JitOps::op_Do_aa(TWord op)
	{
		const auto addr = absAddressExt<Do_aa>();
		DspValue lc(m_block);
		readMem<Do_aa>(lc, op);
		do_exec(lc, addr);
	}

	void JitOps::op_Do_xxx(TWord op)
	{
		const TWord addr = absAddressExt<Do_xxx>();
		const TWord loopcount = getFieldValue<Do_xxx,Field_hhhh, Field_iiiiiiii>(op);

		DspValue lc(m_block, loopcount, DspValue::Immediate24);
		do_exec( lc, addr );
	}

	void JitOps::op_Do_S(TWord op)
	{
		const auto addr = absAddressExt<Do_S>();
		const auto dddddd = getFieldValue<Do_S,Field_DDDDDD>(op);

		DspValue lc(m_block);
		decode_dddddd_read(lc, dddddd);
		do_exec( lc, addr );
	}

	void JitOps::op_Dor_ea(TWord op)
	{
		DspValue lc(m_block);
		readMem<Dor_ea>(lc, op);
		const auto displacement = pcRelativeAddressExt<Dor_xxx>();
		do_exec(lc, m_pcCurrentOp + displacement);
	}

	void JitOps::op_Dor_aa(TWord op)
	{
		DspValue lc(m_block);
		readMem<Dor_aa>(lc, op);
		const auto displacement = pcRelativeAddressExt<Dor_aa>();
		do_exec(lc, m_pcCurrentOp + displacement);
	}

	void JitOps::op_Dor_xxx(TWord op)
	{
        const auto loopcount = getFieldValue<Dor_xxx,Field_hhhh, Field_iiiiiiii>(op);
        const auto displacement = pcRelativeAddressExt<Dor_xxx>();

        const DspValue lc(m_block, loopcount, DspValue::Immediate24);
        do_exec(lc, m_pcCurrentOp + displacement);
	}

	void JitOps::op_Dor_S(TWord op)
	{
		const auto dddddd = getFieldValue<Dor_S,Field_DDDDDD>(op);

		DspValue lc(m_block);
		decode_dddddd_read(lc, dddddd);
		
		const auto displacement = pcRelativeAddressExt<Dor_S>();

		do_exec( lc, m_pcCurrentOp + displacement);
	}

	void JitOps::op_DoForever(TWord op)
	{
		do_execForever(absAddressExt<DoForever>());
	}

	void JitOps::op_DorForever(TWord op)
	{
		const auto displacement = pcRelativeAddressExt<DorForever>();
		do_execForever(m_pcCurrentOp + displacement);
	}

	void JitOps::op_Enddo(TWord op)
	{
		do_end();
	}

	void JitOps::op_BRKcc(TWord op)
	{
		// Exit the current DO loop early:
		//   LA + 1 -> PC; SSL(LF,FV) -> SR; SP-1 -> SP; SSH -> LA; SSL -> LC; SP-1 -> SP
		checkCondition<BRKcc>(op, [&]()
		{
			// LA has to be read here, before do_end() restores it from the stack
			{
				DspValue la(m_block);
				m_dspRegs.getLA(la);

				DspValue pc(m_block, PoolReg::DspPC, false, true);
				m_asm.mov(r32(pc), r32(la));
				m_asm.add(r32(pc), asmjit::Imm(1));
			}

			// do_end() restores LF and FV together here, which is what BRKcc wants
			do_end();
		}, true);
	}

	template<bool BackupCCR> void JitOps::op_Ifcc(const TWord op)
	{
		// preload all registers that the alu op needs to ensure nothing is loaded/unloaded within the if block
		const auto* oiAlu = m_opcodes.findParallelAluOpcodeInfo(op);

		RegisterMask regsWritten;
		RegisterMask regsRead;

		getRegisters(regsWritten, regsRead, oiAlu->getInstruction(), op);

		// remove SR because we lock it anyway below
		reinterpret_cast<uint64_t&>(regsWritten) &= ~static_cast<uint64_t>(RegisterMask::SR);
		reinterpret_cast<uint64_t&>(regsRead) &= ~static_cast<uint64_t>(RegisterMask::SR);

		// we need to read registers that are write-only beause the write is conditional. Otherwise this would discard the current register values if the write is not happening and writes back crap to memory
		regsRead |= regsWritten;

		const TWord cccc = getFieldValue<Ifcc,Field_CCCC>(op);

		const DSPReg sr(m_block, PoolReg::DspSR, true, false);

		const auto lockedRegs = getBlock().dspRegPool().lock(regsRead, regsWritten);

		If(m_block, m_blockRuntimeData, [&](auto _toFalse)
		{
			const auto cc = decode_cccc(cccc);
#ifdef HAVE_ARM64
			m_asm.b(reverseCC(cc), _toFalse);
#else
			m_asm.j(reverseCC(cc), _toFalse);
#endif
		}, [&]()
		{
			auto emitAluOp = [&]
			{
				emit(oiAlu->getInstruction(), op);
			};

			if constexpr(BackupCCR)
			{
				// TODO: alus should not update the CCR so we don't have to use backup stuff
				const RegXMM ccrBackup(m_block);
				m_asm.movd(ccrBackup, r32(m_dspRegs.getSR(JitDspRegs::Read)));

				auto& dirty = m_dspRegs.ccrDirtyFlags();

				const auto dirtyBackup = dirty;

				m_disableCCRUpdates = true;
				emitAluOp();
				m_disableCCRUpdates = false;

				dirty = dirtyBackup;

				if(m_block.dspRegPool().isWritten(PoolReg::DspSR))
				{
					const RegGP r(m_block);
					m_asm.movd(r32(r.get()), ccrBackup);
#ifdef HAVE_ARM64
					m_asm.bfi(r32(m_dspRegs.getSR(JitDspRegs::ReadWrite)), r32(r), asmjit::Imm(0), asmjit::Imm(8));
#else
					m_asm.mov(m_dspRegs.getSR(JitDspRegs::ReadWrite).r8(), r.get().r8());
#endif
				}
			}
			else
			{
				emitAluOp();
			}
		}, [] {}, false, !BackupCCR, false);

		getBlock().dspRegPool().unlock(lockedRegs);
	}

	void JitOps::op_Lua_ea(const TWord _op)
	{
		const auto mm		= getFieldValue<Lua_ea,Field_MM>(_op);
		const auto rrr		= getFieldValue<Lua_ea,Field_RRR>(_op);
		const auto ddddd	= getFieldValue<Lua_ea,Field_ddddd>(_op);

		auto r = updateAddressRegister(mm, rrr, false, true);

		decode_dddddd_write( ddddd, r);
	}

	void JitOps::op_Lua_Rn(TWord op)
	{
		const auto dddd		= getFieldValue<Lua_Rn,Field_dddd>(op);
		const auto a		= getFieldValue<Lua_Rn,Field_aaa, Field_aaaa>(op);
		const auto rrr		= getFieldValue<Lua_Rn,Field_RRR>(op);

		const auto r = decode_RRR_read(rrr, signextend<int,7>(a));

		if( dddd < 8 )									// r0-r7
		{
			m_dspRegs.setR(dddd, r);
		}
		else
		{
			m_dspRegs.setN(dddd & 7, r);
		}
	}

	void callDSPPflushun(DSP* const _dsp, const TWord op)
	{
		_dsp->op_Pflushun(op);
	}

	void callDSPPfree(DSP* const _dsp, const TWord op)
	{
		_dsp->op_Pfree(op);
	}

	void callDSPPlock(DSP* const _dsp, const TWord ea)
	{
		_dsp->cachePlock(ea);
	}

	void JitOps::op_Pflushun(TWord op)
	{
		callDSPFunc(&callDSPPflushun, op);
	}

	void JitOps::op_Pfree(TWord op)
	{
		callDSPFunc(&callDSPPfree, op);
	}

	void JitOps::op_Plock(TWord op)
	{
		const auto ea = effectiveAddress<Plock>(op);
		if(ea.isImm24())
			callDSPFunc(&callDSPPlock, ea.imm24());
		else
			callDSPFunc(&callDSPPlock, r64(ea.get()));
	}

	void JitOps::jmp(const DspValue& _absAddr)
	{
		m_dspRegs.setPC(_absAddr);
	}

	void JitOps::jsr(const DspValue& _absAddr)
	{
		pushPCSR();
		jmp(_absAddr);

		if (m_fastInterruptMode != FastInterruptMode::None)
		{
			DspValue srVal(m_block, PoolReg::DspSR, true, true);
			const auto sr = r32(srVal);

			const SkipLabel skip(m_asm);

			if(m_fastInterruptMode == FastInterruptMode::Dynamic)
			{
				const RegGP processingMode(m_block);
				getDspProcessingMode(r64(processingMode));

				m_asm.cmp(processingMode, DSP::ProcessingMode::FastInterrupt);
				m_asm.jnz(skip);
			}

			// the interrupt control cycle clears the loop flags too, FV as well as LF. On arm64 the
			// masks stay split one bit at a time, the same reason the others already are
#ifdef HAVE_ARM64
			m_asm.and_(sr, asmjit::Imm(~(SR_S1 | SR_S0)));
			m_asm.and_(sr, asmjit::Imm(~(SR_SA)));
			m_asm.and_(sr, asmjit::Imm(~(SR_LF)));
			m_asm.and_(sr, asmjit::Imm(~(SR_FV)));
#else
			m_asm.and_(sr, asmjit::Imm(~(SR_S1 | SR_S0 | SR_SA | SR_LF | SR_FV)));
#endif
			setDspProcessingMode(DSP::LongInterrupt);
		}
	}

	void JitOps::jmp(const TWord _absAddr)
	{
		DspValue r(m_block, _absAddr, DspValue::Immediate24);
		jmp(r);
	}

	void JitOps::jsr(const TWord _absAddr)
	{
		DspValue r(m_block, _absAddr, DspValue::Immediate24);
		jsr(r);
	}

	void JitOps::op_Rti(TWord op)
	{
		popPCSR();

		setDspProcessingMode(DSP::DefaultPreventInterrupt);
	}

	void JitOps::op_Rts(TWord op)
	{
		popPC();
	}

	void callDSPReset(DSP* const _dsp, const TWord op)
	{
		_dsp->op_Reset(op);
	}

	// one run of the instruction at _pc inside a REP loop (rep_exec, repLoopLC): LC counts down before it, then LC is compared
	// with compareValue (or tested for zero) for the jump that follows
	void JitOps::repLoopCycle(const TWord pc, const bool _compare, const TWord compareValue)
	{
		const auto oldPushedRegCount = m_block.stack().pushedRegCount();

		const auto prevLoaded = m_block.dspRegPool().getLoadedRegs();
		const auto prevSpilled = m_block.dspRegPool().getSpilledRegs();

		m_asm.dec(m_dspRegs.getLC(JitDspRegs::ReadWrite));
		emit(pc);

		if(_compare)
		{
			if(compareValue)
				m_asm.cmp(r32(m_dspRegs.getLC(JitDspRegs::Read)), asmjit::Imm(compareValue));
			else
				m_asm.test_(r32(m_dspRegs.getLC(JitDspRegs::Read)));
		}

		const auto newPushedRegCount = m_block.stack().pushedRegCount();

		if(m_repMode != RepFirst)
			assert(newPushedRegCount == oldPushedRegCount);

		if(m_repMode == RepLoop)
		{
			// this is not currently happening, but might be for other code in the future. Check it once it appears.
			// A valid safe bet /workaround is to release the whole pool after each loop iteration, but costs a lot of performance obviously
			const auto written = m_block.dspRegPool().getWrittenRegs();

			const auto nowLoaded = m_block.dspRegPool().getLoadedRegs();
			const auto nowSpilled = m_block.dspRegPool().getSpilledRegs();

			const auto prevNotLoaded = ~prevLoaded;
			const auto prevNotSpilled = ~prevSpilled;

			const auto loadedDuringCycle = prevNotLoaded & nowLoaded;
			const auto spilledDuringCycle = prevNotSpilled & nowSpilled;

			const auto loadedAndWritten = loadedDuringCycle & written;
			const auto spilledAndWritten = spilledDuringCycle & written;

			assert(loadedAndWritten == DspRegFlags::None);
			assert(spilledAndWritten == DspRegFlags::None);

			m_block.dspRegPool().releaseByFlags(loadedAndWritten);
			m_block.dspRegPool().releaseByFlags(spilledAndWritten);
		}
	}

	// Runs the instruction at _pc LC times (none if LC is 0, then it jumps to _end) with the DSP registers kept in host
	// registers: the first two runs fill the register cache, the loop in between must not change it. The caller binds
	// _end after this and then leaves rep mode, see rep_exec
	void JitOps::repLoopLC(const TWord pc, const asmjit::Label& end)
	{
		const auto start = m_asm.newLabel();
		const auto last = m_asm.newLabel();

		m_block.dspRegPool().releaseAll();
		m_block.dspRegPool().setRepMode(true);

		m_asm.test_(r32(m_dspRegs.getLC(JitDspRegs::Read)));
		m_asm.jz(end);

		// execute it two times without being part of the loop to fill register cache
		m_repMode = RepFirst;
		repLoopCycle(pc, true, 1);
		m_asm.jz(last);
		m_asm.test_(r32(m_dspRegs.getLC(JitDspRegs::Read)));
		m_asm.jz(end);

		m_repMode = RepLoop;
		repLoopCycle(pc, true, 1);
		m_asm.jz(last);

		m_asm.bind(start);
		repLoopCycle(pc, true, 1);
		m_asm.jnz(start);

		m_repMode = RepLast;
		m_asm.bind(last);
		repLoopCycle(pc, false);
	}

	void JitOps::rep_exec(const TWord _lc)
	{
		// detect div loops and use custom code to speed them up

		TWord opA;
		TWord opB;
		m_block.dsp().mem.getOpcode(m_pcCurrentOp + 1, opA, opB);

		if(opA && !OpcodeInfo::isParallelOpcode(opA))
		{
			const auto* oi = m_block.dsp().opcodes().findNonParallelOpcodeInfo(opA);
			if(oi && oi->getInstruction() == Div)
			{
				op_Rep_Div(opA, _lc);
				m_opSize++;
				return;
			}
		}
		else if(!opA)
		{
			// rep nop => do nothing
			m_blockRuntimeData.getEncodedInstructionCount() += _lc;

			// Note: We use _lc minus one because the operation itself was already counted once in JitBlock.cpp, where it just counts every translated op already
			m_blockRuntimeData.getEncodedCycleCount() += (_lc-1) * dsp56k::calcCycles(Nop, m_pcCurrentOp, 0, 0, 0);
			m_opSize++;
			return;
		}

		// regular processing
		DspValue lc(m_block, _lc, DspValue::Immediate24);
		rep_exec(lc);
	}

	void JitOps::rep_exec(DspValue& _lc)
	{
		const auto hasImmediateOperand = _lc.isImmediate();
		TWord lcImmediateOperand = hasImmediateOperand ? _lc.imm24() : 0;

		// backup LC
		const RegXMM lcBackup(m_block);
		m_asm.movd(lcBackup, r32(m_dspRegs.getLC(JitDspRegs::Read)));

		if(hasImmediateOperand)
			m_asm.mov(r32(m_dspRegs.getLC(JitDspRegs::Write)), asmjit::Imm(_lc.imm24()));
		else
			m_asm.mov(r32(m_dspRegs.getLC(JitDspRegs::Write)), r32(_lc.get()));

		_lc.release();

		const auto opSize = m_opSize;				// remember old op size as it gets overwritten by the child instruction
		const auto pc = m_pcCurrentOp + m_opSize;

		const auto repBodyCycles = calcCycles(pc);

		if(hasImmediateOperand)
		{
			m_blockRuntimeData.getEncodedInstructionCount() += lcImmediateOperand;
			m_blockRuntimeData.getEncodedCycleCount() += (lcImmediateOperand-1) * repBodyCycles;
		}
		else
		{
			const auto lc = r32(m_dspRegs.getLC(JitDspRegs::Read));
			m_block.increaseInstructionCount(lc);

			const RegGP temp(m_block);
			m_asm.mov(r32(temp), asmjit::Imm(repBodyCycles));
#ifdef HAVE_ARM64
			m_asm.smull(r64(temp), r32(temp), r32(lc));
#else
			m_asm.imul(r32(temp), r32(lc));
#endif
			m_asm.sub(r32(temp), repBodyCycles);
			m_block.increaseCycleCount(r32(temp));
		}

		const auto start = m_asm.newLabel();
		const auto end = m_asm.newLabel();

		if(hasImmediateOperand)
		{
			if(lcImmediateOperand == 0)
				lcImmediateOperand = 65536;

			// unrool up to a size of 4
			if(lcImmediateOperand <= 4)
			{
				for(TWord i=0; i<lcImmediateOperand; ++i)
				{
					if(i == lcImmediateOperand-1)
						m_repMode = RepLast;
					else if(i==0)
						m_repMode = RepFirst;
					else
						m_repMode = RepLoop;

					repLoopCycle(pc, false);
				}
			}
			else
			{
				m_block.dspRegPool().releaseAll();
				m_block.dspRegPool().setRepMode(true);

				// execute it two times without being part of the loop to fill register cache
				m_repMode = RepFirst;
				repLoopCycle(pc, false);

				m_repMode = RepLoop;
				repLoopCycle(pc, false);

				m_asm.bind(start);
				repLoopCycle(pc, true, 1);
				m_asm.jnz(start);

				m_repMode = RepLast;
				repLoopCycle(pc, false);			
			}
		}
		else
		{
			repLoopLC(pc, end);
		}

		m_asm.bind(end);

		m_block.dspRegPool().setRepMode(false);
		m_repMode = RepNone;
		m_repTemps.clear();

		// restore previous LC
		m_asm.movd(r32(m_dspRegs.getLC(JitDspRegs::Write)), lcBackup);

		// op size is the sum of the rep plus the child op. The manual only allows a single-word child, but sim56300
		// repeats a two-word one with its one extension word and continues behind both words, which this does too.
		m_opSize += opSize;
	}

	/*	JitConfig::doLoopMacKernel: the FIR tap loop mac y0,x0,a x:(r0)-,x0 y:(r6)+,y0 run as C++. Called with every DSP register
		in memory and LC = the number of runs (>= 1). Returns 0 without changing anything when it cannot give exactly what the
		plain loop gives (see JitConfig::doLoopMacKernel), then the plain loop runs. Each run: a += 2 * x0 * y0 (fractional
		24 x 24 bit, into the 56-bit accumulator), then x0 = X:(r0), r0 - 1, y0 = Y:(r6), r6 + 1. With no partial sum outside
		56 bits the result is the exact integer sum in any order, so it is summed in blocks; a block that could overflow is
		checked product by product. CCR as the last run leaves it: N Z E U from the result, V clear, L and the rest unchanged.
	*/
	static TWord callDspFirMacLoop(DSP* _dsp, TWord)
	{
		auto& regs = _dsp->regs();
		const TWord sr = static_cast<TWord>(regs.sr.var);

		if(sr & (SR_S0 | SR_S1 | SR_SM | SR_SA))
			return 0;
		if((regs.m[0].var & 0xffffff) != 0xffffff || (regs.m[6].var & 0xffffff) != 0xffffff)
			return 0;

		const TWord n = static_cast<TWord>(regs.lc.var) & 0xffffff;
		const TWord r0 = static_cast<TWord>(regs.r[0].var) & 0xffffff;
		const TWord r6 = static_cast<TWord>(regs.r[6].var) & 0xffffff;

		auto& mem = _dsp->memory();
		if(n == 0 || r0 >= mem.size(MemArea_X) || r0 < n - 1 || r6 + (n - 1) >= mem.size(MemArea_Y))
			return 0;

		const TWord* const xMem = mem.getMemAreaPtr(MemArea_X);
		const TWord* const yMem = mem.getMemAreaPtr(MemArea_Y);

		auto s24 = [](const TWord _w) { return static_cast<int64_t>(static_cast<int32_t>(_w << 8) >> 8); };

		constexpr int64_t lim = int64_t(1) << 55;		// the accumulator: -2^55 .. 2^55-1, right-aligned
		constexpr int64_t maxProduct = int64_t(1) << 47;	// |2 * x * y| for 24-bit fractions

		int64_t acc = regs.a.var >> g_aluBitOffset;

		acc += 2 * s24(static_cast<TWord>(regs.x.var) & 0xffffff) * s24(static_cast<TWord>(regs.y.var) & 0xffffff);
		if(acc >= lim || acc < -lim)
			return 0;

		// the other n-1 runs multiply X:(r0 - k) by Y:(r6 + k), k = 0 .. n-2
		constexpr TWord block = 128;
		for(TWord k = 0; k + 1 < n;)
		{
			const TWord len = std::min(block, n - 1 - k);
			const int64_t reach = static_cast<int64_t>(len) * maxProduct;

			if(acc + reach < lim && acc - reach >= -lim)
			{
				int64_t sum = 0;
				for(TWord i = 0; i < len; ++i)
					sum += s24(xMem[r0 - k - i]) * s24(yMem[r6 + k + i]);
				acc += 2 * sum;
			}
			else
			{
				for(TWord i = 0; i < len; ++i)
				{
					acc += 2 * s24(xMem[r0 - k - i]) * s24(yMem[r6 + k + i]);
					if(acc >= lim || acc < -lim)
						return 0;
				}
			}
			k += len;
		}

		regs.a.var = static_cast<int64_t>(static_cast<uint64_t>(acc) << g_aluBitOffset);
		regs.x.var = (regs.x.var & 0xffffff000000) | (xMem[r0 - (n - 1)] & 0xffffff);
		regs.y.var = (regs.y.var & 0xffffff000000) | (yMem[r6 + (n - 1)] & 0xffffff);
		regs.r[0].var = static_cast<int32_t>((r0 - n) & 0xffffff);
		regs.r[6].var = static_cast<int32_t>((r6 + n) & 0xffffff);

		TWord ccr = sr & ~static_cast<TWord>(CCR_N | CCR_Z | CCR_E | CCR_U | CCR_V);
		if(acc < 0)
			ccr |= CCR_N;
		if(acc == 0)
			ccr |= CCR_Z;
		const int64_t integerPart = acc >> 47;
		if(integerPart != 0 && integerPart != -1)
			ccr |= CCR_E;
		if(((acc >> 47) & 1) == ((acc >> 46) & 1))
			ccr |= CCR_U;
		regs.sr.var = static_cast<int32_t>(ccr);

		return 1;
	}

	bool JitOps::firMacKernel(const TWord _pc) const
	{
		if(!m_block.getConfig().doLoopMacKernel)
			return false;
		TWord opA, opB;
		m_block.dsp().memory().getOpcode(_pc, opA, opB);
		return opA == 0xf0d0d2;		// mac y0,x0,a x:(r0)-,x0 y:(r6)+,y0
	}

	/*	The instruction of a block that is a whole DO loop body, see JitConfig::doLoopBodyInRegisters.
		The plain block runs the instruction once and then its loop end code: if the instruction ends the running loop
		(LF set, LA = its address) and LC > 1, LC is decremented and the block jumps back to its own start, where the DSP
		registers are loaded again; if LC <= 1 the loop ends (do_end). Here the same iterations run in one go: LC times if
		the instruction ends the running loop and LC > 1, once otherwise, the way REP runs its instruction, followed by the
		same do_end if it ends the loop. Meanwhile LC is the REP counter. It gets its old value back afterwards, do_end
		takes LA and LC from the stack anyway. The instruction cannot touch SR, LA, LC or the stack (JitBlock checks), so
		the loop end test gives the same answer before and after the iterations.
		Counts: the block adds one run of the instruction, the remaining LC-1 are added here, as the plain block adds one
		run per iteration. Nothing in between looks at them: the instruction does not access peripherals.
		CCR: computed from the result of the last run, which is what the plain block does too, it skips the CCR update while
		the loop goes on (JitBlock checks the same condition for that).
	*/
	void JitOps::doLoopBodyInRegisters(const TWord _pc, const TWord _cycles, const TWord _loopEnd)
	{
		auto& pool = m_block.dspRegPool();

		const RegXMM lcBackup(m_block);

		{
			// nothing may be allocated inside the branches, see jumpIfLoop in JitBlock::emit
			const RegGP temp(m_block);
			const RegGP temp2(m_block);

			const auto sr = r32(pool.get(PoolReg::DspSR, true, false));
			const auto la = r32(pool.get(PoolReg::DspLA, true, false));
			const auto lc = r32(pool.get(PoolReg::DspLC, true, true));

			pool.lock(PoolReg::DspSR);
			pool.lock(PoolReg::DspLA);
			pool.lock(PoolReg::DspLC);

			m_asm.movd(lcBackup, lc);

			const auto once = m_asm.newLabel();
			const auto counted = m_asm.newLabel();

			jumpIfNotLoopEnd(once, sr, la, r32(temp), _loopEnd);
			m_asm.cmp(lc, asmjit::Imm(1));
			m_asm.jg(counted);				// the loop end code ends the loop on LC <= 1 (jle)
			m_asm.bind(once);
			m_asm.mov(lc, asmjit::Imm(1));
			m_asm.bind(counted);

			// LC-1 more runs than the block counts
			m_asm.mov(r32(temp), lc);
			m_asm.dec(r32(temp));
			m_block.increaseInstructionCount(r32(temp));
			m_asm.mov(r32(temp2), asmjit::Imm(_cycles));
#ifdef HAVE_ARM64
			m_asm.smull(r64(temp), r32(temp), r32(temp2));
#else
			m_asm.imul(r32(temp), r32(temp2));
#endif
			m_block.increaseCycleCount(r32(temp));

			pool.unlock(PoolReg::DspSR);
			pool.unlock(PoolReg::DspLA);
			pool.unlock(PoolReg::DspLC);
		}

		const auto end = m_asm.newLabel();

		if(firMacKernel(_pc))
		{
			// the C++ function reads and writes the DSP registers in memory: everything goes there first, LC holds the run count
			updateDirtyCCR();
			pool.releaseAll();

			{
				const FuncArg r0(m_block, 0);
				const FuncArg r1(m_block, 1);
				m_block.mem().makeDspPtr(r0);
				m_asm.mov(r32(r1), asmjit::Imm(0));
				m_block.stack().call(asmjit::func_as_ptr(&callDspFirMacLoop));
			}

			const auto handled = m_asm.newLabel();
			m_asm.test_(r32(regReturnVal));
			m_asm.jnz(handled);

			// declined: the in-register loop, then the same state as the other path (registers in memory, CCR resolved)
			repLoopLC(_pc, end);
			m_asm.bind(end);

			pool.setRepMode(false);
			m_repMode = RepNone;
			m_repTemps.clear();

			updateDirtyCCR();
			pool.releaseAll();

			m_asm.bind(handled);
		}
		else
		{
			repLoopLC(_pc, end);
			m_asm.bind(end);

			pool.setRepMode(false);
			m_repMode = RepNone;
			m_repTemps.clear();
		}

		m_asm.movd(r32(m_dspRegs.getLC(JitDspRegs::Write)), lcBackup);

		// the loop end code of the plain block, without the jump back
		{
			const RegGP temp(m_block);

			const auto sr = r32(pool.get(PoolReg::DspSR, true, true));
			const auto la = r32(pool.get(PoolReg::DspLA, true, true));
			pool.get(PoolReg::DspLC, true, true);

			pool.lock(PoolReg::DspSR);
			pool.lock(PoolReg::DspLA);
			pool.lock(PoolReg::DspLC);

			const auto skip = m_asm.newLabel();
			jumpIfNotLoopEnd(skip, sr, la, r32(temp), _loopEnd);
			do_end(temp);
			m_asm.bind(skip);

			pool.unlock(PoolReg::DspSR);
			pool.unlock(PoolReg::DspLA);
			pool.unlock(PoolReg::DspLC);
		}
	}

	void JitOps::op_Rep_xxx(TWord op)
	{
		const auto loopcount = getFieldValue<Rep_xxx,Field_hhhh, Field_iiiiiiii>(op);
		rep_exec(loopcount);
	}

	void JitOps::op_Rep_ea(TWord op)
	{
		DspValue lc(m_block);
		readMem<Rep_ea>(lc, op);
		rep_exec(lc);
	}

	void JitOps::op_Rep_aa(TWord op)
	{
		DspValue lc(m_block);
		readMem<Rep_aa>(lc, op);
		rep_exec(lc);
	}

	void JitOps::op_Rep_S(TWord op)
	{
		const auto dddddd = getFieldValue<Rep_S,Field_dddddd>(op);
		DspValue lc(m_block);
		decode_dddddd_read(lc, dddddd);
		rep_exec(lc);
	}

	void JitOps::op_Reset(TWord op)
	{
		callDSPFunc(&callDSPReset, op);
	}

	bool JitOps::isPeriphAddress(const TWord _addr) const
	{
		return _addr >= getPeriphStartAddr();
	}

	bool JitOps::isExternalBusAddress(const TWord _addr) const
	{
		const auto& config = m_block.getConfig();
		return _addr >= config.externalBusBegin && _addr < config.externalBusEnd;
	}

	bool JitOps::isCppHandledAddress(const TWord _addr) const
	{
		return isPeriphAddress(_addr) || isExternalBusAddress(_addr);
	}

	TWord JitOps::getPeriphStartAddr() const
	{
		const auto* mode = m_block.getMode();
		if(!mode)
		{
			assert(!m_block.getConfig().support16BitSCMode);
			return XIO_Reserved_High_First;
		}
		if(mode->testSR(SRB_SC))
			return XIO_Reserved_High_First_16;
		return XIO_Reserved_High_First;
	}

}
