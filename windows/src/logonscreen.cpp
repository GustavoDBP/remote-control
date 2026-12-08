#include "logonscreen.h"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <uiautomationclient.h>

#include <algorithm>
#include <cstdlib>

#include "util.h"

namespace rc {

namespace {

// GUIDs aqui para não depender de qual biblioteca do SDK as define.
const CLSID kClsidUia = {0xff48dba4, 0x60ef, 0x4201, {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
const IID kIidUia = {0x30cbe57d, 0xd9d0, 0x452a, {0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee}};
const IID kIidInvoke = {0xfb377fbe, 0x8ea6, 0x46d5, {0x9c, 0x73, 0x64, 0x99, 0x64, 0x2d, 0x30, 0x59}};
const IID kIidSelectionItem = {0xa8efa66a, 0x0fda, 0x421a, {0x91, 0x94, 0x38, 0x02, 0x1f, 0x35, 0x78, 0xea}};
const IID kIidLegacy = {0x828055ad, 0x355b, 0x4435, {0x86, 0xd5, 0x3b, 0x51, 0xc1, 0x4a, 0x9b, 0x1b}};

const int kInvokePattern = 10000, kSelectionItemPattern = 10010, kLegacyPattern = 10018;
const int kButton = 50000, kEdit = 50004, kHyperlink = 50005, kListItem = 50007, kMenuItem = 50011,
          kRadioButton = 50013, kText = 50020, kCustom = 50025;

// Minúsculo e sem acento, para comparar nomes em português e inglês.
std::wstring Norm(const std::wstring& s) {
  std::wstring out;
  for (wchar_t c : s) {
    wchar_t l = (wchar_t)towlower(c);
    static const wchar_t* from = L"áàâãäéèêëíìîïóòôõöúùûüçñ";
    static const wchar_t* to = L"aaaaaeeeeiiiiooooouuuucn";
    const wchar_t* p = wcschr(from, l);
    if (p && *p) l = to[p - from];
    out += l;
  }
  return out;
}

bool Has(const std::wstring& normText, std::initializer_list<const wchar_t*> words) {
  for (const wchar_t* w : words) {
    if (normText.find(w) != std::wstring::npos) return true;
  }
  return false;
}

// "pin" como palavra (não pega "opinião").
bool HasPinWord(const std::wstring& n) {
  for (size_t pos = n.find(L"pin"); pos != std::wstring::npos; pos = n.find(L"pin", pos + 1)) {
    bool left = pos == 0 || !iswalpha(n[pos - 1]);
    bool right = pos + 3 >= n.size() || !iswalpha(n[pos + 3]);
    if (left && right) return true;
  }
  return false;
}

void PressEscape() {
  INPUT in[2]{};
  in[0].type = in[1].type = INPUT_KEYBOARD;
  in[0].ki.wVk = in[1].ki.wVk = VK_ESCAPE;
  in[1].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(2, in, sizeof(INPUT));
}

// O UI Automation dá posições em pixels reais. A conta SYSTEM usa escala 100%, então sem isto
// um clique numa tela com zoom (125%, 150%) cai no lugar errado (ex.: no botão de desligar).
void UsePhysicalPixels() {
  using SetCtx = void*(WINAPI*)(void*);
  auto set = reinterpret_cast<SetCtx>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
  if (set) set(reinterpret_cast<void*>(static_cast<INT_PTR>(-4)));  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
}

bool ClickAt(int x, int y) {
  if (!SetCursorPos(x, y)) return false;
  Sleep(80);
  POINT now{};
  // Confere que o cursor foi mesmo para lá (mesma escala).
  if (!GetCursorPos(&now) || std::abs(now.x - x) > 2 || std::abs(now.y - y) > 2) return false;
  INPUT in[2]{};
  for (auto& i : in) i.type = INPUT_MOUSE;
  in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
  in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
  return SendInput(2, in, sizeof(INPUT)) == 2;
}

}  // namespace

struct LogonScreen::Elem {
  IUIAutomationElement* e = nullptr;
  std::wstring name, norm, autoId, cls;
  int type = 0;
  bool password = false, offscreen = false, enabled = true;
  RECT rect{};
  bool visible() const { return !offscreen && rect.right > rect.left && rect.bottom > rect.top; }
};

LogonScreen::LogonScreen() {
  UsePhysicalPixels();
  comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  IUIAutomation* u = nullptr;
  if (SUCCEEDED(CoCreateInstance(kClsidUia, nullptr, CLSCTX_INPROC_SERVER, kIidUia, reinterpret_cast<void**>(&u)))) {
    uia_ = u;
  }
}

void LogonScreen::Note(const std::string& line) {
  trace_ += IsoTime(UnixNow()) + "  " + line + "\r\n";
}

static std::string Describe(const std::wstring& name, int type) {
  return "\"" + Utf8(name) + "\" (tipo " + std::to_string(type) + ")";
}

LogonScreen::~LogonScreen() {
  if (uia_) static_cast<IUIAutomation*>(uia_)->Release();
  if (comInit_) CoUninitialize();
}

void LogonScreen::Release(std::vector<Elem>& list) {
  for (auto& el : list) {
    if (el.e) el.e->Release();
  }
  list.clear();
}

namespace {
BOOL CALLBACK CollectWindow(HWND h, LPARAM p) {
  if (IsWindowVisible(h)) reinterpret_cast<std::vector<HWND>*>(p)->push_back(h);
  return TRUE;
}
}  // namespace

std::vector<LogonScreen::Elem> LogonScreen::Snapshot() {
  std::vector<Elem> out;
  auto* uia = static_cast<IUIAutomation*>(uia_);
  if (!uia) return out;
  IUIAutomationCondition* all = nullptr;
  if (FAILED(uia->CreateTrueCondition(&all)) || !all) return out;
  IUIAutomationElement* root = nullptr;
  if (SUCCEEDED(uia->GetRootElement(&root)) && root) {
    Collect(root, all, &out);
    root->Release();
  }
  // Se a raiz não mostrou quase nada, lê cada janela da tela (LogonUI) direto.
  if (out.size() < 3) {
    std::vector<HWND> wins;
    EnumDesktopWindows(GetThreadDesktop(GetCurrentThreadId()), CollectWindow, reinterpret_cast<LPARAM>(&wins));
    if (wins.empty()) EnumWindows(CollectWindow, reinterpret_cast<LPARAM>(&wins));
    if (!windowsNoted_) {
      std::string names;
      for (HWND h : wins) {
        wchar_t cls[128] = L"";
        GetClassNameW(h, cls, 128);
        names += (names.empty() ? "" : ", ") + Utf8(cls);
      }
      Note("janelas na tela: " + (names.empty() ? std::string("nenhuma") : names));
      windowsNoted_ = true;
    }
    for (HWND h : wins) {
      IUIAutomationElement* w = nullptr;
      if (SUCCEEDED(uia->ElementFromHandle(h, &w)) && w) {
        Collect(w, all, &out);
        w->Release();
      }
    }
  }
  all->Release();
  return out;
}

void LogonScreen::Collect(IUIAutomationElement* from, IUIAutomationCondition* all, std::vector<Elem>* outp) {
  std::vector<Elem>& out = *outp;
  IUIAutomationElementArray* arr = nullptr;
  if (SUCCEEDED(from->FindAll(TreeScope_Descendants, all, &arr)) && arr) {
    int n = 0;
    arr->get_Length(&n);
    for (int i = 0; i < n && out.size() < 3000; ++i) {
      Elem el;
      if (FAILED(arr->GetElement(i, &el.e)) || !el.e) continue;
      BSTR b = nullptr;
      if (SUCCEEDED(el.e->get_CurrentName(&b)) && b) el.name = b;
      SysFreeString(b);
      b = nullptr;
      if (SUCCEEDED(el.e->get_CurrentAutomationId(&b)) && b) el.autoId = b;
      SysFreeString(b);
      b = nullptr;
      if (SUCCEEDED(el.e->get_CurrentClassName(&b)) && b) el.cls = b;
      SysFreeString(b);
      CONTROLTYPEID t = 0;
      el.e->get_CurrentControlType(&t);
      el.type = t;
      BOOL v = FALSE;
      if (SUCCEEDED(el.e->get_CurrentIsPassword(&v))) el.password = v != FALSE;
      v = FALSE;
      if (SUCCEEDED(el.e->get_CurrentIsOffscreen(&v))) el.offscreen = v != FALSE;
      v = TRUE;
      if (SUCCEEDED(el.e->get_CurrentIsEnabled(&v))) el.enabled = v != FALSE;
      el.e->get_CurrentBoundingRectangle(&el.rect);
      el.norm = Norm(el.name);
      out.push_back(std::move(el));
    }
  }
  if (arr) arr->Release();
}

// Botões que o auxiliar nunca pode apertar: energia e troca/recuperação de PIN.
static bool IsDangerous(const std::wstring& norm, const std::wstring& autoId) {
  std::wstring id = Norm(autoId);
  return Has(norm, {L"energia", L"desligar", L"reiniciar", L"suspender", L"hibernar", L"power", L"shut down",
                    L"restart", L"sleep", L"esqueci", L"forgot", L"olvid", L"redefin", L"reset", L"alterar",
                    L"change"}) ||
         Has(id, {L"power", L"shutdown", L"restart", L"sleep", L"forgot", L"reset"});
}

bool LogonScreen::Activate(const Elem& el) {
  if (IsDangerous(el.norm, el.autoId)) {
    Note("  recusei clicar em " + Describe(el.name, el.type) + " (botão proibido)");
    return false;
  }
  IUnknown* p = nullptr;
  if (SUCCEEDED(el.e->GetCurrentPatternAs(kInvokePattern, kIidInvoke, reinterpret_cast<void**>(&p))) && p) {
    HRESULT hr = static_cast<IUIAutomationInvokePattern*>(p)->Invoke();
    p->Release();
    if (SUCCEEDED(hr)) return Note("  cliquei (Invoke) em " + Describe(el.name, el.type)), true;
  }
  p = nullptr;
  if (SUCCEEDED(el.e->GetCurrentPatternAs(kSelectionItemPattern, kIidSelectionItem, reinterpret_cast<void**>(&p))) &&
      p) {
    HRESULT hr = static_cast<IUIAutomationSelectionItemPattern*>(p)->Select();
    p->Release();
    if (SUCCEEDED(hr)) return Note("  selecionei " + Describe(el.name, el.type)), true;
  }
  p = nullptr;
  if (SUCCEEDED(el.e->GetCurrentPatternAs(kLegacyPattern, kIidLegacy, reinterpret_cast<void**>(&p))) && p) {
    HRESULT hr = static_cast<IUIAutomationLegacyIAccessiblePattern*>(p)->DoDefaultAction();
    p->Release();
    if (SUCCEEDED(hr)) return Note("  ação padrão em " + Describe(el.name, el.type)), true;
  }
  return ClickElem(el);
}

bool LogonScreen::ClickElem(const Elem& el) {
  if (IsDangerous(el.norm, el.autoId)) {
    Note("  recusei clicar em " + Describe(el.name, el.type) + " (botão proibido)");
    return false;
  }
  if (!el.visible()) return Note("  não deu para clicar (fora da tela) em " + Describe(el.name, el.type)), false;
  int x = (el.rect.left + el.rect.right) / 2, y = (el.rect.top + el.rect.bottom) / 2;
  // Segurança: só clica se o que está naquele ponto for o próprio elemento (ou algo dentro dele).
  // Assim um erro de posição nunca acerta outro botão, como o de desligar.
  if (!IsAt(el, x, y)) {
    Note("  não cliquei: em " + std::to_string(x) + "," + std::to_string(y) + " há outra coisa, não " +
         Describe(el.name, el.type));
    return false;
  }
  if (!ClickAt(x, y)) return Note("  o mouse não foi para " + std::to_string(x) + "," + std::to_string(y)), false;
  Note("  cliquei com o mouse em " + std::to_string(x) + "," + std::to_string(y) + ": " + Describe(el.name, el.type));
  return true;
}

bool LogonScreen::IsAt(const Elem& el, int x, int y) {
  auto* uia = static_cast<IUIAutomation*>(uia_);
  IUIAutomationElement* hit = nullptr;
  POINT pt{x, y};
  if (FAILED(uia->ElementFromPoint(pt, &hit)) || !hit) return false;
  IUIAutomationTreeWalker* walker = nullptr;
  uia->get_RawViewWalker(&walker);
  bool same = false;
  // O ponto pode cair num texto ou ícone dentro do botão: sobe alguns níveis.
  for (int depth = 0; hit && depth < 4 && !same; ++depth) {
    BOOL eq = FALSE;
    if (SUCCEEDED(uia->CompareElements(hit, el.e, &eq)) && eq) same = true;
    IUIAutomationElement* parent = nullptr;
    if (!same && walker) walker->GetParentElement(hit, &parent);
    hit->Release();
    hit = same ? nullptr : parent;
  }
  if (hit) hit->Release();
  if (walker) walker->Release();
  return same;
}

LogonScreen::UserPick LogonScreen::SelectUser(const std::vector<std::string>& names) {
  std::vector<std::wstring> wanted;
  for (const auto& n : names) {
    if (!n.empty()) wanted.push_back(Norm(Wide(n)));
  }
  if (wanted.empty() || !uia_) return UserPick::kNotFound;
  std::vector<Elem> list = Snapshot();
  // A lista do canto mostra "Alternar para Fulano" (ou "Switch to Fulano").
  auto matches = [&](const Elem& el) {
    for (const auto& w : wanted) {
      if (el.norm == w) return true;
      for (const wchar_t* prefix : {L"alternar para ", L"switch to ", L"cambiar a "}) {
        if (el.norm == prefix + w) return true;
      }
    }
    return false;
  };
  UserPick result = UserPick::kNotFound;
  Note("procurando o usuário (" + std::to_string(list.size()) + " elementos na tela)");
  // O nome grande no meio da tela já é o usuário certo?
  // (Ignora textos dentro da lista do canto: lá estão os outros usuários.)
  auto insideList = [&](const Elem& t) {
    for (const auto& li : list) {
      if (li.type == kListItem && t.rect.left >= li.rect.left && t.rect.right <= li.rect.right &&
          t.rect.top >= li.rect.top && t.rect.bottom <= li.rect.bottom) {
        return true;
      }
    }
    return false;
  };
  for (const auto& el : list) {
    if (el.type == kText && el.visible() && matches(el) && !insideList(el)) result = UserPick::kAlready;
  }
  // Lista de usuários no canto inferior esquerdo.
  if (result != UserPick::kAlready) {
    for (const auto& el : list) {
      if ((el.type == kListItem || el.type == kButton || el.type == kCustom) && el.visible() && matches(el)) {
        if (Activate(el)) {
          result = UserPick::kSelected;
          break;
        }
      }
    }
  }
  Release(list);
  Note(result == UserPick::kAlready ? "  o usuário já está na tela"
       : result == UserPick::kSelected ? "  escolhi o usuário" : "  não achei o usuário");
  if (result == UserPick::kSelected) Sleep(1500);
  return result;
}

bool LogonScreen::FocusPinBox() {
  if (!uia_) return false;
  const int kRounds = 6;
  int optionClicks = 0, pinClicks = 0, lastOptionRound = -10;
  for (int round = 0; round < kRounds; ++round) {
    std::vector<Elem> list = Snapshot();
    Note("volta " + std::to_string(round + 1) + ": " + std::to_string(list.size()) + " elementos na tela");
    const Elem* pinBox = nullptr;
    const Elem* anyBox = nullptr;
    for (const auto& el : list) {
      if (el.type != kEdit || !el.password || !el.visible() || !el.enabled) continue;
      if (!anyBox) anyBox = &el;
      if (HasPinWord(el.norm)) pinBox = &el;
    }
    // Nas últimas voltas aceita qualquer caixa de senha (o nome pode vir vazio).
    const Elem* box = pinBox ? pinBox : (round >= kRounds - 2 ? anyBox : nullptr);
    if (box) {
      Note("  achei a caixa " + Describe(box->name, box->type));
      if (FAILED(box->e->SetFocus())) ClickElem(*box);
      Release(list);
      Sleep(300);
      return true;
    }

    // Já está mostrando as opções? Procura o botão do PIN.
    // Se o menu de energia ficou aberto (por um clique antigo), fecha antes de seguir.
    for (const auto& el : list) {
      if (el.visible() && Norm(el.autoId) == L"choicesmenuflyout") {
        Note("  o menu de energia estava aberto: apertei Esc");
        PressEscape();
        Sleep(400);
        break;
      }
    }

    const Elem* pinOption = nullptr;
    const Elem* options = nullptr;
    for (const auto& el : list) {
      if (!el.enabled || IsDangerous(el.norm, el.autoId)) continue;
      bool clickable = el.type == kButton || el.type == kListItem || el.type == kRadioButton ||
                       el.type == kMenuItem || el.type == kHyperlink || el.type == kCustom;
      // Nunca clica em "Esqueci meu PIN" (abre a troca de PIN).
      bool forgot = Has(el.norm, {L"esqueci", L"forgot", L"olvid", L"redefin", L"reset", L"alterar", L"change"});
      if (clickable && el.visible() && HasPinWord(el.norm) && !forgot && !pinOption) pinOption = &el;
      // "Opções de entrada" pode vir como link, botão ou texto: aceita qualquer tipo.
      bool exactId = Norm(el.autoId) == L"signinoptionslink";
      bool isOptions = exactId || el.norm == L"opcoes de entrada" || el.norm == L"opcoes de inicio de sessao" ||
                       el.norm == L"sign-in options" || el.norm == L"sign in options" ||
                       el.norm == L"opciones de inicio de sesion";
      // Prefere o link oficial; depois o que dá para clicar e está na tela.
      if (isOptions) {
        bool better = !options || (exactId && Norm(options->autoId) != L"signinoptionslink") ||
                      (Norm(options->autoId) != L"signinoptionslink" && clickable && el.visible() &&
                       !(options->visible() && options->type != kText));
        if (better) options = &el;
      }
    }
    if (pinOption && pinClicks < 2) {
      Note("  achei a opção do PIN");
      Activate(*pinOption);
      ++pinClicks;
    } else if (options && (optionClicks == 0 || round - lastOptionRound >= 2) && optionClicks < 3) {
      // Clicar de novo logo em seguida fecha as opções: só repete depois de uma volta sem achar o PIN.
      Note("  achei \"Opções de entrada\"");
      // Na segunda tentativa usa o mouse, caso o clique pela automação não tenha aberto nada.
      if (optionClicks == 0 ? !Activate(*options) : !ClickElem(*options)) Activate(*options);
      ++optionClicks;
      lastOptionRound = round;
    } else if (!options && !pinOption) {
      Note("  não achei a caixa do PIN, a opção do PIN nem \"Opções de entrada\"");
      Release(list);
      if (round <= 1) {
        Sleep(1000);  // a tela pode ainda estar aparecendo
        continue;
      }
      return false;
    }
    Release(list);
    Sleep(1200);
  }
  return false;
}

void LogonScreen::Dump(const std::wstring& path) {
  std::vector<Elem> list = Snapshot();
  std::string out = "O que o auxiliar fez:\r\n" + (trace_.empty() ? std::string("(nada)\r\n") : trace_);
  out += "\r\nElementos da tela de bloqueio (" + IsoTime(UnixNow()) + ")\r\n";
  out += "tipo | nome | automationId | classe | senha | visível | retângulo\r\n";
  for (const auto& el : list) {
    char rect[80];
    snprintf(rect, sizeof(rect), "%ld,%ld,%ld,%ld", el.rect.left, el.rect.top, el.rect.right, el.rect.bottom);
    out += std::to_string(el.type) + " | " + Utf8(el.name) + " | " + Utf8(el.autoId) + " | " + Utf8(el.cls) + " | " +
           (el.password ? "s" : "n") + " | " + (el.visible() ? "s" : "n") + " | " + rect + "\r\n";
  }
  if (!uia_) out += "UI Automation indisponível\r\n";
  Release(list);
  WriteWholeFile(path, out);
}

}  // namespace rc
