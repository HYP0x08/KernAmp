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

#include "KemperCoreC.h"
#include "KemperCore.h"

#include <cstring>

namespace dsp56k { extern int g_memWatchTag; extern bool g_coreTraceArmed; }

namespace {
    KemperCore* self(KCHandle h) { return reinterpret_cast<KemperCore*>(h); }
}

void kc_set_watch_tag(int32_t tag) { dsp56k::g_memWatchTag = tag; }

void kc_set_next_rx_sample(KCHandle h, int32_t v24) { self(h)->setNextRxSample(v24); }
void kc_set_rx_buffer(KCHandle h, const int32_t* buf, uint64_t n) { self(h)->setRxBuffer(buf, (size_t)n); }
uint64_t kc_get_frame_count(KCHandle h) { return (uint64_t)self(h)->frameCount(); }

void kc_load_rig(KCHandle h, const uint8_t* data, uint64_t len) { self(h)->loadRig(data, (size_t)len); }
void kc_feed_rig_bytes(KCHandle h) { self(h)->feedRigBytes(); }
int32_t kc_is_rig_loading(KCHandle h) { return self(h)->isRigLoading() ? 1 : 0; }

void kc_set_tx_capture(KCHandle h, int32_t* bufL, int32_t* bufR, uint64_t capacity) { self(h)->setTxCapture(bufL, bufR, (size_t)capacity); }

void kc_set_slot_capture(KCHandle h, int32_t* buf, uint32_t nSlots, uint64_t capacity) { self(h)->setSlotCapture(buf, nSlots, (size_t)capacity); }

void kc_set_core_trace_armed(int32_t armed) { dsp56k::g_coreTraceArmed = armed != 0; }

KCHandle kc_create(const char* segDir, uint32_t entry) {
    KemperCoreConfig cfg;
    cfg.segDir = segDir ? segDir : "";
    cfg.entry  = entry;
    return new (std::nothrow) KemperCore(cfg);
}

KCHandle kc_create_realboot(const uint8_t* streamData, size_t streamLen, uint32_t entry) {
    KemperCoreConfig cfg;
    cfg.entry = entry;
    if (streamData && streamLen)
        cfg.realbootStream.assign(streamData, streamData + streamLen);
    return new (std::nothrow) KemperCore(cfg);
}

void kc_destroy(KCHandle h) { delete self(h); }

int kc_boot(KCHandle h) { return self(h)->boot() ? 1 : 0; }

void kc_exec_interpreter(KCHandle h) { self(h)->execInterpreter(); }
void kc_exec(KCHandle h) { self(h)->exec(); }
void kc_exec_interpreter_n(KCHandle h, uint32_t n) { self(h)->execInterpreterN(n); }
void kc_exec_n(KCHandle h, uint32_t n) { self(h)->execN(n); }
void kc_fast_forward(KCHandle h, uint32_t instr, uint32_t periph) { self(h)->fastForward(instr, periph); }

void   kc_push_shi(KCHandle h, uint32_t word) { self(h)->pushSHI(word); }
void   kc_clear_shi(KCHandle h) { self(h)->clearSHI(); }
size_t kc_shi_rx_count(KCHandle h) { return self(h)->shiRxCount(); }

void kc_inject_interrupt(KCHandle h, uint32_t vector) { self(h)->injectInterrupt(vector); }
void kc_set_pc(KCHandle h, uint32_t addr) { self(h)->setPC(addr); }
void kc_reset_hw(KCHandle h) { self(h)->resetHW(); }

void kc_set_shared_peer(KCHandle h, KCHandle peer) { self(h)->setSharedPeer(self(peer)); }

void kc_write_periph_x(KCHandle h, uint32_t addr, uint32_t val) { self(h)->writePeripheralX(addr, val); }
uint32_t kc_read_periph_x(KCHandle h, uint32_t addr) { return self(h)->readPeripheralX(addr); }
void kc_set_chip_id(KCHandle h, uint32_t id) { self(h)->setChipId(id); }

uint32_t kc_read_memory(KCHandle h, char area, uint32_t addr) { return self(h)->readMemory(area, addr); }
void     kc_write_memory(KCHandle h, char area, uint32_t addr, uint32_t val) { self(h)->writeMemory(area, addr, val); }

uint32_t kc_get_pc(KCHandle h) { return self(h)->getPC(); }
uint64_t kc_instruction_counter(KCHandle h) { return self(h)->instructionCounter(); }

void kc_get_registers(KCHandle h, KCRegisters* out) {
    if (!out) return;
    KemperCore::Registers r = self(h)->getRegisters();
    static_assert(sizeof(KCRegisters) == sizeof(KemperCore::Registers),
        "KCRegisters must mirror KemperCore::Registers layout exactly");
    std::memcpy(out, &r, sizeof(KCRegisters));
}
