// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "IGraphicsLinux.h"

#include "IGraphicsEditorDelegate.h"
#include "ITextEntryControl.h"
#include "IPlugPaths.h"

#include <GLES3/gl3.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <vector>

BEGIN_IPLUG_NAMESPACE
BEGIN_IGRAPHICS_NAMESPACE

// ---- fonts: only font data matters to NanoVG, there are no system font handles ------------------------------

class IGraphicsLinux::Font : public PlatformFont
{
public:
  Font(const char* name, const char* style) : PlatformFont(true), mDescriptor{WDL_String(name), WDL_String(style)} {}
  FontDescriptor GetDescriptor() override { return &mDescriptor; }

private:
  std::pair<WDL_String, WDL_String> mDescriptor;
};

class IGraphicsLinux::FileFont : public Font
{
public:
  FileFont(const char* name, const char* path) : Font(name, ""), mPath(path) { mSystem = false; }
  IFontDataPtr GetFontData() override
  {
    IFontDataPtr data(new IFontData());
    FILE* f = fopen(mPath.Get(), "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END);
    data = std::make_unique<IFontData>((int) ftell(f));
    fseek(f, 0, SEEK_SET);
    if (data->GetSize() && fread(data->Get(), 1, (size_t) data->GetSize(), f) == (size_t) data->GetSize()) data->SetFaceIdx(0);
    fclose(f);
    return data;
  }

private:
  WDL_String mPath;
};

class IGraphicsLinux::MemoryFont : public Font
{
public:
  MemoryFont(const char* name, const void* p, int size) : Font(name, "")
  {
    mSystem = false;
    mData.Set((const uint8_t*) p, size);
  }
  IFontDataPtr GetFontData() override { return IFontDataPtr(new IFontData(mData.Get(), mData.GetSize(), 0)); }

private:
  WDL_TypedBuf<uint8_t> mData;
};

PlatformFontPtr IGraphicsLinux::LoadPlatformFont(const char* fontID, const char* fileNameOrResID)
{
  WDL_String path;
  if (LocateResource(fileNameOrResID, "ttf", path, GetBundleID(), nullptr, nullptr) == EResourceLocation::kNotFound) return nullptr;
  return PlatformFontPtr(new FileFont(fontID, path.Get()));
}

PlatformFontPtr IGraphicsLinux::LoadPlatformFont(const char*, const char* fontName, ETextStyle style)
{
  const char* styles[] = {"normal", "bold", "italic"};
  return PlatformFontPtr(new Font(fontName, styles[(int) style]));
}

PlatformFontPtr IGraphicsLinux::LoadPlatformFont(const char* fontID, void* pData, int dataSize)
{
  return PlatformFontPtr(new MemoryFont(fontID, pData, dataSize));
}

// ---- window -------------------------------------------------------------------------------------------------

IGraphicsLinux::IGraphicsLinux(IGEditorDelegate& dlg, int w, int h, int fps, float scale)
: IGRAPHICS_DRAW_CLASS(dlg, w, h, fps, scale)
{
}

IGraphicsLinux::~IGraphicsLinux()
{
  CloseWindow();
}

static GLuint BuildProgram()
{
  // four corners given as uniforms: xy = clip space, zw = texture
  const char* vs = "#version 300 es\nuniform vec4 c[4]; out vec2 t;\n"
                   "void main() { gl_Position = vec4(c[gl_VertexID].xy, 0.0, 1.0); t = c[gl_VertexID].zw; }\n";
  const char* fs = "#version 300 es\nprecision mediump float; in vec2 t; uniform sampler2D s; out vec4 o;\n"
                   "void main() { o = vec4(texture(s, t).rgb, 1.0); }\n";
  auto shader = [](GLenum type, const char* src) {
    const GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
      char log[512] = {0};
      glGetShaderInfoLog(s, sizeof log, nullptr, log);
      fprintf(stderr, "kernamp: shader: %s\n", log);
    }
    return s;
  };
  const GLuint p = glCreateProgram(), v = shader(GL_VERTEX_SHADER, vs), f = shader(GL_FRAGMENT_SHADER, fs);
  glAttachShader(p, v);
  glAttachShader(p, f);
  glLinkProgram(p);
  glDeleteShader(v);
  glDeleteShader(f);
  return p;
}

void* IGraphicsLinux::OpenWindow(void* pWindow)
{
  mWindow = (SDL_Window*) pWindow;
  mProg = BuildProgram();
  glGenVertexArrays(1, &mVao);
  glGenFramebuffers(1, &mFbo);
  glGenTextures(1, &mTex);
  glGenRenderbuffers(1, &mRbo);
  // NanoVG's framebuffer helper takes whatever is bound at its first use as "the screen": our surface
  glBindFramebuffer(GL_FRAMEBUFFER, mFbo);

  OnViewInitialized(nullptr);
  SetScreenScale(1.f);
  GetDelegate()->LayoutUI(this);
  AttachPopupMenuControl(DEFAULT_TEXT.WithSize(20.f));   // finger-sized rows
  AttachTextEntryControl();
  GetDelegate()->OnUIOpen();
  Fit();
  return pWindow;
}

void IGraphicsLinux::CloseWindow()
{
  if (!mWindow) return;
  OnViewDestroyed();
  glDeleteFramebuffers(1, &mFbo);
  glDeleteTextures(1, &mTex);
  glDeleteRenderbuffers(1, &mRbo);
  glDeleteVertexArrays(1, &mVao);
  glDeleteProgram(mProg);
  mWindow = nullptr;
}

void IGraphicsLinux::Fit()
{
  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(mWindow, &w, &h);
  if (w < 1 || h < 1) return;
  mWinW = w;
  mWinH = h;
  mTurned = h > w;
  const float lng = (float) std::max(w, h), sht = (float) std::min(w, h);
  Resize(Width(), Height(), std::min(lng / (float) Width(), sht / (float) Height()), false);
  mPresentNeeded = true;
}

void IGraphicsLinux::DrawResize()
{
  mSurfW = std::max(1, (int) (WindowWidth() * GetScreenScale()));
  mSurfH = std::max(1, (int) (WindowHeight() * GetScreenScale()));
  glBindTexture(GL_TEXTURE_2D, mTex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, mSurfW, mSurfH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindTexture(GL_TEXTURE_2D, 0);
  glBindRenderbuffer(GL_RENDERBUFFER, mRbo);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, mSurfW, mSurfH);
  glBindRenderbuffer(GL_RENDERBUFFER, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, mFbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mTex, 0);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, mRbo);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) fprintf(stderr, "kernamp: panel surface incomplete\n");
  IGRAPHICS_DRAW_CLASS::DrawResize();
}

bool IGraphicsLinux::DrawIfDirty()
{
  if (!mWindow) return false;

  // the on-screen keyboard follows the text entry control
  ITextEntryControl* te = GetTextEntryControl();
  const bool want = te && te->EditInProgress();
  if (want != mTextInput)
  {
    mTextInput = want;
    if (want) SDL_StartTextInput(mWindow);
    else SDL_StopTextInput(mWindow);
  }

  IRECTList rects;
  if (IsDirty(rects))
  {
    SetAllControlsClean();
    glBindFramebuffer(GL_FRAMEBUFFER, mFbo);
    Draw(rects);
    mPresentNeeded = true;
  }
  if (!mPresentNeeded) return false;
  Present();
  SDL_GL_SwapWindow(mWindow);
  mPresentNeeded = false;
  return true;
}

void IGraphicsLinux::Present()
{
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, mWinW, mWinH);
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_STENCIL_TEST);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(12 / 255.f, 12 / 255.f, 13 / 255.f, 1.f);   // the panel's own background
  glClear(GL_COLOR_BUFFER_BIT);

  // corners: (0,0) (w,0) (0,h) (w,h) of the panel, at their window positions
  const float bw = (float) (mTurned ? mSurfH : mSurfW), bh = (float) (mTurned ? mSurfW : mSurfH);
  const float ox = std::floor((mWinW - bw) / 2), oy = std::floor((mWinH - bh) / 2);
  float c[16];
  for (int i = 0; i < 4; ++i)
  {
    const float u = (float) (i & 1), v = (float) (i >> 1);
    const float px = mTurned ? ox + (1.f - v) * bw : ox + u * bw;
    const float py = mTurned ? oy + u * bh : oy + v * bh;
    c[4 * i + 0] = 2.f * px / (float) mWinW - 1.f;
    c[4 * i + 1] = 1.f - 2.f * py / (float) mWinH;
    c[4 * i + 2] = u;
    c[4 * i + 3] = 1.f - v;   // GL textures start at the bottom
  }
  glUseProgram(mProg);
  glBindVertexArray(mVao);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, mTex);
  glUniform1i(glGetUniformLocation(mProg, "s"), 0);
  glUniform4fv(glGetUniformLocation(mProg, "c"), 4, c);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBindTexture(GL_TEXTURE_2D, 0);
  glBindVertexArray(0);
  glUseProgram(0);
}

bool IGraphicsLinux::SaveScreenshot(const char* path)
{
  if (!mWindow || mWinW < 1) return false;
  IRECTList rects;
  if (IsDirty(rects))   // a covered window is not redrawn by the main loop
  {
    SetAllControlsClean();
    glBindFramebuffer(GL_FRAMEBUFFER, mFbo);
    Draw(rects);
  }
  Present();
  std::vector<uint8_t> px((size_t) mWinW * (size_t) mWinH * 4), row((size_t) mWinW * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, mWinW, mWinH, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  for (int y = 0; y < mWinH / 2; ++y)
  {
    uint8_t *a = &px[(size_t) y * row.size()], *b = &px[(size_t) (mWinH - 1 - y) * row.size()];
    std::copy(a, a + row.size(), row.begin());
    std::copy(b, b + row.size(), a);
    std::copy(row.begin(), row.end(), b);
  }
  SDL_Surface* s = SDL_CreateSurfaceFrom(mWinW, mWinH, SDL_PIXELFORMAT_RGBA32, px.data(), mWinW * 4);
#if SDL_VERSION_ATLEAST(3, 4, 0)
  const bool ok = s && SDL_SavePNG(s, path);
#else   // Debian 13's SDL 3.2, which the release is built with: BMP data under the same name
  const bool ok = s && SDL_SaveBMP(s, path);
#endif
  SDL_DestroySurface(s);
  mPresentNeeded = true;
  return ok;
}

// ---- input --------------------------------------------------------------------------------------------------

void IGraphicsLinux::ToPanel(float px, float py, float& x, float& y) const
{
  const float s = GetDrawScale();
  const float bw = (float) (mTurned ? mSurfH : mSurfW), bh = (float) (mTurned ? mSurfW : mSurfH);
  const float ox = std::floor((mWinW - bw) / 2), oy = std::floor((mWinH - bh) / 2);
  x = (mTurned ? py - oy : px - ox) / s;
  y = (mTurned ? bw - (px - ox) : py - oy) / s;
}

static int VirtualKey(SDL_Keycode k)
{
  switch (k)
  {
    case SDLK_BACKSPACE: return kVK_BACK;
    case SDLK_TAB: return kVK_TAB;
    case SDLK_RETURN: case SDLK_KP_ENTER: return kVK_RETURN;
    case SDLK_ESCAPE: case SDLK_AC_BACK: return kVK_ESCAPE;
    case SDLK_PAGEUP: return kVK_PRIOR;
    case SDLK_PAGEDOWN: return kVK_NEXT;
    case SDLK_END: return kVK_END;
    case SDLK_HOME: return kVK_HOME;
    case SDLK_LEFT: return kVK_LEFT;
    case SDLK_UP: return kVK_UP;
    case SDLK_RIGHT: return kVK_RIGHT;
    case SDLK_DOWN: return kVK_DOWN;
    case SDLK_DELETE: return kVK_DELETE;
    default: return kVK_NONE;
  }
}

void IGraphicsLinux::HandleEvent(const SDL_Event& e)
{
  if (!mWindow) return;
  const SDL_Keymod km = SDL_GetModState();
  const bool shift = (km & SDL_KMOD_SHIFT) != 0, ctrl = (km & SDL_KMOD_CTRL) != 0, alt = (km & SDL_KMOD_ALT) != 0;
  const float density = SDL_GetWindowPixelDensity(mWindow);

  switch (e.type)
  {
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      Fit();
      break;
    case SDL_EVENT_WINDOW_EXPOSED:
      mPresentNeeded = true;
      break;

    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
    {
      IMouseInfo m;
      ToPanel(e.tfinger.x * (float) mWinW, e.tfinger.y * (float) mWinH, m.x, m.y);
      m.ms = IMouseMod(true, false, shift, ctrl, alt, (ITouchID) e.tfinger.fingerID);
      const auto it = mTouches.find(e.tfinger.fingerID);
      if (e.type == SDL_EVENT_FINGER_DOWN)
      {
        mTouches[e.tfinger.fingerID] = {m.x, m.y};
        mMouseX = m.x;
        mMouseY = m.y;
        OnMouseDown({m});
        break;
      }
      if (it == mTouches.end()) break;
      m.dX = m.x - it->second.first;
      m.dY = m.y - it->second.second;
      it->second = {m.x, m.y};
      mMouseX = m.x;
      mMouseY = m.y;
      if (e.type == SDL_EVENT_FINGER_MOTION) OnMouseDrag({m});
      else
      {
        mTouches.erase(it);
        // a cancelled touch (the compositor took it for a gesture) must still release the button under it
        OnMouseUp({m});
      }
      break;
    }

    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    {
      if (e.button.button != SDL_BUTTON_LEFT && e.button.button != SDL_BUTTON_RIGHT) break;
      const bool right = e.button.button == SDL_BUTTON_RIGHT, down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
      IMouseInfo m;
      ToPanel(e.button.x * density, e.button.y * density, m.x, m.y);
      m.ms = IMouseMod(!right, right, shift, ctrl, alt);
      mMouseX = m.x;
      mMouseY = m.y;
      (right ? mMouseDownR : mMouseDown) = down;
      if (down) OnMouseDown({m});
      else OnMouseUp({m});
      break;
    }
    case SDL_EVENT_MOUSE_MOTION:
    {
      IMouseInfo m;
      ToPanel(e.motion.x * density, e.motion.y * density, m.x, m.y);
      m.dX = m.x - mMouseX;
      m.dY = m.y - mMouseY;
      mMouseX = m.x;
      mMouseY = m.y;
      m.ms = IMouseMod(mMouseDown, mMouseDownR, shift, ctrl, alt);
      if (mMouseDown || mMouseDownR) OnMouseDrag({m});
      else OnMouseOver(m.x, m.y, m.ms);
      break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
      OnMouseWheel(mMouseX, mMouseY, IMouseMod(false, false, shift, ctrl, alt), e.wheel.y);
      break;

    case SDL_EVENT_KEY_DOWN:
    {
      int vk = VirtualKey(e.key.key);
      char ch[2] = {0, 0};
      if (vk == kVK_NONE && ctrl && e.key.key >= SDLK_A && e.key.key <= SDLK_Z)   // copy / paste in the text entry
      {
        vk = kVK_A + (int) (e.key.key - SDLK_A);
        ch[0] = (char) e.key.key;
      }
      if (vk != kVK_NONE) OnKeyDown(mMouseX, mMouseY, IKeyPress(ch, vk, shift, ctrl, alt));
      break;
    }
    case SDL_EVENT_TEXT_INPUT:
      // one key press per character (IKeyPress holds a single UTF-8 character)
      for (const char* p = e.text.text; p && *p;)
      {
        const unsigned char b = (unsigned char) *p;
        const int n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
        char u[5] = {0};
        for (int i = 0; i < n && p[i]; ++i) u[i] = p[i];
        p += strlen(u);
        const int vk = b >= 'a' && b <= 'z' ? b - 'a' + kVK_A : (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') ? b : b == ' ' ? kVK_SPACE : kVK_NONE;
        OnKeyDown(mMouseX, mMouseY, IKeyPress(u, vk, shift, false, false));
      }
      break;
    default: break;
  }
}

void IGraphicsLinux::HideMouseCursor(bool hide, bool lock)
{
  if (mCursorHidden == hide) return;
  mCursorHidden = hide;
  mCursorLock = hide && lock;
  if (hide) SDL_HideCursor();
  else SDL_ShowCursor();
}

// ---- dialogs ------------------------------------------------------------------------------------------------

bool IGraphicsLinux::GetTextFromClipboard(WDL_String& str)
{
  char* s = SDL_GetClipboardText();
  str.Set(s ? s : "");
  SDL_free(s);
  return str.GetLength() > 0;
}

EMsgBoxResult IGraphicsLinux::ShowMessageBox(const char* str, const char* title, EMsgBoxType type, IMsgBoxCompletionHandlerFunc completionHandler)
{
  ReleaseMouseCapture();
  EMsgBoxResult r = kOK;
  if (type == kMB_OK) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, title, str, mWindow);
  else
  {
    const bool yesNo = type == kMB_YESNO || type == kMB_YESNOCANCEL;
    const SDL_MessageBoxButtonData b[2] = {{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, yesNo ? "No" : "Cancel"},
                                           {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, yesNo ? "Yes" : "OK"}};
    const SDL_MessageBoxData d = {SDL_MESSAGEBOX_INFORMATION, mWindow, title, str, 2, b, nullptr};
    int hit = 0;
    SDL_ShowMessageBox(&d, &hit);
    r = hit == 1 ? (yesNo ? kYES : kOK) : (yesNo ? kNO : kCANCEL);
  }
  if (completionHandler) completionHandler(r);
  return r;
}

namespace {
struct DialogResult
{
  std::atomic<bool> done{false};
  std::string path;
};

void SDLCALL DialogDone(void* user, const char* const* files, int)
{
  auto* r = (DialogResult*) user;   // may be another thread (the portal's)
  if (!files) fprintf(stderr, "kernamp: file dialog: %s\n", SDL_GetError());
  else if (files[0]) r->path = files[0];
  r->done.store(true, std::memory_order_release);
}
}

// The callers expect a blocking dialog: wait here (audio runs on its own thread).
std::string IGraphicsLinux::RunDialog(bool folder, bool save, const char* start, const char* ext)
{
  ReleaseMouseCapture();
  static DialogResult r;
  r.done = false;
  r.path.clear();
  std::string pattern = ext ? ext : "";
  std::replace(pattern.begin(), pattern.end(), ' ', ';');
  const SDL_DialogFileFilter filter = {pattern.c_str(), pattern.c_str()};
  const int nf = pattern.empty() ? 0 : 1;
  if (folder) SDL_ShowOpenFolderDialog(DialogDone, &r, mWindow, start, false);
  else if (save) SDL_ShowSaveFileDialog(DialogDone, &r, mWindow, nf ? &filter : nullptr, nf, start);
  else SDL_ShowOpenFileDialog(DialogDone, &r, mWindow, nf ? &filter : nullptr, nf, start, false);
  while (!r.done.load(std::memory_order_acquire) && !SDL_HasEvent(SDL_EVENT_QUIT))
  {
    SDL_PumpEvents();
    SDL_Delay(10);
  }
  SDL_FlushEvents(SDL_EVENT_FINGER_DOWN, SDL_EVENT_FINGER_CANCELED);   // taps meant for the dialog
  SDL_FlushEvents(SDL_EVENT_MOUSE_MOTION, SDL_EVENT_MOUSE_WHEEL);
  mTouches.clear();
  mPresentNeeded = true;
  return r.done ? r.path : std::string();
}

void IGraphicsLinux::PromptForFile(WDL_String& fileName, WDL_String& path, EFileAction action, const char* ext, IFileDialogCompletionHandlerFunc completionHandler)
{
  const std::string f = RunDialog(false, action == EFileAction::Save, path.GetLength() ? path.Get() : nullptr, ext);
  fileName.Set(f.c_str());
  path.Set(f.substr(0, f.find_last_of('/') + 1).c_str());
  if (completionHandler) completionHandler(fileName, path);
}

void IGraphicsLinux::PromptForDirectory(WDL_String& dir, IFileDialogCompletionHandlerFunc completionHandler)
{
  const std::string start = dir.Get();
  dir.Set(RunDialog(true, false, start.empty() ? nullptr : start.c_str(), nullptr).c_str());
  if (completionHandler) completionHandler(WDL_String(""), dir);
}

END_IGRAPHICS_NAMESPACE
END_IPLUG_NAMESPACE
