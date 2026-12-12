// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
// IrConvolver / WAV reading: see IrConvolver.h.
#include "IrConvolver.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "HostRate.h"

namespace kernamp {

namespace {
using cd = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;

uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

struct WavFormat { int tag = 0, channels = 0, rate = 0, bits = 0; uint64_t dataPos = 0, dataBytes = 0; bool haveFmt = false, haveData = false; };

// Walks the chunks of an open file; fills `f`. Leaves the stream anywhere.
bool parseWavHeader(std::ifstream& in, WavFormat& f, uint64_t fileSize, std::string& err) {
  uint8_t hdr[12];
  if (!in.read((char*)hdr, 12) || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) { err = "not a WAV file"; return false; }
  uint64_t pos = 12;
  while (pos + 8 <= fileSize) {
    in.seekg((std::streamoff)pos);
    uint8_t ch[8];
    if (!in.read((char*)ch, 8)) break;
    uint64_t n = rd32(ch + 4);
    if (!memcmp(ch, "fmt ", 4) && n >= 16) {
      uint8_t b[40] = {0};
      in.read((char*)b, (std::streamsize)std::min<uint64_t>(n, sizeof b));
      f.tag = rd16(b); f.channels = rd16(b + 2); f.rate = (int)rd32(b + 4); f.bits = rd16(b + 14);
      if (f.tag == 0xFFFE && n >= 26) f.tag = rd16(b + 24);   // extensible: the sub-format's first two bytes
      f.haveFmt = true;
    } else if (!memcmp(ch, "data", 4)) {
      f.dataPos = pos + 8;
      // a streamed file may say 0 / 0xFFFFFFFF: take what is there
      f.dataBytes = (n == 0 || n == 0xFFFFFFFFu || f.dataPos + n > fileSize) ? fileSize - f.dataPos : n;
      f.haveData = true;
      if (f.haveFmt) return true;
    }
    pos += 8 + n + (n & 1);
  }
  if (!f.haveFmt || !f.haveData) { err = "no fmt / data chunk"; return false; }
  return true;
}

bool supported(const WavFormat& f, std::string& err) {
  const bool pcm = f.tag == 1 && (f.bits == 8 || f.bits == 16 || f.bits == 24 || f.bits == 32);
  const bool flt = f.tag == 3 && (f.bits == 32 || f.bits == 64);
  if (!pcm && !flt) { err = "unsupported WAV format"; return false; }
  if (f.channels < 1 || f.rate < 8000 || f.rate > 768000) { err = "unsupported channel count / rate"; return false; }
  return true;
}

// ---- FFT (radix 2, in place, forward unscaled; inverse scaled by 1/N) -----------------------------------------------
struct Fft {
  int n = 0;
  std::vector<cd> tw;
  std::vector<int> rev;
  explicit Fft(int size) : n(size), tw((size_t)size / 2), rev((size_t)size) {
    for (int k = 0; k < n / 2; ++k) tw[(size_t)k] = std::polar(1.0, -2.0 * kPi * k / n);
    int bits = 0;
    while ((1 << bits) < n) ++bits;
    for (int i = 0; i < n; ++i) {
      int r = 0;
      for (int b = 0; b < bits; ++b) if (i & (1 << b)) r |= 1 << (bits - 1 - b);
      rev[(size_t)i] = r;
    }
  }
  void run(cd* a, bool inverse) const {
    for (int i = 0; i < n; ++i) if (i < rev[(size_t)i]) std::swap(a[i], a[rev[(size_t)i]]);
    for (int len = 2; len <= n; len <<= 1) {
      const int half = len / 2, step = n / len;
      for (int i = 0; i < n; i += len)
        for (int j = 0; j < half; ++j) {
          cd w = tw[(size_t)(j * step)];
          if (inverse) w = std::conj(w);
          const cd u = a[i + j], v = a[i + j + half] * w;
          a[i + j] = u + v;
          a[i + j + half] = u - v;
        }
    }
    if (inverse) for (int i = 0; i < n; ++i) a[i] /= (double)n;
  }
};
}  // namespace

// ---- WAV -------------------------------------------------------------------------------------------------------------
WavInfo ReadWavInfo(const std::string& path) {
  WavInfo w;
  std::ifstream in(path, std::ios::binary);
  if (!in) { w.error = "cannot open"; return w; }
  in.seekg(0, std::ios::end);
  const uint64_t size = (uint64_t)in.tellg();
  in.seekg(0);
  WavFormat f;
  if (!parseWavHeader(in, f, size, w.error) || !supported(f, w.error)) return w;
  w.ok = true;
  w.channels = f.channels;
  w.sampleRate = f.rate;
  w.frames = f.dataBytes / (uint64_t)(f.channels * (f.bits / 8));
  return w;
}

bool ReadWav(const std::string& path, std::vector<std::vector<double>>& channels, WavInfo& info, uint64_t maxFrames) {
  info = WavInfo();
  std::ifstream in(path, std::ios::binary);
  if (!in) { info.error = "cannot open"; return false; }
  in.seekg(0, std::ios::end);
  const uint64_t size = (uint64_t)in.tellg();
  in.seekg(0);
  WavFormat f;
  if (!parseWavHeader(in, f, size, info.error) || !supported(f, info.error)) return false;
  const int bytes = f.bits / 8;
  uint64_t frames = f.dataBytes / (uint64_t)(f.channels * bytes);
  if (maxFrames && frames > maxFrames) frames = maxFrames;
  if (frames * (uint64_t)f.channels * (uint64_t)bytes > (256ull << 20)) { info.error = "file too large"; return false; }
  std::vector<uint8_t> raw((size_t)(frames * (uint64_t)f.channels * (uint64_t)bytes));
  in.seekg((std::streamoff)f.dataPos);
  if (!in.read((char*)raw.data(), (std::streamsize)raw.size())) { info.error = "short file"; return false; }
  channels.assign((size_t)f.channels, std::vector<double>((size_t)frames));
  const uint8_t* p = raw.data();
  for (uint64_t i = 0; i < frames; ++i)
    for (int c = 0; c < f.channels; ++c, p += bytes) {
      double v = 0;
      if (f.tag == 3) {
        if (bytes == 4) { float x; memcpy(&x, p, 4); v = x; } else { double x; memcpy(&x, p, 8); v = x; }
      } else if (bytes == 1) v = ((int)p[0] - 128) / 128.0;
      else if (bytes == 2) v = (int16_t)rd16(p) / 32768.0;
      else if (bytes == 3) { int32_t x = p[0] | (p[1] << 8) | (p[2] << 16); if (x & 0x800000) x -= 0x1000000; v = x / 8388608.0; }
      else v = (int32_t)rd32(p) / 2147483648.0;
      channels[(size_t)c][(size_t)i] = std::isfinite(v) ? v : 0.0;
    }
  info.ok = true;
  info.channels = f.channels;
  info.sampleRate = f.rate;
  info.frames = frames;
  return true;
}

// ---- IR loading ------------------------------------------------------------------------------------------------------
bool LoadIr(const std::string& path, double hostRate, IrData& out, std::string& error, double maxSeconds) {
  out = IrData();
  std::vector<std::vector<double>> ch;
  WavInfo info;
  if (!ReadWav(path, ch, info, 0)) { error = info.error; return false; }
  if (ch.empty() || ch[0].empty()) { error = "empty file"; return false; }
  if (ch.size() > 2) ch.resize(2);
  const double inRate = info.sampleRate;
  if (std::fabs(inRate - hostRate) > 0.5) {
    Resampler rs;
    std::vector<std::vector<double>> res(ch.size());
    bool ok = rs.Setup(inRate, hostRate, 1);
    for (size_t c = 0; c < ch.size() && ok; ++c) {
      rs.Reset();
      std::vector<double> in = ch[c];
      in.resize(in.size() + (size_t)rs.Taps() + 8, 0.0);   // flush the filter
      const double* ip[1] = {in.data()};
      std::vector<double> o[1];
      rs.Process(ip, (int)in.size(), o);
      const size_t drop = (size_t)std::llround(rs.DelayInputSamples() * hostRate / inRate);
      const size_t want = (size_t)std::llround((double)ch[c].size() * hostRate / inRate);
      if (o[0].size() > drop) res[c].assign(o[0].begin() + (std::ptrdiff_t)drop, o[0].begin() + (std::ptrdiff_t)std::min(o[0].size(), drop + want));
    }
    if (!ok) {   // a ratio the polyphase filter cannot do: linear interpolation (an IR is band-limited and short; good enough)
      for (size_t c = 0; c < ch.size(); ++c) {
        const size_t n = (size_t)std::llround((double)ch[c].size() * hostRate / inRate);
        res[c].resize(n);
        for (size_t i = 0; i < n; ++i) {
          const double t = (double)i * inRate / hostRate;
          const size_t i0 = (size_t)t;
          const double fr = t - (double)i0;
          const double a = ch[c][std::min(i0, ch[c].size() - 1)], b = ch[c][std::min(i0 + 1, ch[c].size() - 1)];
          res[c][i] = a + (b - a) * fr;
        }
      }
    }
    ch = std::move(res);
  }
  // length limit with a short raised-cosine fade over the last 20 ms (or a tenth of the IR)
  const size_t maxN = (size_t)std::max(1.0, maxSeconds * hostRate);
  for (auto& c : ch) {
    if (c.size() > maxN) c.resize(maxN);
    const size_t fade = std::min(c.size() / 10, (size_t)(0.02 * hostRate));
    for (size_t i = 0; i < fade; ++i) c[c.size() - 1 - i] *= 0.5 - 0.5 * std::cos(kPi * ((double)i + 0.5) / (double)fade);
  }
  // white-noise power gain 1 (of the louder channel)
  double e = 0;
  for (const auto& c : ch) { double s = 0; for (double v : c) s += v * v; e = std::max(e, s); }
  if (!(e > 1e-20)) { error = "silent IR"; return false; }
  const double g = 1.0 / std::sqrt(e);
  for (auto& c : ch) for (double& v : c) v *= g;
  out.taps = std::move(ch);
  out.rate = hostRate;
  const size_t sep = path.find_last_of("\\/");
  out.name = path.substr(sep == std::string::npos ? 0 : sep + 1);
  return true;
}

// ---- the convolver ---------------------------------------------------------------------------------------------------
/*  Two uniformly partitioned overlap-save stages (2026-12-11; it was one stage of 128-sample partitions over the whole IR,
    whose per-block multiply-accumulate grew with the IR length: a 1 s IR at 48 kHz was 375 partitions per 128 samples,
    ~9 % of a core for stereo):
    - taps [0, B): direct, per sample (no latency);
    - taps [B, kSplit): stage 1, partitions of B = 128, computed every 128 samples;
    - taps [kSplit, end): stage 2, partitions of kSplit = 2048, computed every 2048 samples. Its first partition starts at
      tap 2048, so the input it needs for the next 2048 outputs is all there at the block boundary: no added latency.
    Partition k of a stage with block size S covers taps [k*S, (k+1)*S) and uses the input spectrum of block m-k, as before.
    The same zero-latency output, the same test against direct convolution (ir_convolver_test). */
namespace {
struct Stage {
  int B = 0, N = 0, P = 1;      // block size, FFT size 2B, partitions incl. partition 0 (computed elsewhere)
  int k0 = 1;                   // first partition this stage computes
  std::unique_ptr<Fft> fft;
  struct Filt { std::vector<std::vector<double>> Hr, Hi; };   // [k - k0]: bins 0..B, real / imaginary
  std::vector<Filt> filters;
  struct Ch {
    std::vector<double> ring, tail;
    std::vector<std::vector<double>> fdlR, fdlI;   // the last P-1 input spectra, newest at fdlPos
    std::vector<double> accR, accI;
    std::vector<cd> frame, acc;
    int fdlPos = 0;
  };
  Ch ch[2];

  bool active() const { return P > k0; }

  // taps: per filter channel, the whole IR; this stage takes partitions k0 .. P-1 of block size b
  void init(int b, int firstPartition, int partitions, const std::vector<std::vector<double>>& taps) {
    B = b; N = 2 * b; k0 = firstPartition; P = partitions;
    if (!active()) return;
    fft.reset(new Fft(N));
    for (const auto& t : taps) {
      Filt f;
      for (int k = k0; k < P; ++k) {
        std::vector<cd> buf((size_t)N, cd(0, 0));
        for (int i = 0; i < B; ++i) {
          const size_t idx = (size_t)k * (size_t)B + (size_t)i;
          if (idx < t.size()) buf[(size_t)i] = cd(t[idx], 0.0);
        }
        fft->run(buf.data(), false);
        std::vector<double> hr((size_t)B + 1), hi((size_t)B + 1);
        for (int q = 0; q <= B; ++q) { hr[(size_t)q] = buf[(size_t)q].real(); hi[(size_t)q] = buf[(size_t)q].imag(); }
        f.Hr.push_back(std::move(hr));
        f.Hi.push_back(std::move(hi));
      }
      filters.push_back(std::move(f));
    }
    for (auto& c : ch) {
      c.ring.assign((size_t)N, 0.0);
      c.tail.assign((size_t)B, 0.0);
      c.fdlR.assign((size_t)(P - k0), std::vector<double>((size_t)B + 1, 0.0));
      c.fdlI.assign((size_t)(P - k0), std::vector<double>((size_t)B + 1, 0.0));
      c.accR.assign((size_t)B + 1, 0.0);
      c.accI.assign((size_t)B + 1, 0.0);
      c.frame.assign((size_t)N, cd(0, 0));
      c.acc.assign((size_t)N, cd(0, 0));
      c.fdlPos = 0;
    }
  }

  void reset() {
    for (auto& c : ch) {
      std::fill(c.ring.begin(), c.ring.end(), 0.0);
      std::fill(c.tail.begin(), c.tail.end(), 0.0);
      for (auto& x : c.fdlR) std::fill(x.begin(), x.end(), 0.0);
      for (auto& x : c.fdlI) std::fill(x.begin(), x.end(), 0.0);
      c.fdlPos = 0;
    }
  }

  // at a block boundary (n = absolute count of samples written so far): the contribution to the next B outputs
  void startBlock(Ch& c, const Filt& f, uint64_t n) {
    for (int j = 0; j < N; ++j) c.frame[(size_t)j] = cd(c.ring[(size_t)((n - (uint64_t)N + (uint64_t)j) & (uint64_t)(N - 1))], 0.0);
    fft->run(c.frame.data(), false);
    // real input: bins above N/2 are the conjugates of the ones below, so only bins 0..B are stored and multiplied; the
    // full spectrum is rebuilt for the inverse transform. The input spectrum of block m-1 is "partition 1 behind".
    const int D = P - k0;   // delay-line length: spectra of blocks m-1 .. m-(P-1)... only the ones partitions k0.. use
    c.fdlPos = (c.fdlPos + 1) % D;
    {
      double* xr = c.fdlR[(size_t)c.fdlPos].data();
      double* xi = c.fdlI[(size_t)c.fdlPos].data();
      for (int q = 0; q <= B; ++q) { xr[q] = c.frame[(size_t)q].real(); xi[q] = c.frame[(size_t)q].imag(); }
    }
    double* ar = c.accR.data();
    double* ai = c.accI.data();
    std::fill(ar, ar + (B + 1), 0.0);
    std::fill(ai, ai + (B + 1), 0.0);
    for (int k = k0; k < P; ++k) {   // X_{m-k}: the newest spectrum is X_{m-1}, so k-1 slots behind it
      const int back = k - 1 - (k0 - 1);   // slots behind the newest, counted within this stage's line
      const size_t slot = (size_t)(((c.fdlPos - back) % D + D) % D);
      const double* xr = c.fdlR[slot].data();
      const double* xi = c.fdlI[slot].data();
      const double* hr = f.Hr[(size_t)(k - k0)].data();
      const double* hi = f.Hi[(size_t)(k - k0)].data();
      for (int q = 0; q <= B; ++q) {
        ar[q] += hr[q] * xr[q] - hi[q] * xi[q];
        ai[q] += hr[q] * xi[q] + hi[q] * xr[q];
      }
    }
    for (int q = 0; q <= B; ++q) c.acc[(size_t)q] = cd(ar[q], ai[q]);
    for (int q = 1; q < B; ++q) c.acc[(size_t)(N - q)] = std::conj(c.acc[(size_t)q]);
    fft->run(c.acc.data(), true);
    for (int j = 0; j < B; ++j) c.tail[(size_t)j] = c.acc[(size_t)(B + j)].real();
  }
};
}  // namespace

struct IrConvolver::Impl {
  static constexpr int B = IrConvolver::kBlock, kRing = 2 * B, kSplit = 2048;
  std::vector<std::vector<double>> headRev;   // per filter: taps B-1 .. 0
  Stage s1, s2;
  struct State {
    std::vector<double> lin = std::vector<double>(2 * kRing, 0.0);   // the last samples twice over: one run of memory
    uint64_t n = 0;                                                    // absolute sample counter
  };
  State st[2];
};

IrConvolver::IrConvolver(const std::vector<std::vector<double>>& ir) : mImpl(new Impl) {
  Impl& m = *mImpl;
  std::vector<std::vector<double>> taps = ir;
  if (taps.empty() || taps[0].empty()) taps = {{1.0}};
  if (taps.size() > 2) taps.resize(2);
  size_t len = 0;
  for (const auto& t : taps) len = std::max(len, t.size());
  mPartitions = (int)((len + Impl::B - 1) / Impl::B);
  if (mPartitions < 1) mPartitions = 1;
  for (const auto& t : taps) {
    std::vector<double> h(Impl::B, 0.0);
    for (int i = 0; i < Impl::B && (size_t)i < t.size(); ++i) h[(size_t)(Impl::B - 1 - i)] = t[(size_t)i];
    m.headRev.push_back(std::move(h));
  }
  // stage 1: partitions 1 .. up to the split (taps below kSplit); stage 2: partitions of kSplit from 1 on (taps kSplit..)
  const int p1 = (int)std::min<size_t>((len + Impl::B - 1) / Impl::B, (size_t)(Impl::kSplit / Impl::B));
  m.s1.init(Impl::B, 1, std::max(1, p1), taps);
  if (len > (size_t)Impl::kSplit) m.s2.init(Impl::kSplit, 1, (int)((len + Impl::kSplit - 1) / Impl::kSplit), taps);
}

IrConvolver::~IrConvolver() = default;

void IrConvolver::Reset() {
  Impl& m = *mImpl;
  m.s1.reset();
  m.s2.reset();
  for (auto& s : m.st) { std::fill(s.lin.begin(), s.lin.end(), 0.0); s.n = 0; }
}

void IrConvolver::Process(int channel, const double* in, double* out, int n) {
  Impl& m = *mImpl;
  const int c = channel & 1;
  Impl::State& s = m.st[c];
  const size_t fi = m.headRev.size() > 1 ? (size_t)c : 0;
  const double* hr = m.headRev[fi].data();
  Stage::Ch& c1 = m.s1.ch[c];
  Stage::Ch& c2 = m.s2.ch[c];
  const bool st1 = m.s1.active(), st2 = m.s2.active();
  for (int i = 0; i < n; ++i) {
    if (st1 && (s.n % (uint64_t)Impl::B) == 0) m.s1.startBlock(c1, m.s1.filters[fi], s.n);
    // stage 2 of the right channel runs half a block later than the left one's, so the two big blocks never fall into the
    // same host buffer (the worst block, not the average, decides whether a small buffer keeps up)
    const uint64_t off2 = c ? (uint64_t)(Impl::kSplit / 2) : 0;
    const uint64_t pos2 = (s.n + (uint64_t)Impl::kSplit - off2) % (uint64_t)Impl::kSplit;
    if (st2 && pos2 == 0) m.s2.startBlock(c2, m.s2.filters[fi], s.n);
    const double x = in[i];
    if (st1) c1.ring[(size_t)(s.n & (uint64_t)(m.s1.N - 1))] = x;
    if (st2) c2.ring[(size_t)(s.n & (uint64_t)(m.s2.N - 1))] = x;
    // the direct part: the last B samples are one run of memory (written twice), the head reversed: a forward dot product
    // with four partial sums the compiler vectorizes
    const size_t w = (size_t)(s.n & (uint64_t)(Impl::kRing - 1));
    s.lin[w] = x;
    s.lin[w + Impl::kRing] = x;
    const double* xs = &s.lin[w + Impl::kRing - (Impl::B - 1)];
    double a0 = 0, a1 = 0, a2 = 0, a3 = 0;
    for (int k = 0; k < Impl::B; k += 4) {
      a0 += hr[k] * xs[k];
      a1 += hr[k + 1] * xs[k + 1];
      a2 += hr[k + 2] * xs[k + 2];
      a3 += hr[k + 3] * xs[k + 3];
    }
    double y = (a0 + a1) + (a2 + a3);
    if (st1) y += c1.tail[(size_t)(s.n % (uint64_t)Impl::B)];
    if (st2) y += c2.tail[(size_t)pos2];
    out[i] = y;
    ++s.n;
  }
}

}  // namespace kernamp
