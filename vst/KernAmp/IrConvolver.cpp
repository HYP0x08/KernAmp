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
struct IrConvolver::Impl {
  static constexpr int B = IrConvolver::kBlock, N = 2 * B, kRing = 2 * B;   // kRing: power of two >= 2B
  Fft fft{N};
  int P = 1;
  struct Filter { std::vector<double> head; std::vector<std::vector<cd>> H; };   // H[k-1] = FFT of partition k
  std::vector<Filter> filters;   // 1 or 2
  struct State {
    std::vector<double> ring = std::vector<double>(kRing, 0.0), tail = std::vector<double>(B, 0.0);
    std::vector<std::vector<cd>> fdl;   // the last P-1 input spectra, newest first via `fdlPos`
    int fdlPos = 0;
    uint64_t n = 0;                     // absolute sample counter
    int pos = 0;                        // sample inside the block
    std::vector<cd> frame = std::vector<cd>(N), acc = std::vector<cd>(N);
  };
  State st[2];

  void startBlock(State& s, const Filter& f) {
    // frame = the last 2B samples (blocks m-2, m-1)
    for (int j = 0; j < N; ++j) s.frame[(size_t)j] = cd(s.ring[(size_t)((s.n - (uint64_t)N + (uint64_t)j) & (uint64_t)(kRing - 1))], 0.0);
    if (P > 1) {
      fft.run(s.frame.data(), false);
      // real input: bins above N/2 are the conjugates of the ones below, so only bins 0..B are stored and multiplied
      // (half the work and memory); the full spectrum is rebuilt for the inverse transform
      s.fdlPos = (s.fdlPos + 1) % (P - 1);
      std::copy(s.frame.begin(), s.frame.begin() + (B + 1), s.fdl[(size_t)s.fdlPos].begin());
      std::fill(s.acc.begin(), s.acc.begin() + (B + 1), cd(0, 0));
      for (int k = 1; k < P; ++k) {   // X_{m-k} is k-1 slots behind the newest
        const cd* X = s.fdl[(size_t)(((s.fdlPos - (k - 1)) % (P - 1) + (P - 1)) % (P - 1))].data();
        const cd* H = f.H[(size_t)(k - 1)].data();
        cd* a = s.acc.data();
        for (int b = 0; b <= B; ++b) {   // explicit real arithmetic: std::complex's operator* checks for NaN and is slow
          const double hr = H[b].real(), hi = H[b].imag(), xr = X[b].real(), xi = X[b].imag();
          a[b] += cd(hr * xr - hi * xi, hr * xi + hi * xr);
        }
      }
      for (int b = 1; b < B; ++b) s.acc[(size_t)(N - b)] = std::conj(s.acc[(size_t)b]);
      fft.run(s.acc.data(), true);
      for (int j = 0; j < B; ++j) s.tail[(size_t)j] = s.acc[(size_t)(B + j)].real();
    }
  }
};

IrConvolver::IrConvolver(const std::vector<std::vector<double>>& ir) : mImpl(new Impl) {
  Impl& m = *mImpl;
  std::vector<std::vector<double>> taps = ir;
  if (taps.empty() || taps[0].empty()) taps = {{1.0}};
  if (taps.size() > 2) taps.resize(2);
  size_t len = 0;
  for (const auto& t : taps) len = std::max(len, t.size());
  m.P = (int)((len + Impl::B - 1) / Impl::B);
  if (m.P < 1) m.P = 1;
  mPartitions = m.P;
  for (const auto& t : taps) {
    Impl::Filter f;
    f.head.assign(Impl::B, 0.0);
    for (int i = 0; i < Impl::B && (size_t)i < t.size(); ++i) f.head[(size_t)i] = t[(size_t)i];
    for (int k = 1; k < m.P; ++k) {
      std::vector<cd> buf((size_t)Impl::N, cd(0, 0));
      for (int i = 0; i < Impl::B; ++i) {
        const size_t idx = (size_t)k * Impl::B + (size_t)i;
        if (idx < t.size()) buf[(size_t)i] = cd(t[idx], 0.0);
      }
      m.fft.run(buf.data(), false);
      buf.resize((size_t)Impl::B + 1);   // bins 0..B only (see startBlock)
      f.H.push_back(std::move(buf));
    }
    m.filters.push_back(std::move(f));
  }
  for (auto& s : m.st) s.fdl.assign((size_t)std::max(1, m.P - 1), std::vector<cd>((size_t)Impl::B + 1, cd(0, 0)));
}

IrConvolver::~IrConvolver() = default;

void IrConvolver::Reset() {
  Impl& m = *mImpl;
  for (auto& s : m.st) {
    std::fill(s.ring.begin(), s.ring.end(), 0.0);
    std::fill(s.tail.begin(), s.tail.end(), 0.0);
    for (auto& x : s.fdl) std::fill(x.begin(), x.end(), cd(0, 0));
    s.fdlPos = 0; s.n = 0; s.pos = 0;
  }
}

void IrConvolver::Process(int channel, const double* in, double* out, int n) {
  Impl& m = *mImpl;
  Impl::State& s = m.st[channel & 1];
  const Impl::Filter& f = m.filters[m.filters.size() > 1 ? (size_t)(channel & 1) : 0];
  for (int i = 0; i < n; ++i) {
    if (s.pos == 0) m.startBlock(s, f);
    const double x = in[i];
    s.ring[(size_t)(s.n & (uint64_t)(Impl::kRing - 1))] = x;
    double y = s.tail[(size_t)s.pos];
    for (int k = 0; k < Impl::B; ++k) y += f.head[(size_t)k] * s.ring[(size_t)((s.n - (uint64_t)k) & (uint64_t)(Impl::kRing - 1))];
    out[i] = y;
    ++s.n;
    if (++s.pos == Impl::B) s.pos = 0;
  }
}

}  // namespace kernamp
