// Zamphenom -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Andre Zaiats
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

// zamphenom_render -- minimal end-to-end example: boot the emulator from a set of DSP
// segments, load a rig (an ARM->DSP message stream, see tools/kipr2stream.py), render a mono
// guitar WAV through it, and write one WAV file per ESAI TDM output slot.
//
// This is deliberately small. It is NOT the internal development harness this engine was
// built and validated with -- that tool has an extensive getenv()-driven diagnostic surface
// (breakpoints, memory watchpoints, JIT bisection, etc.) that has no place in a public example.
// This file exists to show the KemperCore API (KemperCore.h) used the way a real frontend
// (e.g. a VST plugin) would use it, and to give you something that actually runs and produces
// audible output before you write your own integration.
//
// Usage:
//   zamphenom_render [-jit|-int] <segDir> <rig.stream> <input.wav> <output_dir>
//     -jit  (default) JIT-compile after a short interpreter warmup -- faster
//     -int  interpreter only -- slower, but the project's own correctness reference
//
// <input.wav> must be mono 16-bit PCM. <rig.stream> is produced by tools/kipr2stream.py from a
// .kipr rig file. Output: <output_dir>/slot00.wav .. slot07.wav, one per TDM slot, each
// independently peak-normalized (slots vary enormously in level -- e.g. a dry passthrough slot
// next to a quiet processed one -- so a flat truncation would leave most of them silent).
//
// Which slots carry what depends on the rig's own DirectOutputSource/MainOutputSource settings
// and is not fixed by this tool; on the streams this project has characterized so far, slots
// 2/3/6/7 tend to carry the processed (amp + effects) signal and slot 0 the dry input -- listen
// to all of them rather than assuming.

#include "KemperCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

// Timing instrumentation: separates the pre-rig-load boot phase (plain interpreter, no JIT --
// see KemperCoreConfig::jitAfterFrame) from the post-load amp phase (JIT-eligible once loaded),
// and reports each phase's own realtime ratio. Anchored on the exact frame/instant the
// onRigLoaded hook fires -- the same event that arms spinSkip2 and (in -jit mode, one frame
// later) allows JIT to activate. Mirrors the internal dev harness's TIMING/AMP_RATIO output --
// a slow boot phase here is usually the plain interpreter running below real-time on your
// machine, distinct from the amp phase's own throughput once JIT is active.
struct RenderTiming {
    std::chrono::steady_clock::time_point renderStart;
    std::chrono::steady_clock::time_point rigLoadedAt;
    size_t rigLoadedFrame = 0;
    bool   rigLoaded = false;
};

void onRigLoadedCb(void* ctx, size_t frame)
{
    auto* t = static_cast<RenderTiming*>(ctx);
    t->rigLoadedAt = std::chrono::steady_clock::now();
    t->rigLoadedFrame = frame;
    t->rigLoaded = true;
}

constexpr uint32_t kNumSlots = 8;
constexpr uint32_t kSampleRate = 44100;
// Hold silence until frame 200000, then play the input once from its own start. The rig itself
// finishes loading in well under a tenth of that (a few thousand to ~16000 frames observed) --
// the large margin isn't about waiting for bytes to arrive, it's about giving the engine a
// generous, empirically-proven-safe amount of time to settle before the real signal starts.
constexpr size_t kWavStartFrame = 200000;
constexpr size_t kTailFrames = 40000;      // extra quiet frames after the input, for delay/reverb decay

std::vector<uint8_t> readFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        fprintf(stderr, "error: cannot open %s\n", path.c_str());
        exit(1);
    }
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Minimal 16-bit PCM WAV reader (mono or stereo, stereo gets downmixed to mono by averaging).
// Fails clearly on anything else (float/24-bit/compressed) rather than guessing.
std::vector<int16_t> readWavMono16(const std::string& path)
{
    const auto b = readFile(path);
    if (b.size() < 44 || memcmp(b.data(), "RIFF", 4) != 0 || memcmp(b.data() + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "error: %s is not a RIFF/WAVE file\n", path.c_str());
        exit(1);
    }
    uint16_t channels = 0, bits = 0;
    size_t dataOff = 0, dataSize = 0;
    size_t p = 12;
    while (p + 8 <= b.size()) {
        const uint32_t chunkSize = uint32_t(b[p+4]) | (uint32_t(b[p+5])<<8) | (uint32_t(b[p+6])<<16) | (uint32_t(b[p+7])<<24);
        if (memcmp(&b[p], "fmt ", 4) == 0 && p + 24 <= b.size()) {
            channels = uint16_t(b[p+10] | (b[p+11]<<8));
            bits     = uint16_t(b[p+22] | (b[p+23]<<8));
        } else if (memcmp(&b[p], "data", 4) == 0) {
            dataOff = p + 8;
            dataSize = chunkSize;
            break;
        }
        p += 8 + chunkSize + (chunkSize & 1);
    }
    if (!dataOff || bits != 16 || (channels != 1 && channels != 2)) {
        fprintf(stderr, "error: %s must be mono or stereo 16-bit PCM WAV (found channels=%u bits=%u)\n",
                path.c_str(), channels, bits);
        exit(1);
    }
    const int16_t* samples = reinterpret_cast<const int16_t*>(b.data() + dataOff);
    const size_t frameCount = dataSize / (2 * channels);
    std::vector<int16_t> out(frameCount);
    if (channels == 1) {
        memcpy(out.data(), samples, frameCount * 2);
    } else {
        for (size_t i = 0; i < frameCount; ++i)
            out[i] = int16_t((int32_t(samples[2*i]) + int32_t(samples[2*i+1])) / 2);
    }
    return out;
}

void writeWavMono16(const std::string& path, const std::vector<int16_t>& samples, uint32_t rate)
{
    std::ofstream f(path, std::ios::binary);
    auto w32 = [&](uint32_t x) { f.put(char(x)); f.put(char(x>>8)); f.put(char(x>>16)); f.put(char(x>>24)); };
    auto w16 = [&](uint16_t x) { f.put(char(x)); f.put(char(x>>8)); };
    const uint32_t nb = uint32_t(samples.size() * 2);
    f.write("RIFF", 4); w32(36 + nb); f.write("WAVE", 4);
    f.write("fmt ", 4); w32(16); w16(1); w16(1); w32(rate); w32(rate * 2); w16(2); w16(16);
    f.write("data", 4); w32(nb);
    f.write(reinterpret_cast<const char*>(samples.data()), nb);
}

} // namespace

int main(int argc, char** argv)
{
    std::vector<std::string> args(argv + 1, argv + argc);
    bool useJit = true;
    for (auto it = args.begin(); it != args.end(); ) {
        if (*it == "-jit") { useJit = true; it = args.erase(it); }
        else if (*it == "-int") { useJit = false; it = args.erase(it); }
        else { ++it; }
    }
    if (args.size() != 4) {
        fprintf(stderr,
            "Usage: %s [-jit|-int] <segDir> <rig.stream> <input.wav> <output_dir>\n"
            "  -jit  (default) JIT-compile after a short interpreter warmup\n"
            "  -int  interpreter only (slower, correctness reference)\n",
            argv[0]);
        return 1;
    }
    const std::string segDir     = args[0];
    const std::string streamPath = args[1];
    const std::string wavPath    = args[2];
    const std::string outDir     = args[3];

    const auto rigStream = readFile(streamPath);
    const auto input     = readWavMono16(wavPath);

    KemperCoreConfig cfg;
    cfg.segDir = segDir;
    cfg.entry = 0x802;          // the standard fast-boot shortcut (not REALBOOT)
    cfg.spinSkip = { 0x893 };   // 14.2.1 idle-loop PC -- bit-exact speedup
    cfg.instrPerFrame = 44000;
    // jitAfterFrame=2 (not the "wait for rig load" jitAfterFrame<=1 semantics -- see KemperCore.h)
    // activates JIT almost immediately, before rig loading even starts. This is safe: the JIT's
    // own frame-sync fast-forward (skipToFrameSync, jitops_jmp.cpp) is independently gated on rig
    // load completion (g_esaiFrameSyncJitLoaded), so it stays off during boot/load regardless of
    // when JIT itself activates -- only the (safe, non-accelerated) JIT-compiled execution of the
    // boot busy-wait runs early, which is dramatically faster than the interpreter dispatching it.
    // Confirmed both faster AND more correct than jitAfterFrame=1: the mode transition at the
    // rig-load boundary that jitAfterFrame<=1 forces lands exactly when post-load NRPN parameter
    // messages are being processed, corrupting them (Global/Monitor Volume silently not taking
    // effect) -- jitAfterFrame=2 has no such transition near that window. Verified against
    // several rig streams, including one exercising stomp types that previously hit a since-fixed
    // JIT opcode gap during this same early window, with no errNotImplemented and audio matching
    // the interpreter reference.
    cfg.jitAfterFrame = useJit ? 2 : -1;

    KemperCore core(cfg);
    if (!core.boot()) {
        fprintf(stderr, "error: boot() failed\n");
        return 1;
    }

    RenderTiming timing;
    KemperCoreHooks hooks{};
    hooks.ctx = &timing;
    hooks.onRigLoaded = onRigLoadedCb;
    core.setHooks(hooks);

    core.loadRig(rigStream.data(), rigStream.size());

    // Build the whole render's input up front: silence until kWavStartFrame (matching this
    // project's own WAVSTART recipe), then the real input, then a silent tail for delay/reverb
    // decay. renderBlock()'s internal ESAI RX callback can advance its read position more than
    // once per call (it isn't 1:1 with the output frame count, especially during the very first
    // instructions after boot()), so `in` must have plenty of headroom -- a buffer sized to
    // exactly `n` (or worse, a pointer to a single stack variable, called n=1 at a time) is not
    // safe. One properly-sized array for the entire render sidesteps this entirely.
    const size_t totalFrames = kWavStartFrame + input.size() + kTailFrames;
    std::vector<int32_t> in(totalFrames, 0);
    for (size_t i = 0; i < input.size(); ++i)
        in[kWavStartFrame + i] = int32_t(input[i]) << 8;   // 16-bit -> 24-bit

    std::vector<int32_t> slotBuf(totalFrames * kNumSlots, 0);   // flat: frame*kNumSlots + slot
    core.setSlotCapture(slotBuf.data(), kNumSlots, totalFrames);

    std::vector<int32_t> outL(totalFrames), outR(totalFrames);
    timing.renderStart = std::chrono::steady_clock::now();
    core.renderBlock(in.data(), outL.data(), outR.data(), totalFrames);
    const auto renderEnd = std::chrono::steady_clock::now();
    const size_t frame = totalFrames;

    // Boot phase: renderStart -> rig-loaded. Amp phase: rig-loaded -> end of render. Whether
    // BOOT_PHASE itself runs under JIT depends on cfg.jitAfterFrame relative to how many frames
    // boot actually takes -- with the jitAfterFrame=2 default, JIT is active for nearly all of
    // it. A ratio < 1.0x means that phase cannot keep up with realtime.
    if (timing.rigLoaded) {
        const double bootWallSec = std::chrono::duration<double>(timing.rigLoadedAt - timing.renderStart).count();
        const double bootAudioSec = double(timing.rigLoadedFrame) / kSampleRate;
        const double bootRatio = (bootWallSec > 0) ? bootAudioSec / bootWallSec : 0;

        const size_t ampFrames = frame - timing.rigLoadedFrame;
        const double ampWallSec = std::chrono::duration<double>(renderEnd - timing.rigLoadedAt).count();
        const double ampAudioSec = double(ampFrames) / kSampleRate;
        const double ampRatio = (ampWallSec > 0) ? ampAudioSec / ampWallSec : 0;

        const double totalWallSec = std::chrono::duration<double>(renderEnd - timing.renderStart).count();
        const double totalAudioSec = double(frame) / kSampleRate;
        const double totalRatio = (totalWallSec > 0) ? totalAudioSec / totalWallSec : 0;

        fprintf(stderr, "BOOT_PHASE  frames=%zu wall=%.3fs audio=%.3fs ratio=%.4fx (%s)\n",
                timing.rigLoadedFrame, bootWallSec, bootAudioSec, bootRatio,
                !useJit ? "interpreter" :
                    (cfg.jitAfterFrame <= 1 ? "interpreter, pre-JIT" : "JIT-eligible from frame 2"));
        fprintf(stderr, "AMP_PHASE   frames=%zu wall=%.3fs audio=%.3fs ratio=%.2fx%s\n",
                ampFrames, ampWallSec, ampAudioSec, ampRatio,
                ampRatio < 1.0 ? "  *** BELOW REALTIME ***" : (ampRatio < 1.10 ? "  ** thin margin **" : ""));
        fprintf(stderr, "TOTAL       frames=%zu wall=%.3fs audio=%.3fs ratio=%.4fx\n",
                frame, totalWallSec, totalAudioSec, totalRatio);
    } else {
        fprintf(stderr, "warning: onRigLoaded never fired -- rig did not finish loading within "
                         "%zu frames; no boot/amp timing split available\n", frame);
    }

    if (core.isRigLoading()) {
        fprintf(stderr, "warning: rig was still loading after %zu frames (WAVSTART) -- output "
                         "will be mostly/entirely silent; this rig needs a longer WAVSTART\n",
                (size_t)kWavStartFrame);
    } else {
        fprintf(stderr, "rig finished loading at frame %zu\n", core.rigLoadedFrame());
    }
    fprintf(stderr, "rendered %zu frames (%s)\n", frame, useJit ? "JIT" : "interpreter");

    // The WAVSTART silence above is there so the engine has settled by the time real audio
    // starts -- it's an internal correctness margin, not something a listener needs in the
    // output file. Trim it off the front here; the written WAVs start right at the real input.
    const size_t writeStart = kWavStartFrame;

    // One WAV per slot, each independently peak-normalized to 90% of its own peak.
    for (uint32_t slot = 0; slot < kNumSlots; ++slot) {
        int32_t peak = 1;
        for (size_t f = writeStart; f < frame; ++f)
            peak = std::max(peak, std::abs(slotBuf[f * kNumSlots + slot]));
        const double gain = (32767.0 / double(peak)) * 0.9;

        std::vector<int16_t> out(frame - writeStart);
        for (size_t f = writeStart; f < frame; ++f) {
            const double v = double(slotBuf[f * kNumSlots + slot]) * gain;
            out[f - writeStart] = int16_t(std::max(-32768.0, std::min(32767.0, std::round(v))));
        }
        char name[32];
        snprintf(name, sizeof(name), "/slot%02u.wav", slot);
        writeWavMono16(outDir + name, out, kSampleRate);
    }

    fprintf(stderr, "wrote %u slot WAVs to %s\n", kNumSlots, outDir.c_str());
    return 0;
}
