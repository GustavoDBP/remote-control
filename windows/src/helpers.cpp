#include "helpers.h"

#include <windows.h>

#include <string>
#include <vector>

#include "util.h"

namespace rc {

namespace {

std::wstring InputDesktopName() {
  HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!d) return L"";
  wchar_t name[256] = {0};
  DWORD needed = 0;
  GetUserObjectInformationW(d, UOI_NAME, name, sizeof(name), &needed);
  CloseDesktop(d);
  return name;
}

bool OnLogonDesktop() { return _wcsicmp(InputDesktopName().c_str(), L"Winlogon") == 0; }

bool SendKey(WORD vk, bool up) {
  INPUT in{};
  in.type = INPUT_KEYBOARD;
  in.ki.wVk = vk;
  in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
  in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
  return SendInput(1, &in, sizeof(INPUT)) == 1;
}

bool TapKey(WORD vk, int delayMs) {
  bool ok = SendKey(vk, false);
  Sleep(15);
  ok = SendKey(vk, true) && ok;
  Sleep(delayMs);
  return ok;
}

bool TypeChar(wchar_t c, int delayMs) {
  SHORT scan = VkKeyScanW(c);
  if (scan != -1 && (scan & 0xFF) != 0xFF) {
    WORD vk = scan & 0xFF;
    bool shift = (scan & 0x100) != 0;
    bool ok = true;
    if (shift) ok = SendKey(VK_SHIFT, false) && ok;
    ok = TapKey(vk, 0) && ok;
    if (shift) ok = SendKey(VK_SHIFT, true) && ok;
    Sleep(delayMs);
    return ok;
  }
  // Caractere sem tecla no layout atual: manda como Unicode.
  INPUT in[2]{};
  in[0].type = in[1].type = INPUT_KEYBOARD;
  in[0].ki.wScan = in[1].ki.wScan = c;
  in[0].ki.dwFlags = KEYEVENTF_UNICODE;
  in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
  bool ok = SendInput(2, in, sizeof(INPUT)) == 2;
  Sleep(delayMs);
  return ok;
}

void NudgeMouse() {
  INPUT in[2]{};
  in[0].type = in[1].type = INPUT_MOUSE;
  in[0].mi.dx = 1;
  in[1].mi.dx = -1;
  in[0].mi.dwFlags = in[1].mi.dwFlags = MOUSEEVENTF_MOVE;
  SendInput(2, in, sizeof(INPUT));
}

WORD WakeKeyCode(const std::string& name) {
  if (name == "none") return 0;
  if (name == "ctrl") return VK_CONTROL;
  if (name == "enter") return VK_RETURN;
  if (name == "esc") return VK_ESCAPE;
  return VK_SPACE;
}

std::string ReadStdin() {
  std::string data;
  HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
  char buf[256];
  DWORD n = 0;
  while (ReadFile(in, buf, sizeof(buf), &n, nullptr) && n > 0) data.append(buf, n);
  SecureZeroMemory(buf, sizeof(buf));
  while (!data.empty() && (data.back() == '\n' || data.back() == '\r')) data.pop_back();
  return data;
}

bool WaitUnlocked(int timeoutMs) {
  for (int t = 0; t < timeoutMs; t += 250) {
    if (!OnLogonDesktop()) return true;
    Sleep(250);
  }
  return !OnLogonDesktop();
}

}  // namespace

int RunTypePinHelper(int wakeDelayMs, int keyDelayMs, const std::string& pressEnter,
                     const std::string& wakeKey) {
  std::string pinUtf8 = ReadStdin();
  if (pinUtf8.empty()) return kPinEmpty;
  std::wstring pin = Wide(pinUtf8);
  SecureZeroMemory(pinUtf8.data(), pinUtf8.size());

  HDESK desk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
  if (!desk || !SetThreadDesktop(desk)) return kPinNoDesktop;

  // Segurança: só digita se a tela de login/bloqueio estiver na frente.
  // Assim o PIN nunca vai parar em outro programa.
  if (!OnLogonDesktop()) return kPinNotLocked;

  SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
  NudgeMouse();
  Sleep(300);

  // Tira a "cortina" (a imagem com o relógio) e espera a caixa do PIN aparecer.
  WORD wake = WakeKeyCode(wakeKey);
  if (wake && !TapKey(wake, 0)) return kPinInputFailed;
  Sleep(wakeDelayMs);
  if (!OnLogonDesktop()) return kPinUnlocked;

  // Limpa o que tiver na caixa (a tecla de acordar pode ter ido parar lá).
  for (size_t i = 0; i < pin.size() + 4; ++i) {
    if (!TapKey(VK_BACK, 10)) return kPinInputFailed;
  }

  for (wchar_t c : pin) {
    if (!OnLogonDesktop()) break;  // alguém desbloqueou no meio: para de digitar
    if (!TypeChar(c, keyDelayMs)) {
      SecureZeroMemory(pin.data(), pin.size() * sizeof(wchar_t));
      return kPinInputFailed;
    }
  }
  SecureZeroMemory(pin.data(), pin.size() * sizeof(wchar_t));

  // PIN numérico costuma entrar sozinho. Se não entrou, aperta Enter.
  bool unlocked = WaitUnlocked(1500);
  if (!unlocked && pressEnter != "never") {
    if (OnLogonDesktop()) TapKey(VK_RETURN, 0);
    unlocked = WaitUnlocked(6000);
  }
  return unlocked ? kPinUnlocked : kPinStillLocked;
}

int RunWakeHelper() {
  HDESK desk = OpenInputDesktop(0, FALSE, GENERIC_ALL);
  if (desk) SetThreadDesktop(desk);
  SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
  NudgeMouse();
  return 0;
}

int RunLockHelper() { return LockWorkStation() ? 0 : 1; }

}  // namespace rc
