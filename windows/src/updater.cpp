#include "updater.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "crypto.h"
#include "events.h"
#include "log.h"
#include "service.h"
#include "session.h"
#include "setup.h"
#include "util.h"
#include "version.h"

namespace rc {

namespace {

std::mutex g_mu;
UpdateInfo g_last;
std::atomic<bool> g_running{false};
std::atomic<bool> g_installing{false};
std::thread g_thread;
HANDLE g_stop = nullptr;

bool HttpGet(const std::string& url, std::string* body, std::string* error, size_t maxBytes = 64 * 1024 * 1024) {
  std::wstring wurl = Wide(url);
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {0}, path[4096] = {0}, extra[2048] = {0};
  uc.lpszHostName = host;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = 4096;
  uc.lpszExtraInfo = extra;
  uc.dwExtraInfoLength = 2048;
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
    if (error) *error = "endereço inválido: " + url;
    return false;
  }
  std::wstring agent = Wide(std::string("RemoteControl/") + RC_VERSION);
  HINTERNET s = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
  if (!s) s = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, 0);
  if (!s) {
    if (error) *error = LastErrorMessage("WinHttpOpen");
    return false;
  }
  WinHttpSetTimeouts(s, 10000, 10000, 20000, 60000);
  HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
  std::wstring target = std::wstring(path) + extra;
  HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                  : nullptr;
  bool ok = false;
  if (r) {
    const wchar_t* headers = L"Accept: application/vnd.github+json, application/octet-stream, */*\r\n";
    if (WinHttpSendRequest(r, headers, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
      DWORD status = 0, size = sizeof(status);
      WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                          &status, &size, WINHTTP_NO_HEADER_INDEX);
      body->clear();
      for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(r, &avail) || avail == 0) break;
        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(r, buf.data(), avail, &read) || read == 0) break;
        body->append(buf.data(), read);
        if (body->size() > maxBytes) break;
      }
      if (status == 200) {
        ok = true;
      } else if (error) {
        *error = status == 404 ? "nenhuma versão publicada ainda" : "o servidor respondeu " + std::to_string(status);
      }
    } else if (error) {
      *error = "sem conexão com o GitHub (" + WinErrorText(GetLastError()) + ")";
    }
  } else if (error) {
    *error = LastErrorMessage("WinHttpOpenRequest");
  }
  if (r) WinHttpCloseHandle(r);
  if (c) WinHttpCloseHandle(c);
  WinHttpCloseHandle(s);
  return ok;
}

std::wstring UpdateDir() { return DataDir() + L"\\update"; }

std::vector<int> VersionParts(std::string v) {
  if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
  std::vector<int> parts;
  int cur = 0;
  bool any = false;
  for (char ch : v) {
    if (ch >= '0' && ch <= '9') {
      cur = cur * 10 + (ch - '0');
      any = true;
    } else if (ch == '.') {
      parts.push_back(cur);
      cur = 0;
      any = false;
    } else {
      break;
    }
  }
  if (any || !parts.empty()) parts.push_back(cur);
  return parts;
}

void SetLast(const UpdateInfo& info) {
  std::lock_guard<std::mutex> lock(g_mu);
  g_last = info;
}

}  // namespace

int CompareVersions(const std::string& a, const std::string& b) {
  auto x = VersionParts(a), y = VersionParts(b);
  size_t n = std::max(x.size(), y.size());
  for (size_t i = 0; i < n; ++i) {
    int p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
    if (p != q) return p < q ? -1 : 1;
  }
  return 0;
}

UpdateInfo CheckForUpdate() {
  UpdateInfo info;
  info.current = RC_VERSION;
  info.checkedAt = UnixNow();
  std::string body;
  if (!HttpGet(std::string("https://api.github.com/repos/") + RC_UPDATE_REPO + "/releases/latest", &body,
               &info.error, 4 * 1024 * 1024)) {
    return info;
  }
  json j = json::parse(body, nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    info.error = "resposta inesperada do GitHub";
    return info;
  }
  info.ok = true;
  info.latest = j.value("tag_name", std::string());
  if (!info.latest.empty() && (info.latest[0] == 'v' || info.latest[0] == 'V')) info.latest.erase(0, 1);
  info.notes = j.value("body", std::string());
  if (j.contains("assets") && j["assets"].is_array()) {
    for (const auto& a : j["assets"]) {
      std::string name = a.value("name", std::string());
      std::string url = a.value("browser_download_url", std::string());
      if (name == "RemoteControl.exe") info.exeUrl = url;
      if (name == "RemoteControl.exe.sha256") info.shaUrl = url;
    }
  }
  info.available = !info.exeUrl.empty() && CompareVersions(info.latest, info.current) > 0;
  return info;
}

bool DownloadUpdate(const UpdateInfo& info, std::wstring* downloaded, std::string* error) {
  if (info.exeUrl.empty() || info.shaUrl.empty()) {
    if (error) *error = "a versão publicada não tem o programa do Windows";
    return false;
  }
  std::string shaText, exe;
  if (!HttpGet(info.shaUrl, &shaText, error, 4096)) return false;
  if (!HttpGet(info.exeUrl, &exe, error)) return false;
  std::string expected = LowerAscii(Trim(shaText)).substr(0, 64);
  std::string actual = ToHex(Sha256(exe));
  if (expected.size() != 64 || expected != actual) {
    if (error) *error = "o arquivo baixado não confere (SHA-256 diferente). Tente de novo.";
    return false;
  }
  if (!EnsureDataDir(error)) return false;
  CreateDirectoryW(UpdateDir().c_str(), nullptr);
  std::wstring path = UpdateDir() + L"\\RemoteControl-" + Wide(info.latest) + L".exe";
  if (!WriteWholeFile(path, exe)) {
    if (error) *error = LastErrorMessage("salvar a atualização");
    return false;
  }
  *downloaded = path;
  return true;
}

bool ReplaceExecutable(const std::wstring& downloaded, const std::wstring& target, std::string* error) {
  bool service = IsServiceInstalled();
  if (service) StopServiceIfRunning(nullptr);
  std::wstring old = target + L".old";
  DeleteFileW(old.c_str());
  // Um .exe em uso não pode ser apagado, mas pode ser renomeado.
  bool moved = false;
  for (int i = 0; i < 40 && !moved; ++i) {
    moved = MoveFileExW(target.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE ||
            GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES;
    if (!moved) Sleep(250);
  }
  if (!moved) {
    if (error) *error = LastErrorMessage("liberar o programa antigo");
    if (service) StartServiceNow(nullptr);
    return false;
  }
  if (!CopyFileW(downloaded.c_str(), target.c_str(), FALSE)) {
    if (error) *error = LastErrorMessage("copiar a versão nova");
    MoveFileExW(old.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);  // volta a antiga
    if (service) StartServiceNow(nullptr);
    return false;
  }
  if (service && !StartServiceNow(error)) return false;
  return true;
}

int RunApplyUpdate(const std::wstring& downloaded, const std::wstring& target) {
  LogInit(false);
  Sleep(1500);  // deixa o serviço responder ao celular antes de parar
  std::string err;
  if (ReplaceExecutable(downloaded, target, &err)) {
    Log("Atualização instalada: " + Utf8(target));
    return 0;
  }
  Log("Falha ao instalar a atualização: " + err);
  return 1;
}

void CleanupUpdateFiles() {
  DeleteFileW((SelfPath() + L".old").c_str());
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((UpdateDir() + L"\\*.exe").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    DeleteFileW((UpdateDir() + L"\\" + fd.cFileName).c_str());
  } while (FindNextFileW(h, &fd));
  FindClose(h);
}

UpdateInfo LastUpdateCheck() {
  std::lock_guard<std::mutex> lock(g_mu);
  return g_last;
}

namespace {

// Baixa e chama um processo separado que troca o .exe e reinicia o serviço.
bool InstallFromService(const UpdateInfo& info, std::string* error) {
  if (g_installing.exchange(true)) {
    if (error) *error = "já estou atualizando";
    return false;
  }
  std::wstring downloaded;
  if (!DownloadUpdate(info, &downloaded, error)) {
    g_installing = false;
    return false;
  }
  std::wstring cmd = L"\"" + downloaded + L"\" --apply-update \"" + downloaded + L"\" \"" + SelfPath() + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr,
                      nullptr, &si, &pi)) {
    if (error) *error = LastErrorMessage("iniciar o instalador");
    g_installing = false;
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  AddEvent("service", "Atualizando para a versão " + info.latest);
  return true;
}

}  // namespace

json StartServiceUpdate() {
  UpdateInfo info = CheckForUpdate();
  SetLast(info);
  if (!info.ok) return {{"ok", false}, {"message", "Não consegui buscar atualizações: " + info.error}};
  if (!info.available) return {{"ok", true}, {"message", "O PC já está na versão mais nova (" + info.current + ")."}};
  std::thread([info] {
    std::string err;
    if (!InstallFromService(info, &err)) AddEvent("service", "Falha ao atualizar: " + err);
  }).detach();
  return {{"ok", true},
          {"message", "Atualizando o PC para a versão " + info.latest + ". Ele fica offline por alguns segundos."}};
}

void StartUpdateChecker(ConfigStore* store) {
  if (g_running.exchange(true)) return;
  g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_thread = std::thread([store] {
    // Primeira olhada 1 minuto depois de ligar; depois a cada 6 horas.
    DWORD wait = 60 * 1000;
    while (WaitForSingleObject(g_stop, wait) == WAIT_TIMEOUT) {
      wait = 6 * 3600 * 1000;
      UpdateInfo info = CheckForUpdate();
      UpdateInfo prev = LastUpdateCheck();
      SetLast(info);
      if (!info.available) continue;
      if (prev.latest != info.latest) AddEvent("service", "Nova versão disponível: " + info.latest);
      if (store->Get().auto_update) {
        std::string err;
        if (!InstallFromService(info, &err)) AddEvent("service", "Falha ao atualizar sozinho: " + err);
      }
    }
  });
}

void StopUpdateChecker() {
  if (!g_running.exchange(false)) return;
  SetEvent(g_stop);
  if (g_thread.joinable()) g_thread.join();
  CloseHandle(g_stop);
}

}  // namespace rc
