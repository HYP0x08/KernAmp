// IrConvolver / WAV / LoadIr tests (no firmware). Checks against direct convolution, block-size independence, zero latency,
// WAV reading of every sample format, IR loading (resample, cut, level), and the cost of a long IR.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <vector>
#include "../IrConvolver.h"
#include "../Dsp24.h"
using namespace kernamp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static std::vector<double> direct(const std::vector<double>& x, const std::vector<double>& h) {
  std::vector<double> y(x.size(), 0.0);
  for (size_t n = 0; n < x.size(); ++n)
    for (size_t k = 0; k < h.size() && k <= n; ++k) y[n] += h[k] * x[n - k];
  return y;
}
static std::vector<double> noise(size_t n, unsigned seed) {
  std::mt19937 g(seed); std::uniform_real_distribution<double> d(-1, 1);
  std::vector<double> v(n); for (auto& x : v) x = d(g); return v;
}
static void put32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((v >> (8 * i)) & 255); }
static void put16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(v & 255); b.push_back(v >> 8); }
static std::string writeWav(const char* name, int tag, int ch, int rate, int bits, const std::vector<std::vector<double>>& d, bool ext = false) {
  std::vector<uint8_t> b, data;
  const size_t frames = d[0].size();
  for (size_t i = 0; i < frames; ++i) for (int c = 0; c < ch; ++c) {
    double v = d[(size_t)c][i];
    if (tag == 3 && bits == 32) { float f = (float)v; uint8_t t[4]; memcpy(t, &f, 4); data.insert(data.end(), t, t + 4); }
    else if (tag == 3) { uint8_t t[8]; memcpy(t, &v, 8); data.insert(data.end(), t, t + 8); }
    else if (bits == 16) put16(data, (uint16_t)(int16_t)std::lround(v * 32767));
    else if (bits == 24) { int32_t x = (int32_t)std::lround(v * 8388607); data.push_back(x & 255); data.push_back((x >> 8) & 255); data.push_back((x >> 16) & 255); }
    else if (bits == 8) data.push_back((uint8_t)std::lround(v * 127 + 128));
    else put32(data, (uint32_t)(int32_t)std::llround(v * 2147483647.0));
  }
  b.insert(b.end(), {'R','I','F','F'}); put32(b, 0); b.insert(b.end(), {'W','A','V','E'});
  b.insert(b.end(), {'L','I','S','T'}); put32(b, 4); b.insert(b.end(), {'a','b','c','d'});   // a chunk to skip
  b.insert(b.end(), {'f','m','t',' '}); put32(b, ext ? 40 : 16);
  put16(b, ext ? 0xFFFE : (uint16_t)tag); put16(b, (uint16_t)ch); put32(b, (uint32_t)rate); put32(b, (uint32_t)(rate * ch * bits / 8));
  put16(b, (uint16_t)(ch * bits / 8)); put16(b, (uint16_t)bits);
  if (ext) { put16(b, 22); put16(b, (uint16_t)bits); put32(b, 3); put16(b, (uint16_t)tag); for (int i = 0; i < 14; ++i) b.push_back(0); }
  b.insert(b.end(), {'d','a','t','a'}); put32(b, (uint32_t)data.size()); b.insert(b.end(), data.begin(), data.end());
  const std::string path = std::string("/tmp/") + name;
  std::ofstream(path, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size());
  return path;
}

int main() {
  // 1. against direct convolution: several IR lengths, several host block splits
  for (size_t len : {1u, 10u, 63u, 64u, 65u, 200u, 1000u, 5000u}) {
    const auto h = noise(len, 7 + (unsigned)len), x = noise(30000, 3);
    const auto ref = direct(x, h);
    for (int blk : {1, 7, 64, 100, 512, 4096}) {
      IrConvolver c({h});
      std::vector<double> y(x.size());
      for (size_t i = 0; i < x.size(); i += (size_t)blk) c.Process(0, &x[i], &y[i], (int)std::min<size_t>((size_t)blk, x.size() - i));
      double worst = 0; for (size_t i = 0; i < x.size(); ++i) worst = std::max(worst, std::fabs(y[i] - ref[i]));
      CHECK(worst < 1e-9, "len %zu block %d worst %.3g", len, blk, worst);
    }
  }
  // 2. zero latency: a delta IR returns the input at the same sample; a delayed delta returns it that much later
  {
    std::vector<double> h(300, 0.0); h[0] = 1; const auto x = noise(2000, 1);
    IrConvolver c({h}); std::vector<double> y(x.size()); c.Process(0, x.data(), y.data(), (int)x.size());
    double worst = 0; for (size_t i = 0; i < x.size(); ++i) worst = std::max(worst, std::fabs(y[i] - x[i]));
    CHECK(worst < 1e-12, "delta IR not transparent (%.3g)", worst);
    h[0] = 0; h[150] = 1; IrConvolver d({h}); d.Process(0, x.data(), y.data(), (int)x.size());
    worst = 0; for (size_t i = 150; i < x.size(); ++i) worst = std::max(worst, std::fabs(y[i] - x[i - 150]));
    CHECK(worst < 1e-12, "delayed delta (%.3g)", worst);
  }
  // 3. stereo: two filters, channels independent; mono filter used for both; Reset clears
  {
    const auto hl = noise(500, 11), hr = noise(300, 12), x = noise(5000, 5);
    IrConvolver c({hl, hr}); std::vector<double> yl(x.size()), yr(x.size());
    c.Process(0, x.data(), yl.data(), (int)x.size()); c.Process(1, x.data(), yr.data(), (int)x.size());
    const auto rl = direct(x, hl), rr = direct(x, hr);
    double w = 0; for (size_t i = 0; i < x.size(); ++i) w = std::max({w, std::fabs(yl[i] - rl[i]), std::fabs(yr[i] - rr[i])});
    CHECK(w < 1e-9, "stereo %.3g", w);
    c.Reset(); std::vector<double> z(300, 0.0), o(300);
    c.Process(0, z.data(), o.data(), 300);
    double m = 0; for (double v : o) m = std::max(m, std::fabs(v));
    CHECK(m == 0.0, "reset left a tail (%.3g)", m);
    IrConvolver mono({hl}); mono.Process(1, x.data(), yr.data(), (int)x.size());
    w = 0; for (size_t i = 0; i < x.size(); ++i) w = std::max(w, std::fabs(yr[i] - rl[i]));
    CHECK(w < 1e-9, "mono IR on channel 1 %.3g", w);
  }
  // 4. in place
  {
    const auto h = noise(400, 2); auto x = noise(3000, 4); const auto ref = direct(x, h);
    IrConvolver c({h}); c.Process(0, x.data(), x.data(), (int)x.size());
    double w = 0; for (size_t i = 0; i < x.size(); ++i) w = std::max(w, std::fabs(x[i] - ref[i]));
    CHECK(w < 1e-9, "in place %.3g", w);
  }
  // 5. WAV formats
  {
    std::vector<std::vector<double>> src(2, std::vector<double>(500));
    for (size_t i = 0; i < 500; ++i) { src[0][i] = 0.5 * std::sin(0.05 * (double)i); src[1][i] = -0.25 * std::cos(0.03 * (double)i); }
    struct F { int tag, bits; bool ext; double tol; } fm[] = {{1, 8, false, 0.02}, {1, 16, false, 1e-4}, {1, 24, false, 1e-6}, {1, 32, false, 1e-8}, {3, 32, false, 1e-7}, {3, 64, false, 1e-12}, {1, 24, true, 1e-6}, {3, 32, true, 1e-7}};
    int k = 0;
    for (auto f : fm) {
      const std::string p = writeWav(("ir_test_" + std::to_string(k++) + ".wav").c_str(), f.tag, 2, 48000, f.bits, src, f.ext);
      std::vector<std::vector<double>> got; WavInfo wi;
      const bool ok = ReadWav(p, got, wi);
      CHECK(ok && wi.channels == 2 && wi.sampleRate == 48000 && wi.frames == 500, "wav %d/%d ext %d: %s", f.tag, f.bits, (int)f.ext, wi.error.c_str());
      if (ok) { double w = 0; for (int c = 0; c < 2; ++c) for (size_t i = 0; i < 500; ++i) w = std::max(w, std::fabs(got[(size_t)c][i] - src[(size_t)c][i])); CHECK(w < f.tol, "wav %d/%d err %.3g", f.tag, f.bits, w); }
      const WavInfo hi = ReadWavInfo(p);
      CHECK(hi.ok && hi.frames == 500 && hi.channels == 2, "info %d/%d", f.tag, f.bits);
    }
    std::ofstream("/tmp/ir_test_bad.wav") << "not a wav file at all, really";
    CHECK(!ReadWavInfo("/tmp/ir_test_bad.wav").ok && !ReadWavInfo("/tmp/ir_test_missing.wav").ok, "bad files accepted");
  }
  // 6. LoadIr: level, cut, fade, resample (a 1 kHz sinusoid burst keeps its frequency / timing), channel limit
  {
    std::vector<std::vector<double>> src(1, noise(60000, 9));   // 1.25 s at 48 kHz
    const std::string p = writeWav("ir_test_load.wav", 1, 1, 48000, 32, src);
    IrData d; std::string err;
    CHECK(LoadIr(p, 48000, d, err), "load: %s", err.c_str());
    double e = 0; for (double v : d.taps[0]) e += v * v;
    CHECK(std::fabs(e - 1.0) < 1e-9 && d.taps[0].size() == 48000, "level %.6f size %zu", e, d.taps[0].size());
    CHECK(std::fabs(d.taps[0].back()) < 0.05 * std::fabs(d.taps[0][47000]) + 1e-3, "fade");
    // resample: a delta at 100 ms, 48k -> 44.1k lands at 100 ms (4410), energy normalised to 1
    std::vector<double> delta(9600, 0.0); delta[4800] = 1.0;
    const std::string pd = writeWav("ir_test_delta.wav", 1, 1, 48000, 32, {delta});
    IrData r; CHECK(LoadIr(pd, 44100, r, err), "resample load %s", err.c_str());
    size_t pk = 0; for (size_t i = 0; i < r.taps[0].size(); ++i) if (std::fabs(r.taps[0][i]) > std::fabs(r.taps[0][pk])) pk = i;
    CHECK(std::llabs((long long)pk - 4410) <= 1, "resampled peak at %zu, want 4410", pk);
    CHECK(r.taps[0].size() >= 8800 && r.taps[0].size() <= 8900, "resampled length %zu", r.taps[0].size());
    // silent
    std::vector<double> sil(1000, 0.0); const std::string ps = writeWav("ir_test_silent.wav", 1, 1, 48000, 16, {sil});
    CHECK(!LoadIr(ps, 48000, r, err) && !err.empty(), "silent IR accepted");
  }
  // 7. cost of a 1 s IR at 48 kHz, stereo, in real time terms
  {
    const auto h = noise(48000, 21), x = noise(48000, 22);
    IrConvolver c({h, h}); std::vector<double> y(x.size());
    const auto t0 = std::chrono::steady_clock::now();
    for (int rep = 0; rep < 2; ++rep) { c.Process(0, x.data(), y.data(), (int)x.size()); c.Process(1, x.data(), y.data(), (int)x.size()); }
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / 2;
    printf("1 s stereo through a 1 s IR: %.3f s of CPU per second of audio (%.1f %% of one core)\n", s, 100 * s);
    CHECK(s < 0.6, "too slow: %.3f", s);
  }
  printf(fails ? "ir_convolver_test: %d FAILED\n" : "ir_convolver_test: all passed\n", fails);

  // ---- switching cabinets mid-note: no step (ProcessIrBlock) ----
  {
    const double fs = 44100.0, f = 220.0, amp = 0.5;
    const double steady = 2 * M_PI * f / fs * amp;                       // the sine's own largest step
    const int fadeLen = (int)(fs * 0.020), N = 20000, swapAt = 7000;
    auto run = [&](bool crossfade, bool toNull, bool fromNull) {
      IrConvolver A({std::vector<double>{1.0}}), B({std::vector<double>{-0.8}});
      IrConvolver* from = fromNull ? nullptr : &A;
      IrConvolver* to = toNull ? nullptr : &B;
      std::vector<double> out(N), buf, scr;
      int pos = 0; bool fading = false;
      for (int n0 = 0; n0 < N; n0 += 100) {
        buf.resize(100); scr.resize(100);
        for (int s = 0; s < 100; ++s) buf[s] = amp * std::sin(2 * M_PI * f * (n0 + s) / fs);
        if (n0 < swapAt) ProcessIrBlock(nullptr, from, false, 0, buf.data(), scr.data(), 100, 0, fadeLen);
        else {
          if (n0 == swapAt) { fading = crossfade; pos = 0; }
          ProcessIrBlock(crossfade ? from : nullptr, to, fading, 0, buf.data(), scr.data(), 100, pos, fadeLen);
          if (fading) { pos += 100; if (pos >= fadeLen) fading = false; }
        }
        for (int s = 0; s < 100; ++s) out[n0 + s] = buf[s];
      }
      double mx = 0; for (int n = 1; n < N; ++n) mx = std::max(mx, std::fabs(out[n] - out[n - 1]));
      return mx;
    };
    const double smooth = run(true, false, false), hard = run(false, false, false);
    CHECK(smooth <= 1.05 * steady + 3e-4, "IR -> IR crossfade steps %.4f (steady %.4f)", smooth, steady);
    CHECK(hard > 10 * steady, "the instant switch must fail this test: %.4f (steady %.4f)", hard, steady);
    const double toK = run(true, true, false), fromK = run(true, false, true);   // to / from the Kemper cabinet (null = dry)
    CHECK(toK <= 1.05 * steady + 3e-4, "IR -> Kemper cabinet steps %.4f", toK);
    CHECK(fromK <= 1.05 * steady + 3e-4, "Kemper cabinet -> IR steps %.4f", fromK);
    // after the fade the output is the new filter alone
    IrConvolver A({std::vector<double>{1.0}}), B({std::vector<double>{-0.8}});
    std::vector<double> buf(100, 0.25), scr(100);
    ProcessIrBlock(&A, &B, true, 0, buf.data(), scr.data(), 100, fadeLen + 50, fadeLen);
    CHECK(std::fabs(buf[0] + 0.2) < 1e-12, "fade finished = the new filter only (%f)", buf[0]);
  }
  // ---- NaN / inf into the DSP word ----
  {
    const double nan = std::nan(""), inf = HUGE_VAL;
    CHECK(kernamp::ToDsp24(nan) == 0, "NaN must be silence");
    CHECK(kernamp::ToDsp24(inf) == 8388607 && kernamp::ToDsp24(-inf) == -8388608, "inf saturates");
    CHECK(kernamp::ToDsp24(0.5) == 4194304 && kernamp::ToDsp24(-1.0) == -8388608 && kernamp::ToDsp24(2.0) == 8388607, "normal values");
    CHECK(kernamp::ToDsp24(inf * 0.0) == 0, "inf * 0 is a NaN too");
  }

  return fails ? 1 : 0;
}
