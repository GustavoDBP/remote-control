// Auxiliar do streaming: roda como SYSTEM na sessão do console, no desktop que está na frente
// (tela de bloqueio ou área de trabalho). Captura a tela com GDI, codifica em H.264 com o
// codificador do Media Foundation e injeta o mouse e o teclado que chegam do celular.
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "stream.h"
#include "util.h"

namespace rc {

namespace {

// GUIDs aqui para não depender de qual biblioteca do SDK as define.
const CLSID kClsidH264Encoder = {0x6ca50344, 0x051a, 0x4ded, {0x97, 0x79, 0xa4, 0x33, 0x05, 0x16, 0x5e, 0x35}};
const IID kIidCodecApi = {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};
const IID kIidTransform = {0xbf94c121, 0x5b05, 0x4e6f, {0x80, 0x00, 0xba, 0x59, 0x89, 0x61, 0x41, 0x4d}};
const GUID kApiLowLatency = {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
const GUID kApiRateControl = {0x1c0608e9, 0x370c, 0x4710, {0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23}};
const GUID kApiMeanBitRate = {0xf7222374, 0x2144, 0x4815, {0xb5, 0x50, 0xa3, 0x7f, 0x8e, 0x12, 0xee, 0x52}};
const GUID kApiGopSize = {0x95f31b26, 0x95a4, 0x41aa, {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};
const GUID kApiBFrames = {0x8d390aac, 0xdc5c, 0x4200, {0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2}};
const GUID kApiForceKey = {0x398c1b98, 0x8353, 0x475a, {0x9e, 0xf2, 0x8f, 0x26, 0x5d, 0x26, 0x03, 0x45}};

template <typename T>
void SafeRelease(T*& p) {
  if (p) p->Release();
  p = nullptr;
}

using Clock = std::chrono::steady_clock;
double MsSince(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

// Pixels reais (sem a escala de 125%/150%), para a captura e o mouse baterem com a tela.
void UsePhysicalPixels() {
  using SetCtx = void*(WINAPI*)(void*);
  auto set = reinterpret_cast<SetCtx>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
  if (set) set(reinterpret_cast<void*>(static_cast<INT_PTR>(-4)));  // PER_MONITOR_AWARE_V2
}

std::wstring DesktopName(HDESK d) {
  wchar_t name[256] = L"";
  DWORD needed = 0;
  if (!d || !GetUserObjectInformationW(d, UOI_NAME, name, sizeof(name), &needed)) return L"";
  return name;
}

std::wstring InputDesktopName() {
  HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  std::wstring n = DesktopName(d);
  if (d) CloseDesktop(d);
  return n;
}

// ---------------------------------------------------------------------------------------------
// Captura

struct Capturer {
  int vx = 0, vy = 0, vw = 0, vh = 0;  // tela inteira (todas as telas), em pixels reais
  int ow = 0, oh = 0;                  // tamanho do vídeo
  HDC mem = nullptr;
  HBITMAP dib = nullptr;
  HGDIOBJ old = nullptr;
  uint8_t* bits = nullptr;  // BGRA, de cima para baixo
  POINT cursor{-1, -1};     // onde estava o cursor na última captura

  ~Capturer() {
    if (mem && old) SelectObject(mem, old);
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
  }

  bool Init(int maxWidth, std::string* error) {
    vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw < 16 || vh < 16) return *error = "tela sem tamanho", false;
    // O codificador quer largura múltipla de 16 e altura par.
    ow = std::min(vw, std::clamp(maxWidth, 320, 3840)) & ~15;
    oh = (int)((long long)vh * ow / vw) & ~1;
    if (oh < 16) return *error = "tela muito baixa", false;

    HDC screen = GetDC(nullptr);
    if (!screen) return *error = LastErrorMessage("GetDC"), false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = ow;
    bi.bmiHeader.biHeight = -oh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* p = nullptr;
    mem = CreateCompatibleDC(screen);
    dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!mem || !dib || !p) return *error = "sem memória para a imagem", false;
    bits = static_cast<uint8_t*>(p);
    old = SelectObject(mem, dib);
    SetStretchBltMode(mem, ow == vw ? COLORONCOLOR : HALFTONE);
    SetBrushOrgEx(mem, 0, 0, nullptr);
    return true;
  }

  bool SizeChanged() const {
    return GetSystemMetrics(SM_XVIRTUALSCREEN) != vx || GetSystemMetrics(SM_YVIRTUALSCREEN) != vy ||
           GetSystemMetrics(SM_CXVIRTUALSCREEN) != vw || GetSystemMetrics(SM_CYVIRTUALSCREEN) != vh;
  }

  void DrawCursor() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci)) return;
    cursor = ci.ptScreenPos;
    if (!(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return;
    ICONINFO ii{};
    int hx = 0, hy = 0, cw = 32, ch = 32;
    if (GetIconInfo(ci.hCursor, &ii)) {
      hx = (int)ii.xHotspot;
      hy = (int)ii.yHotspot;
      BITMAP bm{};
      if (ii.hbmColor && GetObject(ii.hbmColor, sizeof(bm), &bm)) {
        cw = bm.bmWidth;
        ch = bm.bmHeight;
      } else if (ii.hbmMask && GetObject(ii.hbmMask, sizeof(bm), &bm)) {
        cw = bm.bmWidth;
        ch = bm.bmHeight / 2;  // máscara monocromática: AND em cima, XOR embaixo
      }
      if (ii.hbmMask) DeleteObject(ii.hbmMask);
      if (ii.hbmColor) DeleteObject(ii.hbmColor);
    }
    double s = (double)ow / vw;
    int x = (int)((ci.ptScreenPos.x - vx - hx) * s), y = (int)((ci.ptScreenPos.y - vy - hy) * s);
    DrawIconEx(mem, x, y, ci.hCursor, std::max(8, (int)(cw * s)), std::max(8, (int)(ch * s)), 0, nullptr,
               DI_NORMAL);
  }

  bool Grab() {
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    BOOL ok = ow == vw && oh == vh ? BitBlt(mem, 0, 0, ow, oh, screen, vx, vy, SRCCOPY | CAPTUREBLT)
                                   : StretchBlt(mem, 0, 0, ow, oh, screen, vx, vy, vw, vh, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, screen);
    if (!ok) return false;
    DrawCursor();
    GdiFlush();
    return true;
  }
};

// BGRA -> NV12 (BT.601, faixa limitada: o padrão que os decodificadores esperam).
void BgraToNv12(const uint8_t* bgra, int w, int h, uint8_t* nv12) {
  uint8_t* yPlane = nv12;
  uint8_t* uv = nv12 + (size_t)w * h;
  for (int y = 0; y < h; y += 2) {
    const uint8_t* r0 = bgra + (size_t)y * w * 4;
    const uint8_t* r1 = r0 + (size_t)w * 4;
    uint8_t* y0 = yPlane + (size_t)y * w;
    uint8_t* y1 = y0 + w;
    uint8_t* uvRow = uv + (size_t)(y / 2) * w;
    for (int x = 0; x < w; x += 2) {
      int sb = 0, sg = 0, sr = 0;
      const uint8_t* px[4] = {r0 + x * 4, r0 + x * 4 + 4, r1 + x * 4, r1 + x * 4 + 4};
      uint8_t* out[4] = {y0 + x, y0 + x + 1, y1 + x, y1 + x + 1};
      for (int k = 0; k < 4; ++k) {
        int b = px[k][0], g = px[k][1], r = px[k][2];
        *out[k] = (uint8_t)(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        sb += b;
        sg += g;
        sr += r;
      }
      sb >>= 2;
      sg >>= 2;
      sr >>= 2;
      uvRow[x] = (uint8_t)(((-38 * sr - 74 * sg + 112 * sb + 128) >> 8) + 128);
      uvRow[x + 1] = (uint8_t)(((112 * sr - 94 * sg - 18 * sb + 128) >> 8) + 128);
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Codificador H.264 (o do próprio Windows, por software; existe desde o Windows 7).

struct EncodedFrame {
  std::string data;  // Annex-B
  bool key = false;
  int64_t pts100ns = 0;
};

class H264Encoder {
 public:
  ~H264Encoder() {
    if (mft_) {
      mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
      mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }
    SafeRelease(codec_);
    SafeRelease(mft_);
  }

  bool Init(int w, int h, int fps, int kbps, std::string* error, std::string* notes) {
    w_ = w;
    h_ = h;
    fps_ = fps;
    HRESULT hr = CoCreateInstance(kClsidH264Encoder, nullptr, CLSCTX_INPROC_SERVER, kIidTransform,
                                  reinterpret_cast<void**>(&mft_));
    if (FAILED(hr)) return Fail(error, "o codificador H.264 do Windows não está disponível", hr);

    if (SUCCEEDED(mft_->QueryInterface(kIidCodecApi, reinterpret_cast<void**>(&codec_)))) {
      // Antes dos tipos de mídia: alguns valores só valem se vierem antes.
      SetApi(kApiRateControl, VT_UI4, 0, notes);  // CBR
      SetApi(kApiMeanBitRate, VT_UI4, (ULONG)kbps * 1000, notes);
      SetApi(kApiGopSize, VT_UI4, (ULONG)fps * 2, notes);  // quadro-chave a cada 2 s
      SetApi(kApiBFrames, VT_UI4, 0, notes);
      SetApi(kApiLowLatency, VT_BOOL, 1, notes);
    }

    IMFMediaType* out = nullptr;
    IMFMediaType* in = nullptr;
    MFCreateMediaType(&out);
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)kbps * 1000);
    MFSetAttributeSize(out, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(out, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(out, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_MPEG2_PROFILE, 66);  // Baseline: sem quadros B, decodifica em qualquer celular
    hr = mft_->SetOutputType(0, out, 0);
    SafeRelease(out);
    if (FAILED(hr)) return Fail(error, "o codificador recusou o formato de saída", hr);

    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(in, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(in, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(in, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = mft_->SetInputType(0, in, 0);
    SafeRelease(in);
    if (FAILED(hr)) return Fail(error, "o codificador recusou o formato de entrada", hr);

    MFT_OUTPUT_STREAM_INFO info{};
    mft_->GetOutputStreamInfo(0, &info);
    providesSamples_ = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    outSize_ = std::max<DWORD>(info.cbSize, (DWORD)(w * h * 3 / 2 + 4096));

    mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
  }

  bool Encode(const uint8_t* nv12, int64_t pts100ns, bool forceKey, std::vector<EncodedFrame>* frames,
              std::string* error) {
    if (forceKey && codec_) {
      VARIANT v;
      VariantInit(&v);
      v.vt = VT_UI4;
      v.ulVal = 1;
      codec_->SetValue(&kApiForceKey, &v);
    }
    const DWORD size = (DWORD)(w_ * h_ * 3 / 2);
    IMFMediaBuffer* buf = nullptr;
    IMFSample* sample = nullptr;
    if (FAILED(MFCreateMemoryBuffer(size, &buf))) return Fail(error, "sem memória", E_OUTOFMEMORY);
    BYTE* p = nullptr;
    buf->Lock(&p, nullptr, nullptr);
    memcpy(p, nv12, size);
    buf->Unlock();
    buf->SetCurrentLength(size);
    MFCreateSample(&sample);
    sample->AddBuffer(buf);
    sample->SetSampleTime(pts100ns);
    sample->SetSampleDuration(10000000LL / fps_);
    SafeRelease(buf);

    HRESULT hr = mft_->ProcessInput(0, sample, 0);
    if (hr == MF_E_NOTACCEPTING) {
      if (!Drain(frames, error)) return SafeRelease(sample), false;
      hr = mft_->ProcessInput(0, sample, 0);
    }
    SafeRelease(sample);
    if (FAILED(hr)) return Fail(error, "falha ao codificar", hr);
    return Drain(frames, error);
  }

 private:
  bool Fail(std::string* error, const std::string& msg, HRESULT hr) {
    char code[16];
    snprintf(code, sizeof(code), "0x%08lX", (unsigned long)hr);
    if (error) *error = msg + " (" + code + ")";
    return false;
  }

  void SetApi(const GUID& api, VARTYPE vt, ULONG value, std::string* notes) {
    VARIANT v;
    VariantInit(&v);
    v.vt = vt;
    if (vt == VT_BOOL) v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    else v.ulVal = value;
    HRESULT hr = codec_->SetValue(&api, &v);
    if (FAILED(hr) && notes) {
      char buf[64];
      snprintf(buf, sizeof(buf), "ajuste %08lX recusado (0x%08lX); ", (unsigned long)api.Data1, (unsigned long)hr);
      *notes += buf;
    }
  }

  bool Drain(std::vector<EncodedFrame>* frames, std::string* error) {
    for (int guard = 0; guard < 16; ++guard) {
      MFT_OUTPUT_DATA_BUFFER ob{};
      ob.dwStreamID = 0;
      IMFSample* outSample = nullptr;
      if (!providesSamples_) {
        IMFMediaBuffer* ob_buf = nullptr;
        if (FAILED(MFCreateMemoryBuffer(outSize_, &ob_buf))) return Fail(error, "sem memória", E_OUTOFMEMORY);
        MFCreateSample(&outSample);
        outSample->AddBuffer(ob_buf);
        SafeRelease(ob_buf);
        ob.pSample = outSample;
      }
      DWORD status = 0;
      HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
      if (ob.pEvents) ob.pEvents->Release();
      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
        SafeRelease(outSample);
        return true;
      }
      if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        SafeRelease(outSample);
        IMFMediaType* t = nullptr;
        if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &t))) {
          mft_->SetOutputType(0, t, 0);
          SafeRelease(t);
        }
        continue;
      }
      if (FAILED(hr)) {
        SafeRelease(outSample);
        return Fail(error, "falha ao tirar o vídeo do codificador", hr);
      }
      IMFSample* got = ob.pSample;
      if (got) {
        IMFMediaBuffer* cb = nullptr;
        if (SUCCEEDED(got->ConvertToContiguousBuffer(&cb))) {
          BYTE* p = nullptr;
          DWORD len = 0;
          if (SUCCEEDED(cb->Lock(&p, nullptr, &len))) {
            EncodedFrame f;
            f.data.assign(reinterpret_cast<const char*>(p), len);
            cb->Unlock();
            f.key = MFGetAttributeUINT32(got, MFSampleExtension_CleanPoint, 0) != 0;
            LONGLONG t = 0;
            got->GetSampleTime(&t);
            f.pts100ns = t;
            if (!f.data.empty()) frames->push_back(std::move(f));
          }
          SafeRelease(cb);
        }
      }
      if (got != outSample) SafeRelease(got);
      SafeRelease(outSample);
    }
    return true;
  }

  IMFTransform* mft_ = nullptr;
  ICodecAPI* codec_ = nullptr;
  int w_ = 0, h_ = 0, fps_ = 20;
  bool providesSamples_ = false;
  DWORD outSize_ = 0;
};

// Há SPS (7), PPS (8) e IDR (5) no Annex-B? Usado no teste.
void CountNals(const std::string& d, int* sps, int* pps, int* idr) {
  for (size_t i = 0; i + 3 < d.size(); ++i) {
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      int t = d[i + 3] & 0x1f;
      if (t == 7) ++*sps;
      if (t == 8) ++*pps;
      if (t == 5) ++*idr;
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Saída (stdout -> serviço -> celular)

std::mutex g_outMu;
std::atomic<bool> g_quit{false};
std::atomic<bool> g_wantKey{true};
// Quadros mandados e confirmados pelo app (modo "ack"). Limita quantos ficam a caminho.
std::atomic<bool> g_ackMode{false};
std::atomic<uint32_t> g_sentFrames{0};
std::atomic<uint32_t> g_ackedFrames{0};

bool WriteAll(HANDLE h, const void* data, size_t len) {
  const char* p = static_cast<const char*>(data);
  while (len > 0) {
    DWORD n = 0;
    if (!WriteFile(h, p, (DWORD)std::min<size_t>(len, 1 << 20), &n, nullptr) || n == 0) return false;
    p += n;
    len -= n;
  }
  return true;
}

bool SendMsg(int type, const std::string& header, const std::string& payload) {
  std::string msg;
  uint32_t len = (uint32_t)(header.size() + payload.size());
  msg.reserve(5 + len);
  msg.push_back((char)type);
  for (int s = 24; s >= 0; s -= 8) msg.push_back((char)((len >> s) & 0xff));
  msg += header;
  msg += payload;
  std::lock_guard<std::mutex> lock(g_outMu);
  if (!WriteAll(GetStdHandle(STD_OUTPUT_HANDLE), msg.data(), msg.size())) {
    g_quit = true;
    return false;
  }
  return true;
}

void SendJsonMsg(int type, const json& j) { SendMsg(type, "", j.dump()); }

// Posição do cursor (0..65535 sobre a tela inteira): o app usa para acompanhar o cursor com zoom.
void SendCursor(int x, int y, int vx, int vy, int vw, int vh) {
  auto norm = [](int v, int origin, int size) {
    return (uint16_t)std::clamp((long long)(v - origin) * 65535 / std::max(1, size - 1), 0LL, 65535LL);
  };
  uint16_t nx = norm(x, vx, vw), ny = norm(y, vy, vh);
  std::string p{(char)(nx >> 8), (char)(nx & 0xff), (char)(ny >> 8), (char)(ny & 0xff)};
  SendMsg(stream::kCursor, "", p);
}

void SendVideo(const EncodedFrame& f) {
  std::string h;
  h.push_back(f.key ? 1 : 0);
  uint64_t us = (uint64_t)(f.pts100ns / 10);
  for (int s = 56; s >= 0; s -= 8) h.push_back((char)((us >> s) & 0xff));
  if (SendMsg(stream::kVideo, h, f.data)) ++g_sentFrames;
}

// ---------------------------------------------------------------------------------------------
// Entrada (celular -> serviço -> stdin): mouse e teclado

class InputInjector {
 public:
  void Handle(int type, const std::vector<uint8_t>& p) {
    SyncDesktop();
    auto u16 = [&](size_t i) { return (uint16_t)((p[i] << 8) | p[i + 1]); };
    switch (type) {
      case stream::kMouseAbs:
        if (p.size() >= 4) MoveAbs(u16(0), u16(2));
        break;
      case stream::kMouseRel:
        if (p.size() >= 4) MoveRel((int16_t)u16(0), (int16_t)u16(2));
        break;
      case stream::kButton:
        if (p.size() >= 2) Button(p[0], p[1] != 0);
        break;
      case stream::kWheel:
        if (p.size() >= 3) Wheel((int16_t)u16(0), p[2] != 0);
        break;
      case stream::kKey:
        if (p.size() >= 5) Key(u16(0), u16(2), p[4]);
        break;
      case stream::kText:
        Text(std::string(p.begin(), p.end()));
        break;
      default:
        break;
    }
  }

 private:
  // A thread precisa estar no desktop da frente (tela de bloqueio ou área de trabalho) para o
  // Windows aceitar as teclas. Confere de vez em quando e quando uma injeção falha.
  void SyncDesktop(bool force = false) {
    auto now = Clock::now();
    if (!force && now - lastCheck_ < std::chrono::milliseconds(300)) return;
    lastCheck_ = now;
    HDESK d = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!d) return;
    std::wstring name = DesktopName(d);
    if (name != current_) {
      if (SetThreadDesktop(d)) {
        if (desk_) CloseDesktop(desk_);
        desk_ = d;
        current_ = name;
        UsePhysicalPixels();
        return;
      }
    }
    CloseDesktop(d);
  }

  void Send(INPUT* in, UINT n) {
    if (SendInput(n, in, sizeof(INPUT)) != n) {
      SyncDesktop(true);
      SendInput(n, in, sizeof(INPUT));
    }
  }

  void MoveAbs(int x, int y) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = x;
    in.mi.dy = y;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    Send(&in, 1);
    lastMove_ = Clock::now();
  }

  // Relativo sem a aceleração do Windows: soma ao ponto atual e manda como absoluto.
  void MoveRel(int dx, int dy) {
    POINT pt{};
    GetCursorPos(&pt);
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = std::max(2, GetSystemMetrics(SM_CXVIRTUALSCREEN)), vh = std::max(2, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    int x = std::clamp((int)pt.x + dx, vx, vx + vw - 1), y = std::clamp((int)pt.y + dy, vy, vy + vh - 1);
    MoveAbs((int)((long long)(x - vx) * 65535 / (vw - 1)), (int)((long long)(y - vy) * 65535 / (vh - 1)));
  }

  // O Windows 11 (barra de tarefas, menus, apps novos) ignora clique que chega todo de uma vez:
  // o cursor precisa "pousar" antes de apertar, e o botão ficar apertado um instante.
  static void WaitSince(Clock::time_point since, int ms) {
    auto left = std::chrono::milliseconds(ms) - (Clock::now() - since);
    if (left > std::chrono::milliseconds(0)) std::this_thread::sleep_for(left);
  }

  void Button(int b, bool down) {
    if (b < 0 || b > 2) return;
    WaitSince(down ? lastMove_ : lastDown_[b], down ? 30 : 60);
    if (down) lastDown_[b] = Clock::now();
    INPUT in{};
    in.type = INPUT_MOUSE;
    if (b == 0) in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    else if (b == 1) in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    else if (b == 2) in.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    else return;
    Send(&in, 1);
  }

  void Wheel(int delta, bool horizontal) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    in.mi.mouseData = (DWORD)delta;
    Send(&in, 1);
  }

  void Key(int vk, int scan, int flags) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    bool down = flags & 1;
    if ((flags & 4) && scan) {
      in.ki.wScan = (WORD)scan;
      in.ki.dwFlags = KEYEVENTF_SCANCODE;
    } else {
      if (!vk) return;
      in.ki.wVk = (WORD)vk;
      in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    }
    if (flags & 2) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (!down) in.ki.dwFlags |= KEYEVENTF_KEYUP;
    Send(&in, 1);
  }

  void TapVk(WORD vk) {
    INPUT in[2]{};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    Send(in, 2);
  }

  void Text(const std::string& utf8) {
    for (wchar_t c : Wide(utf8)) {
      if (c == L'\n' || c == L'\r') {
        TapVk(VK_RETURN);
        continue;
      }
      if (c == L'\t') {
        TapVk(VK_TAB);
        continue;
      }
      INPUT in[2]{};
      in[0].type = in[1].type = INPUT_KEYBOARD;
      in[0].ki.wScan = in[1].ki.wScan = c;
      in[0].ki.dwFlags = KEYEVENTF_UNICODE;
      in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
      Send(in, 2);
    }
  }

  HDESK desk_ = nullptr;
  std::wstring current_;
  Clock::time_point lastMove_{}, lastDown_[3]{};
  Clock::time_point lastCheck_{};
};

bool ReadExact(HANDLE h, void* buf, size_t len) {
  char* p = static_cast<char*>(buf);
  while (len > 0) {
    DWORD n = 0;
    if (!ReadFile(h, p, (DWORD)len, &n, nullptr) || n == 0) return false;
    p += n;
    len -= n;
  }
  return true;
}

void InputLoop() {
  UsePhysicalPixels();
  HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
  InputInjector inj;
  std::vector<uint8_t> payload;
  for (;;) {
    uint8_t hdr[3];
    if (!ReadExact(in, hdr, 3)) break;
    size_t len = ((size_t)hdr[1] << 8) | hdr[2];
    payload.resize(len);
    if (len && !ReadExact(in, payload.data(), len)) break;
    switch (hdr[0]) {
      case stream::kKeyframe:
        g_wantKey = true;
        break;
      case stream::kPing:
        SendMsg(stream::kPong, "", std::string(payload.begin(), payload.end()));
        break;
      case stream::kAck:
        if (payload.size() >= 4) {
          g_ackedFrames = ((uint32_t)payload[0] << 24) | ((uint32_t)payload[1] << 16) | ((uint32_t)payload[2] << 8) |
                          (uint32_t)payload[3];
        }
        break;
      default:
        inj.Handle(hdr[0], payload);
    }
  }
  g_quit = true;  // o serviço fechou a conexão
}

// ---------------------------------------------------------------------------------------------
// Vídeo

struct Params {
  int maxWidth = 1280, fps = 20, kbps = 4000;
};

std::atomic<bool> g_fatal{false};

// Uma sessão de vídeo num desktop. Termina quando o desktop da frente muda (bloqueio/desbloqueio)
// ou o tamanho da tela muda; aí começa outra numa thread nova.
void VideoSession(HDESK desk, std::wstring name, Params prm) {
  if (!SetThreadDesktop(desk)) {
    Sleep(300);
    return;
  }
  UsePhysicalPixels();
  bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  {
    std::string err, notes;
    Capturer cap;
    if (!cap.Init(prm.maxWidth, &err)) {
      SendJsonMsg(stream::kError, {{"message", "Não consegui capturar a tela: " + err}});
      Sleep(1000);
    } else {
      H264Encoder enc;
      if (!enc.Init(cap.ow, cap.oh, prm.fps, prm.kbps, &err, &notes)) {
        SendJsonMsg(stream::kError, {{"message", "Não consegui iniciar o vídeo: " + err}});
        g_fatal = true;
      } else {
        SendJsonMsg(stream::kInfo, {{"width", cap.ow},
                                    {"height", cap.oh},
                                    {"screen_width", cap.vw},
                                    {"screen_height", cap.vh},
                                    {"desktop", Utf8(name)}});
        g_wantKey = true;
        std::vector<uint8_t> nv12((size_t)cap.ow * cap.oh * 3 / 2), prev;
        std::vector<EncodedFrame> frames;
        auto start = Clock::now();
        auto lastEncode = start - std::chrono::seconds(10);
        auto lastChange = start;
        auto lastDeskCheck = start;
        const auto interval = std::chrono::microseconds(1000000 / prm.fps);
        // Quadros que podem estar a caminho ao mesmo tempo (~1/3 de segundo de vídeo).
        const uint32_t window = (uint32_t)std::max(4, prm.fps / 3);
        int failures = 0;
        POINT sentCursor{-1, -1};
        while (!g_quit) {
          auto t0 = Clock::now();
          if (t0 - lastDeskCheck > std::chrono::milliseconds(250)) {
            lastDeskCheck = t0;
            if (InputDesktopName() != name || cap.SizeChanged()) break;
          }
          if (g_ackMode && g_sentFrames - g_ackedFrames >= window) {
            // Rede lenta: espera o app receber o que já foi. Assim o atraso não acumula.
            Sleep(5);
            continue;
          }
          if (!cap.Grab()) {
            if (++failures > 10) break;  // o desktop deve ter mudado
            Sleep(100);
            continue;
          }
          failures = 0;
          if (cap.cursor.x != sentCursor.x || cap.cursor.y != sentCursor.y) {
            sentCursor = cap.cursor;
            SendCursor(sentCursor.x, sentCursor.y, cap.vx, cap.vy, cap.vw, cap.vh);
          }
          BgraToNv12(cap.bits, cap.ow, cap.oh, nv12.data());
          bool key = g_wantKey.exchange(false);
          // Tela parada: não codifica de novo (economiza CPU), mas manda algo a cada segundo.
          bool same = !key && prev.size() == nv12.size() && memcmp(prev.data(), nv12.data(), nv12.size()) == 0;
          if (!same) lastChange = t0;
          // Depois de uma mudança, segue mandando quadros por 1 s: muitos celulares seguram alguns quadros
          // no decodificador e só mostram a imagem nova quando chegam outros atrás dela.
          if (!same || t0 - lastChange < std::chrono::seconds(1) || t0 - lastEncode > std::chrono::seconds(1)) {
            int64_t pts = std::chrono::duration_cast<std::chrono::microseconds>(t0 - start).count() * 10;
            frames.clear();
            if (!enc.Encode(nv12.data(), pts, key, &frames, &err)) {
              SendJsonMsg(stream::kError, {{"message", "Erro no vídeo: " + err}});
              g_fatal = true;
              break;
            }
            for (const auto& f : frames) SendVideo(f);
            lastEncode = t0;
            prev.swap(nv12);
            nv12.resize(prev.size());
          }
          auto spent = Clock::now() - t0;
          if (spent < interval) std::this_thread::sleep_for(interval - spent);
        }
      }
    }
  }
  if (com) CoUninitialize();
}

}  // namespace

int RunStreamHelper(int maxWidth, int fps, int kbps, bool ack) {
  g_ackMode = ack;
  Params prm;
  prm.maxWidth = std::clamp(maxWidth, 320, 3840);
  prm.fps = std::clamp(fps, 5, 60);
  prm.kbps = std::clamp(kbps, 300, 50000);
  if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
    SendJsonMsg(stream::kError, {{"message", "O Media Foundation (vídeo do Windows) não está disponível."}});
    return 2;
  }
  std::thread(InputLoop).detach();
  while (!g_quit && !g_fatal) {
    HDESK d = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!d) {
      Sleep(300);
      continue;
    }
    std::thread t(VideoSession, d, DesktopName(d), prm);
    t.join();
    CloseDesktop(d);
  }
  MFShutdown();
  return g_fatal ? 3 : 0;
}

int RunStreamSelfTest(const std::wstring& outPath, int seconds) {
  // Mostra no stdout e grava em <arquivo>.txt (um programa de janela nem sempre tem console).
  std::string report;
  auto print = [&](const std::string& s) {
    DWORD n = 0;
    std::string line = s + "\r\n";
    report += line;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line.data(), (DWORD)line.size(), &n, nullptr);
    WriteWholeFile(outPath + L".txt", report);
  };
  UsePhysicalPixels();
  if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return print("MFStartup falhou"), 2;
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  int rc = 0;
  {
    std::string err, notes;
    Capturer cap;
    if (!cap.Init(1280, &err)) {
      print("captura: " + err);
      return 3;
    }
    print("tela " + std::to_string(cap.vw) + "x" + std::to_string(cap.vh) + " -> vídeo " + std::to_string(cap.ow) +
          "x" + std::to_string(cap.oh));
    H264Encoder enc;
    if (!enc.Init(cap.ow, cap.oh, 20, 4000, &err, &notes)) {
      print("codificador: " + err);
      return 4;
    }
    if (!notes.empty()) print("avisos do codificador: " + notes);
    std::string all;
    std::vector<uint8_t> nv12((size_t)cap.ow * cap.oh * 3 / 2);
    std::vector<EncodedFrame> frames;
    int total = seconds * 20, grabbed = 0, synthetic = 0, keys = 0, outFrames = 0;
    double tGrab = 0, tConv = 0, tEnc = 0;
    for (int i = 0; i < total; ++i) {
      auto t0 = Clock::now();
      bool ok = cap.Grab();
      tGrab += MsSince(t0);
      // Sem tela de verdade (ex.: servidor de CI), desenha um quadro de teste que se mexe.
      bool blank = true;
      if (ok) {
        for (size_t k = 0; k < (size_t)cap.ow * cap.oh * 4 && blank; k += 4 * 97) blank = cap.bits[k] == 0 && cap.bits[k + 1] == 0 && cap.bits[k + 2] == 0;
      }
      if (!ok || blank) {
        ++synthetic;
        for (int y = 0; y < cap.oh; ++y) {
          for (int x = 0; x < cap.ow; ++x) {
            uint8_t* p = cap.bits + ((size_t)y * cap.ow + x) * 4;
            bool box = x > i * 12 % cap.ow && x < i * 12 % cap.ow + 120 && y > 200 && y < 320;
            p[0] = box ? 255 : (uint8_t)(x * 255 / cap.ow);
            p[1] = box ? 255 : (uint8_t)(y * 255 / cap.oh);
            p[2] = box ? 255 : 80;
          }
        }
      } else {
        ++grabbed;
      }
      auto t1 = Clock::now();
      BgraToNv12(cap.bits, cap.ow, cap.oh, nv12.data());
      tConv += MsSince(t1);
      auto t2 = Clock::now();
      frames.clear();
      if (!enc.Encode(nv12.data(), (int64_t)i * 500000, i == total / 2, &frames, &err)) {
        print("codificar: " + err);
        rc = 5;
        break;
      }
      tEnc += MsSince(t2);
      for (const auto& f : frames) {
        all += f.data;
        keys += f.key ? 1 : 0;
        ++outFrames;
      }
    }
    int sps = 0, pps = 0, idr = 0;
    CountNals(all, &sps, &pps, &idr);
    char line[256];
    snprintf(line, sizeof(line),
             "quadros: %d capturados, %d de teste, %d codificados (%d chave) | SPS %d, PPS %d, IDR %d | %zu bytes",
             grabbed, synthetic, outFrames, keys, sps, pps, idr, all.size());
    print(line);
    snprintf(line, sizeof(line), "tempo médio por quadro: captura %.1f ms, conversão %.1f ms, codificação %.1f ms",
             tGrab / total, tConv / total, tEnc / total);
    print(line);
    if (!WriteWholeFile(outPath, all)) print("não consegui gravar " + Utf8(outPath));
    if (rc == 0 && (outFrames == 0 || sps == 0 || idr == 0)) rc = 6;
  }
  CoUninitialize();
  MFShutdown();
  print(rc == 0 ? "OK" : "FALHOU");
  return rc;
}

}  // namespace rc
