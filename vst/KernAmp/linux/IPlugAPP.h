// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The standalone app's API class on Linux. iPlug2's own IPlugAPP is tied to SWELL dialogs, RtAudio and RtMidi
// (IPlug/APP/), none of which are wired up for Linux; this one has the same name and base classes, so the plug-in
// sources compile unchanged with APP_API, and the host around it is linux/main.cpp + AudioIo + MidiIn. The build puts
// this folder before iPlug2's on the include path and leaves IPlug/APP out.
#pragma once

#define _IPLUGAPI_

// iPlug2 leaves these undefined on Linux; they mean something on Apple platforms only
#define BUNDLE_ID ""
#define APP_GROUP_ID ""

#include "IPlugPlatform.h"
#include "IPlugAPIBase.h"
#include "IPlugProcessor.h"

BEGIN_IPLUG_NAMESPACE

struct InstanceInfo
{
  void* pAppHost = nullptr;
};

class IPlugAPP : public IPlugAPIBase
               , public IPlugProcessor
{
public:
  IPlugAPP(const InstanceInfo& info, const Config& config);

  // IPlugAPIBase
  void BeginInformHostOfParamChange(int idx) override {}
  void InformHostOfParamChange(int idx, double normalizedValue) override {}
  void EndInformHostOfParamChange(int idx) override {}
  void InformHostOfPresetChange() override {}
  bool EditorResize(int viewWidth, int viewHeight) override;

  // IEditorDelegate / IPlugProcessor: the plug-in sends no MIDI
  void SendSysexMsgFromUI(const ISysEx& msg) override {}
  bool SendMidiMsg(const IMidiMsg& msg) override { return false; }
  bool SendSysEx(const ISysEx& msg) override { return false; }

  // ---- host side (linux/main.cpp) ----
  /** Main thread, no audio running: rate and largest block. Keeps the engine (no OnActivate(false)), so changing the
   * audio device does not reload the rig. */
  void Prepare(double sampleRate, int maxBlock);
  /** Audio thread: any number of frames up to maxBlock. */
  void AppProcess(double** inputs, double** outputs, int nFrames);
  /** MIDI thread (one producer): delivered to ProcessMidiMsg at the next block. */
  void PushMidi(const IMidiMsg& msg) { mMidiIn.Push(msg); }

private:
  IPlugQueue<IMidiMsg> mMidiIn {1024};
};

IPlugAPP* MakePlug(const InstanceInfo& info);

END_IPLUG_NAMESPACE
