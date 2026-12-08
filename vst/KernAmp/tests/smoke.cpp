// Standalone smoke test: drives the SAME kempercore engine the VST uses, against a
// caller-supplied DSP segment directory and rig stream (no embedded firmware/rig data --
// bring your own, same as the VST's "Load Firmware..."/"Load Rig..." buttons), feeding a
// guitar WAV, to confirm the linked engine produces the amp sound.
//
//   kernamp_smoke <segDir> <rig.stream> <input.wav> <output.wav>
//
// This is NOT part of the plugin -- it is a headless proxy for the "plug it into a DAW" test.

#include "KemperCore.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

// ---- minimal WAV I/O (16-bit PCM) ----

static bool readWav16(const char* path, std::vector<int16_t>& out, uint32_t& rate)
{
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  uint8_t hdr[44];
  if (fread(hdr, 1, 44, f) != 44) { fclose(f); return false; }
  rate = hdr[24] | (hdr[25] << 8) | (hdr[26] << 16) | (hdr[27] << 24);
  const uint16_t chans = hdr[22] | (hdr[23] << 8);
  // Find 'data' chunk (assume canonical layout; data size at offset 40).
  uint32_t dataBytes = hdr[40] | (hdr[41] << 8) | (hdr[42] << 16) | (hdr[43] << 24);
  std::vector<int16_t> raw(dataBytes / 2);
  size_t got = fread(raw.data(), 2, raw.size(), f);
  raw.resize(got);
  fclose(f);
  // Downmix to mono if needed.
  if (chans <= 1) { out = raw; return true; }
  out.resize(raw.size() / chans);
  for (size_t i = 0; i < out.size(); ++i) out[i] = raw[i * chans];
  return true;
}

static void writeWavStereo16(const char* path, const std::vector<int16_t>& l,
                             const std::vector<int16_t>& r, uint32_t rate)
{
  const uint32_t n = (uint32_t)std::min(l.size(), r.size());
  const uint32_t dataBytes = n * 2 * 2;
  FILE* f = fopen(path, "wb");
  auto w32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
  auto w16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
  fwrite("RIFF", 1, 4, f); w32(36 + dataBytes); fwrite("WAVE", 1, 4, f);
  fwrite("fmt ", 1, 4, f); w32(16); w16(1); w16(2); w32(rate);
  w32(rate * 4); w16(4); w16(16);
  fwrite("data", 1, 4, f); w32(dataBytes);
  for (uint32_t i = 0; i < n; ++i) { w16((uint16_t)l[i]); w16((uint16_t)r[i]); }
  fclose(f);
}

static inline void EncSingle(uint8_t out[8], int id, int value)
{
  out[0] = 0xF4; out[1] = 0x0B; out[2] = 0x00;
  out[3] = (uint8_t)((id >> 7) & 0x7F); out[4] = (uint8_t)(id & 0x7F);
  out[5] = (uint8_t)((value >> 7) & 0x7F); out[6] = (uint8_t)(value & 0x7F); out[7] = 0xF7;
}

static bool readWholeFile(const char* path, std::vector<uint8_t>& out)
{
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !out.empty();
}

int main(int argc, char** argv)
{
  if (argc < 5) {
    printf("usage: kernamp_smoke <segDir> <rig.stream> <input.wav> <output.wav>\n");
    return 2;
  }
  const char* segDir = argv[1];
  const char* rigStreamPath = argv[2];
  const char* inPath = argv[3];
  const char* outPath = argv[4];

  std::vector<uint8_t> rigBytes;
  if (!readWholeFile(rigStreamPath, rigBytes)) { printf("cannot read %s\n", rigStreamPath); return 1; }

  std::vector<int16_t> in16;
  uint32_t rate = 0;
  if (!readWav16(inPath, in16, rate)) { printf("cannot read %s\n", inPath); return 1; }
  printf("input: %zu samples @ %u Hz\n", in16.size(), rate);

  // Config identical to the VST's WarmCore.
  KemperCoreConfig cfg;
  cfg.segDir = segDir;
  cfg.spinSkip = {0x893};             // firmware 14.2.1 idle loop (806 used 0x89f -- do not mix)
  // Same as KernAmp.cpp's WarmCore:
  // JIT from frame 8000, not 2 (2026-11-18): around frame 2800-4600 the firmware's boot-time linker
  // patches code in the shared RAM through X writes, which the JIT does not track, so code it compiled
  // before the patch ran stale and every rig came out ~1.1 dB off the interpreter. From frame 8000 the
  // linker is done and the JIT compiles the patched code (output bit-identical to the interpreter on
  // the Crunch rigs). Do not go back to <= 1: that switches modes right as post-load NRPNs are processed.
  cfg.jitAfterFrame = 8000;
  cfg.aguBitreverse = true;
  cfg.instrPerFrame = 44000;
  cfg.msgGap = 200;
  cfg.msgGapSmall = 40;

  KemperCore core(cfg);
  if (!core.boot()) { printf("boot() failed -- check segDir: %s\n", segDir); return 1; }

  const size_t CHUNK = 2048;
  std::vector<int32_t> zin(CHUNK, 0), ol(CHUNK), orr(CHUNK);
  auto runSilent = [&](size_t frames) {
    size_t d = 0; while (d < frames) { size_t c = std::min(CHUNK, frames - d);
      core.renderBlock(zin.data(), ol.data(), orr.data(), c); d += c; }
  };

  runSilent(12000);
  core.loadRig(rigBytes.data(), rigBytes.size());
  size_t guard = 0;
  while (core.isRigLoading() && guard < 600000) {
    core.renderBlock(zin.data(), ol.data(), orr.data(), CHUNK); guard += CHUNK;
  }
  // Let the load transient die out before the guitar enters, otherwise a load-transient drone
  // dominates -- the guitar must enter an already-settled engine.
  runSilent(18000);
  printf("rig loaded at frame %zu (loading took ~%zu frames), settled to frame %zu\n",
         core.rigLoadedFrame(), guard, core.frameCount());

  // Feed the guitar.
  const size_t N = in16.size();
  std::vector<int32_t> din(N), doutL(N), doutR(N);
  for (size_t i = 0; i < N; ++i) din[i] = (int32_t)in16[i] << 8;  // 16 -> 24 bit
  size_t done = 0;
  while (done < N) {
    size_t c = std::min(CHUNK, N - done);
    core.renderBlock(&din[done], &doutL[done], &doutR[done], c);
    done += c;
  }

  // Metrics: RMS of L, and best ENVELOPE correlation vs input (a distorted amp's raw waveform
  // correlates poorly with the clean input; the envelope is what "tracks the guitar" means).
  double sumsq = 0; for (size_t i = 0; i < N; ++i) sumsq += (double)doutL[i] * doutL[i];
  const double rms = std::sqrt(sumsq / N);

  auto envelope = [&](auto getSample) {
    const int win = 441;               // ~10 ms moving average of |sample|
    std::vector<double> e(N, 0.0);
    double acc = 0;
    for (size_t i = 0; i < N; ++i) {
      acc += std::fabs((double)getSample(i));
      if (i >= (size_t)win) acc -= std::fabs((double)getSample(i - win));
      e[i] = acc / win;
    }
    return e;
  };
  std::vector<double> envIn = envelope([&](size_t i){ return din[i]; });
  std::vector<double> envOut = envelope([&](size_t i){ return doutL[i]; });

  double bestCorr = 0;
  for (int lag = 0; lag <= 4000; lag += 25) {
    double sx = 0, sy = 0, sxy = 0, sxx = 0, syy = 0; size_t m = 0;
    for (size_t i = 0; i + lag < N; i += 8) {
      double x = envIn[i], y = envOut[i + lag];
      sx += x; sy += y; sxy += x * y; sxx += x * x; syy += y * y; ++m;
    }
    double num = m * sxy - sx * sy;
    double den = std::sqrt((m * sxx - sx * sx) * (m * syy - sy * sy));
    if (den > 0) { double c = num / den; if (c > bestCorr) bestCorr = c; }
  }
  printf("slot0 RMS = %.1f (24-bit)   envelope corr(input) = %.3f\n", rms, bestCorr);
  printf("verdict: %s\n", (rms > 10000.0 && bestCorr > 0.3) ? "PASS (amp tracks guitar)"
                                                            : "CHECK (low signal or correlation)");
  // Windowed RMS: does output dynamics follow input dynamics?
  const int W = 8;
  printf("window:   ");
  for (int w = 0; w < W; ++w) {
    size_t a = N * w / W, b = N * (w + 1) / W; double si = 0, so = 0;
    for (size_t i = a; i < b; ++i) { si += (double)din[i] * din[i]; so += (double)doutL[i] * doutL[i]; }
    printf(" in=%6.0f out=%7.0f |", std::sqrt(si / (b - a)), std::sqrt(so / (b - a)));
    if (w == 3) printf("\n          ");
  }
  printf("\n");

  // Live-param test: prove sendSysEx changes the sound mid-stream (the knob path the VST uses).
  {
    const size_t C = std::min<size_t>(20000, N);
    std::vector<int32_t> pl(C), pr(C);
    core.renderBlock(din.data(), pl.data(), pr.data(), C);
    double before = 0; for (size_t i = 0; i < C; ++i) before += (double)pl[i] * pl[i];
    before = std::sqrt(before / C);

    uint8_t msg[8]; EncSingle(msg, 513, 0);   // RigVol = 0 -> exact silence
    core.sendSysEx(msg, 8);
    std::vector<int32_t> z(2048, 0), zl(2048), zr(2048);
    for (int k = 0; k < 3; ++k) core.renderBlock(z.data(), zl.data(), zr.data(), 2048);

    core.renderBlock(din.data(), pl.data(), pr.data(), C);
    double after = 0; for (size_t i = 0; i < C; ++i) after += (double)pl[i] * pl[i];
    after = std::sqrt(after / C);

    printf("live-param test: RigVol 100%%->0  RMS %.0f -> %.0f  %s\n", before, after,
           (after < before * 0.1) ? "PASS (live NRPN changed the sound)" : "CHECK");
  }

  // Write a listenable stereo WAV with makeup gain (matches the VST's +26 dB).
  const double makeup = 20.0;
  std::vector<int16_t> l16(N), r16(N);
  auto to16 = [&](int32_t v) {
    double s = (double)v / 8388608.0 * makeup * 32768.0;
    if (s > 32767) s = 32767; if (s < -32768) s = -32768; return (int16_t)s;
  };
  for (size_t i = 0; i < N; ++i) { l16[i] = to16(doutL[i]); r16[i] = to16(doutR[i]); }
  writeWavStereo16(outPath, l16, r16, 44100);
  printf("wrote %s\n", outPath);
  return 0;
}
