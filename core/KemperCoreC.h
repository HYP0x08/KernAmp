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

// KemperCoreC — thin extern "C" ABI over KemperCore, for non-C++ consumers (e.g. Python
// ctypes, or a non-C++ plugin host).
//
// Deliberately minimal: exposes only what a caller needs to boot the DSP the usual way
// (entry=802 shortcut or REALBOOT) and drive it step-by-step or block-by-block, matching
// what the harness already does internally. No config knob not needed for that is exposed
// yet — extend this file, not KemperCore.h, as the bridge grows.
#pragma once
#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
  #define KC_API extern "C" __declspec(dllexport)
#else
  #define KC_API extern "C" __attribute__((visibility("default")))
#endif

// Opaque handle — the real KemperCore* is never exposed to the C caller.
typedef void* KCHandle;

// C-layout mirror of KemperCore::Registers (KemperCore.h). Kept in sync by hand; the two
// must match field-for-field since kc_get_registers() does a raw struct copy.
struct KCRegisters {
    uint32_t r[8], n[8], m[8];
    uint64_t a, b, x, y;
    uint32_t sr, sp, sc, la, lc, omr, pc;
    uint64_t ss[16];
};

// ---- Lifecycle ----

// Create a core configured to boot from filesystem .p24 segments (segDir) at entry point
// `entry` (e.g. 0x802 for the fast-boot shortcut). Returns NULL on allocation failure only
// (boot() failures are reported separately by kc_boot()'s return value).
KC_API KCHandle kc_create(const char* segDir, uint32_t entry);

// Same as kc_create(), but the DSP boots via a REALBOOT-style SHI stream instead of preloaded
// segments. streamData/streamLen is the raw captured boot-ROM transmission (see
// dsp/lod/<fw>/*.u32 in the project tree). entry is still required — it selects the fallback
// non-REALBOOT jump target used by some internal codepaths.
KC_API KCHandle kc_create_realboot(const uint8_t* streamData, size_t streamLen, uint32_t entry);

KC_API void kc_destroy(KCHandle h);

// Runs the configured boot path (segment preload, or REALBOOT stream replay). Returns 1 on
// success, 0 on failure. Must be called exactly once, before any exec/read/write call.
KC_API int kc_boot(KCHandle h);

// ---- Stepping ----

KC_API void kc_exec_interpreter(KCHandle h);          // one DSP instruction (interpreter)
KC_API void kc_exec(KCHandle h);                      // one JIT block
// Batched: N instructions/blocks in a single call, looping in C++ -- avoids paying one FFI
// marshaling round-trip per instruction for drivers that step a large N (e.g. a Python
// round-robin rendering audio frames).
KC_API void kc_exec_interpreter_n(KCHandle h, uint32_t n);
KC_API void kc_exec_n(KCHandle h, uint32_t n);
KC_API void kc_fast_forward(KCHandle h, uint32_t instr, uint32_t periph);

// ---- SHI FIFO (host -> DSP) ----

KC_API void   kc_push_shi(KCHandle h, uint32_t word);
KC_API void   kc_clear_shi(KCHandle h);
KC_API size_t kc_shi_rx_count(KCHandle h);

// ---- Interrupts / control ----

KC_API void kc_inject_interrupt(KCHandle h, uint32_t vector);
KC_API void kc_set_pc(KCHandle h, uint32_t addr);
KC_API void kc_reset_hw(KCHandle h);

// ---- Dual-core (DSP56720 Core0+Core1 co-emulation) ----
// Mirrors h's writes to the shared external region [>=0x30000] into peer's memory, real-time,
// per-write. Call on both handles with each other as peer for bidirectional mirroring; pass
// NULL peer to disable.
KC_API void kc_set_shared_peer(KCHandle h, KCHandle peer);

// Write through the X-space peripheral dispatch (not Memory::set() -- see KemperCore.h).
KC_API void kc_write_periph_x(KCHandle h, uint32_t addr, uint32_t val);

// Tags every subsequent shared-memory write (see CORETRACE in memory.cpp) with `tag` until
// changed again -- call with 0/1 before each core's round-robin quantum. Process-global (not
// per-handle) by nature, matching the underlying g_memWatchTag it wraps.
KC_API void kc_set_watch_tag(int32_t tag);

// Feed one 24-bit signed sample for the core's ESAI RX to pick up on its next poll -- the
// single-sample counterpart to renderBlock()'s whole-buffer rxBuf, for drivers (e.g. a dual
// core round-robin) that don't use renderBlock()'s per-block frame loop.
//
// CAUTION: only correct if the caller guarantees at most one real ESAI RX event fires between
// calls. A driver stepping in coarse batches under JIT (execN(n) -- one call per compiled JIT
// BLOCK, not per instruction) cannot guarantee that: a single batch can span several real audio
// frames once hot loops compile into few, large blocks. Prefer kc_set_rx_buffer() below.
KC_API void kc_set_next_rx_sample(KCHandle h, int32_t v24);

// Preload a whole buffer of RX input samples, like renderBlock()'s `in` parameter -- the ESAI
// RX callback pulls sequentially from `buf`, auto-advancing its own position INSIDE the C++
// callback every time a real RX event fires, so it stays correct no matter how many real frames
// elapse inside one execN()/exec() batch (unlike kc_set_next_rx_sample(), see caution above).
// `buf` must stay valid and hold at least `n` samples for as long as it's armed. Pass
// buf=NULL to disarm (falls back to kc_set_next_rx_sample()'s single-value path).
KC_API void kc_set_rx_buffer(KCHandle h, const int32_t* buf, uint64_t n);

// Queue a rig SysEx capture for real, MSGGAP-paced injection -- wraps KemperCore::loadRig().
// Call once, then call kc_feed_rig_bytes() once per outer loop iteration while
// kc_is_rig_loading() is true. Without this, a driver that pushes the whole rig into the SHI
// FIFO unpaced (e.g. one push_shi() call for the whole capture) loads ~15x faster (in real
// frames) than actual hardware, which was found to desync the firmware's own real-time state
// during rig load -- this is the SAME mechanism renderBlock() already uses internally, just
// exposed for drivers that don't call renderBlock().
KC_API void kc_load_rig(KCHandle h, const uint8_t* data, uint64_t len);

// Pace one chunk of the queued rig into the SHI FIFO, respecting MSGGAP/MSGGAPSMALL -- see
// KemperCore::feedRigBytes(). Internally gated on the real frame counter, so calling this more
// than once per real frame is harmless (it no-ops until the next frame boundary).
KC_API void kc_feed_rig_bytes(KCHandle h);

KC_API int32_t kc_is_rig_loading(KCHandle h);

// Real audio-frame counter, incremented once per genuine ESAI TX callback firing (i.e. once
// per real audio frame the DSP's own internal clock has actually produced) -- NOT an assumed
// fixed instruction-count-per-frame ratio. A driver stepping the DSP instruction-by-instruction
// (or in batches) should poll this and only advance to the next input sample when it changes,
// exactly like the proven single-core harness's own `outbuf.size()`-driven loop (a round-robin
// that instead advanced the input every fixed N instructions desynchronized from the DSP's real
// frame boundary and produced corrupted audio).
KC_API uint64_t kc_get_frame_count(KCHandle h);

// Arm the core's TX callback to capture the real stereo output pair (slot2=L, slot3=R) into
// caller-owned int32 buffers, one 24-bit sample per audio frame, up to `capacity` frames --
// the counterpart to kc_set_next_rx_sample() for drivers that don't use renderBlock(). Pass
// bufL=bufR=NULL to disable.
KC_API void kc_set_tx_capture(KCHandle h, int32_t* bufL, int32_t* bufR, uint64_t capacity);

// Per-slot TX capture, matching the harness's TXSLOTS convention -- flat buffer, layout
// buf[frame*nSlots + slot]. Pass buf=NULL to disable.
KC_API void kc_set_slot_capture(KCHandle h, int32_t* buf, uint32_t nSlots, uint64_t capacity);

// Arms/disarms CORETRACE recording (see memory.cpp) -- starts false, so the real boot-ROM
// path's own tens-of-millions-of-writes loading/init work is never traced. Call with 1 right
// before injecting a rig, once boot is complete. Process-global, no handle needed.
KC_API void kc_set_core_trace_armed(int32_t armed);
KC_API uint32_t kc_read_periph_x(KCHandle h, uint32_t addr);
KC_API void kc_set_chip_id(KCHandle h, uint32_t id);

// ---- Memory ----
// area: 'P' (program), 'X' (X-data), 'Y' (Y-data). addr/val are 24-bit words.

KC_API uint32_t kc_read_memory(KCHandle h, char area, uint32_t addr);
KC_API void     kc_write_memory(KCHandle h, char area, uint32_t addr, uint32_t val);

// ---- Registers ----

KC_API uint32_t kc_get_pc(KCHandle h);
KC_API uint64_t kc_instruction_counter(KCHandle h);
KC_API void     kc_get_registers(KCHandle h, KCRegisters* out);
