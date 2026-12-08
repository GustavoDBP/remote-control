#include "logonbridge.h"

#include <windows.h>
#include <sddl.h>

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../third_party/json.hpp"
#include "cp_shared.h"
#include "log.h"
#include "util.h"

namespace rc {

using json = nlohmann::json;

namespace {

const int kResourceCpDll = 300;
const ULONGLONG kQueueTtlMs = 30000;

struct Client {
  HANDLE pipe = INVALID_HANDLE_VALUE;
  std::mutex writeMu;
  std::string scenario;
  ULONGLONG connectedAt = 0;
};

std::mutex g_mu;
std::condition_variable g_cv;
std::vector<std::shared_ptr<Client>> g_clients;
std::map<uint64_t, LogonAttempt> g_attempts;
std::string g_queued;  // pedido esperando uma tela conectar
uint64_t g_queuedId = 0;
ULONGLONG g_queuedAt = 0;
uint64_t g_nextId = 1;
HANDLE g_stop = nullptr;
std::thread g_accept;

void Wipe(std::string& s) {
  if (!s.empty()) SecureZeroMemory(s.data(), s.size());
  s.clear();
}

bool WriteMessage(Client& c, const std::string& data) {
  std::lock_guard<std::mutex> lock(c.writeMu);
  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ov.hEvent) return false;
  DWORD written = 0;
  BOOL ok = WriteFile(c.pipe, data.data(), (DWORD)data.size(), &written, &ov);
  if (!ok && GetLastError() == ERROR_IO_PENDING) {
    if (WaitForSingleObject(ov.hEvent, 3000) != WAIT_OBJECT_0) CancelIoEx(c.pipe, &ov);
    ok = GetOverlappedResult(c.pipe, &ov, &written, TRUE);
  }
  CloseHandle(ov.hEvent);
  return ok && written == data.size();
}

void HandleMessage(const std::shared_ptr<Client>& c, const std::string& raw) {
  json m = json::parse(raw, nullptr, false);
  if (!m.is_object()) return;
  std::string type = m.value("type", std::string());
  if (type == "hello") {
    std::string queued;
    uint64_t queuedId = 0;
    {
      std::lock_guard<std::mutex> lock(g_mu);
      c->scenario = m.value("scenario", std::string());
      if (!g_queued.empty() && GetTickCount64() - g_queuedAt < kQueueTtlMs) {
        queued.swap(g_queued);
        queuedId = g_queuedId;
      }
      Wipe(g_queued);
    }
    Log("tela de login conectada (" + c->scenario + ")");
    if (!queued.empty()) {
      bool ok = WriteMessage(*c, queued);
      Wipe(queued);
      std::lock_guard<std::mutex> lock(g_mu);
      if (ok) g_attempts[queuedId].delivered = true;
      g_cv.notify_all();
    }
    return;
  }
  uint64_t id = m.value("id", (uint64_t)0);
  std::lock_guard<std::mutex> lock(g_mu);
  auto it = g_attempts.find(id);
  if (it == g_attempts.end()) return;
  if (type == "submitted") {
    it->second.submitted = true;
  } else if (type == "result") {
    it->second.hasResult = true;
    it->second.status = (long)m.value("status", 0LL);
    it->second.substatus = (long)m.value("substatus", 0LL);
  }
  g_cv.notify_all();
}

void ClientLoop(std::shared_ptr<Client> c) {
  std::string buf(64 * 1024, '\0'), message;
  HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  while (ev) {
    OVERLAPPED ov{};
    ov.hEvent = ev;
    ResetEvent(ev);
    DWORD got = 0;
    BOOL ok = ReadFile(c->pipe, buf.data(), (DWORD)buf.size(), &got, &ov);
    DWORD err = ok ? 0 : GetLastError();
    if (!ok && err == ERROR_IO_PENDING) {
      HANDLE waits[2] = {g_stop, ev};
      if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
        CancelIoEx(c->pipe, &ov);
        GetOverlappedResult(c->pipe, &ov, &got, TRUE);
        break;
      }
      ok = GetOverlappedResult(c->pipe, &ov, &got, FALSE);
      err = ok ? 0 : GetLastError();
    }
    if (ok || err == ERROR_MORE_DATA) {
      message.append(buf.data(), got);
      if (ok) {
        HandleMessage(c, message);
        message.clear();
      }
      continue;
    }
    break;
  }
  if (ev) CloseHandle(ev);
  {
    std::lock_guard<std::mutex> lock(g_mu);
    for (auto it = g_clients.begin(); it != g_clients.end(); ++it) {
      if (*it == c) {
        g_clients.erase(it);
        break;
      }
    }
  }
  std::lock_guard<std::mutex> lock(c->writeMu);
  DisconnectNamedPipe(c->pipe);
  CloseHandle(c->pipe);
  c->pipe = INVALID_HANDLE_VALUE;
}

void AcceptLoop() {
  PSECURITY_DESCRIPTOR sd = nullptr;
  // Só SYSTEM: a tela de login roda como SYSTEM, e nenhum usuário consegue ler as senhas.
  ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)", SDDL_REVISION_1, &sd, nullptr);
  SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
  bool first = true;
  while (WaitForSingleObject(g_stop, 0) == WAIT_TIMEOUT) {
    DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    HANDLE h = CreateNamedPipeW(kCpPipeName, openMode,
                                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                PIPE_UNLIMITED_INSTANCES, 64 * 1024, 64 * 1024, 0, &sa);
    if (h == INVALID_HANDLE_VALUE) {
      Log(LastErrorMessage("criar o canal da tela de login"));
      if (WaitForSingleObject(g_stop, 5000) == WAIT_OBJECT_0) break;
      continue;
    }
    first = false;
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool connected = ConnectNamedPipe(h, &ov) != FALSE;
    DWORD err = connected ? 0 : GetLastError();
    if (err == ERROR_PIPE_CONNECTED) {
      connected = true;
    } else if (err == ERROR_IO_PENDING) {
      HANDLE waits[2] = {g_stop, ov.hEvent};
      if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        DWORD dummy = 0;
        connected = GetOverlappedResult(h, &ov, &dummy, FALSE) != FALSE;
      } else {
        CancelIoEx(h, &ov);
      }
    }
    CloseHandle(ov.hEvent);
    if (!connected) {
      CloseHandle(h);
      continue;
    }
    auto c = std::make_shared<Client>();
    c->pipe = h;
    c->connectedAt = GetTickCount64();
    {
      std::lock_guard<std::mutex> lock(g_mu);
      g_clients.push_back(c);
    }
    std::thread(ClientLoop, c).detach();
  }
  if (sd) LocalFree(sd);
}

std::shared_ptr<Client> NewestClient() {
  std::shared_ptr<Client> best;
  for (auto& c : g_clients) {
    if (c->scenario.empty()) continue;  // ainda não se apresentou
    if (!best || c->connectedAt > best->connectedAt) best = c;
  }
  return best;
}

// ---------- instalação ----------

const wchar_t kCpRegKey[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\Credential Providers\\";
const wchar_t kClsidRegKey[] = L"SOFTWARE\\Classes\\CLSID\\";

bool SetRegString(HKEY root, const std::wstring& path, const wchar_t* name, const std::wstring& value,
                  std::string* error) {
  HKEY k;
  LONG r = RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &k, nullptr);
  if (r == ERROR_SUCCESS) {
    r = RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       (DWORD)((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
  }
  if (r != ERROR_SUCCESS && error) *error = "registro do Windows: " + WinErrorText((DWORD)r);
  return r == ERROR_SUCCESS;
}

}  // namespace

void StartLogonBridge() {
  if (g_stop) return;
  g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_accept = std::thread(AcceptLoop);
}

void StopLogonBridge() {
  if (!g_stop) return;
  SetEvent(g_stop);
  if (g_accept.joinable()) g_accept.join();
}

bool LogonScreenConnected(std::string* scenario) {
  std::lock_guard<std::mutex> lock(g_mu);
  auto c = NewestClient();
  if (c && scenario) *scenario = c->scenario;
  return c != nullptr;
}

LogonAttempt SendLogonToScreen(const std::string& sid, const std::string& display, const std::string& user,
                               const std::string& domain, const std::string& password, int waitMs) {
  uint64_t id;
  std::shared_ptr<Client> target;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    id = g_nextId++;
    g_attempts[id].id = id;
    target = NewestClient();
    if (g_attempts.size() > 50) g_attempts.erase(g_attempts.begin());
  }
  json msg = {{"type", "logon"}, {"id", id}, {"sid", sid}, {"display", display}, {"user", user}, {"domain", domain},
              {"password", password}};
  std::string data = msg.dump();
  msg.clear();
  bool sent = target && WriteMessage(*target, data);
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (sent) {
      g_attempts[id].delivered = true;
      Wipe(g_queued);
    } else {
      Wipe(g_queued);
      g_queued = data;  // entrega quando a tela conectar
      g_queuedId = id;
      g_queuedAt = GetTickCount64();
    }
  }
  Wipe(data);

  std::unique_lock<std::mutex> lock(g_mu);
  g_cv.wait_for(lock, std::chrono::milliseconds(waitMs), [&] {
    const LogonAttempt& a = g_attempts[id];
    return a.submitted || a.hasResult;
  });
  LogonAttempt out = g_attempts[id];
  if (!out.delivered && g_queuedId == id) {
    Wipe(g_queued);  // ninguém pegou: não deixa a senha guardada
  }
  return out;
}

LogonAttempt GetLogonAttempt(uint64_t id) {
  std::lock_guard<std::mutex> lock(g_mu);
  auto it = g_attempts.find(id);
  return it == g_attempts.end() ? LogonAttempt{} : it->second;
}

void CancelLogonOnScreen() {
  std::vector<std::shared_ptr<Client>> clients;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    Wipe(g_queued);
    clients = g_clients;
  }
  for (auto& c : clients) WriteMessage(*c, R"({"type":"cancel"})");
}

bool InstallCredentialProvider(const std::wstring& dir, std::string* error) {
  HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kResourceCpDll), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
  HGLOBAL mem = res ? LoadResource(nullptr, res) : nullptr;
  const void* data = mem ? LockResource(mem) : nullptr;
  DWORD size = res ? SizeofResource(nullptr, res) : 0;
  if (!data || size == 0) {
    if (error) *error = "este .exe não traz o módulo da tela de login";
    return false;
  }
  std::string bytes(static_cast<const char*>(data), size);
  std::wstring dest = dir + L"\\" + kCpDllName;

  std::string current;
  if (!ReadWholeFile(dest, &current) || current != bytes) {
    std::wstring tmp = dest + L".new";
    if (!WriteWholeFile(tmp, bytes)) {
      if (error) *error = LastErrorMessage("gravar o módulo da tela de login");
      return false;
    }
    if (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES) {
      // A tela de login pode estar usando a DLL: renomear funciona mesmo assim.
      std::wstring old = dest + L".old" + std::to_wstring(GetTickCount64());
      if (MoveFileExW(dest.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (!DeleteFileW(old.c_str())) MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
      }
    }
    if (!MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      if (error) *error = LastErrorMessage("trocar o módulo da tela de login");
      DeleteFileW(tmp.c_str());
      return false;
    }
  }

  std::wstring clsidKey = std::wstring(kClsidRegKey) + kCpClsidText;
  return SetRegString(HKEY_LOCAL_MACHINE, clsidKey, nullptr, L"Remote Control", error) &&
         SetRegString(HKEY_LOCAL_MACHINE, clsidKey + L"\\InprocServer32", nullptr, dest, error) &&
         SetRegString(HKEY_LOCAL_MACHINE, clsidKey + L"\\InprocServer32", L"ThreadingModel", L"Apartment", error) &&
         SetRegString(HKEY_LOCAL_MACHINE, std::wstring(kCpRegKey) + kCpClsidText, nullptr, L"Remote Control", error);
}

bool UninstallCredentialProvider(const std::wstring& dir, std::string* error) {
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, (std::wstring(kCpRegKey) + kCpClsidText).c_str());
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, (std::wstring(kClsidRegKey) + kCpClsidText).c_str());
  std::wstring dest = dir + L"\\" + kCpDllName;
  if (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(dest.c_str())) {
    MoveFileExW(dest.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  }
  (void)error;
  return true;
}

bool CredentialProviderRegistered() {
  HKEY k;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (std::wstring(kCpRegKey) + kCpClsidText).c_str(), 0,
                    KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) {
    return false;
  }
  RegCloseKey(k);
  return true;
}

}  // namespace rc
