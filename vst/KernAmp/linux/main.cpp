// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The standalone app on Linux: an SDL3 window with the rack panel (IGraphicsLinux), audio (AudioIo) and MIDI (MidiIn)
// around the unchanged plug-in class (KernAmp.cpp).
//
//   kernamp                       the app
//   kernamp --import <kaos.bin>   import the Profiler update file, then exit (what "Import kaos.bin..." does)
//   kernamp --windowed [WxH]      a window instead of full screen
//   kernamp --headless            audio and MIDI only
//   kernamp --speed-test [s]      MENU > Speed Test without a window: prints the result, then exits (1 = dropouts)
//
// SIGUSR1 saves a screenshot to $XDG_RUNTIME_DIR/kernamp.png; KERNAMP_STATS=1 prints the audio status every second.
#include "IPlugAPP.h"
#include "IGraphicsLinux.h"
#include "IGraphicsEditorDelegate.h"

#include "AudioIo.h"
#include "KernAmpConfig.h"
#include "MidiIn.h"
#include "SpeedTestView.h"
#include "update/FirmwareImport.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>

using namespace iplug;
using namespace igraphics;

static kernamp::AudioIo* gAudio = nullptr;
static kernamp::MidiIn* gMidi = nullptr;

kernamp::AudioIo* LinuxAudio() { return gAudio; }   // SpeedTestView, AudioSettingsView (UI thread)

// The line below the status text (KernAmp::UpdateStatusText, UI thread).
std::string LinuxAudioStatus()
{
  if (!gAudio) return "";
  const kernamp::AudioStatus s = gAudio->Status();
  char b[256];
  if (s.usb)
    snprintf(b, sizeof b, "%.20s   %.1f kHz   %d x %d   peak load %.0f%%   dropouts %llu", s.name.c_str(), s.rate / 1000.0, s.period,
             s.periods, s.load * 100, (unsigned long long)s.xruns);
  else
    snprintf(b, sizeof b, "No USB sound card: phone output (%s), no input   peak load %.0f%%", s.name.empty() ? "nothing" : s.name.c_str(), s.load * 100);
  std::string r = b;
  if (gMidi && gMidi->Ports() > 0) r += "   MIDI: " + std::to_string(gMidi->Ports());
  if (!s.error.empty()) r = s.error + "   |   " + r;   // first: the line is cut at its end
  return r;
}

// Output buffer + rate conversion, without the DSP's own delay; 0 = no output, or not known yet
double LinuxAudioDelayMs()
{
  const kernamp::AudioStatus s = gAudio ? gAudio->Status() : kernamp::AudioStatus{};
  return s.outMs > 0 ? s.outMs + s.convMs : 0;
}

static volatile sig_atomic_t gShot = 0, gQuit = 0;

static std::string ConfigFolder()
{
  const std::string p = kernamp::GetConfigPath();
  return p.substr(0, p.find_last_of('/'));
}

static int Import(const char* kaos)
{
  kernamp::Config cfg;
  kernamp::LoadConfig(cfg);
  kernamp::SaveConfig(cfg);   // makes the folder
  kernamp::ImportResult r;
  std::string err;
  if (!kernamp::ImportUpdate(kaos, ConfigFolder(), r, err))
  {
    fprintf(stderr, "kernamp: import failed: %s\n", err.c_str());
    return 1;
  }
  cfg.fwDir = r.fwDir;
  if (!r.segDir.empty()) cfg.segDir = r.segDir;
  if ((cfg.rigStream.empty() || !std::ifstream(cfg.rigStream)) && !r.firstRig.empty()) cfg.rigStream = r.firstRig;
  kernamp::SaveConfig(cfg);
  printf("Firmware %s: %d DSP segments, %d factory rigs, in %s\n", r.version.c_str(), r.segments, r.rigs, r.fwDir.c_str());
  return 0;
}

int main(int argc, char** argv)
{
  bool windowed = false, headless = false;
  double speedTest = 0;
  int w = 1400, h = 630;
  for (int i = 1; i < argc; ++i)
  {
    if (!strcmp(argv[i], "--import") && i + 1 < argc) return Import(argv[i + 1]);
    if (!strcmp(argv[i], "--headless")) headless = true;
    else if (!strcmp(argv[i], "--speed-test"))
    {
      headless = true;
      speedTest = i + 1 < argc && atof(argv[i + 1]) > 0 ? atof(argv[++i]) : 30;
    }
    else if (!strcmp(argv[i], "--windowed"))
    {
      windowed = true;
      if (i + 1 < argc && sscanf(argv[i + 1], "%dx%d", &w, &h) == 2) ++i;
    }
    else { fprintf(stderr, "usage: kernamp [--import <kaos.bin>] [--windowed [WxH]] [--headless] [--speed-test [seconds]]\n"); return 2; }
  }
  signal(SIGUSR1, [](int) { gShot = 1; });
  signal(SIGINT, [](int) { gQuit = 1; });
  signal(SIGTERM, [](int) { gQuit = 1; });

  kernamp::UseBigCores();   // before any thread starts: the engine's warm-up thread inherits it
  kernamp::StayAwake awake;

  SDL_Window* win = nullptr;
  SDL_GLContext gl = nullptr;
  if (!headless)
  {
    SDL_SetAppMetadata("KernAmp", nullptr, "io.github.hyp0x08.KernAmp");   // = the .desktop file's name
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");   // fingers are handled as fingers
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
    // SDL picks X11 where the desktop lacks the fifo-v1 protocol (Denial 0.7.12 on the phone), and Denial ignores the
    // full-screen wish of an X11 window: its status bar and gesture bar lay over the panel (2026-12-28). The environment
    // variable SDL_VIDEO_DRIVER still wins.
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "kernamp: SDL: %s\n", SDL_GetError()); return 1; }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
    win = SDL_CreateWindow("KernAmp", w, h, SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE | (windowed ? 0 : SDL_WINDOW_FULLSCREEN));
    gl = win ? SDL_GL_CreateContext(win) : nullptr;
    if (!gl) { fprintf(stderr, "kernamp: window: %s\n", SDL_GetError()); return 1; }
    SDL_GL_SetSwapInterval(1);
    SDL_DisableScreenSaver();
  }

  std::unique_ptr<IPlugAPP> plug(MakePlug(InstanceInfo()));
  plug->SetHost("standalone", 0x10000);
  IGraphicsLinux* ui = nullptr;
  if (win)
  {
    plug->OpenWindow(win);
    ui = static_cast<IGraphicsLinux*>(dynamic_cast<IGEditorDelegate*>(plug.get())->GetUI());
  }

  kernamp::AudioIo audio(kernamp::AudioConfig::Load(ConfigFolder() + "/audio.conf"),
    [&](double rate, int maxBlock) { plug->Prepare(rate, maxBlock); },
    [&](double** in, double** out, int n) { plug->AppProcess(in, out, n); },
    ConfigFolder() + "/audio.conf");
  kernamp::MidiIn midi([&](uint8_t s, uint8_t d1, uint8_t d2) { plug->PushMidi(IMidiMsg(0, s, d1, d2)); });
  gAudio = &audio;
  gMidi = &midi;
  audio.Start();
  midi.Start();

  const bool stats = getenv("KERNAMP_STATS") != nullptr;
  auto nextStats = std::chrono::steady_clock::now();
  int frames = 0, result = 0;
  bool testing = false;
  while (!gQuit)
  {
    if (speedTest > 0)
    {
      const kernamp::SpeedResult r = audio.Test().Get();
      if (!testing && audio.Status().load > 0.1)   // the engine runs
      {
        const std::string err = audio.Test().Start(audio.Status().rate, speedTest);
        if (!err.empty()) { fprintf(stderr, "kernamp: %s\n", err.c_str()); result = 2; break; }
        testing = true;
      }
      else if (testing && r.done)
      {
        const kernamp::AudioStatus s = audio.Status();
        printf("%s, %d Hz, %d x %d frames: typical load %.0f%%, slowest block %.0f%%, over 100%%: %llu of %llu, dropouts %llu, at the start %llu%s\n",
               s.name.c_str(), s.rate, s.period, s.periods, r.typical * 100, r.worst * 100, (unsigned long long)r.over, (unsigned long long)r.blocks,
               (unsigned long long)r.dropouts, (unsigned long long)r.startDropouts, r.cut ? ", cut short" : "");
        result = r.dropouts ? 1 : 0;
        break;
      }
    }
    SDL_Event e;
    if (win)
    {
      for (bool got = SDL_WaitEventTimeout(&e, 8); got; got = SDL_PollEvent(&e))
      {
        if (e.type == SDL_EVENT_QUIT) gQuit = 1;
        else ui->HandleEvent(e);
      }
    }
    else SDL_Delay(8);
    Timer_impl::RunTimers();   // the plug-in's OnIdle
    if (win && !(SDL_GetWindowFlags(win) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED))) frames += ui->DrawIfDirty();
    if (win && gShot)
    {
      gShot = 0;
      const char* dir = getenv("XDG_RUNTIME_DIR");
      const std::string path = std::string(dir ? dir : ".") + "/kernamp.png";
      fprintf(stderr, "kernamp: %s %s\n", path.c_str(), ui->SaveScreenshot(path.c_str()) ? "saved" : SDL_GetError());
    }
    if (stats && std::chrono::steady_clock::now() >= nextStats)
    {
      nextStats += std::chrono::seconds(1);
      const kernamp::AudioStatus s = audio.Status();
      fprintf(stderr, "audio %s %d Hz %d x %d  worst block %.0f%%  xruns %llu  midi %d  fps %d  %s\n", s.name.c_str(), s.rate, s.period, s.periods,
              s.load * 100, (unsigned long long)s.xruns, midi.Ports(), frames, s.error.c_str());
      frames = 0;
    }
  }

  midi.Stop();
  audio.Stop();
  gAudio = nullptr;
  gMidi = nullptr;
  if (win) plug->CloseWindow();
  plug.reset();
  if (gl) SDL_GL_DestroyContext(gl);
  if (win) SDL_DestroyWindow(win);
  if (!headless) SDL_Quit();
  return result;
}
