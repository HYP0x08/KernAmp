// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "IPlugAPP.h"

#include <sys/stat.h>

BEGIN_IPLUG_NAMESPACE

IPlugAPP::IPlugAPP(const InstanceInfo&, const Config& config)
: IPlugAPIBase(config, kAPIAPP)
, IPlugProcessor(config, kAPIAPP)
{
  SetChannelConnections(ERoute::kInput, 0, MaxNChannels(ERoute::kInput), true);
  SetChannelConnections(ERoute::kOutput, 0, MaxNChannels(ERoute::kOutput), true);
  SetBlockSize(DEFAULT_BLOCK_SIZE);
  CreateTimer();
}

bool IPlugAPP::EditorResize(int viewWidth, int viewHeight)
{
  SetEditorSize(viewWidth, viewHeight);
  return false;   // the window keeps its size; IGraphicsLinux places the panel in it
}

void IPlugAPP::Prepare(double sampleRate, int maxBlock)
{
  SetBlockSize(maxBlock);
  SetSampleRate(sampleRate);
  OnReset();
  OnActivate(true);
}

void IPlugAPP::AppProcess(double** inputs, double** outputs, int nFrames)
{
  AttachBuffers(ERoute::kInput, 0, NChannelsConnected(ERoute::kInput), inputs, nFrames);
  AttachBuffers(ERoute::kOutput, 0, NChannelsConnected(ERoute::kOutput), outputs, nFrames);
  IMidiMsg msg;
  while (mMidiIn.Pop(msg)) ProcessMidiMsg(msg);
  ENTER_PARAMS_MUTEX
  ProcessBuffers(0.0, nFrames);
  LEAVE_PARAMS_MUTEX
}

// iPlug2 declares these per platform (IPlugPaths). Only absolute file names are resources here: the panel's fonts are
// compiled in (KernAmp.cpp falls back to them when the resource lookup finds nothing).
EResourceLocation LocateResource(const char* name, const char*, WDL_String& result, const char*, void*, const char*)
{
  struct stat st;
  if (name && name[0] == '/' && stat(name, &st) == 0)
  {
    result.Set(name);
    return EResourceLocation::kAbsolutePath;
  }
  return EResourceLocation::kNotFound;
}

const void* LoadWinResource(const char*, const char*, int&, void*) { return nullptr; }

END_IPLUG_NAMESPACE
