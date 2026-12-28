// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// IGraphics on Linux: an SDL3 window with an OpenGL ES 3 context, drawn with NanoVG. iPlug2's file of the same name is
// an empty stub; the build puts this folder first on the include path.
//
// The panel has a fixed landscape layout. It is drawn into a surface of its own and that surface is put on the window,
// centred, as large as fits -- turned by 90 degrees when the window is taller than wide (a phone held upright whose
// compositor does not rotate), so the panel always uses the long side.
#pragma once

#include "IPlugPlatform.h"
#include "IGraphics_select.h"

#include <SDL3/SDL.h>

#include <map>
#include <string>

BEGIN_IPLUG_NAMESPACE
BEGIN_IGRAPHICS_NAMESPACE

class IGraphicsLinux final : public IGRAPHICS_DRAW_CLASS
{
  class Font;
  class FileFont;
  class MemoryFont;

public:
  IGraphicsLinux(IGEditorDelegate& dlg, int w, int h, int fps, float scale);
  ~IGraphicsLinux();

  // ---- called by the app's main loop (linux/main.cpp) ----
  void HandleEvent(const SDL_Event& e);
  /** Draws what changed and presents it. false = nothing to do. */
  bool DrawIfDirty();
  /** Saves the window's contents as a PNG (GL thread). */
  bool SaveScreenshot(const char* path);

  // ---- IGraphics ----
  void* OpenWindow(void* pWindow) override;   // an SDL_Window* with a current GLES 3 context
  void CloseWindow() override;
  void* GetWindow() override { return mWindow; }
  bool WindowIsOpen() override { return mWindow != nullptr; }
  void DrawResize() override;
  const char* GetPlatformAPIStr() override { return "SDL3"; }

  void GetMouseLocation(float& x, float& y) const override { x = mMouseX; y = mMouseY; }
  void HideMouseCursor(bool hide, bool lock) override;
  void MoveMouseCursor(float x, float y) override {}
  void ForceEndUserEdit() override {}
  void UpdateTooltips() override {}

  bool GetTextFromClipboard(WDL_String& str) override;
  bool SetTextInClipboard(const char* str) override { return SDL_SetClipboardText(str); }
  EMsgBoxResult ShowMessageBox(const char* str, const char* title, EMsgBoxType type, IMsgBoxCompletionHandlerFunc completionHandler) override;
  void PromptForFile(WDL_String& fileName, WDL_String& path, EFileAction action, const char* ext, IFileDialogCompletionHandlerFunc completionHandler) override;
  void PromptForDirectory(WDL_String& dir, IFileDialogCompletionHandlerFunc completionHandler) override;
  bool PromptForColor(IColor&, const char*, IColorPickerHandlerFunc) override { return false; }
  bool OpenURL(const char* url, const char*, const char*, const char*) override { return SDL_OpenURL(url); }
  bool PlatformSupportsMultiTouch() const override { return true; }

protected:
  // the built-in pop-up menu and text entry controls are attached in OpenWindow, so these are not used
  IPopupMenu* CreatePlatformPopupMenu(IPopupMenu&, const IRECT, bool& isAsync) override { isAsync = false; return nullptr; }
  void CreatePlatformTextEntry(int, const IText&, const IRECT&, int, const char*) override {}

private:
  PlatformFontPtr LoadPlatformFont(const char* fontID, const char* fileNameOrResID) override;
  PlatformFontPtr LoadPlatformFont(const char* fontID, const char* fontName, ETextStyle style) override;
  PlatformFontPtr LoadPlatformFont(const char* fontID, void* pData, int dataSize) override;
  void CachePlatformFont(const char*, const PlatformFontPtr&) override {}

  void Fit();                                        // panel scale and orientation for the window's size
  void Present();
  void ToPanel(float px, float py, float& x, float& y) const;   // window pixels -> panel units
  std::string RunDialog(bool folder, bool save, const char* start, const char* ext);

  SDL_Window* mWindow = nullptr;
  int mWinW = 0, mWinH = 0;                          // pixels
  bool mTurned = false;                              // the panel is drawn turned by 90 degrees
  bool mPresentNeeded = true;
  unsigned mFbo = 0, mTex = 0, mRbo = 0, mProg = 0, mVao = 0;   // the panel's surface, and what puts it on the window
  int mSurfW = 0, mSurfH = 0;
  float mMouseX = 0.f, mMouseY = 0.f;
  bool mMouseDown = false, mMouseDownR = false;
  bool mTextInput = false;                           // the on-screen keyboard is asked for
  std::map<SDL_FingerID, std::pair<float, float>> mTouches;     // last position, panel units
};

END_IGRAPHICS_NAMESPACE
END_IPLUG_NAMESPACE
