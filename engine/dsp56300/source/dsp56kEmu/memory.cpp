#include "memory.h"


#include <fstream>
#include <iomanip>

#include "disasm.h"
#include "dsp.h"
#include "error.h"
#include "omfloader.h"

namespace dsp56k
{
	int g_memWatchTag = 0;	// harness sets this per-core before running (WRWATCH tag)

	// CORETRACE only records once armed (see kc_set_core_trace_armed) -- the real boot-ROM
	// path's own loading/init work generates tens of millions of shared-memory writes before
	// a rig is ever injected (confirmed: >20M lines in well under a minute), which is both an
	// impractical amount of disk I/O and irrelevant to a stomps-on/off
	// comparison (boot is deterministic and rig-independent, so tracing it never helps the
	// diff). Default false so accidentally leaving CORETRACE set doesn't silently reintroduce
	// the same problem.
	bool g_coreTraceArmed = false;

	// PC of the instruction currently being interpreted, published by DSP::execOp. WRWATCH must use THIS
	// rather than m_dsp->getPC(): inside a DO loop the DSP's own PC does not advance per instruction, so
	// every write in the loop body inherited the same (or a stale) PC — which produced thousands of writes
	// attributed to pc=000000 and identical window-sized counts for two different watched ranges.
	TWord g_lastExecPC = 0;

	// Audio TX frame counter, published by the caller once per rendered frame. Consumed by
	// TIERTRACE below so its log lines are directly comparable to MEMWATCH/PMEMDUMP/XMEMDUMP
	// frame numbers from the same render. uint64_t (not TWord) because a long render can exceed
	// 2^24 frames.
	uint64_t g_dspFrameCount = 0;

	// env-gated PER-PC WRITE PROFILER: WRPCS=<pc>[,<pc>...] (hex, up to 8 storing instructions).
	// WRWATCH answers "who wrote into this window" with a single register snapshot; this answers the
	// complementary question "how far did that store actually sweep, and how many times did it run".
	// A CONTIGUOUS RUN of ascending offsets maps 1:1 onto one DO-loop invocation, so the run list gives
	// the per-invocation start address and length directly — which discriminates "the pointer is wrong"
	// from "the loop iterates far more often than the counter read at the top suggests".
	struct WrPcProfiler
	{
		static constexpr int MaxPcs		= 8;
		static constexpr int MaxRuns	= 64;

		struct Run { TWord start, end; uint32_t n; int area; };
		struct Entry { TWord pc; uint64_t count; Run runs[MaxRuns]; int nRuns; };

		Entry	entries[MaxPcs];
		int		count	= 0;
		bool	active	= false;

		WrPcProfiler()
		{
			const char* s = getenv("WRPCS");
			if(!s)
				return;
			while(*s && count < MaxPcs)
			{
				char* end = nullptr;
				const TWord pc = static_cast<TWord>(strtoul(s, &end, 16));
				if(end == s)
					break;
				entries[count].pc = pc;
				entries[count].count = 0;
				entries[count].nRuns = 0;
				++count;
				s = end;
				while(*s == ',' || *s == ' ')
					++s;
			}
			active = count > 0;
		}

		void note(const TWord _pc, const int _area, const TWord _offset)
		{
			for(int i=0; i<count; ++i)
			{
				if(entries[i].pc != _pc)
					continue;
				Entry& e = entries[i];
				++e.count;
				if(e.nRuns > 0)
				{
					Run& r = e.runs[e.nRuns-1];
					// extend while the store keeps walking upwards through the same area
					if(r.area == _area && (_offset == r.end + 1 || _offset == r.end))
					{
						r.end = _offset;
						++r.n;
						return;
					}
				}
				if(e.nRuns < MaxRuns)
				{
					Run& r = e.runs[e.nRuns++];
					r.start = r.end = _offset;
					r.n = 1;
					r.area = _area;
				}
				return;
			}
		}

		bool dumped = false;

		// Callable from the harness's SIGSEGV handler: the run of interest dies by signal and the
		// harness exits with _exit(), which skips static destructors — so an exit-time-only dump
		// would never be seen on exactly the runs we care about.
		void dump()
		{
			if(!active || dumped)
				return;
			dumped = true;
			for(int i=0; i<count; ++i)
			{
				const Entry& e = entries[i];
				fprintf(stderr, "WRPCS pc=%06x writes=%llu runs=%d\n", e.pc, static_cast<unsigned long long>(e.count), e.nRuns);
				for(int r=0; r<e.nRuns; ++r)
					fprintf(stderr, "   run%02d area=%d %05x..%05x n=%u\n", r, e.runs[r].area, e.runs[r].start, e.runs[r].end, e.runs[r].n);
			}
			fflush(stderr);
		}

		~WrPcProfiler()
		{
			dump();
		}
	};

	static WrPcProfiler g_wrPcProfiler;

	// env-gated WRITER HISTOGRAM: WRHIST=<lo>[:<hi>] (hex X-addresses, hi defaults to lo+0x80).
	// The inverse question to WRPCS: given an address range, WHICH instructions write it and how often.
	// WRWATCH would answer this too but prints one line per write, and the model range is rewritten every
	// audio block — millions of lines. This keeps only a per-PC count plus the min/max offset touched.
	struct WrHist
	{
		static constexpr int MaxPcs = 64;

		struct Entry { TWord pc; uint64_t count; TWord lo, hi; int area; };

		Entry	entries[MaxPcs];
		int		count	= 0;
		bool	active	= false;
		TWord	lo		= 0;
		TWord	hi		= 0;
		bool	dumped	= false;

		const char*	label	= "WRHIST";
		const char*	verb	= "writes";

		// Parameterised by env var so the SAME structure can answer the read-side question. RDHIST is
		// the counterpart the model hunt needs: the descriptor coefficient buffers are provably inert,
		// so the question is no longer "who writes the model" but "who READS the coefficients the audio
		// path actually uses, and from which addresses".
		explicit WrHist(const char* _env = "WRHIST", const char* _verb = "writes")
			: label(_env), verb(_verb)
		{
			const char* s = getenv(_env);
			if(!s)
				return;
			char* end = nullptr;
			lo = static_cast<TWord>(strtoul(s, &end, 16));
			hi = (end && *end == ':') ? static_cast<TWord>(strtoul(end+1, nullptr, 16)) : lo + 0x80;
			active = hi > lo;
		}

		void note(const TWord _pc, const int _area, const TWord _offset)
		{
			for(int i=0; i<count; ++i)
			{
				if(entries[i].pc != _pc || entries[i].area != _area)
					continue;
				++entries[i].count;
				if(_offset < entries[i].lo) entries[i].lo = _offset;
				if(_offset > entries[i].hi) entries[i].hi = _offset;
				return;
			}
			if(count < MaxPcs)
			{
				Entry& e = entries[count++];
				e.pc = _pc; e.count = 1; e.lo = e.hi = _offset; e.area = _area;
			}
		}

		void dump()
		{
			if(!active || dumped)
				return;
			dumped = true;
			fprintf(stderr, "%s range %05x..%05x — %d distinct PCs\n", label, lo, hi, count);
			for(int i=0; i<count; ++i)
				fprintf(stderr, "   pc=%06x area=%d %s=%llu span=%05x..%05x\n",
					entries[i].pc, entries[i].area, verb,
					static_cast<unsigned long long>(entries[i].count), entries[i].lo, entries[i].hi);
			fflush(stderr);
		}

		~WrHist() { dump(); }
	};

	static WrHist g_wrHist;
	static WrHist g_rdHist("RDHIST", "reads");

	void dumpWrPcProfiler()
	{
		g_wrPcProfiler.dump();
		g_wrHist.dump();
		g_rdHist.dump();
	}

	constexpr bool g_useInitPattern	= false;
	constexpr TWord g_initPattern	= 0xabcabcab;

	// _____________________________________________________________________________
	// Memory
	//
	Memory::Memory(const IMemoryValidator& _memoryMap, TWord _memSize/* = 0xc00000*/, TWord* _externalBuffer/* = nullptr*/)
		: m_memoryMap(_memoryMap)
		, m_size({_memSize, _memSize, _memSize})
		, m_mem({nullptr})
		, m_bridgedMemoryAddress(_memSize)
		, m_dsp(nullptr)
	{
		auto* address = _externalBuffer;

		if(!address)
		{
			m_buffer.resize(static_cast<size_t>(_memSize) * MemArea_COUNT, 0);
			address = &m_buffer[0];
		}

		p = address;	address += sizeP();
		x = address;	address += sizeXY();
		y = address;

		m_mem[MemArea_X] = x;
		m_mem[MemArea_Y] = y;
		m_mem[MemArea_P] = p;

#if MEMORY_HEAT_MAP
		for(size_t i=0; i<MemArea_COUNT; ++i)
			m_heatMap[i].resize(size());
#endif

		if(g_useInitPattern)
			fillWithInitPattern();
	}

	Memory::Memory(const IMemoryValidator& _memoryMap, TWord _memSizeP, TWord _memSizeXY, TWord _brigedMemoryAddress/* = 0*/, TWord* _externalBuffer/* = nullptr*/, std::vector<MemoryMirror> _mirrors/* = {}*/)
		: m_memoryMap(_memoryMap)
		, m_size({_memSizeP, _memSizeXY, _memSizeXY})
		, m_mem({nullptr})
		, m_bridgedMemoryAddress(_brigedMemoryAddress)
		, m_dsp(nullptr)
	{
		// As XY is bridged to P for all addresses >= _brigedMemoryAddress, we need to allocate more for P but less for XY if a bridged address is specified
		const auto pSize = calcPMemSize(_memSizeP, _memSizeXY, _brigedMemoryAddress);
		const auto xySize = calcXYMemSize(_memSizeXY, _brigedMemoryAddress);

		m_mmuBuffer.reset(new MemoryBuffer(pSize, xySize, _brigedMemoryAddress, _mirrors));

		if(m_mmuBuffer->isValid())
		{
			x = m_mmuBuffer->ptrX();
			y = m_mmuBuffer->ptrY();
			p = m_mmuBuffer->ptrP();
			m_mirrors = std::move(_mirrors);
		}
		else
		{
			// only the host MMU can show the same memory at two addresses
			if(!_mirrors.empty())
				LOG("Memory mirrors are not available without the host MMU, they are ignored");

			m_mmuBuffer.reset();
			auto* address = _externalBuffer;

			if(!address)
			{
				m_buffer.resize(calcMemSize(_memSizeP, _memSizeXY, _brigedMemoryAddress), 0);
				address = &m_buffer[0];
			}

			// try to keep internal XY and P addresses as close together as possible
			if(xySize < pSize)
			{
				x = address;	address += xySize;
				y = address;	address += xySize;
				p = address;
			}
			else
			{
				p = address;	address += pSize;
				x = address;	address += xySize;
				y = address;
			}
		}

		m_mem[MemArea_X] = x;
		m_mem[MemArea_Y] = y;
		m_mem[MemArea_P] = p;
	}

	// _____________________________________________________________________________
	// set
	//
	bool Memory::dspWrite( EMemArea& _area, TWord& _offset, TWord _value )
	{
#if MEMORY_HEAT_MAP
		++m_heatMap[_area][_offset];
#endif

#if DSP56300_DEBUGGER
		if(m_dsp->getDebugger())
			m_dsp->getDebugger()->onMemoryWrite(_area, _offset, _value);
#endif

		memTranslateAddress(_area, _offset);

		// SUPPRESSWRITEBACK=1 -- audio-artifact investigation, a
		// binary causal test: the DLY stomp's interpolation stage writes its computed result back
		// into the same delay buffer at P:0x555d/0x561, at 4x the rate of the main write loop
		// (confirmed via WRWATCH value logging). This drops ONLY those two writes (code-level,
		// PC-gated skip -- NOT a live memory clamp, which twice this session broke unrelated
		// firmware state when targeting a too-broadly-shared address). If the artifact disappears
		// with this set, the write-back path is causal; if it persists, look elsewhere (the read
		// path instead). Silent no-op when unset.
		static const char* const s_envSUPPRESSWRITEBACK = getenv("SUPPRESSWRITEBACK");	// read once: this runs per instruction / write
		if(const char* swb = s_envSUPPRESSWRITEBACK)
		{
			(void)swb;
			if(g_lastExecPC == 0x00555d || g_lastExecPC == 0x005561)
				return true;
		}
		// SUPPRESSMAINWRITE=1 -- follow-up to SUPPRESSWRITEBACK above: that test showed the
		// interpolation write-back is NOT the artifact's source (no reduction in the quiet-gap
		// spectral test). Testing the MAIN write loop (P:0x53c7/0x53c8) instead.
		static const char* const s_envSUPPRESSMAINWRITE = getenv("SUPPRESSMAINWRITE");	// read once: this runs per instruction / write
		if(const char* smw = s_envSUPPRESSMAINWRITE)
		{
			(void)smw;
			if(g_lastExecPC == 0x0053c7 || g_lastExecPC == 0x0053c8)
				return true;
		}

		if(g_wrPcProfiler.active)
			g_wrPcProfiler.note(g_lastExecPC, static_cast<int>(_area), _offset);

		if(g_wrHist.active && _offset >= g_wrHist.lo && _offset < g_wrHist.hi)
			g_wrHist.note(g_lastExecPC, static_cast<int>(_area), _offset);

		// env-gated WRITE-WATCH (tagged by core): log the PC of any write to a watched range
		{
			static const char* ww = getenv("WRWATCH");
			static uint32_t wwlo = ww ? (uint32_t)strtoul(ww,0,16) : 0;
			if(wwlo && _offset>=wwlo && _offset<wwlo+0x800 && m_dsp)
			{
				// On the FIRST watched write, dump R and M. The stores of interest sit inside DO loops,
				// where harness breakpoints never fire, so this is the only way to see the addressing
				// registers at the moment of the write. M != 0xffffff means MODULO addressing, which makes
				// (rN)+ wrap inside a circular buffer and can land writes far from the apparent pointer.
				// Skip (a) the zero-fill clear and (b) anything before the interpreter starts — segment
				// loading and POKE run with g_lastExecPC still 0 and would otherwise steal the report.
				// WRWATCHPC=<hex> narrows it further to one storing instruction, which is what you need
				// when a legitimate writer (e.g. the allocator at 0x545b9) hits the range before the
				// corrupting one does.
				static const char* wwpcEnv = getenv("WRWATCHPC");
				static const uint32_t wwpc = wwpcEnv ? (uint32_t)strtoul(wwpcEnv,0,16) : 0;
				static bool first = true;
				if(first && _value && g_lastExecPC && (!wwpc || g_lastExecPC == wwpc))
				{
					first = false;
					const auto& r = m_dsp->regs();
					fprintf(stderr,"WRWATCH first hit at %d:%05x pc=%06x\n  r:", (int)_area,_offset,g_lastExecPC);
					for(int i=0;i<8;++i) fprintf(stderr," %06x", r.r[i].var & 0xffffff);
					fprintf(stderr,"\n  m:");
					for(int i=0;i<8;++i) fprintf(stderr," %06x", r.m[i].var & 0xffffff);
					fprintf(stderr,"\n  n:");
					for(int i=0;i<8;++i) fprintf(stderr," %06x", r.n[i].var & 0xffffff);
					fprintf(stderr,"\n");
				}
				fprintf(stderr,"WR tag=%d %d:%05x=%06x pc=%06x frame=%llu\n", g_memWatchTag,(int)_area,_offset,_value&0xffffff,g_lastExecPC,
					(unsigned long long)g_dspFrameCount);
			}
		}

		// BURSTWATCH=<lo_frame>:<hi_frame>[:<addr_lo>:<addr_hi>] -- audio-artifact investigation,
		// hardware-vs-emulator impulse comparison: real Kemper hardware and this
		// emulator were both fed the same isolated-click test signal through the JMP rig's DLY-only
		// stream and independently analyzed (no cross-alignment, since hardware/emulator share no
		// common internal "time zero"). At matched RELATIVE offsets from each
		// recording's own click onset (~420-450ms and ~891ms later), real hardware produces a clean
		// spectral copy of the click (~2.3kHz) while THIS EMULATOR produces a broadband, near-Nyquist
		// noise burst instead -- confirmed by ear. In this exact render (JMP rig, DLY-only,
		// audio/input/impulse_test.wav, the standard SETTLE=350000/WAVSTART=200000 recipe), those
		// bursts land at approximately frame 264900 and frame 284470 (click onset measured at frame
		// 245188). This logs every write into the Y-space delay buffer (Y:0x7b0000-0x7bffff) during
		// a given frame window, to catch the writer red-handed -- silent no-op unless set.
		if(_area == MemArea_Y && _offset >= 0x7b0000 && _offset < 0x7c0000)
		{
			static const char* bw = getenv("BURSTWATCH");
			static uint64_t bwLo = 0, bwHi = 0;
			static TWord bwAddrLo = 0x7b0000, bwAddrHi = 0x7c0000;
			static bool bwParsed = false;
			if(bw && !bwParsed)
			{
				bwParsed = true;
				char* end = nullptr;
				bwLo = strtoull(bw, &end, 10);
				bwHi = (end && *end == ':') ? strtoull(end+1, &end, 10) : bwLo;
				if(end && *end == ':')
				{
					bwAddrLo = static_cast<TWord>(strtoul(end+1, &end, 16));
					bwAddrHi = (end && *end == ':') ? static_cast<TWord>(strtoul(end+1, nullptr, 16)) : bwAddrLo + 0x100;
				}
			}
			if(bw && g_dspFrameCount >= bwLo && g_dspFrameCount <= bwHi && _offset >= bwAddrLo && _offset < bwAddrHi)
				fprintf(stderr, "BURSTWATCH frame=%llu y:%06x=%06x pc=%06x\n",
					(unsigned long long)g_dspFrameCount, _offset, _value & 0xffffff, g_lastExecPC);
		}

		// BURSTWATCHX=<lo_frame>:<hi_frame>:<addr_lo>:<addr_hi> -- same as BURSTWATCH above but for
		// X-space, added to trace X:0x602-0x644 (the "x1" stream source feeding the P:0x2345-0x2369
		// gain-smoothing utility's macr at P:0x235f) -- the self-feedback-aliasing hypothesis (this
		// call reading its own prior output) was checked and REFUTED by direct trace (the r4=0x1a32
		// call's r2 output always lands at X:0x641+, never X:0x602+); X:0x602-0x642 is instead a
		// heavily-multiplexed shared scratch region written by several unrelated routines (confirmed
		// via WRHIST=600:682). This finds the LAST writer/value before a given read point.
		if(_area == MemArea_X)
		{
			static const char* bwx = getenv("BURSTWATCHX");
			static uint64_t bwxLo = 0, bwxHi = 0;
			static TWord bwxAddrLo = 0, bwxAddrHi = 0;
			static bool bwxParsed = false;
			if(bwx && !bwxParsed)
			{
				bwxParsed = true;
				char* end = nullptr;
				bwxLo = strtoull(bwx, &end, 10);
				bwxHi = (end && *end == ':') ? strtoull(end+1, &end, 10) : bwxLo;
				if(end && *end == ':')
				{
					bwxAddrLo = static_cast<TWord>(strtoul(end+1, &end, 16));
					bwxAddrHi = (end && *end == ':') ? static_cast<TWord>(strtoul(end+1, nullptr, 16)) : bwxAddrLo + 0x100;
				}
			}
			if(bwx && g_dspFrameCount >= bwxLo && g_dspFrameCount <= bwxHi && _offset >= bwxAddrLo && _offset < bwxAddrHi)
				fprintf(stderr, "BURSTWATCHX frame=%llu x:%06x=%06x pc=%06x\n",
					(unsigned long long)g_dspFrameCount, _offset, _value & 0xffffff, g_lastExecPC);
		}

		// env-gated TIERTRACE=<file>: records EVERY write (not just harness-frame-boundary polls)
		// to X:0x1b5b/X:0x1b5c, the CPU-load/quality-tier selector's output (P:0x3a27/0x3a29 is
		// the selector's own store,
		// P:0x43d1/0x43d4 is a downstream consumer, func_004383, that can reset it again inside the
		// SAME audio frame). Uses g_lastExecPC (the true write-time PC) and g_dspFrameCount (the
		// harness's own frame counter) rather than a post-hoc per-frame poll, which was confirmed to
		// hide same-frame flicker between these two writers.
		{
			struct TierTrace
			{
				FILE* fp = nullptr;
				TierTrace()
				{
					const char* path = getenv("TIERTRACE");
					if(path) fp = fopen(path, "w");
					if(fp) setvbuf(fp, nullptr, _IOLBF, 0);
				}
				~TierTrace() { if(fp) fclose(fp); }
			};
			static TierTrace tt;
			if(tt.fp && _area == MemArea_X && (_offset == 0x1b5b || _offset == 0x1b5c))
				fprintf(tt.fp, "frame=%llu addr=%05x val=%06x pc=%06x\n",
					(unsigned long long)g_dspFrameCount, _offset, _value & 0xffffff, g_lastExecPC);
		}

#ifdef _DEBUG
		assert(_offset < XIO_Reserved_High_First);
		if(!m_memoryMap.memValidateAccess(_area, _offset, true))
			return false;

		if( _offset >= size(_area) )
		{
			LOG_ERR_MEM_WRITE( _offset );
			return false;
		}
#endif
/*
		if( m_dsp && m_dsp->getICTR() )
		{
			const auto oldValue = m_mem[_area][_offset];

			if(oldValue != _value)
			{
				STransaction trans;
				trans.area = _area;
				trans.ictr = m_dsp->getICTR();
				trans.newVal = _value;
				trans.offset = _offset;
				trans.oldVal = m_mem[_area][_offset];
				m_transactionHistory.push_back( trans );

				LOGF( "MEMCHANGE " << g_memAreaNames[_area] << ":" << std::hex << _offset << ", " << std::hex << trans.oldVal << " => " << std::hex << trans.newVal << ", ictr " << trans.ictr );
			}
		}
*/
		if (_offset < size(_area))		// Fix the amazing "write to wrong address" bug
			m_mem[_area][_offset] = _value & 0x00ffffff;

		// DSP56720 dual-core: mirror writes to the shared external region into the peer core's memory,
		// giving TRUE unified external RAM (per-write, instant) instead of periodic delta-sync. Bounded
		// to the real $030000-$03FFFF window (DSP56720RM.txt ch.16) -- anything above it is a core's own
		// private external RAM and must not leak into the peer.
		if (m_sharedPeer && isSharedAddress(_offset))
			m_sharedPeer->mirrorSharedWrite(_area, _offset, _value);

		// env-gated CORETRACE=<file>: records EVERY write into the shared external region
		// (dual-core co-emulation), tagged by g_memWatchTag (the harness sets this to
		// 0/1 before each core's round-robin quantum -- same convention as WRWATCH) so a
		// post-hoc diff can attribute shared-memory activity to whichever core actually wrote
		// it. WRWATCH's own hook is unsuitable here: it's capped to a fixed 0x800-word window,
		// far smaller than the real $030000-$03FFFF shared region (DSP56720RM.txt ch.16).
		if (g_coreTraceArmed && isSharedAddress(_offset))
		{
			struct CoreTrace
			{
				FILE* fp = nullptr;
				CoreTrace()
				{
					const char* path = getenv("CORETRACE");
					if(path) fp = fopen(path, "w");
					if(fp) setvbuf(fp, nullptr, _IOLBF, 0);
				}
				~CoreTrace() { if(fp) fclose(fp); }
			};
			static CoreTrace ct;
			if(ct.fp)
				fprintf(ct.fp, "core=%d area=%d addr=%06x val=%06x pc=%06x\n",
					g_memWatchTag, (int)_area, _offset, _value & 0xffffff, g_lastExecPC);
		}

		return true;
	}

	// _____________________________________________________________________________
	// get
	//
	TWord Memory::get( EMemArea _area, TWord _offset ) const
	{
#if MEMORY_HEAT_MAP
		++m_heatMap[_area][_offset];
#endif

#if DSP56300_DEBUGGER
		if(m_dsp->getDebugger())
			m_dsp->getDebugger()->onMemoryRead(_area, _offset);
#endif

		memTranslateAddress(_area, _offset);

		// env-gated READ HISTOGRAM: RDHIST=<lo>[:<hi>] — which instructions READ this range, how often,
		// and over what span. Uses g_lastExecPC for the same reason WRWATCH does (getPC() is off by one
		// inside the interpreter).
		if(g_rdHist.active && _offset >= g_rdHist.lo && _offset < g_rdHist.hi)
			g_rdHist.note(g_lastExecPC, static_cast<int>(_area), _offset);

		// env-gated READ-WATCH: log the PC of any read to a watched address (dynamic consumer trace)
		{
			static const char* rw = getenv("RDWATCH");
			static uint32_t rwlo = rw ? (uint32_t)strtoul(rw,0,16) : 0;
			if(rwlo && _offset>=rwlo && _offset<rwlo+0x10 && m_dsp)
				fprintf(stderr,"RD frame=%llu %d:%05x pc=%06x\n",(unsigned long long)g_dspFrameCount,(int)_area,_offset,m_dsp->getPC().toWord());
		}

#ifdef _DEBUG
		assert(_offset < XIO_Reserved_High_First);
		if(!m_memoryMap.memValidateAccess(_area, _offset, true))
			return 0;
#endif
		if( _offset >= size(_area) )
		{
			LOG_ERR_MEM_READ( _offset );
			return 0;
		}

		auto res = m_mem[_area][_offset];

		// FORCEREAD=<lo_frame>:<hi_frame>:<addr_lo>:<addr_hi>[:<value_hex>] -- audio-artifact
		// investigation, surgical ablation: force reads in a narrow
		// frame+address window to a fixed value (default 0) instead of the real memory content, to
		// test causality of a SPECIFIC input stream without silencing the whole delay buffer (the
		// earlier SUPPRESSWRITEBACK/SUPPRESSMAINWRITE tests were too broad and couldn't distinguish
		// "removed the bug" from "removed the delay's own legitimate echo"). Used here to freeze the "x1" stream
		// (X:0x602-0x622) feeding the P:0x2345-0x2369 gain-smoothing utility's macr, at the exact
		// frame window of the confirmed near-Nyquist burst. Silent no-op unless set.
		if(_area == MemArea_X)
		{
			static const char* fr = getenv("FORCEREAD");
			static uint64_t frLo = 0, frHi = 0;
			static TWord frAddrLo = 0, frAddrHi = 0, frValue = 0;
			static bool frParsed = false;
			if(fr && !frParsed)
			{
				frParsed = true;
				char* end = nullptr;
				frLo = strtoull(fr, &end, 10);
				frHi = (end && *end == ':') ? strtoull(end+1, &end, 10) : frLo;
				if(end && *end == ':')
				{
					frAddrLo = static_cast<TWord>(strtoul(end+1, &end, 16));
					frAddrHi = (end && *end == ':') ? static_cast<TWord>(strtoul(end+1, &end, 16)) : frAddrLo + 0x1;
					if(end && *end == ':')
						frValue = static_cast<TWord>(strtoul(end+1, nullptr, 16));
				}
			}
			if(fr && g_dspFrameCount >= frLo && g_dspFrameCount <= frHi)
			{
				fprintf(stderr, "FORCEREAD-DEBUG frame=%llu offset=%06x lo=%06x hi=%06x match=%d\n",
					(unsigned long long)g_dspFrameCount, _offset, frAddrLo, frAddrHi, (_offset >= frAddrLo && _offset < frAddrHi) ? 1 : 0);
				if(_offset >= frAddrLo && _offset < frAddrHi)
					res = frValue;
			}
		}

#ifdef _DEBUG
		if( res == g_initPattern)
			LOG_ERR_MEM_READ_UNINITIALIZED(_area,_offset);
#endif

		return res;
	}

	void Memory::getOpcode(TWord _offset, TWord& _wordA, TWord& _wordB) const
	{
#if MEMORY_HEAT_MAP
		++m_heatMap[MemArea_P][_offset];
#endif

#ifdef _DEBUG
		assert(_offset < XIO_Reserved_High_First);
		if(!m_memoryMap.memValidateAccess(MemArea_P, _offset, true))
		{
			_wordA = _wordB =  0x00badbad;
			return;			
		}

		if( _offset >= sizeP() )
		{
			LOG_ERR_MEM_READ( _offset );
			assert( 0 && "invalid memory address" );
			_wordA = _wordB =  0x00badbad;
			return;
		}
#endif

		_wordA = p[_offset];
		_wordB = p[_offset+1];

#ifdef _DEBUG
		if( _wordA == g_initPattern || _wordB == g_initPattern)
			LOG_ERR_MEM_READ_UNINITIALIZED(MemArea_P,_offset);
#endif
	}

	// _____________________________________________________________________________
	// loadOMF
	//
	bool Memory::loadOMF( const std::string& _filename )
	{
		OMFLoader loader;
		return loader.load( _filename, *this );
	}
	
	bool Memory::save(const char* _file, EMemArea _area) const
	{
		std::ofstream out(_file, std::ios::binary | std::ios::trunc);

		if(!out.is_open())
			return false;

		std::vector<uint8_t> buf;
		buf.resize(size(_area) * 3);

		size_t index = 0;

		for(uint32_t i=0; i<size(_area); ++i)
		{
			const auto w = get(_area, i);

			buf[index++] =(w>>16) & 0xff;
			buf[index++] =(w>>8) & 0xff;
			buf[index++] =(w) & 0xff;
		}

		out.write(reinterpret_cast<const char*>(&buf.front()), size(_area) * 3);

		out.close();

		return true;
	}

	bool Memory::saveAssembly(const char* _file, TWord _offset, const TWord _count, bool _skipNops, bool _skipDC, const IPeripherals* _peripheralsX, const IPeripherals* _peripheralsY) const
	{
		std::ofstream out(_file, std::ios::trunc);

		if(!out.is_open())
			return false;

		const Opcodes opcodes;
		Disassembler disasm(opcodes);

		disasm.addSymbols(*this);
		
		if(_peripheralsX)
			_peripheralsX->setSymbols(disasm);

		if (_peripheralsY)
			_peripheralsY->setSymbols(disasm);

		std::vector<TWord> temp;
		temp.resize(_offset + _count);
		for(TWord i=_offset; i<_offset + _count; ++i)
			temp[i] = p[i];

		std::string output;
		disasm.disassembleMemoryBlock(output, temp, 0, _skipNops, true, true);
		out << output;
		out.close();
		return true;
	}

	bool Memory::saveAsText(const char* _file, EMemArea _area, const TWord _offset, const TWord _count) const
	{
		std::ofstream out(_file, std::ios::trunc);
		if(!out.is_open())
			return false;

		auto putVal = [&](TWord v)
		{
			char temp[16];
			sprintf(temp, "%06x", v);
			return std::string(temp);
		};

		const auto last = _offset+_count;

		for(auto i=_offset; i<last; i += 8)
		{
			out << "0x" << putVal(i) << ':';

			for(uint32_t j=i; j<i+8 && j < last; ++j)
			{
				out << ' ' << putVal(get(_area, j));
			}

			out << std::endl;
		}
		return true;
	}

	void Memory::setSymbol(char _area, TWord _address, const std::string& _name)
	{
		SSymbol s;
		s.address = _address;
		s.area = _area;
		s.names.insert(_name);

		const auto itArea = m_symbols.find(_area);

		if(itArea == m_symbols.end())
		{
			std::map<TWord, SSymbol> symbols;
			symbols.insert(std::make_pair(_address, s));
			m_symbols.insert(std::make_pair(_area, symbols));
		}
		else
		{
			auto& symbols = itArea->second;

			auto itAddress = symbols.find(_address);
			if(itAddress == symbols.end())
			{
				symbols.insert(std::make_pair(_address, s));				
			}
			else
			{
				auto& symbol = itAddress->second;

				if(symbol.names.find(_name) == symbol.names.end())
				{
					symbol.names.insert(_name);
				}
			}
		}
	}

	const std::string& Memory::getSymbol(EMemArea _memArea, const TWord addr) const
	{
		static std::string empty;

		auto c = g_memAreaNames[_memArea];

		const auto it = m_symbols.find(c);
		if(it == m_symbols.end())
			return empty;
		const auto it2 = it->second.find(addr);
		if(it2 == it->second.end())
			return empty;
		return *it2->second.names.begin();
	}

	// _____________________________________________________________________________
	// fillWithInitPattern
	//
	void Memory::fillWithInitPattern()
	{
		for(size_t a=0; a<m_mem.size(); ++a)
		{
			for(size_t i=0; i<size(static_cast<EMemArea>(a)); ++i)
				m_mem[a][i] = g_initPattern;
		}
	}

	void Memory::memTranslateAddress(EMemArea& _area, const TWord& _addr) const
	{
		// m_mmuBuffer is null if the host MMU could not be used, do not dereference it
		if(hasMmuSupport())
			return;

//		if(_addr >= m_bridgedMemoryAddress)
//			_area = MemArea_P;

		// It's magic...
		auto o = static_cast<int32_t>(_addr - m_bridgedMemoryAddress);
		o >>= 24;
		_area = static_cast<EMemArea>(_area & o);
//		assert(_area >= 0 && _area < MemArea_COUNT);
	}
}
