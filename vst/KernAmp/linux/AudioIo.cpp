// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "AudioIo.h"

#include <alsa/asoundlib.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <systemd/sd-bus.h>

#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <memory>
#include <vector>

namespace kernamp {

namespace {
using clk = std::chrono::steady_clock;
constexpr int kMaxBlock = 1024;

std::string Trim(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\r\n");
  return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::vector<int> CoreCapacities() {
  std::vector<int> v;
  for (int c = 0;; ++c) {
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(c) + "/cpu_capacity");
    int cap = 0;
    if (!(f >> cap)) break;
    v.push_back(cap);
  }
  return v;
}

// cores with at least `share` of the fastest one's capacity; false = unknown machine (all equal, or not reported)
bool CoreMask(double share, cpu_set_t& set) {
  const std::vector<int> cap = CoreCapacities();
  if (cap.empty()) return false;
  const int top = *std::max_element(cap.begin(), cap.end());
  CPU_ZERO(&set);
  for (size_t c = 0; c < cap.size(); ++c)
    if (cap[c] >= share * top) CPU_SET(c, &set);
  return CPU_COUNT(&set) > 0;
}

int FirstCpu(const cpu_set_t& set) {
  int c = 0;
  while (c < CPU_SETSIZE && !CPU_ISSET(c, &set)) ++c;
  return c;
}

double ConversionMs(double rate) { return rate == 44100.0 ? 0.0 : 2.3; }

constexpr double kClockShare = 0.54;   // ClockFloor while the engine plays

// A real-time thread that does not sleep for 200 ms is killed by the kernel, and the app with it (RLIMIT_RTTIME, which
// rtkit demands). At the soft limit there is a signal first: fall back to normal scheduling there -- dropouts, but the app
// lives -- and let the manager thread make it real-time again (RestoreRealtime).
// 2026-12-28: more than half of the starts on the phone's own output ended in that kill, right when the engine got ready.
// The core had gone down to its lowest clock (595 MHz) while there was nothing to play, a block then took 6.5 ms of its
// 5.3, so the thread never slept -- and the clock did not move while it ran on as a real-time thread; as a normal one it
// went up within 10 ms. ClockFloor avoids that start, this is for when it is not permitted or something else stalls. Four traps:
//  - PipeWire's module-rt sets both limits to 200 ms: no signal. Hence LimitRealtime() from its thread, after that.
//  - rtkit sets SCHED_RESET_ON_FORK, which only a privileged process may clear: plain SCHED_OTHER fails with EPERM.
//  - the kernel moves the soft limit up by 1 s with each signal, beyond the hard one: set it again every time.
//  - the kernel's count only goes back to 0 when the thread sleeps and wakes up *as a real-time thread*. Made real-time
//    again in the middle of a block it was over the limit at the next tick (seen: down again at once, every second, and
//    each time a bit closer to the hard limit). So the soft limit makes room, and the thread takes a short nap (Nap).
std::atomic<pid_t> g_demoted{0};
std::atomic<bool> g_nap{false};

void LimitRealtime(rlim_t soft = 100000) {
  rlimit rl{};
  if (prlimit(0, RLIMIT_RTTIME, nullptr, &rl) != 0) return;
  rl.rlim_max = std::min<rlim_t>(rl.rlim_max, 200000);   // rtkit's maximum
  rl.rlim_cur = std::min(rl.rlim_max, soft);
  prlimit(0, RLIMIT_RTTIME, &rl, nullptr);
}

void OnXcpu(int) {
  const int e = errno;
  const pid_t tid = (pid_t)syscall(SYS_gettid);
  sched_param sp{};
  syscall(SYS_sched_setscheduler, tid, SCHED_OTHER | SCHED_RESET_ON_FORK, &sp);
  LimitRealtime();
  g_demoted = tid;
  errno = e;
}

void GuardRealtime() {
  signal(SIGXCPU, OnXcpu);
  LimitRealtime();
}

// audio thread, at the start of a block
void Nap() {
  if (!g_nap.load(std::memory_order_relaxed)) return;
  g_nap = false;
  const timespec t{0, 100000};
  nanosleep(&t, nullptr);
  LimitRealtime();
}

bool Realtime(pid_t tid, std::string* how) {
  sched_param sp{};
  sp.sched_priority = 70;
  if (sched_setscheduler(tid, SCHED_FIFO | SCHED_RESET_ON_FORK, &sp) == 0) {
    if (how) *how = "SCHED_FIFO 70";
    return true;
  }
  sd_bus* bus = nullptr;
  int prio = 20;
  sd_bus_error err = SD_BUS_ERROR_NULL;
  bool ok = false;
  if (sd_bus_open_system(&bus) >= 0) {
    static const char *dst = "org.freedesktop.RealtimeKit1", *obj = "/org/freedesktop/RealtimeKit1";
    int32_t maxPrio = 0;
    if (sd_bus_get_property_trivial(bus, dst, obj, dst, "MaxRealtimePriority", nullptr, 'i', &maxPrio) >= 0 && maxPrio > 0) prio = maxPrio;
    ok = sd_bus_call_method(bus, dst, obj, dst, "MakeThreadRealtime", &err, nullptr, "tu", (uint64_t)tid, (uint32_t)prio) >= 0;
  }
  if (how) *how = ok ? "rtkit " + std::to_string(prio) : std::string("not real-time: ") + (err.message ? err.message : "no rtkit");
  sd_bus_error_free(&err);
  sd_bus_flush_close_unref(bus);
  return ok;
}

// Manager thread, every 250 ms: an audio thread that OnXcpu took down goes back up after about a second.
void RestoreRealtime() {
  static int waited = 0;
  if (!g_demoted) { waited = 0; return; }
  if (++waited < 4) return;
  waited = 0;
  std::string how;
  LimitRealtime(180000);
  if (Realtime(g_demoted.exchange(0), &how)) g_nap = true;
  else LimitRealtime();
  fprintf(stderr, "kernamp: the audio thread was busy for 100 ms without a pause; now %s again\n", how.c_str());
}
}  // namespace

// ---- configuration ----------------------------------------------------------------------------------------

AudioConfig AudioConfig::Load(const std::string& path) {
  AudioConfig c;
  std::ifstream f(path);
  for (std::string line; std::getline(f, line);) {
    line = Trim(line.substr(0, line.find('#')));
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
    const int n = atoi(v.c_str());
    if (k == "device") c.device = v;
    else if (k == "rate" && n >= 22050) c.rate = n;
    else if (k == "period" && n >= 16 && n <= kMaxBlock) c.period = n;
    else if (k == "periods" && n >= 2 && n <= 16) c.periods = n;
    else if (k == "input" && n >= 1) c.input = n;
    else if (k == "return" && n >= 1) c.ret = n;
    else if (k == "speaker" && n >= 32 && n <= kMaxBlock) c.speaker = n;
    else fprintf(stderr, "kernamp: %s: ignored \"%s\"\n", path.c_str(), line.c_str());
  }
  return c;
}

bool AudioConfig::Save(const std::string& path) const {
  std::vector<std::pair<std::string, std::string>> want = {{"device", device}, {"rate", std::to_string(rate)}, {"period", std::to_string(period)},
    {"periods", std::to_string(periods)}, {"input", std::to_string(input)}, {"return", std::to_string(ret)}, {"speaker", std::to_string(speaker)}};
  std::string out;
  {
    std::ifstream f(path);
    for (std::string line; std::getline(f, line);) {
      const size_t hash = line.find('#'), eq = line.find('=');
      const std::string k = eq < hash ? Trim(line.substr(0, eq)) : std::string();
      const auto it = std::find_if(want.begin(), want.end(), [&](const auto& w) { return w.first == k; });
      if (it != want.end()) {
        line = k + " = " + it->second + (hash == std::string::npos ? "" : "   " + line.substr(hash));
        want.erase(it);
      }
      out += line + "\n";
    }
  }
  for (const auto& w : want) out += w.first + " = " + w.second + "\n";
  const std::string tmp = path + ".new";
  { std::ofstream f(tmp); f << out; if (!f.flush()) return false; }
  return rename(tmp.c_str(), path.c_str()) == 0;
}

// ---- scheduling -------------------------------------------------------------------------------------------

void UseBigCores() {
  cpu_set_t set;
  if (CoreMask(0.5, set)) sched_setaffinity(0, sizeof set, &set);
}

bool MakeThreadRealtime(std::string* how) {
  // the fastest core(s); KERNAMP_RT_CPUS=<list, e.g. 3,4> overrides (measurements)
  cpu_set_t set;
  if (const char* e = getenv("KERNAMP_RT_CPUS")) {
    CPU_ZERO(&set);
    for (const char* p = e; *p;) {
      CPU_SET(strtol(p, const_cast<char**>(&p), 10), &set);
      if (*p) ++p;
    }
    sched_setaffinity(0, sizeof set, &set);
  } else if (CoreMask(0.95, set)) {
    sched_setaffinity(0, sizeof set, &set);
  }

  GuardRealtime();
  return Realtime((pid_t)syscall(SYS_gettid), how);
}

// The governor (schedutil) sees a core that is idle most of the time and clocks it down until the audio thread fills
// about 80 % of each period: no margin left, single blocks over 100 %. Measured on a Cortex-X3 (2026-12-28), 64 frames,
// real-time pacing: median 70 %, worst 107-213 % at ~1.1 GHz; with the core's minimum clock at 1.59 GHz median 44 %,
// worst 59 %. uclamp.min on the thread is no substitute: it only counts while the thread is awake, so the clock swings
// with every block and the worst ones get slower. Writing the minimum needs the permission from kernamp-tmpfiles.conf;
// without it everything still works, with less margin. The old value is kept in $XDG_RUNTIME_DIR for a run that crashed.
namespace {
std::string ClockNote() {
  const char* dir = getenv("XDG_RUNTIME_DIR");
  return std::string(dir ? dir : "/tmp") + "/kernamp.clock";
}
bool WriteLong(const std::string& path, long v) {
  std::ofstream f(path);
  f << v << std::flush;
  return f.good();
}
long ReadLong(const std::string& path) {
  std::ifstream f(path);
  long v = 0;
  return f >> v ? v : 0;
}
}  // namespace

void ClockFloor::RestoreStale() {
  std::ifstream f(ClockNote());
  std::string path;
  long old = 0;
  if (f >> path >> old && old > 0) WriteLong(path, old);
  unlink(ClockNote().c_str());
}

ClockFloor::ClockFloor(double share, int cpu) {
  if (cpu < 0) {
    cpu_set_t set;
    if (sched_getaffinity(0, sizeof set, &set) != 0) return;
    cpu = FirstCpu(set);
  }
  const std::string dir = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/";
  const long top = ReadLong(dir + "cpuinfo_max_freq"), old = ReadLong(dir + "scaling_min_freq"), want = (long)(share * (double)top);
  if (top <= 0 || old <= 0 || old >= want || access((dir + "scaling_min_freq").c_str(), W_OK) != 0) return;
  { std::ofstream(ClockNote()) << dir << "scaling_min_freq " << old << "\n"; }
  if (!WriteLong(dir + "scaling_min_freq", want)) return;
  m_path = dir + "scaling_min_freq";
  m_old = old;
}

ClockFloor::~ClockFloor() {
  if (m_path.empty()) return;
  WriteLong(m_path, m_old);
  unlink(ClockNote().c_str());
}

StayAwake::StayAwake() {
  sd_bus* bus = nullptr;
  sd_bus_message* r = nullptr;
  sd_bus_error err = SD_BUS_ERROR_NULL;
  int fd = -1;
  if (sd_bus_open_system(&bus) >= 0 &&
      sd_bus_call_method(bus, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Inhibit", &err, &r,
                         "ssss", "idle:sleep", "KernAmp", "Playing live", "block") >= 0 &&
      sd_bus_message_read(r, "h", &fd) >= 0)
    m_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);   // the message owns its copy
  if (m_fd < 0) fprintf(stderr, "kernamp: cannot keep the system awake: %s\n", err.message ? err.message : "no logind");
  sd_bus_message_unref(r);
  sd_bus_error_free(&err);
  sd_bus_flush_close_unref(bus);
}

StayAwake::~StayAwake() {
  if (m_fd >= 0) close(m_fd);
}

// ---- PipeWire playback -------------------------------------------------------------------------------------

struct AudioIo::Pw {
  AudioIo& io;
  pw_thread_loop* loop = nullptr;
  pw_stream* stream = nullptr;
  pw_stream_events ev{};
  bool pinned = false;
  std::atomic<int> lastBlock{0};
  std::atomic<double> outMs{0.0};
  uint64_t lastTicks = 0;   // audio thread
  int lastN = 0;
  std::vector<double> zero, l, r;
  static constexpr int kRate = 48000;

  explicit Pw(AudioIo& a) : io(a), zero(kMaxBlock, 0.0), l(kMaxBlock), r(kMaxBlock) {}

  static void OnProcess(void* user) {
    Pw& p = *(Pw*)user;
    if (!p.pinned) {   // PipeWire made the thread real-time already; it still may sit on a slow core
      p.pinned = true;
      cpu_set_t set;
      if (CoreMask(0.95, set)) sched_setaffinity(0, sizeof set, &set);
      GuardRealtime();
    }
    // A cycle this stream was not ready for is a gap, and nothing else says so: the graph's clock went on by more than
    // the block played last. Not reliable at 64 frames (2026-12-28, the phone's speaker: PipeWire's own error count rose by
    // about 100 a second there and this saw none), which is one reason why the settings page starts at 128.
    pw_time now{};
    if (pw_stream_get_time_n(p.stream, &now, sizeof now) == 0 && now.rate.denom) {
      const uint64_t t = now.ticks * now.rate.num * kRate / now.rate.denom;
      if (p.lastTicks && t > p.lastTicks + (uint64_t)p.lastN * 3 / 2) {
        p.io.m_xruns.fetch_add(1, std::memory_order_relaxed);
        if (p.io.m_test.Playing()) p.io.m_test.Dropout();
      }
      p.lastTicks = t;
      // The way to the device: this block plus what the sink keeps queued. Compared with the kernel's own figure on the
      // phone's speaker (2026-12-28, 256 frames): 736 frames here; the driver's delay said about 672 right after a write
      // (its position moves in steps of 480).
      if (now.delay > 0) p.outMs.store(1000.0 * (double)now.delay * now.rate.num / now.rate.denom, std::memory_order_relaxed);
    }
    pw_buffer* b = pw_stream_dequeue_buffer(p.stream);
    if (!b) return;
    spa_data& d = b->buffer->datas[0];
    auto* out = (float*)d.data;
    if (out) {
      int n = (int)(d.maxsize / (2 * sizeof(float)));
      if (b->requested) n = std::min(n, (int)b->requested);
      p.lastBlock.store(n, std::memory_order_relaxed);
      p.lastN = n;
      for (int done = 0; done < n;) {
        const int k = std::min(n - done, kMaxBlock);
        double *in[2] = {p.zero.data(), p.zero.data()}, *o[2] = {p.l.data(), p.r.data()};
        p.io.Render(in, o, k, kRate);
        for (int i = 0; i < k; ++i) {
          out[2 * (done + i)] = (float)std::clamp(o[0][i], -1.0, 1.0);
          out[2 * (done + i) + 1] = (float)std::clamp(o[1][i], -1.0, 1.0);
        }
        done += k;
      }
      d.chunk->offset = 0;
      d.chunk->stride = 2 * sizeof(float);
      d.chunk->size = (uint32_t)(n * 2 * (int)sizeof(float));
    }
    pw_stream_queue_buffer(p.stream, b);
  }

  bool Start() {
    loop = pw_thread_loop_new("kernamp-pw", nullptr);
    if (!loop) return false;
    ev.version = PW_VERSION_STREAM_EVENTS;
    ev.process = OnProcess;
    pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Production",
                                             PW_KEY_APP_NAME, "KernAmp", PW_KEY_NODE_NAME, "KernAmp", PW_KEY_NODE_LATENCY, (std::to_string(io.m_cfg.speaker) + "/" + std::to_string(kRate)).c_str(), nullptr);
    pw_thread_loop_lock(loop);
    stream = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "KernAmp", props, &ev, this);
    uint8_t buf[1024];
    spa_pod_builder pb = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32;
    info.rate = kRate;
    info.channels = 2;
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    const spa_pod* params[1] = {spa_format_audio_raw_build(&pb, SPA_PARAM_EnumFormat, &info)};
    const bool ok = stream && pw_stream_connect(stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                                                (pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS),
                                                params, 1) >= 0;
    pw_thread_loop_unlock(loop);
    return ok && pw_thread_loop_start(loop) >= 0;
  }

  ~Pw() {
    if (loop) pw_thread_loop_stop(loop);
    if (stream) pw_stream_destroy(stream);
    if (loop) pw_thread_loop_destroy(loop);
  }
};

// ---- ALSA, full duplex ------------------------------------------------------------------------------------

namespace {

struct Pcm {
  snd_pcm_t* h = nullptr;
  unsigned rate = 0, channels = 0;
  snd_pcm_uframes_t period = 0, buffer = 0;
  snd_pcm_format_t fmt = SND_PCM_FORMAT_UNKNOWN;
  std::vector<uint8_t> buf;
  ~Pcm() { if (h) snd_pcm_close(h); }

  int Bytes() const { return snd_pcm_format_physical_width(fmt) / 8; }

  // Asked for both directions before either is set up: setting one to a rate the other cannot do can tie the device to
  // that rate until it is closed (seen with snd-aloop), and then no fallback rate works.
  bool Can(unsigned wantRate) const {
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    return snd_pcm_hw_params_any(h, hw) >= 0 && snd_pcm_hw_params_test_rate(h, hw, wantRate, 0) == 0;
  }

  int Configure(unsigned wantRate, snd_pcm_uframes_t wantPeriod, unsigned periods, unsigned minChannels) {
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    int e = snd_pcm_hw_params_any(h, hw);
    if (e < 0) return e;
    if ((e = snd_pcm_hw_params_set_access(h, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) return e;
    e = -EINVAL;
    for (snd_pcm_format_t f : {SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S16_LE})
      if (snd_pcm_hw_params_test_format(h, hw, f) == 0) { fmt = f; e = snd_pcm_hw_params_set_format(h, hw, f); break; }
    if (e < 0) return e;
    if ((e = snd_pcm_hw_params_set_rate_resample(h, hw, 0)) < 0) return e;
    if ((e = snd_pcm_hw_params_set_rate(h, hw, wantRate, 0)) < 0) return e;
    channels = minChannels;
    if ((e = snd_pcm_hw_params_set_channels_near(h, hw, &channels)) < 0) return e;
    period = wantPeriod;
    if ((e = snd_pcm_hw_params_set_period_size_near(h, hw, &period, nullptr)) < 0) return e;
    buffer = period * periods;
    if ((e = snd_pcm_hw_params_set_buffer_size_near(h, hw, &buffer)) < 0) return e;
    if ((e = snd_pcm_hw_params(h, hw)) < 0) return e;
    rate = wantRate;
    snd_pcm_sw_params_t* sw;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(h, sw);
    snd_pcm_sw_params_set_start_threshold(h, sw, buffer * 4);   // started by hand, after the prefill
    snd_pcm_sw_params_set_avail_min(h, sw, period);
    if ((e = snd_pcm_sw_params(h, sw)) < 0) return e;
    buf.assign((size_t)std::max(period, buffer) * channels * (size_t)Bytes(), 0);
    return 0;
  }

  double Get(size_t frame, unsigned ch) const {
    const uint8_t* p = &buf[(frame * channels + ch) * (size_t)Bytes()];
    switch (fmt) {
      case SND_PCM_FORMAT_S16_LE: return (int16_t)(p[0] | (p[1] << 8)) / 32768.0;
      case SND_PCM_FORMAT_S32_LE: { int32_t v; memcpy(&v, p, 4); return v / 2147483648.0; }
      default: return (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)) / 2147483648.0;   // both 24-bit forms
    }
  }

  void Put(size_t frame, unsigned ch, double x) {
    uint8_t* p = &buf[(frame * channels + ch) * (size_t)Bytes()];
    x = std::clamp(x, -1.0, 1.0);
    if (fmt == SND_PCM_FORMAT_S16_LE) {
      const int v = (int)std::lrint(x * 32767.0);
      p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    } else if (fmt == SND_PCM_FORMAT_S32_LE) {
      const int32_t v = (int32_t)std::lrint(x * 8388607.0) * 256;   // 24 bits, what the DSP gives
      memcpy(p, &v, 4);
    } else {
      const int32_t v = (int32_t)std::lrint(x * 8388607.0);
      p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16);
      if (Bytes() == 4) p[3] = (uint8_t)(v >> 24);
    }
  }
};

// The desktop's sound server opens every new card too. The D-Bus reservation protocol (org.freedesktop.ReserveDevice1)
// makes it let go and stay away while this object lives.
class CardReservation {
 public:
  explicit CardReservation(int card) {
    if (card < 0 || sd_bus_open_user(&m_bus) < 0) return;
    const std::string name = "org.freedesktop.ReserveDevice1.Audio" + std::to_string(card);
    const std::string path = "/org/freedesktop/ReserveDevice1/Audio" + std::to_string(card);
    if (sd_bus_request_name(m_bus, name.c_str(), 0) >= 0) return;
    sd_bus_call_method(m_bus, name.c_str(), path.c_str(), "org.freedesktop.ReserveDevice1", "RequestRelease", nullptr, nullptr, "i", INT32_MAX);
    sd_bus_request_name(m_bus, name.c_str(), SD_BUS_NAME_REPLACE_EXISTING);
  }
  ~CardReservation() { sd_bus_flush_close_unref(m_bus); }

 private:
  sd_bus* m_bus = nullptr;
};

}  // namespace

std::vector<AudioCard> AudioIo::Cards() {
  std::vector<AudioCard> v;
  for (int c = -1; snd_card_next(&c) == 0 && c >= 0;) {
    const std::string dir = "/proc/asound/card" + std::to_string(c);
    if (access((dir + "/usbid").c_str(), F_OK) != 0) continue;
    // a USB MIDI controller is a "card" too: it needs a playback PCM
    int dev = -1;
    if (DIR* d = opendir(dir.c_str())) {
      while (dirent* e = readdir(d)) {
        int n = -1;
        char dirn = 0;
        if (sscanf(e->d_name, "pcm%d%c", &n, &dirn) == 2 && dirn == 'p' && (dev < 0 || n < dev)) dev = n;
      }
      closedir(d);
    }
    if (dev < 0) continue;
    std::string id;
    std::ifstream(dir + "/id") >> id;
    char* s = nullptr;
    v.push_back({"hw:" + (id.empty() ? std::to_string(c) : id) + "," + std::to_string(dev), snd_card_get_name(c, &s) == 0 && s ? s : "USB audio"});
    free(s);
  }
  return v;
}

std::string AudioIo::PickAlsa(std::string& name) const {
  if (m_cfg.device == "pipewire") return {};
  if (m_cfg.device == "auto") {
    const std::vector<AudioCard> cards = Cards();
    if (cards.empty()) return {};
    name = cards[0].name;
    return cards[0].hw;
  }
  const size_t colon = m_cfg.device.find(':');
  if (colon == std::string::npos) return {};
  const std::string card = m_cfg.device.substr(colon + 1, m_cfg.device.find(',') - colon - 1);
  const int index = snd_card_get_index(card.c_str());   // number or id
  if (index < 0) return {};                             // not plugged in (yet)
  char* s = nullptr;
  name = snd_card_get_name(index, &s) == 0 && s ? s : m_cfg.device;
  free(s);
  return m_cfg.device;
}

bool AudioIo::RunAlsa(const std::string& hw, const std::string& name) {
  int card = -1;
  if (sscanf(hw.c_str(), "hw:%d", &card) != 1) card = snd_card_get_index(hw.substr(hw.find(':') + 1, hw.find(',') - hw.find(':') - 1).c_str());
  CardReservation reservation(card);
  auto fail = [&](const std::string& what, int e) {
    const std::string msg = name + ": " + what + ": " + snd_strerror(e);
    fprintf(stderr, "kernamp: %s\n", msg.c_str());
    std::lock_guard<std::mutex> g(m_mutex);
    m_status.error = msg;
    return false;
  };

  Pcm play, cap;
  int e = -EBUSY;
  for (int i = 0; i < 40 && !m_stop && !m_reopen; ++i) {   // the sound server may still be probing a card just plugged in
    e = snd_pcm_open(&play.h, hw.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
    if (e != -EBUSY && e != -EAGAIN) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  if (e < 0) return fail("cannot open the output", e);
  snd_pcm_nonblock(play.h, 0);
  if (snd_pcm_open(&cap.h, hw.c_str(), SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK) < 0) cap.h = nullptr;   // e.g. a headphone dongle
  else snd_pcm_nonblock(cap.h, 0);

  e = -EINVAL;
  for (unsigned rate : {(unsigned)m_cfg.rate, 44100u, 48000u, 88200u, 96000u}) {
    if (!play.Can(rate) || (cap.h && !cap.Can(rate))) continue;
    e = play.Configure(rate, (snd_pcm_uframes_t)m_cfg.period, (unsigned)m_periods, 2);
    if (e < 0) continue;
    // the input's buffer is only a safety margin (it is read as soon as a period is there): keep it roomy
    if (!cap.h || (e = cap.Configure(rate, play.period, (unsigned)std::max(m_periods, 4), (unsigned)std::max({m_cfg.input, m_cfg.ret, 1}))) >= 0) break;
  }
  if (e < 0) return fail("no usable format", e);
  if (cap.h && cap.period != play.period) return fail("input and output blocks differ", -EINVAL);
  const int n = (int)play.period;
  if (n > kMaxBlock) return fail("blocks too large", -EINVAL);
  const bool linked = cap.h && snd_pcm_link(cap.h, play.h) == 0;

  m_prepare(play.rate, kMaxBlock);
  {
    std::lock_guard<std::mutex> g(m_mutex);
    m_status.usb = true;
    m_status.name = name;
    m_status.rate = (int)play.rate;
    m_status.period = n;
    m_status.periods = (int)(play.buffer / play.period);
    m_status.outMs = 1000.0 * (double)play.buffer / play.rate;   // the output starts full: a sample comes back out one buffer after it went in
    m_status.convMs = ConversionMs(play.rate);
    m_status.error = cap.h ? "" : "this device has no input";
  }
  std::string how;
  MakeThreadRealtime(&how);
  const ClockFloor clock(kClockShare);
  fprintf(stderr, "kernamp: ALSA %s (%s): %u Hz, %d x %d frames, in %u ch %s, out %u ch %s, %s, %s, minimum clock %s\n", hw.c_str(), name.c_str(), play.rate, n,
          (int)(play.buffer / play.period), cap.channels, cap.h ? snd_pcm_format_name(cap.fmt) : "-", play.channels, snd_pcm_format_name(play.fmt),
          linked ? "linked" : "not linked", how.c_str(), clock.Active() ? "raised" : "unchanged");

  std::vector<double> i0((size_t)n), i1((size_t)n), o0((size_t)n), o1((size_t)n);
  const unsigned chIn = (unsigned)m_cfg.input - 1, chRet = (unsigned)m_cfg.ret - 1;
  auto start = [&]() -> int {
    snd_pcm_drop(play.h);
    if (cap.h) snd_pcm_drop(cap.h);
    int r = snd_pcm_prepare(play.h);
    if (r < 0) return r;
    // Also when linked. With only the output prepared, every restart after a dropout ran into the next one within 0.5 ms
    // (2026-12-28, snd-aloop; with this call each restart works at once). Presumably: the kernel prepares both, but on ARM
    // alsa-lib keeps its own copy of the read position (no mapped control page) and only a call on this handle resets it.
    if (cap.h && (r = snd_pcm_prepare(cap.h)) < 0) return r;
    snd_pcm_format_set_silence(play.fmt, play.buf.data(), (unsigned)play.buffer * play.channels);
    const snd_pcm_sframes_t w = snd_pcm_writei(play.h, play.buf.data(), play.buffer);
    if (w < 0) return (int)w;
    if ((r = snd_pcm_start(cap.h ? cap.h : play.h)) < 0) return r;
    return cap.h && !linked ? snd_pcm_start(play.h) : 0;
  };
  // A card (or hub, or a busy phone) whose timing the buffer does not cover: 4 dropouts within 10 s add one period,
  // up to 8. Kept until the app ends. At 64 frames each one is 1.5 ms more latency.
  constexpr int kMaxPeriods = 8;
  constexpr size_t kGrowAfter = 4;
  std::vector<clk::time_point> drops;
  int err = start(), lost = 0;
  while (!m_stop && !m_reopen) {
    if (err < 0) {   // xrun: start over; anything that does not go away = unplugged
      if (err == -ENODEV || err == -ENOTTY || err == -EBADFD || ++lost > 20) break;
      m_xruns.fetch_add(1, std::memory_order_relaxed);
      if (m_test.Playing()) m_test.Dropout();
      const auto now = clk::now();
      drops.erase(std::remove_if(drops.begin(), drops.end(), [&](clk::time_point t) { return now - t > std::chrono::seconds(10); }), drops.end());
      drops.push_back(now);
      if (drops.size() >= kGrowAfter && m_periods < kMaxPeriods) {
        ++m_periods;
        fprintf(stderr, "kernamp: %zu dropouts in 10 s: %d periods from now on\n", drops.size(), m_periods);
        break;   // Run() opens the card again
      }
      if (lost > 1) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      if ((err = start()) < 0) std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }
    if (cap.h) {
      const int w = snd_pcm_wait(cap.h, 500);
      if (w <= 0) { err = w < 0 ? w : -EPIPE; continue; }
      const snd_pcm_sframes_t r = snd_pcm_readi(cap.h, cap.buf.data(), (snd_pcm_uframes_t)n);
      if (r != n) { err = r < 0 ? (int)r : -EPIPE; continue; }
      for (int k = 0; k < n; ++k) {
        i0[(size_t)k] = chIn < cap.channels ? cap.Get((size_t)k, chIn) : 0.0;
        i1[(size_t)k] = chRet < cap.channels ? cap.Get((size_t)k, chRet) : 0.0;
      }
    }
    m_test.Go();   // if one waits
    double *in[2] = {i0.data(), i1.data()}, *out[2] = {o0.data(), o1.data()};
    Render(in, out, n, play.rate);
    for (int k = 0; k < n; ++k)
      for (unsigned c = 0; c < play.channels; ++c) play.Put((size_t)k, c, c == 0 ? o0[(size_t)k] : c == 1 ? o1[(size_t)k] : 0.0);
    const snd_pcm_sframes_t w = snd_pcm_writei(play.h, play.buf.data(), (snd_pcm_uframes_t)n);
    if (w != n) { err = w < 0 ? (int)w : -EPIPE; continue; }
    lost = 0;
  }
  if (linked) snd_pcm_unlink(cap.h);
  fprintf(stderr, "kernamp: ALSA %s closed%s%s\n", hw.c_str(), err < 0 ? ": " : "", err < 0 ? snd_strerror(err) : "");
  return true;
}

// ---- manager ----------------------------------------------------------------------------------------------

AudioIo::AudioIo(AudioConfig cfg, Prepare prepare, Process process, std::string cfgPath)
    : m_cfg(std::move(cfg)), m_asked(m_cfg), m_cfgPath(std::move(cfgPath)), m_periods(m_cfg.periods), m_prepare(std::move(prepare)), m_process(std::move(process)) {
  pw_init(nullptr, nullptr);
}

AudioIo::~AudioIo() { Stop(); }

void AudioIo::Start() {
  m_stop = false;
  m_thread = std::thread([this] { Run(); });
}

void AudioIo::Stop() {
  m_stop = true;
  if (m_thread.joinable()) m_thread.join();
}

void AudioIo::Run() {
  ClockFloor::RestoreStale();
  std::string failed;   // a card that would not open: left alone until it is unplugged
  std::string last;
  while (!m_stop) {
    if (m_reopen.exchange(false)) {   // new settings; no audio thread runs here
      {
        std::lock_guard<std::mutex> g(m_mutex);
        m_cfg = m_asked;
        m_status.error.clear();
      }
      m_periods = m_cfg.periods;
      failed.clear();
      m_test.Abort();
    }
    std::string name;
    const std::string hw = PickAlsa(name);
    if (hw.empty()) failed.clear();
    if (hw != last) m_test.Abort();   // another output; nothing plays right now
    last = hw;
    if (!hw.empty() && hw != failed) {
      // its own thread: real-time scheduling ends with it
      std::future<bool> ok = std::async(std::launch::async, [&] { return RunAlsa(hw, name); });
      while (ok.wait_for(std::chrono::milliseconds(250)) != std::future_status::ready) RestoreRealtime();
      if (!ok.get()) failed = hw;
      std::lock_guard<std::mutex> g(m_mutex);
      m_status.usb = false;
      continue;
    }
    // no (usable) card: PipeWire until one turns up
    m_prepare(Pw::kRate, kMaxBlock);
    // Before the first block: at the lowest clock the engine never catches up (OnXcpu). Raised here, not on the audio thread.
    cpu_set_t fast;
    const ClockFloor clock(kClockShare, CoreMask(0.95, fast) ? FirstCpu(fast) : 0);
    Pw pw(*this);
    const bool up = pw.Start();
    {
      std::lock_guard<std::mutex> g(m_mutex);
      m_status.usb = false;
      m_status.name = up ? "PipeWire" : "";
      m_status.rate = Pw::kRate;
      m_status.periods = 1;
      m_status.outMs = 0;
      m_status.convMs = ConversionMs(Pw::kRate);
      if (!up) m_status.error = "PipeWire is not running";
      else if (failed.empty()) m_status.error.clear();
    }
    fprintf(stderr, "kernamp: %s\n", up ? "PipeWire playback" : "PipeWire is not running");
    for (int i = 0; !m_stop && !m_reopen; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      RestoreRealtime();
      if (m_test.Active()) {
        if (up) m_test.Go();   // if one waits
        else m_test.Abort();
      }
      const std::string now = PickAlsa(name);
      if (now.empty()) failed.clear();
      if (!now.empty() && now != failed) break;
      if (!up && i > 20) break;   // try again
      std::lock_guard<std::mutex> g(m_mutex);
      m_status.period = pw.lastBlock.load(std::memory_order_relaxed);
      m_status.outMs = pw.outMs.load(std::memory_order_relaxed);
    }
  }
}

void AudioIo::Render(double** in, double** out, int frames, double rate) {
  Nap();
  if (!m_test.Playing()) { Timed(in, out, frames, rate); return; }
  if (!m_test.Usable(rate)) { m_test.End(true); Timed(in, out, frames, rate); return; }
  // Speed test: the recording instead of the guitar, in blocks of a sound card's size also where PipeWire asks for more.
  double rec[kMaxBlock];
  for (int at = 0; at < frames;) {
    const int k = std::min({frames - at, m_cfg.period, kMaxBlock});
    m_test.Input(rec, k);
    double *i[2] = {rec, in[1] + at}, *o[2] = {out[0] + at, out[1] + at};
    const double load = Timed(i, o, k, rate);
    m_test.Block(load, k);
    at += k;
  }
  if (m_test.Finished()) m_test.End(false);
}

double AudioIo::Timed(double** in, double** out, int frames, double rate) {
  const auto t0 = clk::now();
  m_process(in, out, frames);
  const double load = std::chrono::duration<double>(clk::now() - t0).count() * rate / frames;
  static thread_local int seen = 0;
  if (load > m_peak.load(std::memory_order_relaxed)) m_peak.store(load, std::memory_order_relaxed);
  if ((seen += frames) >= (int)rate) {
    seen = 0;
    m_load.store(m_peak.exchange(0.0, std::memory_order_relaxed), std::memory_order_relaxed);
  }
  return load;
}

AudioConfig AudioIo::Config() const {
  std::lock_guard<std::mutex> g(m_mutex);
  return m_asked;
}

void AudioIo::Configure(const AudioConfig& cfg) {
  {
    std::lock_guard<std::mutex> g(m_mutex);
    m_asked = cfg;
  }
  m_reopen = true;
  if (!m_cfgPath.empty() && !cfg.Save(m_cfgPath)) fprintf(stderr, "kernamp: cannot write %s\n", m_cfgPath.c_str());
}

AudioStatus AudioIo::Status() const {
  std::lock_guard<std::mutex> g(m_mutex);
  AudioStatus s = m_status;
  s.xruns = m_xruns.load(std::memory_order_relaxed);
  s.load = m_load.load(std::memory_order_relaxed);
  return s;
}

}  // namespace kernamp
