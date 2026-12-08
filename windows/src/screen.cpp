#include "screen.h"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <wincodec.h>

#include <algorithm>
#include <mutex>
#include <vector>

#include "config.h"
#include "session.h"
#include "util.h"

namespace rc {

namespace {

// GUIDs aqui para não depender de qual biblioteca do SDK as define.
const CLSID kClsidWicFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
const IID kIidWicFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
const GUID kContainerJpeg = {0x19e4a5aa, 0x5662, 0x4fc5, {0xa0, 0xc0, 0x17, 0x58, 0x02, 0x8e, 0x10, 0x57}};
const GUID kFormat24bppBgr = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0c}};

const int kShotOk = 0, kShotNoDesktop = 20, kShotCaptureFailed = 21, kShotEncodeFailed = 22, kShotWriteFailed = 23;

// Pixels reais da tela, mesmo com zoom (125%, 150%) e mesmo como SYSTEM.
void UsePhysicalPixels() {
  using SetCtx = void*(WINAPI*)(void*);
  auto set = reinterpret_cast<SetCtx>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
  if (set) set(reinterpret_cast<void*>(static_cast<INT_PTR>(-4)));  // PER_MONITOR_AWARE_V2
}

template <typename T>
void SafeRelease(T*& p) {
  if (p) p->Release();
  p = nullptr;
}

// Codifica pixels BGR de 24 bits (linhas de baixo para cima não; de cima para baixo) em JPEG.
bool EncodeJpeg(const BYTE* bits, int w, int h, int stride, int quality, std::string* out, std::string* error) {
  bool comInit = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  IWICImagingFactory* factory = nullptr;
  IWICBitmapEncoder* encoder = nullptr;
  IWICBitmapFrameEncode* frame = nullptr;
  IPropertyBag2* props = nullptr;
  IStream* stream = nullptr;
  bool ok = false;
  std::string step;
  do {
    step = "WIC";
    if (FAILED(CoCreateInstance(kClsidWicFactory, nullptr, CLSCTX_INPROC_SERVER, kIidWicFactory,
                                reinterpret_cast<void**>(&factory)))) break;
    step = "CreateStreamOnHGlobal";
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) break;
    step = "CreateEncoder";
    if (FAILED(factory->CreateEncoder(kContainerJpeg, nullptr, &encoder))) break;
    if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
    step = "CreateNewFrame";
    if (FAILED(encoder->CreateNewFrame(&frame, &props))) break;
    if (props) {
      PROPBAG2 opt{};
      opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
      VARIANT v;
      VariantInit(&v);
      v.vt = VT_R4;
      v.fltVal = std::clamp(quality, 30, 95) / 100.0f;
      props->Write(1, &opt, &v);
    }
    step = "Initialize";
    if (FAILED(frame->Initialize(props))) break;
    if (FAILED(frame->SetSize(w, h))) break;
    WICPixelFormatGUID fmt = kFormat24bppBgr;
    if (FAILED(frame->SetPixelFormat(&fmt)) || fmt != kFormat24bppBgr) {
      step = "formato de pixel";
      break;
    }
    step = "WritePixels";
    if (FAILED(frame->WritePixels(h, stride, stride * h, const_cast<BYTE*>(bits)))) break;
    step = "Commit";
    if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) break;
    HGLOBAL mem = nullptr;
    if (FAILED(GetHGlobalFromStream(stream, &mem))) break;
    STATSTG st{};
    stream->Stat(&st, STATFLAG_NONAME);
    const void* p = GlobalLock(mem);
    if (!p) break;
    out->assign(static_cast<const char*>(p), static_cast<size_t>(st.cbSize.QuadPart));
    GlobalUnlock(mem);
    ok = !out->empty();
  } while (false);
  SafeRelease(props);
  SafeRelease(frame);
  SafeRelease(encoder);
  SafeRelease(stream);
  SafeRelease(factory);
  if (comInit) CoUninitialize();
  if (!ok && error) *error = "falha ao gerar o JPEG (" + step + ")";
  return ok;
}

// Desenha o cursor do mouse (ajuda a ver onde um clique vai cair).
void DrawCursor(HDC dc, int originX, int originY) {
  CURSORINFO ci{};
  ci.cbSize = sizeof(ci);
  if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return;
  ICONINFO ii{};
  int hx = 0, hy = 0;
  if (GetIconInfo(ci.hCursor, &ii)) {
    hx = (int)ii.xHotspot;
    hy = (int)ii.yHotspot;
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
  }
  DrawIconEx(dc, ci.ptScreenPos.x - originX - hx, ci.ptScreenPos.y - originY - hy, ci.hCursor, 0, 0, 0, nullptr,
             DI_NORMAL);
}

// Tira a foto da tela do desktop desta thread.
bool CaptureToJpeg(int maxWidth, int quality, std::string* jpeg, std::string* error) {
  UsePhysicalPixels();
  int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
  int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  if (w <= 0 || h <= 0) {
    if (error) *error = "tela sem tamanho";
    return false;
  }
  maxWidth = std::clamp(maxWidth, 320, 3840);
  int ow = w, oh = h;
  if (ow > maxWidth) {
    oh = std::max(1, (int)((long long)h * maxWidth / w));
    ow = maxWidth;
  }

  HDC screen = GetDC(nullptr);
  if (!screen) {
    if (error) *error = LastErrorMessage("GetDC");
    return false;
  }
  auto makeDib = [&](int bw, int bh, BYTE** bits) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = bw;
    bi.bmiHeader.biHeight = -bh;  // de cima para baixo
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    void* p = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
    *bits = static_cast<BYTE*>(p);
    return bmp;
  };

  bool ok = false;
  HDC full = CreateCompatibleDC(screen);
  BYTE* fullBits = nullptr;
  HBITMAP fullBmp = makeDib(w, h, &fullBits);
  HDC scaledDc = nullptr;
  HBITMAP scaledBmp = nullptr;
  BYTE* scaledBits = nullptr;
  if (full && fullBmp) {
    HGDIOBJ oldFull = SelectObject(full, fullBmp);
    if (BitBlt(full, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT)) {
      DrawCursor(full, x, y);
      GdiFlush();
      const BYTE* outBits = fullBits;
      int outW = w, outH = h;
      if (ow != w) {
        scaledDc = CreateCompatibleDC(screen);
        scaledBmp = makeDib(ow, oh, &scaledBits);
        if (scaledDc && scaledBmp) {
          HGDIOBJ oldScaled = SelectObject(scaledDc, scaledBmp);
          SetStretchBltMode(scaledDc, HALFTONE);
          SetBrushOrgEx(scaledDc, 0, 0, nullptr);
          StretchBlt(scaledDc, 0, 0, ow, oh, full, 0, 0, w, h, SRCCOPY);
          GdiFlush();
          SelectObject(scaledDc, oldScaled);
          outBits = scaledBits;
          outW = ow;
          outH = oh;
        }
      }
      int stride = ((outW * 3) + 3) & ~3;
      ok = EncodeJpeg(outBits, outW, outH, stride, quality, jpeg, error);
    } else if (error) {
      *error = LastErrorMessage("BitBlt");
    }
    SelectObject(full, oldFull);
  } else if (error) {
    *error = "sem memória para a imagem";
  }
  if (scaledBmp) DeleteObject(scaledBmp);
  if (scaledDc) DeleteDC(scaledDc);
  if (fullBmp) DeleteObject(fullBmp);
  if (full) DeleteDC(full);
  ReleaseDC(nullptr, screen);
  return ok;
}

std::mutex g_shotMutex;

}  // namespace

int RunScreenshotHelper(int maxWidth, int quality, const std::wstring& outPath) {
  // A tela que está na frente: a de bloqueio (Winlogon) ou a do usuário (Default).
  HDESK desk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
  if (!desk || !SetThreadDesktop(desk)) return kShotNoDesktop;
  std::string jpeg, err;
  if (!CaptureToJpeg(maxWidth, quality, &jpeg, &err)) {
    WriteWholeFile(outPath + L".err", err);
    return err.rfind("falha ao gerar", 0) == 0 ? kShotEncodeFailed : kShotCaptureFailed;
  }
  return WriteWholeFile(outPath, jpeg) ? kShotOk : kShotWriteFailed;
}

bool CaptureScreen(int maxWidth, int quality, std::string* jpeg, std::string* error) {
  std::lock_guard<std::mutex> lock(g_shotMutex);
  if (!IsLocalSystem()) {
    // Modo de teste (RemoteControl run): o próprio processo vê a tela.
    return CaptureToJpeg(maxWidth, quality, jpeg, error);
  }
  DWORD session = ConsoleSessionId();
  if (session == 0xFFFFFFFF) {
    if (error) *error = "nenhuma tela ativa no PC";
    return false;
  }
  std::wstring path = DataDir() + L"\\screen.jpg";
  DeleteFileW(path.c_str());
  DeleteFileW((path + L".err").c_str());
  std::wstring args = L"--screenshot " + std::to_wstring(maxWidth) + L" " + std::to_wstring(quality) + L" \"" +
                      path + L"\"";
  LaunchResult r = RunSelfAsSystem(session, args, L"winsta0\\winlogon", "", 15000);
  if (!r.ok) {
    if (error) *error = r.timedOut ? "o auxiliar demorou demais" : r.error;
    return false;
  }
  if (r.exitCode != kShotOk) {
    std::string detail;
    ReadWholeFile(path + L".err", &detail);
    DeleteFileW((path + L".err").c_str());
    if (error) {
      *error = r.exitCode == kShotNoDesktop ? "não consegui acessar a tela"
               : !detail.empty()            ? detail
                                            : "o auxiliar terminou com código " + std::to_string(r.exitCode);
    }
    return false;
  }
  bool ok = ReadWholeFile(path, jpeg) && !jpeg->empty();
  DeleteFileW(path.c_str());
  if (!ok && error) *error = "a imagem não foi gravada";
  return ok;
}

}  // namespace rc
