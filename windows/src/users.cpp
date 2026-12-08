#include "users.h"

#include <windows.h>
#include <lm.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cstdio>
#include <map>

#include "crypto.h"
#include "session.h"
#include "util.h"

namespace rc {

namespace {

std::string SidToText(PSID sid) {
  LPWSTR s = nullptr;
  if (!sid || !ConvertSidToStringSidW(sid, &s)) return {};
  std::string out = Utf8(s);
  LocalFree(s);
  return out;
}

std::string ComputerName() {
  wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1] = {0};
  DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
  GetComputerNameW(buf, &n);
  return Utf8(buf);
}

std::string SidOfAccount(const std::string& domain, const std::string& user) {
  std::wstring full = Wide(domain.empty() ? user : domain + "\\" + user);
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD sidSize = sizeof(sid);
  wchar_t dom[256];
  DWORD domSize = 256;
  SID_NAME_USE use;
  if (!LookupAccountNameW(nullptr, full.c_str(), sid, &sidSize, dom, &domSize, &use)) return {};
  return SidToText(sid);
}

void AddLocalUsers(std::vector<WinUser>* out) {
  std::string computer = ComputerName();
  LPBYTE buf = nullptr;
  DWORD read = 0, total = 0, resume = 0;
  NET_API_STATUS st;
  do {
    st = NetUserEnum(nullptr, 0, FILTER_NORMAL_ACCOUNT, &buf, MAX_PREFERRED_LENGTH, &read, &total, &resume);
    if (st != NERR_Success && st != ERROR_MORE_DATA) break;
    auto* list = reinterpret_cast<USER_INFO_0*>(buf);
    for (DWORD i = 0; i < read; ++i) {
      WinUser u;
      bool disabled = false;
      LPBYTE b23 = nullptr;
      if (NetUserGetInfo(nullptr, list[i].usri0_name, 23, &b23) == NERR_Success) {
        auto* u23 = reinterpret_cast<USER_INFO_23*>(b23);
        disabled = (u23->usri23_flags & UF_ACCOUNTDISABLE) != 0;
        u.name = Utf8(u23->usri23_name);
        u.fullName = u23->usri23_full_name ? Utf8(u23->usri23_full_name) : "";
        u.sid = SidToText(u23->usri23_user_sid);
        NetApiBufferFree(b23);
      } else {
        // Caminho mais simples (algumas versões não têm o nível 23).
        u.name = Utf8(list[i].usri0_name);
        LPBYTE b1 = nullptr;
        if (NetUserGetInfo(nullptr, list[i].usri0_name, 1, &b1) == NERR_Success) {
          disabled = (reinterpret_cast<USER_INFO_1*>(b1)->usri1_flags & UF_ACCOUNTDISABLE) != 0;
          NetApiBufferFree(b1);
        }
        LPBYTE b10 = nullptr;
        if (NetUserGetInfo(nullptr, list[i].usri0_name, 10, &b10) == NERR_Success) {
          auto* u10 = reinterpret_cast<USER_INFO_10*>(b10);
          if (u10->usri10_full_name) u.fullName = Utf8(u10->usri10_full_name);
          NetApiBufferFree(b10);
        }
        u.sid = SidOfAccount(computer, u.name);
      }
      if (disabled || u.sid.empty()) continue;
      u.kind = "local";
      u.logonUser = u.name;
      u.logonDomain = computer;
      LPBYTE b24 = nullptr;
      if (NetUserGetInfo(nullptr, list[i].usri0_name, 24, &b24) == NERR_Success) {
        auto* u24 = reinterpret_cast<USER_INFO_24*>(b24);
        if (u24->usri24_internet_identity && u24->usri24_internet_principal_name) {
          u.kind = "microsoft";
          u.email = Utf8(u24->usri24_internet_principal_name);
          u.logonUser = u.email;
          u.logonDomain = "MicrosoftAccount";
        }
        NetApiBufferFree(b24);
      }
      out->push_back(std::move(u));
    }
    if (buf) NetApiBufferFree(buf);
    buf = nullptr;
  } while (st == ERROR_MORE_DATA);
}

// Contas de domínio que já entraram neste PC (aparecem em ProfileList).
void AddDomainProfiles(std::vector<WinUser>* out) {
  std::string computer = ComputerName();
  HKEY key;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", 0,
                    KEY_READ, &key) != ERROR_SUCCESS) {
    return;
  }
  wchar_t name[256];
  for (DWORD i = 0;; ++i) {
    DWORD len = 256;
    if (RegEnumKeyExW(key, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
    std::string sidText = Utf8(name);
    if (sidText.rfind("S-1-5-21-", 0) != 0) continue;
    bool known = std::any_of(out->begin(), out->end(), [&](const WinUser& u) { return u.sid == sidText; });
    if (known) continue;
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(name, &sid)) continue;
    wchar_t acc[256], dom[256];
    DWORD accLen = 256, domLen = 256;
    SID_NAME_USE use;
    bool ok = LookupAccountSidW(nullptr, sid, acc, &accLen, dom, &domLen, &use) && use == SidTypeUser;
    LocalFree(sid);
    if (!ok || _wcsicmp(Wide(computer).c_str(), dom) == 0) continue;
    WinUser u;
    u.sid = sidText;
    u.name = Utf8(acc);
    u.kind = "domain";
    u.logonUser = u.name;
    u.logonDomain = Utf8(dom);
    out->push_back(std::move(u));
  }
  RegCloseKey(key);
}

void FillSessions(std::vector<WinUser>* users) {
  DWORD console = ConsoleSessionId();
  WTS_SESSION_INFOW* list = nullptr;
  DWORD count = 0;
  if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &count)) return;
  for (DWORD i = 0; i < count; ++i) {
    SessionInfo s = QuerySession(list[i].SessionId);
    if (s.user.empty()) continue;
    std::string sid = SidOfAccount(s.domain, s.user);
    for (auto& u : *users) {
      if (u.sid != sid) continue;
      // Se o usuário tem mais de uma sessão, fica a do monitor.
      if (u.loggedIn && !(s.id == console)) continue;
      u.loggedIn = true;
      u.locked = s.locked == 1;
      u.onScreen = s.id == console;
      u.session = s.id;
    }
  }
  WTSFreeMemory(list);
}

}  // namespace

std::string DisplayName(const WinUser& u) { return u.fullName.empty() ? u.name : u.fullName; }

std::vector<WinUser> ListWindowsUsers() {
  std::vector<WinUser> users;
  AddLocalUsers(&users);
  AddDomainProfiles(&users);
  FillSessions(&users);
  std::sort(users.begin(), users.end(), [](const WinUser& a, const WinUser& b) {
    return LowerAscii(DisplayName(a)) < LowerAscii(DisplayName(b));
  });
  return users;
}

const WinUser* FindWindowsUser(const std::vector<WinUser>& users, const std::string& query) {
  std::string q = Trim(NormalizeText(query));
  if (q.empty()) return nullptr;
  for (const auto& u : users) {
    if (u.sid == query) return &u;
  }
  for (const auto& u : users) {
    for (const std::string& n : {u.name, u.fullName, u.email}) {
      if (!n.empty() && Trim(NormalizeText(n)) == q) return &u;
    }
  }
  // Primeiro nome ("gustavo" acha "Gustavo Peres").
  for (const auto& u : users) {
    std::vector<std::string> words = SplitWords(NormalizeText(DisplayName(u)));
    if (!words.empty() && words[0] == q) return &u;
  }
  return nullptr;
}

std::string LockScreenUserSid() {
  SessionInfo s = QuerySession(ConsoleSessionId());
  if (!s.user.empty()) {
    std::string sid = SidOfAccount(s.domain, s.user);
    if (!sid.empty()) return sid;
  }
  wchar_t buf[256] = {0};
  DWORD size = sizeof(buf);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\LogonUI",
                   L"LastLoggedOnUserSID", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS) {
    return Utf8(buf);
  }
  return {};
}

bool UsesWindowsHelloBiometrics(const std::string& sid) {
  if (sid.empty()) return false;
  std::wstring path = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WinBio\\AccountInfo\\" + Wide(sid);
  DWORD factors = 0, size = sizeof(factors);
  LONG r = RegGetValueW(HKEY_LOCAL_MACHINE, path.c_str(), L"EnrolledFactors", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY,
                        nullptr, &factors, &size);
  return r == ERROR_SUCCESS && factors != 0;
}

bool VerifyWindowsPassword(const WinUser& u, const std::string& password, std::string* error) {
  std::wstring pw = Wide(password);
  HANDLE tok = nullptr;
  BOOL ok = LogonUserW(Wide(u.logonUser).c_str(), Wide(u.logonDomain).c_str(), pw.c_str(),
                       LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, &tok);
  DWORD err = ok ? 0 : GetLastError();
  if (!ok && u.kind == "microsoft" && err == ERROR_LOGON_FAILURE) {
    // Algumas instalações só aceitam o nome local junto com a senha da conta Microsoft.
    ok = LogonUserW(Wide(u.name).c_str(), L".", pw.c_str(), LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT,
                    &tok);
    if (!ok) err = GetLastError();
  }
  SecureZeroMemory(pw.data(), pw.size() * sizeof(wchar_t));
  if (ok) {
    CloseHandle(tok);
    return true;
  }
  if (error) {
    switch (err) {
      case ERROR_LOGON_FAILURE: *error = "senha incorreta"; break;
      case ERROR_ACCOUNT_RESTRICTION:
        *error = "o Windows não aceita esta conta assim (conta sem senha não pode entrar por aqui)";
        break;
      case ERROR_ACCOUNT_LOCKED_OUT: *error = "a conta está bloqueada por muitas tentativas"; break;
      case ERROR_PASSWORD_EXPIRED:
      case ERROR_PASSWORD_MUST_CHANGE: *error = "a senha expirou; troque no Windows primeiro"; break;
      default: *error = WinErrorText(err);
    }
  }
  return false;
}

const UserSecrets* SecretsFor(const Config& cfg, const std::string& sid) {
  auto it = cfg.users.find(sid);
  return it == cfg.users.end() ? nullptr : &it->second;
}

bool SaveUserSecret(const WinUser& u, const std::string& kind, const std::string& value, std::string* error) {
  if (value.empty()) {
    if (error) *error = "vazio";
    return false;
  }
  std::string prot;
  if (!ProtectSecret(value, &prot, error)) return false;
  json j;
  if (!EnsureConfigFile(error) || !LoadConfigJson(&j, error)) return false;
  if (!j.contains("users") || !j["users"].is_object()) j["users"] = json::object();
  json& entry = j["users"][u.sid];
  if (!entry.is_object()) entry = json::object();
  entry["name"] = DisplayName(u);
  entry[kind == "pin" ? "pin_protected" : "password_protected"] = prot;
  return SaveConfigJson(j, error);
}

bool ClearUserSecret(const std::string& sid, const std::string& kind, std::string* error) {
  json j;
  if (!LoadConfigJson(&j, error)) return false;
  if (!j.contains("users") || !j["users"].is_object() || !j["users"].contains(sid)) return true;
  j["users"][sid].erase(kind == "pin" ? "pin_protected" : "password_protected");
  return SaveConfigJson(j, error);
}

std::string LogonStatusText(long status, long substatus) {
  switch ((unsigned long)status) {
    case 0: return "ok";
    case 0xC000006DUL:
      if ((unsigned long)substatus == 0xC0000064UL) return "o Windows não achou o usuário";
      return "senha incorreta (troque na janela do Remote Control, aba Usuários)";
    case 0xC000006EUL: return "a conta tem uma restrição (conta sem senha não entra por aqui)";
    case 0xC0000072UL: return "a conta está desativada";
    case 0xC0000234UL: return "a conta está bloqueada por muitas tentativas";
    case 0xC0000071UL:
    case 0xC0000224UL: return "a senha expirou; troque no Windows primeiro";
    case 0xC000015BUL: return "esta conta não tem permissão para entrar neste PC";
    case 0xC00000DCUL: return "o Windows ainda não terminou de iniciar o login";
  }
  char buf[64];
  snprintf(buf, sizeof(buf), "o Windows recusou (0x%08lX)", (unsigned long)status);
  return buf;
}

}  // namespace rc
