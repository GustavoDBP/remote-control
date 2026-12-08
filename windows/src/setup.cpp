#include "setup.h"

#include <windows.h>
#include <netlistmgr.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cctype>

#include "config.h"
#include "crypto.h"
#include "service.h"
#include "session.h"
#include "sysinfo.h"
#include "util.h"
#include "version.h"

namespace rc {

namespace {

// GUIDs do Network List Manager (definidos aqui para não depender da biblioteca uuid).
const GUID kClsidNetworkListManager = {0xDCB00C01, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
const GUID kIidNetworkListManager = {0xDCB00000, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
const GUID kIidShellItem = {0x43826d1e, 0xe718, 0x42ee, {0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe}};
const GUID kIidEnumShellItems = {0x70629033, 0xe363, 0x4a28, {0xa5, 0x67, 0x0d, 0xb7, 0x80, 0x06, 0xe6, 0xd7}};
const GUID kBhidEnumItems = {0x94f60519, 0x2850, 0x4924, {0xaa, 0x5a, 0xd1, 0x5e, 0x84, 0x86, 0x80, 0x39}};
const GUID kClsidShellLink = {0x00021401, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID kIidShellLinkW = {0x000214F9, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
const GUID kIidPersistFile = {0x0000010b, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

template <typename T>
struct ComPtr {
  T* p = nullptr;
  ~ComPtr() {
    if (p) p->Release();
  }
  T** operator&() { return &p; }
  T* operator->() { return p; }
  explicit operator bool() const { return p != nullptr; }
};

DWORD RunHidden(const std::wstring& cmdline) {
  std::wstring cmd = cmdline;
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                      &pi)) {
    return (DWORD)-1;
  }
  WaitForSingleObject(pi.hProcess, 30000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code;
}

std::wstring StartMenuShortcut() {
  PWSTR p = nullptr;
  std::wstring dir = L"C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs";
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_CommonPrograms, 0, nullptr, &p))) dir = p;
  if (p) CoTaskMemFree(p);
  return dir + L"\\Remote Control.lnk";
}

bool CreateShortcut(const std::wstring& target, const std::wstring& lnk) {
  bool init = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
  bool ok = false;
  {
    ComPtr<IShellLinkW> link;
    if (SUCCEEDED(CoCreateInstance(kClsidShellLink, nullptr, CLSCTX_INPROC_SERVER, kIidShellLinkW,
                                   reinterpret_cast<void**>(&link)))) {
      link->SetPath(target.c_str());
      link->SetDescription(L"Configurar o Remote Control (controle do PC pelo celular)");
      ComPtr<IPersistFile> file;
      if (SUCCEEDED(link->QueryInterface(kIidPersistFile, reinterpret_cast<void**>(&file)))) {
        ok = SUCCEEDED(file->Save(lnk.c_str(), TRUE));
      }
    }
  }
  if (init) CoUninitialize();
  return ok;
}

void ConfigureFirewall(const std::wstring& exe, int port) {
  std::wstring rule = std::wstring(L"name=\"") + RC_FIREWALL_RULE + L"\"";
  RunHidden(L"netsh advfirewall firewall delete rule " + rule);
  RunHidden(L"netsh advfirewall firewall add rule " + rule + L" dir=in action=allow enable=yes program=\"" + exe +
            L"\" protocol=TCP localport=" + std::to_wstring(port) + L"," + std::to_wstring(port + 1) +
            L" profile=private,domain");
}

}  // namespace

void RefreshFirewall() {
  json j;
  std::string err;
  if (!LoadConfigJson(&j, &err)) return;
  ConfigureFirewall(SelfPath(), ParseConfig(j).port);
}

bool IsElevated() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
  TOKEN_ELEVATION el{};
  DWORD len = 0;
  bool ok = GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &len) && el.TokenIsElevated;
  CloseHandle(tok);
  return ok;
}

std::wstring InstallDir() {
  PWSTR p = nullptr;
  std::wstring dir = L"C:\\Program Files";
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &p))) dir = p;
  if (p) CoTaskMemFree(p);
  return dir + L"\\RemoteControl";
}

std::wstring InstalledExe() { return InstallDir() + L"\\RemoteControl.exe"; }

bool IsServiceInstalled() { return ServiceStateText() != "não instalado"; }

bool InstallAll(std::string* error) {
  std::wstring dir = InstallDir();
  std::wstring dest = InstalledExe();
  std::wstring self = SelfPath();

  StopServiceIfRunning(nullptr);
  CreateDirectoryW(dir.c_str(), nullptr);
  if (_wcsicmp(self.c_str(), dest.c_str()) != 0) {
    // O serviço roda como SYSTEM: o .exe precisa ficar numa pasta que só administradores alteram.
    bool copied = false;
    for (int i = 0; i < 20 && !copied; ++i) {
      copied = CopyFileW(self.c_str(), dest.c_str(), FALSE) != FALSE;
      if (!copied) Sleep(250);  // o serviço pode estar terminando de fechar
    }
    if (!copied) {
      if (error) *error = LastErrorMessage("copiar o programa para Arquivos de Programas");
      return false;
    }
  }
  DeleteFileW((dir + L"\\rcservice.exe").c_str());  // nome usado na primeira versão

  if (!EnsureConfigFile(error)) return false;
  json j;
  LoadConfigJson(&j, error);
  ConfigureFirewall(dest, ParseConfig(j).port);
  CreateShortcut(dest, StartMenuShortcut());
  RemoveLegacyLogonModule();
  return InstallService(dest, error);
}

bool UninstallAll(std::string* error) {
  if (!UninstallService(error)) return false;
  RunHidden(std::wstring(L"netsh advfirewall firewall delete rule name=\"") + RC_FIREWALL_RULE + L"\"");
  DeleteFileW(StartMenuShortcut().c_str());
  RemoveLegacyLogonModule();
  return true;
}

void RemoveLegacyLogonModule() {
  // {5A40DCDC-...}: módulo da tela de login das versões 1.2.8 e 1.2.9.
  const wchar_t* clsid = L"{5A40DCDC-A980-46CA-89FF-CBA0295869E5}";
  RegDeleteTreeW(HKEY_LOCAL_MACHINE,
                 (std::wstring(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\Credential Providers\\") + clsid).c_str());
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, (std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + clsid).c_str());
  std::wstring dll = InstallDir() + L"\\RemoteControlCP.dll";
  if (GetFileAttributesW(dll.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(dll.c_str())) {
    // A tela de login ainda está com ela aberta: some no próximo reinício.
    MoveFileExW(dll.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  }
}

bool RegenerateKey(std::string* error) {
  json j;
  if (!EnsureConfigFile(error) || !LoadConfigJson(&j, error)) return false;
  j["key"] = GeneratePairingKey();
  return SaveConfigJson(j, error);
}

std::vector<std::string> LocalAddresses() {
  std::vector<std::string> out;
  for (const auto& n : NetworkInterfaces()) {
    for (const auto& ip : n.ipv4) out.push_back(ip);
  }
  return out;
}

std::string PairingUri() {
  json j;
  std::string err;
  if (!LoadConfigJson(&j, &err)) return {};
  Config cfg = ParseConfig(j);
  std::string hosts;
  for (const auto& ip : LocalAddresses()) hosts += (hosts.empty() ? "" : ",") + ip;
  auto enc = [](const std::string& v) {
    std::string out;
    const char* hex = "0123456789ABCDEF";
    for (unsigned char ch : v) {
      if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
        out.push_back((char)ch);
      } else {
        out += '%';
        out += hex[ch >> 4];
        out += hex[ch & 15];
      }
    }
    return out;
  };
  std::string uri = "remotecontrol://pair?h=" + hosts + "&p=" + std::to_string(cfg.port) + "&k=" + cfg.key +
                    "&n=" + enc(Hostname());
  // Ponte na nuvem: só entra no QR se não for a padrão (o app já conhece a padrão).
  if (cfg.relay.enabled && cfg.relay.url != kDefaultRelayUrl) uri += "&r=" + enc(cfg.relay.url);
  if (cfg.relay.enabled && !cfg.relay.token.empty()) uri += "&t=" + enc(cfg.relay.token);
  if (!cfg.relay.enabled) uri += "&r=off";
  return uri;
}

std::vector<std::string> PublicNetworks() {
  std::vector<std::string> out;
  ComPtr<INetworkListManager> nlm;
  if (FAILED(CoCreateInstance(kClsidNetworkListManager, nullptr, CLSCTX_ALL, kIidNetworkListManager,
                              reinterpret_cast<void**>(&nlm)))) {
    return out;
  }
  ComPtr<IEnumNetworks> nets;
  if (FAILED(nlm->GetNetworks(NLM_ENUM_NETWORK_CONNECTED, &nets)) || !nets) return out;
  for (;;) {
    INetwork* net = nullptr;
    ULONG fetched = 0;
    if (nets->Next(1, &net, &fetched) != S_OK || !net) break;
    NLM_NETWORK_CATEGORY cat;
    if (SUCCEEDED(net->GetCategory(&cat)) && cat == NLM_NETWORK_CATEGORY_PUBLIC) {
      BSTR name = nullptr;
      net->GetName(&name);
      out.push_back(name ? Utf8(name) : "rede sem nome");
      if (name) SysFreeString(name);
    }
    net->Release();
  }
  return out;
}

bool MakeNetworksPrivate(std::string* error) {
  ComPtr<INetworkListManager> nlm;
  HRESULT hr = CoCreateInstance(kClsidNetworkListManager, nullptr, CLSCTX_ALL, kIidNetworkListManager,
                                reinterpret_cast<void**>(&nlm));
  if (FAILED(hr)) {
    if (error) *error = "não consegui acessar as redes (" + WinErrorText((DWORD)hr) + ")";
    return false;
  }
  ComPtr<IEnumNetworks> nets;
  if (FAILED(nlm->GetNetworks(NLM_ENUM_NETWORK_CONNECTED, &nets)) || !nets) return false;
  bool ok = true;
  for (;;) {
    INetwork* net = nullptr;
    ULONG fetched = 0;
    if (nets->Next(1, &net, &fetched) != S_OK || !net) break;
    NLM_NETWORK_CATEGORY cat;
    if (SUCCEEDED(net->GetCategory(&cat)) && cat == NLM_NETWORK_CATEGORY_PUBLIC) {
      HRESULT r = net->SetCategory(NLM_NETWORK_CATEGORY_PRIVATE);
      if (FAILED(r)) {
        ok = false;
        if (error) *error = "o Windows recusou (" + WinErrorText((DWORD)r) + ")";
      }
    }
    net->Release();
  }
  return ok;
}

std::vector<StartApp> ListStartMenuApps() {
  std::vector<StartApp> out;
  ComPtr<IShellItem> folder;
  if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, kIidShellItem,
                                  reinterpret_cast<void**>(&folder)))) {
    return out;
  }
  ComPtr<IEnumShellItems> items;
  if (FAILED(folder->BindToHandler(nullptr, kBhidEnumItems, kIidEnumShellItems, reinterpret_cast<void**>(&items))) ||
      !items) {
    return out;
  }
  for (;;) {
    IShellItem* item = nullptr;
    ULONG fetched = 0;
    if (items->Next(1, &item, &fetched) != S_OK || !item) break;
    PWSTR name = nullptr, parsing = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) &&
        SUCCEEDED(item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &parsing))) {
      StartApp a;
      a.name = Utf8(name);
      std::wstring p = parsing;
      a.target = "shell:AppsFolder\\" + Utf8(p);
      std::wstring lower = p;
      for (auto& c : lower) c = (wchar_t)towlower(c);
      if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, L".exe") == 0) {
        size_t slash = p.find_last_of(L"\\/");
        a.process = Utf8(slash == std::wstring::npos ? p : p.substr(slash + 1));
      }
      out.push_back(std::move(a));
    }
    if (name) CoTaskMemFree(name);
    if (parsing) CoTaskMemFree(parsing);
    item->Release();
  }
  std::sort(out.begin(), out.end(), [](const StartApp& a, const StartApp& b) {
    return LowerAscii(a.name) < LowerAscii(b.name);
  });
  return out;
}

}  // namespace rc
