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

// KemperCore — shared DSP emulation engine for the Kemper Profiler.
// Single source of truth for callers that need to boot and drive the emulated
// DSP56720 (e.g. the VST plugin). No POSIX, no env-vars, no printf. All
// platform/diagnostic concerns live in the caller.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#define KEMPERCORE_API_VERSION 1

// A pre-loaded segment for bootFromBuffers() (no filesystem access).
struct KemperSegment {
    const uint8_t* data;     // raw .p24 bytes (3 bytes per 24-bit word, big-endian)
    size_t         len;      // byte count
    char           space;    // 'P', 'X', or 'Y'
    uint32_t       addr;     // load address
};

struct KemperCoreConfig {
    // Boot source — EITHER segDir (filesystem) OR segments via bootFromBuffers()
    std::string segDir;                    // e.g. "dsp/segments/1421" (firmware-agnostic: caller supplies whichever version's segments)
    uint32_t    entry = 0x802;
    std::vector<uint8_t> realbootStream;   // empty = use .p24 segments

    // Spin-skip (speed) -- PC addresses are firmware-specific; caller must match segDir's version
    std::vector<uint32_t> spinSkip;        // e.g. {0x893} for 14.2.1, {0x89f} for 8.0.6
    std::vector<uint32_t> spinSkip2;       // e.g. {0x89d, 0x40b50} for 8.0.6 (no known 14.2.1 equivalent yet)

    // JIT
    int  jitAfterFrame = -1;               // -1 = off (interpreter only)
    bool jitNoSpin = false;
    bool irqInterpreter = false;
    bool noScale = false;
    bool aguBitreverse = true;
    // single instruction DO loop bodies (the cabinet FIR's MAC loop) iterate in host registers, like REP; see
    // dsp56k::JitConfig::doLoopBodyInRegisters. 2026-11-20: output bit-identical to the plain JIT, see AGENTS.md
    bool jitLoopBodyInRegs = true;
    // the cabinet FIR's MAC loop run as one C++ function (exact integer sum, declines and falls back to the loop above on
    // anything it cannot match); see dsp56k::JitConfig::doLoopMacKernel. On since 2026-12-11: M1 Max, 14.2.2 MK2, dsp_bench
    // 10 s x 4 rigs (Pea V 6505 #2, Value Crunch #1, Sold S+L+O crunch, High Watt crunchy): out.raw bit-identical to the kernel
    // off and to 55539bb, 5.2-5.4x -> 6.3-6.4x real time (+19 %). KERNAMP_MACKERNEL=0 turns it off for a comparison.
    bool jitMacKernel = true;
    // the JIT's frame-sync spin skip runs to the next peripheral event instead of one instruction short (2026-12-11, M1, 4 rigs:
    // out.raw bit-identical, 1.8 fewer loop passes per frame, +0.3-1.4 %). KERNAMP_SKIPFULL=0 / 1 overrides.
    bool jitSkipFullStep = true;
    std::vector<uint32_t> jitFixDo;        // default: {0x2f64}
    uint32_t jitInterpLo = 0, jitInterpHi = 0;

    // Rig / sound
    int  directOutputSource = 6;           // NRPN 16282
    bool loaderState = false;              // omr=0x80, sp=0

    // Load timing
    size_t injectFrame = 12000;
    size_t feedBudget  = 12100;
    size_t settleFrames = 3000;
    size_t shiRate = 24;
    size_t msgGap = 200;
    size_t msgGapSmall = 40;

    // Audio
    size_t wavStartFrame = 0;
    size_t totalFrames = 0;                // 0 = auto-compute
    size_t instrPerFrame = 13000;

    // Output look-ahead (2026-11-19, for a future "Live mode"; 0 = off, the default, and then nothing changes).
    // The firmware plays its main output from a ring in shared RAM that its ESAI transmit interrupt (P:$38, a fast
    // interrupt: `movep y:(r7)+,x:M_TX2` / `movep x:M_RX0,y:(r7)+`) walks one word pair per TDM slot, 16 words per
    // frame. Each 64-frame block is processed in place and lands in the ring 100+ frames before the transmitter
    // reaches it; on hardware that is just the firmware's own buffering (input -> main output latency is 193
    // frames). With N > 0, renderBlock()'s outL/outR at each frame carry the main stereo pair (slot 2/3) the
    // transmitter will play N frames later, read straight from that ring: the same samples, N frames earlier.
    // The DSP itself is not touched (read-only; input timing, Send / slot capture / onTxFrame stay live).
    // Range (research/latency_probe, 14.2.1 + 14.2.2, JIT (arm64, x86_64) + interpreter, host blocks 16/64/100/512):
    // 64 bit-exact (out[i] == out_without[i + N]) everywhere, through NRPN bursts and a rig switch, MK1- and
    // MK2-model rig streams. Larger N fails for a few frames around a rig switch (the firmware writes those blocks
    // late, and in two passes: the early sample was half the final one): 96 and 100 failed with MK2-model streams
    // (the plug-in's default), 88 passed. Use 64; do not go above ~80. Clamped to 128.
    // lookaheadMismatches() counts frames whose early sample later turned out different from what was played
    // (should stay 0 after the first rig load). Firmware-specific: 14.2.x ring layout; falls back to the live
    // sample when the transmit interrupt / r7 ring is not recognised.
    size_t outputLookahead = 0;
};

// Hooks: raw function pointers + opaque context. RT-safe (no std::function).
//
// JIT interaction: in JIT mode, dsp.exec() runs a whole basic block per call.
// Hooks fire per exec() call (per k-loop iteration), NOT per DSP instruction.
// Fine-grained per-instruction diagnostics require interpreter mode (jitAfterFrame = -1).
struct KemperCoreHooks {
    void* ctx = nullptr;

    // Fires once per k-loop iteration (per exec/execInterpreter call).
    // In interpreter mode: once per instruction. In JIT mode: once per block.
    // Return true to continue, false to stop renderBlock early (BPEXIT, pcTrap, etc.).
    bool (*onPostExec)(void* ctx, uint32_t pc, size_t frame) = nullptr;

    // Fires once per TX audio frame. rawTxFrame is a const Audio::TxFrame*
    // (the harness casts it — transitional, avoids leaking dsp56kEmu types here).
    void (*onTxFrame)(void* ctx, size_t frame, const void* rawTxFrame) = nullptr;

    // Fires when the rig finishes loading (all bytes drained + FIFO empty).
    void (*onRigLoaded)(void* ctx, size_t frame) = nullptr;
};

class KemperCore {
public:
    explicit KemperCore(const KemperCoreConfig& cfg);
    ~KemperCore();

    // Boot from filesystem (reads .p24 files from cfg.segDir). NOT RT-safe.
    bool boot();

    // Boot from pre-loaded memory buffers (no filesystem). For VST use.
    bool bootFromBuffers(const KemperSegment* segs, size_t count);

    // Queue a rig for incremental loading. renderBlock() injects bytes gradually.
    void loadRig(const uint8_t* data, size_t len);

    // Pace one chunk of the queued rig into the SHI FIFO, respecting MSGGAP/MSGGAPSMALL between
    // messages (KemperCoreConfig::msgGap/msgGapSmall) -- the same real mechanism renderBlock()
    // calls once per instruction internally (see feedRigBytes()'s own gating on currentFrame,
    // which makes calling this more than once per real frame harmless). Exposed as a public
    // method for drivers (e.g. a round-robin dual-core bridge) that step the DSP directly
    // instead of using renderBlock() -- call this once per outer loop iteration while
    // isRigLoading() is true. Without it, such a driver has no way to reach the real paced
    // injection path and is tempted to push the whole rig into the SHI FIFO unpaced, which loads
    // roughly 15x faster (in real frames) than actual hardware and was found to desync the
    // firmware's own real-time state during rig load.
    void feedRigBytes();

    // Queue a SysEx message for post-load injection (parameter change, etc.).
    void sendSysEx(const uint8_t* data, size_t len);

    bool     isRigLoading() const;
    size_t   rigLoadedFrame() const;
    size_t   frameCount() const;

    // Arm SPINSKIP2 (called by harness after rig finishes loading).
    void     armSpinSkip2();
    // Total spin-skip fast-forwards applied.
    uint64_t spinSkipCount() const;
    // measurement: passes of renderBlock's loop (one per JIT block run) since boot, and with KERNAMP_PCHIST=1 the PCs
    // the passes ended at, most frequent first
    uint64_t loopPasses() const;
    void resetMeasurement();   // loop passes and the PC histogram start over (a benchmark leaves out the warm-up)
    std::vector<std::pair<uint32_t, uint64_t>> pcHistogram() const;

    // Render n mono input frames → n stereo output frames (24-bit in int32). RT-safe.
    void renderBlock(const int32_t* in, int32_t* outL, int32_t* outR, size_t n);

    // KemperCoreConfig::outputLookahead diagnostics. Mismatches: frames handed out early whose sample differed from
    // what the transmitter played N frames later (the early sample was not final yet -- N too large for the DSP
    // load, or the ring layout is not what the tap expects). Fallbacks: frames where the ring was not recognised
    // (boot, before the firmware set it up) and the live TX sample was handed out instead.
    uint64_t lookaheadMismatches() const;
    uint64_t lookaheadFallbacks() const;
    // Change KemperCoreConfig::outputLookahead while running (Live mode in the plug-in, 2026-11-19): call between
    // renderBlock() calls, on the thread that renders. The output jumps by the difference once (a step of N frames
    // forward or back); the mismatch check starts over. Clamped like the config value.
    void setOutputLookahead(size_t n);
    size_t outputLookahead() const;

    void setHooks(const KemperCoreHooks& hooks);

    // --- Memory access (permanent API — safe for VST + harness) ---
    // Memory areas: 'P' = program, 'X' = X-data, 'Y' = Y-data
    uint32_t readMemory(char area, uint32_t addr) const;
    void     writeMemory(char area, uint32_t addr, uint32_t val);

    // --- Register / state queries (permanent API) ---
    uint32_t getPC() const;
    size_t   shiRxCount() const;
    uint64_t instructionCounter() const;

    // Register snapshot for diagnostics / ENDREGS
    struct Registers {
        uint32_t r[8], n[8], m[8];
        uint64_t a, b, x, y;
        uint32_t sr, sp, sc, la, lc, omr, pc;
        uint64_t ss[16];  // system stack
    };
    Registers getRegisters() const;

    // Inject an interrupt vector (e.g. 0x44 for SHI receive). Harness-only.
    void injectInterrupt(uint32_t vector);

    // Set the program counter. Harness-only (for REALBOOT jump).
    void setPC(uint32_t addr);

    // Hardware reset: peripherals + M/R/N registers + IPR only. Does NOT touch P/X/Y memory
    // (matches real DSP56300 SRAM-retains-through-reset behaviour). Harness-only — models a real
    // DSP core reset between two Mode-0 SHI-boot cycles (see DSP56720 Reference Manual Table 5-7:
    // the boot ROM is single-shot per reset, so a second REALBOOT-style load needs one of these
    // between the two transmissions).
    void resetHW();

    // DSP56720 dual-core: mirror this core's writes to the shared external region
    // [>=0x30000, real hardware boundary per DSP56720RM.txt] into peer's memory, per-write and
    // real-time (Memory::setSharedPeer). Call on BOTH cores with each other as peer for
    // bidirectional mirroring — pass nullptr to disable. Harness-only.
    void setSharedPeer(KemperCore* peer);

    // Write directly through the X-space peripheral dispatch (Peripherals56362::write), NOT
    // Memory::set() -- addresses >= the peripheral I/O threshold (e.g. X:$FFFFF5, CIM's Chip ID
    // Register) are read by the DSP's own instruction execution from the peripherals' own
    // backing store, entirely separate from Memory's. writeMemory() silently misses these.
    // Harness-only (for initialising fixed/hardwired peripheral state dsp56kEmu doesn't model).
    void writePeripheralX(uint32_t addr, uint32_t val);
    uint32_t readPeripheralX(uint32_t addr) const;   // diagnostic counterpart

    // Set this core's Chip ID Register value (X:$FFFFF5/CHIDR -- DSP56720RM.txt Table 6-1):
    // 0x000720 for Core-0, 0x010720 for Core-1. See Peripherals56362::setChipId().
    void setChipId(uint32_t id);

    // Push a raw 24-bit word into the SHI FIFO (for REALBOOT). Harness-only.
    void pushSHI(uint32_t word);

    // Drop any word(s) resident in the SHI FIFO without the firmware reading them (for
    // REALBOOT: discards the boot-ROM stream's trailing pad word before rig injection
    // starts, so the post-boot engine sees a genuinely empty FIFO like the entry=802
    // shortcut does). Harness-only.
    void clearSHI();

    // Clear burst-cache sync registers. Harness-only (for forceCall).
    void clearSync();

    // Set the next RX input sample (24-bit in int32). Called per frame by the harness
    // before running instructions. The core's internal ESAI RX callback reads this.
    //
    // CAUTION: this single-value mechanism is only correct if the caller can
    // guarantee at most ONE real ESAI RX event fires between two calls. A driver that steps
    // the DSP in coarse batches under JIT (e.g. execN(2000) -- one call per JIT BLOCK, not
    // per instruction) cannot guarantee that: empirically, a single batch can span several
    // real audio frames once hot loops compile into few, large blocks (observed 3, then 7
    // frames advancing inside one batch). Every frame that elapses "inside" a batch re-reads
    // the SAME stale sample, corrupting the input the DSP actually processes (heard as
    // broadband noise/"chiado" on every output bus fed by that corrupted signal). Prefer
    // setRxBuffer() below for any driver that doesn't call renderBlock() per-instruction.
    void setNextRxSample(int32_t v24);

    // Preload a whole buffer of RX input samples (24-bit in int32), like renderBlock()'s `in`
    // parameter. The core's internal ESAI RX callback pulls sequentially from this buffer,
    // auto-advancing its own position EVERY time a real ESAI RX event fires -- inside the C++
    // callback itself, not from external polling -- so it stays correct no matter how many
    // real frames elapse inside a single execN()/exec() batch. This is the exact mechanism
    // renderBlock() already uses (`Impl::rxBuf`/`rxPos`); exposed here for callers (e.g. a
    // round-robin dual-core driver) that step the DSP directly instead of calling
    // renderBlock(). `buf` must stay valid and hold at least `n` samples for as long as it's
    // armed -- ownership stays with the caller. Pass buf=nullptr to disarm (falls back to
    // setNextRxSample()'s single-value path).
    void setRxBuffer(const int32_t* buf, size_t n);

    // Arm the already-installed TX callback's stereo capture (slot2=L, slot3=R, the real
    // MainOutputSource pair -- see installEsaiCallbacks()) to write into caller-owned buffers,
    // one 24-bit sample per audio frame, up to `capacity` frames. For callers (e.g. a
    // round-robin dual-core driver) that step the DSP directly via execInterpreter()/exec()
    // instead of renderBlock(), which is the only other path that sets these. Pass
    // bufL=bufR=nullptr to disable.
    void setTxCapture(int32_t* bufL, int32_t* bufR, size_t capacity);

    // Per-slot TX capture -- every TDM slot's TX2 register, not just the slot2/slot3 stereo
    // pair. `buf` must be a flat caller-owned array of size `nSlots * capacity`, laid out as
    // buf[frame*nSlots + slot]. Pass buf=nullptr to disable.
    void setSlotCapture(int32_t* buf, uint32_t nSlots, size_t capacity);

    // Profiling I/O (2026-11-19). For the next renderBlock() calls: `ret` is the Return input (the reference
    // amp coming back), fed to RX TDM slot 2 -- the only slot the firmware's profiling reads it from; `send`
    // receives TX slot 0 (Direct Out / Send, where the firmware puts its test signal). Both hold at least as
    // many frames as renderBlock's `n`; nullptr = silent Return / no Send capture. Caller-owned.
    void setProfilingIo(const int32_t* ret, int32_t* send);

    // DSP -> ARM: the bytes the firmware queued for the ARM since the last call (at most `max`; the rest stay
    // for the next call). The firmware writes them, left-justified, into its SHI transmit ring (X:$3C000,
    // modulo 5000, write pointer X:$23 -- 14.2.x); this reads that ring on its own read pointer, which starts
    // at the write pointer of the first call, so earlier bytes are skipped. Framing: F4 <func> ... F7 (single
    // 0x0B, multi 0x06) and F0 00 20 33 00 00 <func 07> ... F7 (blob).
    size_t readDspToArm(uint8_t* out, size_t max);

    // JIT diagnostic config (JITDO, JITMAXOPS, etc.) — harness-only env-var knobs.
    struct JitDiagConfig {
        int maxDoIterations = -1;          // -1 = don't change
        int maxInstructionsPerBlock = -1;
        int dynamicFastInterrupts = -1;    // 0=off, 1=on, -1=don't change
        int dynamicPeripheralAddressing = -1;
        int memoryWritesCallCpp = -1;
        int enableOptimizer = -1;
        int aguSupportBitreverse = -1;     // 0=off, 1=on, -1=don't change
    };
    void setJitDiagConfig(const JitDiagConfig& dcfg);

    // --- Harness engine wrappers (for the harness's own frame loop) ---
    // These thin wrappers let the harness drive the DSP without #include "dsp.h".
    // The VST uses renderBlock() instead and does NOT call these.
    void execInterpreter();                    // run one instruction (interpreter)
    void exec();                               // run one block (JIT)
    // Batched: loop in C++ instead of once per FFI call -- for drivers (e.g. a Python
    // round-robin) that would otherwise pay one call-marshaling round-trip per
    // instruction. JIT speeds up the DSP-side work per call; it does NOT reduce call count,
    // so it does nothing for that specific cost -- these do.
    void execInterpreterN(uint32_t n);
    void execN(uint32_t n);
    void fastForward(uint32_t instr, uint32_t periph);
    uint32_t getRemainingPeripheralsCycles() const;
    // ESAI frame-sync wait remaining cycles. polarity: true=brclr(wait-for-set), false=brset(wait-for-clear)
    uint32_t getEsaiRemainingForSync(bool polarity) const;
    void addJitVolatileP(uint32_t addr);
    void setJitConfig(bool aguBitreverse);     // set JIT config fields
    // Raw register access (void* = dsp56k::DspRegs*). For JITDIFF save/restore.
    void* getRegsPtr();
    void  clearSRBits(uint32_t mask);          // dsp.regs().sr.var &= ~mask

    // ESAI handle for harness callback installation (returns void* to dsp56k::Esai).
    // Used by the harness to install its own RX/TX callbacks for diagnostic capture.
    void* getEsaiHandle();

private:
    struct Impl;
    Impl* m_impl;
};
