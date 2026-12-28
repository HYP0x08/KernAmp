// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Andre Zaiats (Zamphenom)
// Copyright (C) 2026 KernAmp contributors (modifications)
//
// This program is free software: you can redistribute it and/or modify it under
// the terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//
// This program is distributed in the hope that it will be useful, but WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along with
// this program. If not, see <https://www.gnu.org/licenses/>.

// KemperCore implementation — ESAI callbacks + renderBlock + SPINSKIP + JIT dispatch.
#include "KemperCore.h"

#include "dsp.h"
#include "memory.h"
#include "peripherals.h"
#include "audio.h"
#include "esaiclock.h"
#include "dsp56kBase/logging.h"

#include <algorithm>
#include <unordered_map>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

using namespace dsp56k;

namespace dsp56k {
    extern bool g_esaiFrameSyncSpinloopOpt;
    extern bool g_esaiSpinloopTfsOnly;
    extern bool g_interruptsUseInterpreter;
    extern bool g_noScale;
}

static int32_t sext24(TWord v) { return (v&0x800000) ? (int32_t)(v|0xff000000) : (int32_t)(v&0xffffff); }

// ---- PIMPL ----

struct KemperCore::Impl {
    KemperCoreConfig cfg;
    KemperCoreHooks  hooks{};

    DefaultMemoryValidator mv;
    Peripherals56362       pX;
    Peripherals56367       pY;
    // bridgedMemoryAddress: DSP56720RM.txt's memory map documents $030000 as the Shared-RAM
    // boundary consistently across all 5 memory-switch-mode figures (3-2 through 3-6) -- P, X and
    // Y all reference the same physical SRAM for addresses at or above it. loadSegmentData()
    // (below) already used 0x30000 independently for its own P/X/Y mirroring when preloading
    // .p24 segments; this used to be 0x200000 here (matching nothing in the datasheet), so the
    // DSP core's own real-time memory access (used by every actual instruction, e.g. REALBOOT's
    // real record-loader writing X:0x40000) never mirrored into P/Y the way real hardware and the
    // segment preloader both do. Fixed 2026-08-24 -- confirmed empirically that with
    // the corrected threshold, REALBOOT's real DSP-instruction writes and the entry=802
    // shortcut's preloaded segments now produce byte-identical P/X/Y content at the same
    // addresses (previously diverged, e.g. P:0x40af8 stayed empty under REALBOOT only).
    Memory mem{mv, 0x100000, 0x1000000, 0x30000};
    DSP    dsp{mem, &pX, &pY};

    size_t currentFrame = 0;
    size_t rigLoadedAt  = (size_t)-1;
    bool   esaiInstalled = false;
    bool   jitConfigured = false;

    // renderBlock state: set before each call, read by ESAI callbacks
    const int32_t* rxBuf = nullptr;
    size_t         rxLen = 0;          // samples available at rxBuf
    int32_t*       txBufL = nullptr;
    int32_t*       txBufR = nullptr;
    const int32_t* retBuf = nullptr;   // setProfilingIo: Return input -> RX slot 2
    int32_t*       sendBuf = nullptr;  // setProfilingIo: TX slot 0 (Send) capture
    uint32_t       armReadPos = ~0u;   // readDspToArm: our read pointer into the SHI transmit ring
    size_t         rxPos = 0;
    size_t         txPos = 0;
    size_t         framesToProduce = 0;

    // Per-slot TX capture -- register index 2 (TX2) is the one ESAI's real ISR ships to
    // hardware for every slot, for a round-robin-stepped driver that doesn't use renderBlock().
    // Flat layout: slotBuf[frame*slotCapacityCount + slot].
    int32_t*       slotBuf = nullptr;
    uint32_t       slotCapacityCount = 0;   // slots captured per frame (<= f.size())
    size_t         slotFramesToProduce = 0;
    size_t         slotPos = 0;

    // SPINSKIP: cached from config for fast access in the hot loop
    bool    hasSpinSkip = false;
    bool    hasSpinSkip2 = false;
    bool    spinSkip2Armed = false;
    uint64_t spinSkips = 0;
    // measurement (2026-12-11): renderBlock loop passes, and with KERNAMP_PCHIST=1 the PC each pass ends at
    uint64_t loopPasses = 0;
    std::unordered_map<uint32_t, uint64_t> pcHist;
    bool pcHistOn = [] { const char* e = std::getenv("KERNAMP_PCHIST"); return e && *e == '1'; }();

    // Harness RX input (single-sample, set by setNextRxSample)
    int32_t nextRxSample = 0;

    // Output look-ahead (KemperCoreConfig::outputLookahead): what was handed out early, per absolute frame, to check
    // against what the transmitter really plays when that frame comes round.
    struct LookaheadEntry { int32_t l = 0, r = 0; bool valid = false; };
    static constexpr size_t kLookaheadHist = 256;   // > the largest allowed N (kMaxLookahead)
    static constexpr size_t kMaxLookahead = 128;
    LookaheadEntry laHist[kLookaheadHist];
    uint64_t laMismatches = 0, laFallbacks = 0;
    bool     laRingCode = false;                     // P:$38/$39 hold the ring-walking TX interrupt (checked per block)
    bool tapRing(size_t n, int32_t& l, int32_t& r);

    // JIT state
    bool    useJit = false;
    bool    jitActive = false;
    std::set<uint32_t> jitFixDoSet;
    uint32_t jitFixDoLo = 0xffffffff, jitFixDoHi = 0;   // bounds of jitFixDoSet: the set is looked up once per JIT block otherwise

    // Rig injection state (slice 3)
    std::vector<uint8_t> rigQueue;     // queued SysEx bytes to inject
    size_t  rigPos = 0;                // current position in rigQueue
    bool    rigInjecting = false;      // true while bytes are being fed
    size_t  rigLastFedFrame = (size_t)-1;  // frame at which last chunk was pushed
    size_t  rigMsgStart = 0;           // byte offset of the start of the current message
    size_t  rigHoldUntil = 0;          // frame until which to hold (MSGGAP)

    Impl(const KemperCoreConfig& c) : cfg(c) {
        hasSpinSkip  = !c.spinSkip.empty();
        hasSpinSkip2 = !c.spinSkip2.empty();
        useJit = (c.jitAfterFrame >= 0);
        if (cfg.outputLookahead > kMaxLookahead) cfg.outputLookahead = kMaxLookahead;
        jitFixDoSet.insert(c.jitFixDo.begin(), c.jitFixDo.end());
        if (!jitFixDoSet.empty()) { jitFixDoLo = *jitFixDoSet.begin(); jitFixDoHi = *jitFixDoSet.rbegin(); }
        // no JIT frame-sync fast-forward until the first rig has finished loading (set true in feedRigBytes)
        dsp.setFrameSyncSkipAllowed(false);
    }

    void installEsaiCallbacks();
    void configureJit();
    void feedRigBytes();  // called from renderBlock to pace SHI injection
};

void KemperCore::Impl::installEsaiCallbacks()
{
    if (esaiInstalled) return;
    esaiInstalled = true;

    auto& esai = pX.getEsai();

    // ESAI_1 (pY's Esai) has no clock generator of its own in the DSP56720 package — per
    // DSP56720RM Ch.21 SS21.3.6 (EICCR), its frame/bit clocks are internally wired to ESAI's.
    // EsxiClock::exec() (ticked every cycle as part of pX's own exec()) only calls execTX/execRX
    // on Esai objects registered in ITS OWN m_esais list via setEsaiDivider — pX only ever
    // registered itself, so pY's Esai was never ticked at all, regardless of what the firmware
    // wrote to its registers. This mirrors real hardware's EICCR link instead of giving pY its
    // own independent clock (which the real chip doesn't have either).
    pX.getEsaiClock().setEsaiDivider(&pY.getEsai(), 0);

    // ESAI_1/ESAI_3 (pY's Esai) RX callback -- MUST be installed, even though this project has no
    // real S/PDIF/ASRC input to feed it. Without this, Esai::execRX() (which pY's own firmware
    // legitimately drives once it enables its receiver, e.g. Core1's real boot code sets RCR bits
    // for ESAI_3) falls through to the Audio base class's DEFAULT constructor-installed RX
    // callback (audio.cpp), which does `m_audioInputs.pop_front()` on a Lock=true RingBuffer --
    // a REAL blocking semaphore wait, not a busy-spin. Nothing ever produces into that buffer in
    // this single-threaded, deterministic harness, so it blocks forever. Diagnosed via gdb
    // backtrace (dsp56k::Esai::execRX -> readSlotFromFrame -> the default
    // lambda's pthread_cond_wait, called from DSP::op_Wait's peripheral-tick loop) -- this is
    // exactly why Core1's `wait` never resolved once its own ESAI_3 receiver was actually
    // exercised: not a masking bug, not a vector-routing bug (both checked out correct), just this
    // missing callback wiring. Feed silence: this project has no real secondary-ESAI input source
    // to model, and silence is the safe, non-fabricating choice (matches an idle/unconnected
    // S/PDIF input) rather than reusing the primary ESAI's guitar signal, which would misrepresent
    // ESAI_3 as receiving audio it has no real path to on this hardware.
    pY.getEsai().setReadRxCallback([](uint64_t&, Audio::RxFrame& f) {
        if (f.size() < 8) f.resize(8);
        for (uint32_t sl = 0; sl < f.size(); ++sl)
            for (uint32_t r = 0; r < Audio::RxRegisterCount; ++r)
                f[sl][r] = 0;
    });

    // a sample as the 24-bit word of an ADC that clips at full scale
    static const auto adcWord = [](int32_t x) { return (TWord)(std::min(std::max(x, -0x800000), 0x7fffff) & 0xffffff); };

    // RX callback: feed input from the caller's buffer.
    // Called once per audio frame by the ESAI.
    esai.setReadRxCallback([this](uint64_t&, Audio::RxFrame& f) {
        // rxBuf (renderBlock()'s whole-buffer path) takes priority when set; otherwise fall
        // back to nextRxSample (setNextRxSample()'s single-sample path) -- e.g. a round-robin
        // dual-core driver that doesn't use renderBlock()'s per-block frame loop at all.
        // Both are signed, 24-bit full scale = slot 0 full scale (louder is allowed, see below).
        // A single exec step can run for many frames: the interpreter runs a whole DO loop in one call, and the
        // firmware's boot-time linker loop lasts ~1800 frames. The buffer only covers the frames the caller asked
        // for, so past its end the input is silence. Before 2026-11-18 it read on past the caller's buffer and fed
        // that memory to the DSP as input (seen in the raw RX ring at Y:$39000 during boot).
        int32_t v24 = rxBuf ? (rxPos < rxLen ? rxBuf[rxPos] : 0) : nextRxSample;
        // Profiling Return (setProfilingIo): RX slot 2, measured 2026-11-19 -- only slot 2 lets the firmware's
        // return level search succeed (slot 3's role is unknown; it stays silent)
        const TWord ret = (TWord)((retBuf && rxBuf && rxPos < rxLen ? retBuf[rxPos] : 0) & 0xffffff);
        rxPos++;
        const TWord v = adcWord(v24);
        if (f.size() < 8) f.resize(8);
        // The firmware reads only RX0 (fast interrupt P:$39) but takes two TDM slots of it as the guitar input:
        // two ADC channels of the same jack, slot 1 with 24 dB (x1/16) less gain than slot 0. An envelope-driven
        // crossfade moves from slot 0 to slot 1 as the input gets loud. Measured 2026-11-18 by sweeping the
        // slot 1 level against the input level: only slot 1 = slot 0 / 16 makes the dry output linear (constant
        // -18.9 dB from -40 to 0 dBFS input, crest factor kept); the same sample in both slots turned the input
        // stage into a level-dependent expander (+20 dB of gain change over that range), and slot 0 alone made the
        // main path go silent from about -6 dBFS on. The other slots carry nothing here, so they stay silent.
        // The caller's sample is the slot 0 (high gain) channel. 2026-12-28: it may go past 24-bit full scale, up to
        // +24 dB: slot 0 then clips like the ADC it stands for, and slot 1 is taken from the unclipped sample (its ADC has
        // 24 dB more headroom), so a loud guitar crosses over to a clean slot 1 as on the device. Within 24 bits nothing
        // changes. Before, slot 0 wrapped around and a caller had to clip both channels to be safe.
        const TWord v1 = adcWord(v24 >> 4);
        for (uint32_t sl = 0; sl < f.size(); ++sl)
            for (uint32_t r = 0; r < Audio::RxRegisterCount; ++r)
                f[sl][r] = sl == 0 ? v : sl == 1 ? v1 : sl == 2 ? ret : 0;
    });

    // TX callback: capture stereo output (slot2=L, slot3=R) and fire hook.
    // slot0/slot1 (the historical tap) are NOT a real stereo pair: slot0 tracks
    // DirectOutputSource (a mono DI/reamp jack on real hardware) and slot1 is an
    // unidentified near-noise-floor bus that never carries program material --
    // confirmed via an on/off routing census (see project docs). The genuine
    // MainOutputSource stereo pair (defaults to Master Stereo at DSP reset,
    // matching real hardware's factory default) lives on slot2/slot3.
    esai.setWriteTxCallback([this](uint64_t&, const Audio::TxFrame& f) {
        currentFrame++;
        int32_t outL = f.size() > 2 ? sext24(f[2][2]) : 0;  // slot2, TX2
        int32_t outR = f.size() > 3 ? sext24(f[3][2]) : 0;  // slot3, TX2
        if (const size_t la = cfg.outputLookahead) {
            // the frame playing now was handed out `la` frames ago: was it final then?
            auto& h = laHist[(currentFrame - 1) % kLookaheadHist];
            if (h.valid && (h.l != outL || h.r != outR)) laMismatches++;
            h.valid = false;
            int32_t el, er;
            if (tapRing(la, el, er)) {
                laHist[(currentFrame - 1 + la) % kLookaheadHist] = {el, er, true};
                outL = el; outR = er;
            } else {
                laFallbacks++;
            }
        }
        if (txBufL && txBufR && txPos < framesToProduce) {
            txBufL[txPos] = outL;
            txBufR[txPos] = outR;
        }
        if (sendBuf && txPos < framesToProduce)
            sendBuf[txPos] = f.size() > 0 ? sext24(f[0][2]) : 0;   // slot0, TX2: Direct Out / Send
        txPos++;
        if (slotBuf && slotPos < slotFramesToProduce) {
            for (uint32_t sl = 0; sl < slotCapacityCount; ++sl)
                slotBuf[slotPos * slotCapacityCount + sl] = sl < f.size() ? sext24(f[sl][2]) : 0;
        }
        slotPos++;
        // Fire the hook so the harness can capture full TX data
        if (hooks.onTxFrame)
            hooks.onTxFrame(hooks.ctx, currentFrame - 1, &f);
    });

    // ESAI_1/ESAI_3 (pY's Esai) TX callback -- MUST also be installed unconditionally, for the
    // same reason as the RX callback above: the Audio base class's DEFAULT TX callback pushes
    // into a Lock=true (real-semaphore) ring buffer that nothing ever drains in this harness, so
    // after RingBufferSize successful writes it would block forever on the write semaphore. This
    // used to only be installed when ESAI1TXCAP=1 was set, which meant the very first real run
    // exercising pY's transmitter without that flag would hit the identical class of deadlock the
    // RX callback above was fixed for. Discard the data by default (correctness note: this project
    // has no real second-ESAI output consumer to feed either) -- ESAI1TXCAP=1 additionally prints
    // any nonzero frame for diagnostics, but does not change the underlying "always install a
    // non-blocking callback" fix.
    const bool esai1TxCap = getenv("ESAI1TXCAP") != nullptr;
    pY.getEsai().setWriteTxCallback([esai1TxCap](uint64_t&, const Audio::TxFrame& f) {
        if (!esai1TxCap)
            return;
        static uint64_t frameNo = 0, hits = 0;
        const uint64_t n = frameNo++;
        bool nonzero = false;
        for (size_t sl = 0; sl < f.size() && !nonzero; ++sl)
            for (uint32_t r = 0; r < Audio::TxRegisterCount; ++r)
                if (f[sl][r] != 0) { nonzero = true; break; }
        if (nonzero && hits < 200) {
            ++hits;
            fprintf(stderr, "ESAI_1 TX frame %llu nonzero:", (unsigned long long)n);
            for (size_t sl = 0; sl < f.size(); ++sl)
                for (uint32_t r = 0; r < Audio::TxRegisterCount; ++r)
                    if (f[sl][r] != 0)
                        fprintf(stderr, " slot%zu.tx%u=0x%06x", sl, r, f[sl][r]);
            fprintf(stderr, "\n");
        }
    });
}

// Output look-ahead (KemperCoreConfig::outputLookahead), measured 2026-11-19 with research/ring_probe and
// research/latency_probe:
// - The ESAI transmit-data interrupt is a fast interrupt at P:$38/$39: `movep y:(r7)+,x:M_TX2` then
//   `movep x:M_RX0,y:(r7)+`. Per TDM slot it reads the slot's TX word and stores the RX word right behind it, so the
//   ring holds a (TX, RX) word pair per slot, 16 words per frame. In 14.2.x r7 walks Y:$39000 with m7 = $BFF:
//   3072 words = 192 frames = 3 blocks of 64.
// - At this callback r7 is frame aligned and the frame being played is the 16 words just behind it (interpreter:
//   4000 of 4000 callbacks; slot s of the played frame == the word the ISR read at r7 - 16 + 2 s).
// - The firmware writes each processed block back over the same ring positions (writers P:$18E8-$19B3), so a sample
//   comes out one revolution (192 frames) after it came in: 193 frames input -> main output. The last write of a
//   main-output word lands 103-190 frames before the transmitter reads it (interpreter, 10 rigs, 16000 frames each,
//   minimum 103 shortly after a rig load; typically 111-117 for a block's first frame, i.e. a block is back in the
//   ring ~11-17 frames after its last input frame). At the very start of the first rig load after boot it drops
//   to 6 (inaudible: the output is at -126 dBFS then); around later rig switches it dips for a few blocks. Hence
//   the frame N ahead, at r7 - 16 + 16 N, is already final for N up to about 90 (64 verified bit-exact
//   everywhere, see KemperCore.h).
// - Most of that margin is the firmware's own triple buffering (a block is played a whole ring revolution after
//   its input arrived, up to two blocks after it is ready). Part of it is probably emulator speed: the emulated
//   ESAI ticks a slot every 2080 instructions (EsxiClock, reset PCTL $2B60C2 at an assumed 48 kHz stereo), 16640
//   instructions per 8-slot frame (measured). If the real chip ran at the reset-PCTL 199.68 MHz it would have
//   4528 cycles per 44.1 kHz frame, i.e. less time per frame -- an estimate only: the ARM sets the PLL at run
//   time and instructions are not cycles.
// Returns false (caller plays the live TX sample) when r7/m7 do not look like that ring, e.g. during boot.
bool KemperCore::Impl::tapRing(size_t n, int32_t& l, int32_t& r)
{
    if (!laRingCode) return false;
    const TWord m7 = dsp.regs().m[7].toWord();
    const TWord r7 = dsp.regs().r[7].toWord();
    // modulo addressing (m7 = size - 1, below $8000), whole frames, room for n frames ahead plus the one playing
    if (m7 == 0 || m7 >= 0x7fff) return false;
    const TWord size = m7 + 1;
    if (size % 16 || size / 16 <= n + 1) return false;
    TWord span = 1;
    while (span < size) span <<= 1;
    const TWord base = r7 & ~(span - 1);
    const TWord off = r7 - base;
    if (off >= size || (off & 15)) return false;
    const TWord at = base + (off + size - 16 + TWord(16 * (n % (size / 16)))) % size;
    l = sext24(mem.get(MemArea_Y, at + 4));   // slot 2 TX word
    r = sext24(mem.get(MemArea_Y, at + 6));   // slot 3 TX word
    return true;
}

void KemperCore::Impl::configureJit()
{
    if (jitConfigured || !useJit) return;
    jitConfigured = true;

    // These three are still process-global (they apply to every engine in the process). They are research
    // switches, off in the plugin and the examples, so several engines per process (2026-11-19: one per
    // plugin instance) never disagree about them.
    if (cfg.noScale)        { dsp56k::g_noScale = true; }
    if (cfg.irqInterpreter) { dsp56k::g_interruptsUseInterpreter = true; }
    if (cfg.jitNoSpin)      { dsp56k::g_esaiFrameSyncSpinloopOpt = false; }
    // The upstream JIT also fast-forwards spins on RFS/TDE/RDF; only the TFS spin is validated against the
    // interpreter for the Kemper firmware, so keep the others off. Process-global too, but every engine sets
    // the same value and nothing clears it; written only once so a second engine warming up does not write
    // to a variable the first one's JIT is reading.
    if (!dsp56k::g_esaiSpinloopTfsOnly) dsp56k::g_esaiSpinloopTfsOnly = true;

    auto jcfg = dsp.getJit().getConfig();
    jcfg.aguSupportBitreverse = cfg.aguBitreverse;
    jcfg.doLoopBodyInRegisters = cfg.jitLoopBodyInRegs;
    {   // measurement switch, read once (no getenv on a hot path)
        static const int macKernelEnv = [] { const char* e = std::getenv("KERNAMP_MACKERNEL"); return e && *e ? (*e == '0' ? 0 : 1) : -1; }();
        jcfg.doLoopMacKernel = macKernelEnv < 0 ? cfg.jitMacKernel : macKernelEnv == 1;
    }
    {   // the JIT's frame-sync spin skip to the event, not one short of it (DSP::setFrameSyncSkipFullStep); KERNAMP_SKIPFULL=0/1 overrides
        static const int env = [] { const char* e = std::getenv("KERNAMP_SKIPFULL"); return e && *e ? (*e == '0' ? 0 : 1) : -1; }();
        dsp.setFrameSyncSkipFullStep(env < 0 ? cfg.jitSkipFullStep : env == 1);
    }
    dsp.getJit().setConfig(jcfg);

    if (cfg.jitInterpHi > cfg.jitInterpLo)
        for (uint32_t a = cfg.jitInterpLo; a < cfg.jitInterpHi; ++a)
            dsp.getJit().addVolatileP(a);

    for (uint32_t pc : cfg.jitFixDo)
        dsp.getJit().addVolatileP(pc);
}

// ---- helpers ----

// Returns the highest P address written (or -1 if none), so the caller can tell the JIT about it.
static int64_t loadSegmentData(Memory& mem, char space, uint32_t addr,
                               const uint8_t* raw, size_t rawLen)
{
    EMemArea ar = space == 'P' ? MemArea_P
               : space == 'Y' ? MemArea_Y
               :                 MemArea_X;
    bool ext = addr >= 0x30000;
    int64_t maxP = -1;
    for (size_t i = 0; i + 3 <= rawLen; i += 3) {
        uint32_t w = ((uint32_t)raw[i] << 16) | ((uint32_t)raw[i+1] << 8) | raw[i+2];
        uint32_t idx = (uint32_t)(i / 3);
        if (ext) {
            mem.set(MemArea_P, addr + idx, w);
            mem.set(MemArea_X, addr + idx, w);
            mem.set(MemArea_Y, addr + idx, w);
            maxP = std::max<int64_t>(maxP, addr + idx);
        } else {
            mem.set(ar, addr + idx, w);
            if (ar == MemArea_P)
                maxP = std::max<int64_t>(maxP, addr + idx);
        }
    }
    return maxP;
}

// Memory::set() (used by the segment preloader) does not notify the JIT about P writes. On
// platforms where MmuArray reserves the whole P range up front (Linux/Windows MMU path) that's
// harmless, but on macOS MmuArray uses its fallback (a vector grown on P-write notifications),
// so the JIT entry table stays NULL and the first interrupt (e.g. SHI 0x44, dispatched through
// m_jitEntries even in interpreter mode) dereferences it. clearOpcodeCache(addr) is the DSP's
// public "P memory changed" notification; one call at the highest written address sizes the
// table for everything below it. (The opcode cache itself is already all-unresolved after
// construction, so per-address invalidation isn't needed here.)
static void notifyPreloadedP(DSP& dsp, int64_t maxP)
{
    if (maxP >= 0)
        dsp.clearOpcodeCache((TWord)maxP);
}

// ---- construction / destruction ----

KemperCore::KemperCore(const KemperCoreConfig& cfg)
    : m_impl(new Impl(cfg))
{
    Logging::setLogFunc([](const std::string&){});
}

KemperCore::~KemperCore()
{
    delete m_impl;
}

// ---- boot (filesystem) ----

bool KemperCore::boot()
{
    auto& d = *m_impl;
    d.dsp.resetHW();

    // DSP56720 CGM: 24.576 MHz EXTAL crystal, PCTL reset value 0x2B60C2 (PINIT=1)
    // => Fout = 24.576 MHz * 195 / (12 * 2) = 199.68 MHz, cyclesPerSample = 2080
    d.pX.getEsaiClock().setExternalClockFrequency(24576000);
    d.pX.getEsaiClock().setPCTL(0x2B60C2);

    if (!d.cfg.segDir.empty()) {
        // std::filesystem, not dirent.h -- this must build on both the Linux harness and MSVC
        // (no dirent.h on Windows; a prior dirent.h/opendir version silently stubbed out to
        // `return false` under _WIN32, so BYOF segDir loading never worked on Windows at all).
        std::vector<std::string> files;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(d.cfg.segDir, ec)) {
            if (!entry.is_regular_file()) continue;
            std::string n = entry.path().filename().string();
            if (n.size() > 4 && n.substr(n.size()-4) == ".p24")
                files.push_back(n);
        }
        std::sort(files.begin(), files.end());
        int64_t maxP = -1;
        for (auto& fn : files) {
            size_t p1 = fn.find('_'), p2 = fn.find('_', p1+1), p3 = fn.find('_', p2+1);
            if (p3 == std::string::npos) continue;
            std::string sp = fn.substr(p1+1, p2-p1-1);
            uint32_t ad = (uint32_t)strtoul(fn.substr(p2+1, p3-p2-1).c_str(), nullptr, 16);
            std::ifstream f(d.cfg.segDir + "/" + fn, std::ios::binary);
            std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)),
                                      std::istreambuf_iterator<char>());
            if (raw.empty()) continue;
            char space = sp == "P" ? 'P' : sp == "Y" ? 'Y' : 'X';
            maxP = std::max(maxP, loadSegmentData(d.mem, space, ad, raw.data(), raw.size()));
        }
        notifyPreloadedP(d.dsp, maxP);
    }

    if (d.cfg.loaderState) {
        d.dsp.regs().omr = TReg24(0x80);
        d.dsp.regs().sp  = TReg24(0);
    }

    // REALSTATE=1: replicate the CPU register state a REAL boot (REALBOOT2/REALBOOT, the boot-ROM
    // protocol + Kemper's own record loader) leaves behind at the instant it jumps to P:0x802 --
    // measured directly (2026-08-24) via a `STATEDUMP` capture at that exact PC, on the
    // SAME firmware/segments this shortcut also boots. The loader's own exit is a bare `jmp (r0)`,
    // not a call/reset, so real hardware's register bank at the engine's entry point is whatever
    // the loader's own record-dispatch work left it as -- this shortcut's resetHW() instead leaves
    // everything at zero. A parallel STATEDUMP capture of the peripheral I/O page (SHI, ESAI,
    // ESAI_1, DMA, IPR, PCTL -- X:0xffff80-0xffffff and Y:0xffff80-0xffffff) showed ZERO
    // differences between the two boot paths, so only CPU-register state needs replicating here.
    // Gated for A/B testing before considering it a permanent default.
    if (getenv("REALSTATE")) {
        auto& regs = d.dsp.regs();
        regs.sr  = TReg24(0xc40014);
        regs.omr = TReg24(0x000080);
        regs.sp  = TReg24(1);
        regs.sc  = TReg5(1);
        regs.a.var = 0x00000802000000ll;
        regs.b.var = 0x00000000000000ll;
        regs.x.var = 0x80000000000cll;
        regs.y.var = 0x0205a4000000ll;
        regs.r[0] = TReg24(0x000802); regs.n[0] = TReg24(0x000000);
        regs.r[1] = TReg24(0x0800c4); regs.n[1] = TReg24(0x000000);
        regs.r[2] = TReg24(0x00001f); regs.n[2] = TReg24(0x000004);
        regs.r[3] = TReg24(0x000000); regs.n[3] = TReg24(0x000000);
        regs.r[4] = TReg24(0x004002); regs.n[4] = TReg24(0x000000);
        regs.r[5] = TReg24(0x000000); regs.n[5] = TReg24(0x000000);
        regs.r[6] = TReg24(0x000000); regs.n[6] = TReg24(0x000000);
        regs.r[7] = TReg24(0x000000); regs.n[7] = TReg24(0x000000);
        static const uint64_t ss[16] = {
            0x000000000000ull, 0x08009cc40314ull, 0x08009fc40314ull, 0x0800a0c48314ull,
            0x0800afc48314ull, 0x0001c1c48314ull, 0x000000000000ull, 0x000000000000ull,
            0x000000000000ull, 0x0001c0040010ull, 0x000206040010ull, 0x0002db040010ull,
            0x0001e7040014ull, 0x0001e7048000ull, 0x000000000000ull, 0x000000000000ull,
        };
        for (int i = 0; i < 16; ++i) regs.ss[i].var = (int64_t)ss[i];
    }

    d.dsp.setPC(d.cfg.entry);
    d.installEsaiCallbacks();
    d.configureJit();
    return true;
}

// ---- boot (from buffers) ----

bool KemperCore::bootFromBuffers(const KemperSegment* segs, size_t count)
{
    auto& d = *m_impl;
    d.dsp.resetHW();

    // DSP56720 CGM: 24.576 MHz EXTAL crystal, PCTL reset value 0x2B60C2 (PINIT=1)
    d.pX.getEsaiClock().setExternalClockFrequency(24576000);
    d.pX.getEsaiClock().setPCTL(0x2B60C2);

    int64_t maxP = -1;
    for (size_t i = 0; i < count; ++i)
        maxP = std::max(maxP, loadSegmentData(d.mem, segs[i].space, segs[i].addr, segs[i].data, segs[i].len));
    notifyPreloadedP(d.dsp, maxP);

    if (d.cfg.loaderState) {
        d.dsp.regs().omr = TReg24(0x80);
        d.dsp.regs().sp  = TReg24(0);
    }

    d.dsp.setPC(d.cfg.entry);
    d.installEsaiCallbacks();
    d.configureJit();
    return true;
}

// ---- renderBlock ----

void KemperCore::renderBlock(const int32_t* in, int32_t* outL, int32_t* outR, size_t n)
{
    auto& d = *m_impl;

    d.rxBuf = in;
    d.rxLen = in ? n : 0;
    d.txBufL = outL;
    d.txBufR = outR;
    d.rxPos = 0;
    d.txPos = 0;
    d.framesToProduce = n;
    // outputLookahead: the tap only trusts r7 while the ESAI transmit vector holds the ring-walking fast interrupt
    // (the two instruction words of `movep y:(r7)+,x:$ffffa2` / `movep x:$ffffa8,y:(r7)+`)
    if (d.cfg.outputLookahead)
        d.laRingCode = d.mem.get(MemArea_P, 0x38) == 0x07df62 && d.mem.get(MemArea_P, 0x39) == 0x075f68;

    const uint64_t maxInstr = n * d.cfg.instrPerFrame + 1000000;
    // JITINTERP / JITFIXDO are bisect switches: unset in normal use, and fixed for the life of the core (the config is
    // only read in the constructor). Decided once per call, so the JIT branch below does not read the program counter
    // and test two ranges on every block when neither is set (callgrind-measured on the PC before it is kept).
    const bool jitDebugRanges = (d.cfg.jitInterpHi > d.cfg.jitInterpLo) || !d.jitFixDoSet.empty();
    const bool pcHist = d.pcHistOn;

    uint64_t k = 0;

    /*  Fast path (2026-12-11): the steady state of a running plug-in -- JIT active, no rig bytes to feed, no bisect switch,
        no hook, no second spin list, at most one spin address. It is the general loop below with everything that cannot
        change during this call taken out of it and the rest kept in a register: the general loop reloads a dozen fields of
        the Impl after every block (exec() calls through function pointers, so the compiler cannot keep them), and those
        loads were about 15 % of the run time at ~78 passes per frame (M1 line profile, 6505 #2). rigInjecting cannot turn
        true inside this call (only loadRig / sendSysEx set it, between calls), jitActive stays true. Same order of every
        step as the general loop, so the output is the same (M1 identity gate, see AGENTS.md). */
    static const bool noFast = [] { const char* e = std::getenv("KERNAMP_NOFASTLOOP"); return e && *e == '1'; }();   // A/B measurement
    const bool fast = !noFast && d.useJit && d.jitActive && !jitDebugRanges && !pcHist && !d.rigInjecting && !d.hooks.onPostExec &&
                      !d.hasSpinSkip2 && d.cfg.spinSkip.size() <= 1;
    if (fast) {
        auto& dsp = d.dsp;
        auto& pX = d.pX;
        const bool hasSpin = d.hasSpinSkip;
        const uint32_t spinA = hasSpin ? d.cfg.spinSkip[0] : 0xffffffff;
        auto* const periph = static_cast<Peripherals56362*>(dsp.getPeriph(0));
        uint32_t pc = dsp.getPC().toWord();
        for (; k < maxInstr && d.txPos < n; ++k) {
            if (pc == spinA && pX.shiRxCount() == 0) {   // SPINSKIP, as below
                const TWord rem = periph->getEsaiClock().getRemainingInstructionsUntil<true>(periph->getEsai().getTransmitFrameSync() != 0);
                const uint32_t untilPeriph = dsp.getRemainingPeripheralsCycles();
                const TWord step = (rem < untilPeriph) ? rem : (TWord)untilPeriph;
                if (step > 0) { dsp.fastForward(step, step); d.spinSkips++; }
            }
            dsp.exec();
            pc = dsp.getPC().toWord();
            if (pc < 2 && d.currentFrame > 64)
                break;
            if ((k & 0xf) == 0 && pX.shiRxCount() > 0)
                dsp.injectInterrupt(0x44);
            if ((k & 0xfff) == 0) {
                const TWord txWr = d.mem.get(MemArea_X, 0x23);
                const TWord txRd = d.mem.get(MemArea_X, 0x24);
                if (txWr != txRd)
                    dsp.injectInterrupt(0x40);
            }
        }
        d.loopPasses += k;
        return;
    }

    for (; k < maxInstr && d.txPos < n; ++k) {
        // Rig injection: pace SHI bytes into the DSP (once per frame boundary). The test in front is the one that
        // feedRigBytes starts with: the loop runs once per JIT block, and outside of a rig load the call was 3-4 % of
        // the run time (2026-11-20 profile)
        if (d.rigInjecting) d.feedRigBytes();

        // SPINSKIP: skip frame-sync busy-wait (brclr M_TFS)
        if (d.hasSpinSkip && d.pX.shiRxCount() == 0) {
            const uint32_t pcnow = d.dsp.getPC().toWord();
            for (uint32_t a : d.cfg.spinSkip) {
                if (a == pcnow) {
                    auto* p = static_cast<Peripherals56362*>(d.dsp.getPeriph(0));
                    const TWord rem = p->getEsaiClock().getRemainingInstructionsUntil<true>(p->getEsai().getTransmitFrameSync() != 0);
                    const uint32_t untilPeriph = d.dsp.getRemainingPeripheralsCycles();
                    const TWord step = (rem < untilPeriph) ? rem : (TWord)untilPeriph;
                    // All the way to the next event (2026-11-20; was step-1). Stopping one short made every event two
                    // trips through here: the spin instruction ran once more right before the event, read the status
                    // register while nothing could have changed yet and took the spin again, and only the next exec()
                    // ran the peripherals. Now the peripherals run first and the spin instruction reads the status
                    // after the event, at the same instruction count as before (the skipped read is counted by the
                    // fast-forward instead). Output bit-identical to step-1 and to the interpreter without SPINSKIP
                    // (see AGENTS.md); 35 % of all returns to this loop were this spin.
                    if (step > 0) { d.dsp.fastForward(step, step); d.spinSkips++; }
                    break;
                }
            }
        }

        // SPINSKIP2: second frame-sync spin (brset M_TFS), post-load only
        if (d.hasSpinSkip2 && d.spinSkip2Armed && d.pX.shiRxCount() == 0) {
            const uint32_t pcnow = d.dsp.getPC().toWord();
            for (uint32_t a : d.cfg.spinSkip2) {
                if (a == pcnow) {
                    auto* p = static_cast<Peripherals56362*>(d.dsp.getPeriph(0));
                    const TWord rem = p->getEsaiClock().getRemainingInstructionsUntil<false>(p->getEsai().getTransmitFrameSync() != 0);
                    const uint32_t untilPeriph = d.dsp.getRemainingPeripheralsCycles();
                    const TWord step = (rem < untilPeriph) ? rem : (TWord)untilPeriph;
                    if (step > 1) { d.dsp.fastForward(step-1, step-1); d.spinSkips++; }
                    break;
                }
            }
        }

        // Instruction dispatch: interpreter by default, JIT when active and threshold reached
        if (d.useJit && d.jitActive) {
            if (!jitDebugRanges) {
                d.dsp.exec();
            } else {
                const uint32_t pcNow = d.dsp.getPC().toWord();
                // JITINTERP range: run these PCs on the interpreter to bisect by address
                if (d.cfg.jitInterpHi > d.cfg.jitInterpLo &&
                    pcNow >= d.cfg.jitInterpLo && pcNow < d.cfg.jitInterpHi)
                    d.dsp.execInterpreter();
                // JITFIXDO: interpret known-bad do instructions
                else if (pcNow >= d.jitFixDoLo && pcNow <= d.jitFixDoHi && d.jitFixDoSet.count(pcNow))
                    d.dsp.execInterpreter();
                else
                    d.dsp.exec();
            }
        } else {
            d.dsp.execInterpreter();
        }
        // JIT activation: once frame threshold is reached and rig has loaded
        if (d.useJit && !d.jitActive) {
            int threshold = d.cfg.jitAfterFrame;
            if (threshold <= 1) {
                // FASTJIT=1: activate after rig loads (rigLoadedAt + 1 frame delay)
                if (d.rigLoadedAt != (size_t)-1 && d.currentFrame > d.rigLoadedAt)
                    d.jitActive = true;
            } else if ((int)d.currentFrame >= threshold) {
                d.jitActive = true;
            }
        }

        uint32_t pc = d.dsp.getPC().toWord();
        if (pcHist) ++d.pcHist[pc];

        // NULLJSR guard
        if (pc < 2 && d.currentFrame > 64)
            break;

        // SHI RX interrupt injection (when FIFO has data)
        if (d.pX.shiRxCount() > 0 && (k & 0xf) == 0)
            d.dsp.injectInterrupt(0x44);

        // SHI TX: drain outbound DSP→ARM ring when non-empty.
        // Rate must be low — each ISR (~30 instr) forces a JIT context switch.
        if ((k & 0xfff) == 0) {
            TWord txWr = d.mem.get(MemArea_X, 0x23);
            TWord txRd = d.mem.get(MemArea_X, 0x24);
            if (txWr != txRd)
                d.dsp.injectInterrupt(0x40);
        }

        // Check if rig finished loading (all bytes sent + FIFO drained)
        if (d.rigInjecting && d.rigPos >= d.rigQueue.size() && d.pX.shiRxCount() == 0) {
            d.rigInjecting = false;
            d.rigLoadedAt = d.currentFrame;
            d.spinSkip2Armed = true;
            d.dsp.setFrameSyncSkipAllowed(true);
            if (d.hooks.onRigLoaded)
                d.hooks.onRigLoaded(d.hooks.ctx, d.currentFrame);
        }

        // Fire the post-exec hook (harness diagnostics)
        if (d.hooks.onPostExec) {
            if (!d.hooks.onPostExec(d.hooks.ctx, pc, d.currentFrame))
                break;
        }
    }
    d.loopPasses += k;
}

uint64_t KemperCore::loopPasses() const { return m_impl->loopPasses; }
void KemperCore::resetMeasurement() { m_impl->loopPasses = 0; m_impl->pcHist.clear(); }
std::vector<std::pair<uint32_t, uint64_t>> KemperCore::pcHistogram() const {
    std::vector<std::pair<uint32_t, uint64_t>> v(m_impl->pcHist.begin(), m_impl->pcHist.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return v;
}

// ---- rig injection (slice 3) ----

// Paced SHI feed: push at most one chunk of bytes per new frame, wait for FIFO drain,
// and respect MSGGAP between messages. Matches the harness's original injection logic.
void KemperCore::Impl::feedRigBytes()
{
    if (!rigInjecting) return;

    const size_t fr = currentFrame;

    // All bytes already pushed into the queue -- just waiting for the SHI FIFO to finish
    // draining (the DSP's own ISR services it over the following instructions/frames). This
    // must be checked on EVERY call, not just the one that pushed the last byte: the FIFO
    // essentially never drains on that exact same call (the DSP hasn't run yet), so without this
    // branch a caller that doesn't duplicate the same check itself (renderBlock()'s own loop
    // does, which is why this went unnoticed there -- a round-robin driver that calls only this
    // function does not) would see rigInjecting stay true forever once rigPos reaches the end,
    // even after the FIFO has genuinely drained.
    if (rigPos >= rigQueue.size()) {
        if (pX.shiRxCount() == 0) {
            rigInjecting = false;
            rigLoadedAt = fr;
            spinSkip2Armed = true;
            dsp.setFrameSyncSkipAllowed(true);
            if (hooks.onRigLoaded)
                hooks.onRigLoaded(hooks.ctx, fr);
        }
        return;
    }

    // Only feed once per new frame, and only after MSGGAP hold
    if (fr == rigLastFedFrame) return;
    if (fr < rigHoldUntil) return;

    // Wait for the SHI FIFO to drain before pushing the next chunk
    if (pX.shiRxCount() != 0) return;

    size_t take = std::min<size_t>(cfg.shiRate, rigQueue.size() - rigPos);

    // SHI bytes are HIGH-justified: the firmware reads HRX and masks with 0xff0000
    for (size_t t = 0; t < take; ++t) {
        uint8_t bb = rigQueue[rigPos++];
        pX.pushSHI((TWord)bb << 16);

        // MSGGAP: stop at message boundary (F7) and hold
        if (cfg.msgGap && bb == 0xF7) {
            const size_t msgLen = rigPos - rigMsgStart;
            rigMsgStart = rigPos;
            rigHoldUntil = fr + (msgLen <= 64 ? cfg.msgGapSmall : cfg.msgGap);
            break;
        }
    }
    rigLastFedFrame = fr;

    // Check if all bytes have been injected and FIFO has drained
    if (rigPos >= rigQueue.size() && pX.shiRxCount() == 0) {
        rigInjecting = false;
        rigLoadedAt = fr;
        spinSkip2Armed = true;
        dsp.setFrameSyncSkipAllowed(true);

        if (hooks.onRigLoaded)
            hooks.onRigLoaded(hooks.ctx, fr);
    }
}

void KemperCore::loadRig(const uint8_t* data, size_t len)
{
    auto& d = *m_impl;
    d.rigQueue.assign(data, data + len);
    d.rigPos = 0;
    d.rigInjecting = true;
    d.rigLastFedFrame = (size_t)-1;
    d.rigMsgStart = 0;
    d.rigHoldUntil = 0;
    d.rigLoadedAt = (size_t)-1;
}

void KemperCore::feedRigBytes() { m_impl->feedRigBytes(); }

void KemperCore::sendSysEx(const uint8_t* data, size_t len)
{
    auto& d = *m_impl;
    // Append to the existing queue (may be called while a rig is loading)
    d.rigQueue.insert(d.rigQueue.end(), data, data + len);
    if (!d.rigInjecting) {
        d.rigInjecting = true;
        d.rigLastFedFrame = (size_t)-1;
        d.rigHoldUntil = 0;
    }
}

bool KemperCore::isRigLoading() const { return m_impl->rigInjecting; }
size_t KemperCore::rigLoadedFrame() const { return m_impl->rigLoadedAt; }
size_t KemperCore::frameCount() const { return m_impl->currentFrame; }
void KemperCore::setOutputLookahead(size_t n) {
    if (n > Impl::kMaxLookahead) n = Impl::kMaxLookahead;
    if (n == m_impl->cfg.outputLookahead) return;
    m_impl->cfg.outputLookahead = n;
    for (auto& h : m_impl->laHist) h.valid = false;   // what was handed out early under the old N is not checked
    if (n) m_impl->laRingCode = m_impl->mem.get(MemArea_P, 0x38) == 0x07df62 && m_impl->mem.get(MemArea_P, 0x39) == 0x075f68;
}
size_t KemperCore::outputLookahead() const { return m_impl->cfg.outputLookahead; }
uint64_t KemperCore::lookaheadMismatches() const { return m_impl->laMismatches; }
uint64_t KemperCore::lookaheadFallbacks() const { return m_impl->laFallbacks; }
void KemperCore::setHooks(const KemperCoreHooks& h) { m_impl->hooks = h; }

void KemperCore::armSpinSkip2() { m_impl->spinSkip2Armed = true; }
uint64_t KemperCore::spinSkipCount() const { return m_impl->spinSkips; }

// ---- memory access (permanent API) ----

static EMemArea charToArea(char c) {
    return c == 'P' ? MemArea_P : c == 'Y' ? MemArea_Y : MemArea_X;
}

uint32_t KemperCore::readMemory(char area, uint32_t addr) const {
    return m_impl->mem.get(charToArea(area), addr);
}

void KemperCore::writeMemory(char area, uint32_t addr, uint32_t val) {
    // P-space MUST go through DSP::memWriteP(), not a raw mem.set(): memWriteP is what invalidates
    // m_opcodeCache[addr] when the word actually changes. Skipping that (as this used to do
    // unconditionally) left REALBOOT's stage-2 loader re-executing stage 1's CACHED opcode handler
    // for P:0x100 against stage 2's freshly-written (and different) bits at that same address --
    // stage 1 occupies that address first, so its decoded instruction gets cached there, and
    // nothing ever told the cache stage 2 overwrote it. Corrupted an AGU M-register and derailed
    // execution on stage 2's very first instruction. X/Y have no opcode cache, so they're unaffected.
    if (area == 'P') { m_impl->dsp.memWriteP(addr, val); return; }
    m_impl->mem.set(charToArea(area), addr, val);
}

// ---- register / state queries (permanent API) ----

uint32_t KemperCore::getPC() const { return m_impl->dsp.getPC().toWord(); }
size_t   KemperCore::shiRxCount() const { return m_impl->pX.shiRxCount(); }
uint64_t KemperCore::instructionCounter() const { return m_impl->dsp.getInstructionCounter(); }

KemperCore::Registers KemperCore::getRegisters() const {
    const auto& r = m_impl->dsp.regs();
    Registers out{};
    for (int i = 0; i < 8; ++i) {
        out.r[i] = r.r[i].var & 0xffffff;
        out.n[i] = r.n[i].var & 0xffffff;
        out.m[i] = r.m[i].var & 0xffffff;
    }
    out.a  = r.a.var;   out.b  = r.b.var;
    out.x  = r.x.var;   out.y  = r.y.var;
    // getSR() (NOT r.sr.var directly): the interpreter defers E/U/N CCR bits into a dirty-flag
    // cache (DSP::ccrCache) rather than updating reg.sr on every ALU op -- reading r.sr.var
    // directly can return a STALE value for those bits until something else happens to force a
    // materialization first. Found via a snapshot-based comparison against real hardware
    // behavior: a real Negative-flag mismatch appeared after a `macr` deep in a delay-line
    // reader/writer MAC loop, and vanished once this call went through getSR() instead --
    // the accumulator VALUE always matched, only this API's own SR snapshot was stale.
    out.sr = m_impl->dsp.getSR().var & 0xffffff;
    out.sp = r.sp.var & 0xffffff;
    out.sc = r.sc.var;
    out.la = r.la.var & 0xffffff;
    out.lc = r.lc.var & 0xffffff;
    out.omr = r.omr.var & 0xffffff;
    out.pc = m_impl->dsp.getPC().toWord();
    for (int i = 0; i < 16; ++i)
        out.ss[i] = r.ss[i].var;
    return out;
}

void KemperCore::injectInterrupt(uint32_t vector) { m_impl->dsp.injectInterrupt(vector); }
void KemperCore::setPC(uint32_t addr) { m_impl->dsp.setPC(addr); }
void KemperCore::pushSHI(uint32_t word) { m_impl->pX.pushSHI(word); }
void KemperCore::clearSHI() { m_impl->pX.clearSHI(); }
void KemperCore::clearSync() { /* ODBC auto-clears in Peripherals56367::write() */ }
void KemperCore::resetHW() { m_impl->dsp.resetHW(); }

void KemperCore::setSharedPeer(KemperCore* peer) {
    m_impl->mem.setSharedPeer(peer ? &peer->m_impl->mem : nullptr);
}

void KemperCore::writePeripheralX(uint32_t addr, uint32_t val) {
    m_impl->pX.write(addr, val);
}

uint32_t KemperCore::readPeripheralX(uint32_t addr) const {
    return m_impl->pX.read(addr, Nop);
}

void KemperCore::setChipId(uint32_t id) {
    m_impl->pX.setChipId(id);
}

// ---- harness engine wrappers ----

void KemperCore::execInterpreter() { m_impl->dsp.execInterpreter(); }
void KemperCore::exec()            { m_impl->dsp.exec(); }

// Batched counterparts: loop in C++ instead of once per Python/ctypes call. A round-robin
// driver stepping two cores instruction-by-instruction from Python previously paid
// one ctypes marshaling round-trip PER INSTRUCTION (e.g. 44000 calls per audio frame per core)
// -- JIT only speeds up the DSP-side work per call, it does not reduce that call count, so it
// did nothing for this specific bottleneck. These let the caller ask for N instructions/blocks
// in a single call.
void KemperCore::execInterpreterN(uint32_t n) { for (uint32_t i = 0; i < n; ++i) m_impl->dsp.execInterpreter(); }
void KemperCore::execN(uint32_t n)            { for (uint32_t i = 0; i < n; ++i) m_impl->dsp.exec(); }

void KemperCore::fastForward(uint32_t instr, uint32_t periph) {
    m_impl->dsp.fastForward(instr, periph);
}

uint32_t KemperCore::getRemainingPeripheralsCycles() const {
    return m_impl->dsp.getRemainingPeripheralsCycles();
}

uint32_t KemperCore::getEsaiRemainingForSync(bool polarity) const {
    auto* p = static_cast<Peripherals56362*>(m_impl->dsp.getPeriph(0));
    if (polarity)
        return p->getEsaiClock().getRemainingInstructionsUntil<true>(p->getEsai().getTransmitFrameSync() != 0);
    else
        return p->getEsaiClock().getRemainingInstructionsUntil<false>(p->getEsai().getTransmitFrameSync() != 0);
}

void KemperCore::setProfilingIo(const int32_t* ret, int32_t* send) {
    m_impl->retBuf = ret;
    m_impl->sendBuf = send;
}

size_t KemperCore::readDspToArm(uint8_t* out, size_t max) {
    auto& d = *m_impl;
    constexpr uint32_t kRing = 0x3C000, kRingSize = 5000, kWritePtr = 0x23;
    const uint32_t wp = d.mem.get(MemArea_X, kWritePtr);
    if (wp < kRing || wp >= kRing + kRingSize) return 0;   // not set up yet (boot)
    if (d.armReadPos == ~0u) d.armReadPos = wp;
    size_t n = 0;
    while (d.armReadPos != wp && n < max) {
        out[n++] = (uint8_t)(d.mem.get(MemArea_X, d.armReadPos) >> 16);
        d.armReadPos = d.armReadPos + 1 >= kRing + kRingSize ? kRing : d.armReadPos + 1;
    }
    return n;
}

void KemperCore::addJitVolatileP(uint32_t addr) {
    m_impl->dsp.getJit().addVolatileP(addr);
}

void KemperCore::setJitConfig(bool aguBitreverse) {
    auto cfg = m_impl->dsp.getJit().getConfig();
    cfg.aguSupportBitreverse = aguBitreverse;
    m_impl->dsp.getJit().setConfig(cfg);
}

void* KemperCore::getRegsPtr() { return &m_impl->dsp.regs(); }

void KemperCore::clearSRBits(uint32_t mask) {
    m_impl->dsp.regs().sr.var &= ~mask;
}

// ---- harness-specific accessors ----

void KemperCore::setNextRxSample(int32_t v24) { m_impl->nextRxSample = v24; }

void KemperCore::setRxBuffer(const int32_t* buf, size_t n) {
    auto& d = *m_impl;
    d.rxBuf = buf;
    d.rxLen = buf ? n : 0;      // past n the input is silence, see the RX callback
    d.rxPos = 0;
}

void KemperCore::setTxCapture(int32_t* bufL, int32_t* bufR, size_t capacity) {
    auto& d = *m_impl;
    d.txBufL = bufL;
    d.txBufR = bufR;
    d.txPos = 0;
    d.framesToProduce = (bufL && bufR) ? capacity : 0;
}

void KemperCore::setSlotCapture(int32_t* buf, uint32_t nSlots, size_t capacity) {
    auto& d = *m_impl;
    d.slotBuf = buf;
    d.slotCapacityCount = buf ? nSlots : 0;
    d.slotPos = 0;
    d.slotFramesToProduce = buf ? capacity : 0;
}

void KemperCore::setJitDiagConfig(const JitDiagConfig& d) {
    auto cfg = m_impl->dsp.getJit().getConfig();
    if (d.maxDoIterations >= 0)          cfg.maxDoIterations = (uint32_t)d.maxDoIterations;
    if (d.maxInstructionsPerBlock >= 0)   cfg.maxInstructionsPerBlock = (uint32_t)d.maxInstructionsPerBlock;
    if (d.dynamicFastInterrupts >= 0)    cfg.dynamicFastInterrupts = (bool)d.dynamicFastInterrupts;
    if (d.dynamicPeripheralAddressing>=0)cfg.dynamicPeripheralAddressing = (bool)d.dynamicPeripheralAddressing;
    if (d.memoryWritesCallCpp >= 0)      cfg.memoryWritesCallCpp = (bool)d.memoryWritesCallCpp;
    if (d.enableOptimizer >= 0)          cfg.enableOptimizer = (bool)d.enableOptimizer;
    if (d.aguSupportBitreverse >= 0)     cfg.aguSupportBitreverse = (bool)d.aguSupportBitreverse;
    m_impl->dsp.getJit().setConfig(cfg);
}

void* KemperCore::getEsaiHandle() { return &m_impl->pX.getEsai(); }
