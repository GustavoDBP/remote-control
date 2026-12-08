#include "config.h"

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>


#include "crypto.h"
#include "log.h"
#include "util.h"

namespace rc {

std::wstring DataDir() {
  static std::wstring dir = [] {
    PWSTR p = nullptr;
    std::wstring base = L"C:\\ProgramData";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &p))) base = p;
    if (p) CoTaskMemFree(p);
    return base + L"\\RemoteControl";
  }();
  return dir;
}

std::wstring ConfigPath() { return DataDir() + L"\\config.json"; }

bool EnsureDataDir(std::string* error) {
  std::wstring dir = DataDir();
  if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
  // Só SYSTEM e Administradores podem ler a pasta: ela guarda a chave e o PIN cifrado.
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",
                                                           SDDL_REVISION_1, &sd, nullptr)) {
    sa.lpSecurityDescriptor = sd;
  }
  BOOL ok = CreateDirectoryW(dir.c_str(), sd ? &sa : nullptr);
  if (sd) LocalFree(sd);
  if (!ok && GetLastError() != ERROR_ALREADY_EXISTS) {
    if (error) *error = LastErrorMessage("CreateDirectory");
    return false;
  }
  return true;
}

const char kDefaultRelayUrl[] = "wss://relay-production-26615f34.up.railway.app";

json DefaultConfigJson() {
  json j;
  j["port"] = 8765;
  j["bind"] = "0.0.0.0";
  j["key"] = GeneratePairingKey();
  j["pin_protected"] = "";
  j["shutdown_delay_seconds"] = 5;
  j["auto_update"] = false;
  j["unlock"] = {{"wake_delay_ms", 1500}, {"key_delay_ms", 50}, {"press_enter", "auto"}, {"wake_key", "space"}};
  j["apps"] = json::array({
      {{"id", "claude"},
       {"name", "Claude"},
       {"aliases", {"claude", "cloud", "clode"}},
       {"path", "%LOCALAPPDATA%\\AnthropicClaude\\claude.exe"},
       {"args", ""},
       {"process", "claude.exe"}},
      {{"id", "notepad"},
       {"name", "Bloco de Notas"},
       {"aliases", {"bloco de notas", "notepad", "notas"}},
       {"path", "notepad.exe"},
       {"process", "notepad.exe"}},
      {{"id", "explorer"},
       {"name", "Explorador de Arquivos"},
       {"aliases", {"explorador", "arquivos", "pastas", "explorer"}},
       {"path", "explorer.exe"},
       {"shell", false}},
  });
  j["tracked_processes"] = json::array({
      {{"name", "Claude"}, {"exe", "claude.exe"}},
      {{"name", "Chrome"}, {"exe", "chrome.exe"}},
  });
  return j;
}

bool LoadConfigJson(json* out, std::string* error) {
  std::string text;
  if (!ReadWholeFile(ConfigPath(), &text)) {
    if (error) *error = "não consegui abrir " + Utf8(ConfigPath());
    return false;
  }
  try {
    *out = json::parse(text, nullptr, true, /*ignore_comments=*/true);
  } catch (const std::exception& e) {
    if (error) *error = std::string("config.json inválido: ") + e.what();
    return false;
  }
  return true;
}

bool SaveConfigJson(const json& j, std::string* error) {
  if (!EnsureDataDir(error)) return false;
  std::wstring tmp = ConfigPath() + L".tmp";
  if (!WriteWholeFile(tmp, j.dump(2))) {
    if (error) *error = LastErrorMessage(("gravar " + Utf8(tmp)).c_str());
    return false;
  }
  if (!MoveFileExW(tmp.c_str(), ConfigPath().c_str(), MOVEFILE_REPLACE_EXISTING)) {
    if (error) *error = LastErrorMessage("MoveFileEx");
    return false;
  }
  return true;
}

bool EnsureConfigFile(std::string* error) {
  if (!EnsureDataDir(error)) return false;
  if (GetFileAttributesW(ConfigPath().c_str()) != INVALID_FILE_ATTRIBUTES) return true;
  return SaveConfigJson(DefaultConfigJson(), error);
}

Config ParseConfig(const json& j) {
  Config c;
  c.port = j.value("port", c.port);
  c.bind = j.value("bind", c.bind);
  c.key = j.value("key", std::string());
  c.pin_protected = j.value("pin_protected", std::string());
  if (j.contains("users") && j["users"].is_object()) {
    for (auto it = j["users"].begin(); it != j["users"].end(); ++it) {
      if (!it.value().is_object()) continue;
      UserSecrets u;
      u.name = it.value().value("name", std::string());
      u.pin_protected = it.value().value("pin_protected", std::string());
      c.users[it.key()] = std::move(u);
    }
  }
  c.shutdown_delay_seconds = j.value("shutdown_delay_seconds", c.shutdown_delay_seconds);
  c.auto_update = j.value("auto_update", c.auto_update);
  if (j.contains("unlock") && j["unlock"].is_object()) {
    const auto& u = j["unlock"];
    c.unlock.wake_delay_ms = u.value("wake_delay_ms", c.unlock.wake_delay_ms);
    c.unlock.key_delay_ms = u.value("key_delay_ms", c.unlock.key_delay_ms);
    c.unlock.press_enter = u.value("press_enter", c.unlock.press_enter);
    c.unlock.wake_key = u.value("wake_key", c.unlock.wake_key);
  }
  c.relay.url = kDefaultRelayUrl;
  if (j.contains("relay") && j["relay"].is_object()) {
    const auto& r = j["relay"];
    c.relay.enabled = r.value("enabled", c.relay.enabled);
    std::string url = r.value("url", std::string());
    if (!url.empty()) c.relay.url = url;
    c.relay.token = r.value("token", std::string());
  }
  if (j.contains("apps") && j["apps"].is_array()) {
    for (const auto& a : j["apps"]) {
      if (!a.is_object()) continue;
      AppEntry e;
      e.id = a.value("id", std::string());
      e.name = a.value("name", e.id);
      e.path = a.value("path", std::string());
      e.args = a.value("args", std::string());
      e.process = a.value("process", std::string());
      e.shell = a.value("shell", false);
      if (a.contains("aliases") && a["aliases"].is_array()) {
        for (const auto& al : a["aliases"]) {
          if (al.is_string()) e.aliases.push_back(al.get<std::string>());
        }
      }
      if (e.id.empty() || e.path.empty()) continue;
      c.apps.push_back(std::move(e));
    }
  }
  if (j.contains("tracked_processes") && j["tracked_processes"].is_array()) {
    for (const auto& t : j["tracked_processes"]) {
      if (!t.is_object()) continue;
      TrackedProcess p;
      p.exe = t.value("exe", std::string());
      p.name = t.value("name", p.exe);
      if (!p.exe.empty()) c.tracked.push_back(std::move(p));
    }
  }
  return c;
}

namespace {
uint64_t FileMtime(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA attr{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attr)) return 0;
  return (uint64_t(attr.ftLastWriteTime.dwHighDateTime) << 32) | attr.ftLastWriteTime.dwLowDateTime;
}
}  // namespace

bool ConfigStore::Init(std::string* error) {
  if (!EnsureConfigFile(error)) return false;
  json j;
  if (!LoadConfigJson(&j, error)) return false;
  std::lock_guard<std::mutex> lock(mu_);
  cfg_ = ParseConfig(j);
  mtime_ = FileMtime(ConfigPath());
  if (cfg_.key.empty()) {
    if (error) *error = "config.json não tem \"key\". Abra o Remote Control e clique em \"Nova chave\".";
    return false;
  }
  return true;
}

Config ConfigStore::Get() {
  std::lock_guard<std::mutex> lock(mu_);
  uint64_t m = FileMtime(ConfigPath());
  if (m != 0 && m != mtime_) {
    json j;
    std::string err;
    if (LoadConfigJson(&j, &err)) {
      Config next = ParseConfig(j);
      if (!next.key.empty()) {
        cfg_ = std::move(next);
        Log("config.json recarregado");
      }
    } else {
      Log("config.json mudou mas não pôde ser lido: " + err);
    }
    mtime_ = m;
  }
  return cfg_;
}

}  // namespace rc
