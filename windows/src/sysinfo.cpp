#include "sysinfo.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <wtsapi32.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "events.h"
#include "session.h"
#include "updater.h"
#include "users.h"
#include "logonbridge.h"
#include "util.h"
#include "version.h"

namespace rc {

namespace {

uint64_t FtToU64(const FILETIME& ft) { return (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime; }

int64_t FtToUnix(const FILETIME& ft) {
  uint64_t v = FtToU64(ft);
  if (v == 0) return 0;
  return (int64_t)(v / 10000000ULL) - 11644473600LL;
}

uint64_t NowFt() {
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  return FtToU64(ft);
}

int CpuCount() {
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return si.dwNumberOfProcessors > 0 ? (int)si.dwNumberOfProcessors : 1;
}

// Para calcular CPU por processo comparamos com a leitura anterior.
struct CpuSample {
  uint64_t cpu;
  uint64_t wall;
};
std::mutex g_cpuMu;
std::map<std::pair<DWORD, uint64_t>, CpuSample> g_cpuPrev;

std::atomic<double> g_systemCpu{-1};
std::atomic<bool> g_monitorRun{false};
std::thread g_monitor;

std::string RegString(HKEY root, const wchar_t* sub, const wchar_t* name) {
  wchar_t buf[256];
  DWORD size = sizeof(buf);
  if (RegGetValueW(root, sub, name, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS) return Utf8(buf);
  return {};
}

}  // namespace

bool SameExe(const std::string& a, const std::string& b) {
  std::string x = LowerAscii(a), y = LowerAscii(b);
  auto strip = [](std::string& s) {
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".exe") == 0) s.resize(s.size() - 4);
  };
  strip(x);
  strip(y);
  return x == y;
}

std::vector<ProcInfo> SnapshotProcesses() {
  std::vector<ProcInfo> out;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return out;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  uint64_t now = NowFt();
  int cpus = CpuCount();
  std::map<std::pair<DWORD, uint64_t>, CpuSample> next;
  std::lock_guard<std::mutex> lock(g_cpuMu);
  for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
    ProcInfo p;
    p.pid = pe.th32ProcessID;
    p.parentPid = pe.th32ParentProcessID;
    p.exe = Utf8(pe.szExeFile);
    ProcessIdToSessionId(p.pid, &p.session);
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, p.pid);
    if (!h) h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid);
    if (h) {
      PROCESS_MEMORY_COUNTERS pmc{};
      if (GetProcessMemoryInfo(h, &pmc, sizeof(pmc))) p.memoryBytes = pmc.WorkingSetSize;
      FILETIME c, e, k, u;
      if (GetProcessTimes(h, &c, &e, &k, &u)) {
        p.startTime = FtToUnix(c);
        uint64_t cpu = FtToU64(k) + FtToU64(u);
        auto key = std::make_pair(p.pid, FtToU64(c));
        auto it = g_cpuPrev.find(key);
        if (it != g_cpuPrev.end() && now > it->second.wall && now - it->second.wall < 600000000ULL) {
          double pct = 100.0 * double(cpu - it->second.cpu) / double(now - it->second.wall) / cpus;
          p.cpuPercent = std::clamp(pct, 0.0, 100.0);
        }
        next[key] = {cpu, now};
      }
      CloseHandle(h);
    }
    out.push_back(std::move(p));
  }
  CloseHandle(snap);
  g_cpuPrev.swap(next);
  return out;
}

std::vector<NetInterface> NetworkInterfaces() {
  std::vector<NetInterface> out;
  ULONG size = 16 * 1024;
  std::vector<BYTE> buf;
  ULONG rc = ERROR_BUFFER_OVERFLOW;
  for (int i = 0; i < 3 && rc == ERROR_BUFFER_OVERFLOW; ++i) {
    buf.resize(size);
    rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                              nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &size);
  }
  if (rc != NO_ERROR) return out;
  for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    NetInterface ni;
    ni.name = Utf8(a->FriendlyName ? a->FriendlyName : L"");
    char mac[32] = {0};
    if (a->PhysicalAddressLength == 6) {
      snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", a->PhysicalAddress[0], a->PhysicalAddress[1],
               a->PhysicalAddress[2], a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
    }
    ni.mac = mac;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
      if (sin->sin_family != AF_INET) continue;
      char ip[INET_ADDRSTRLEN] = {0};
      inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
      if (strncmp(ip, "169.254.", 8) == 0) continue;
      ni.ipv4.push_back(ip);
      uint32_t addr = ntohl(sin->sin_addr.s_addr);
      uint8_t prefix = u->OnLinkPrefixLength;
      uint32_t mask = prefix == 0 ? 0 : (prefix >= 32 ? 0xFFFFFFFFu : ~((1u << (32 - prefix)) - 1));
      in_addr b{};
      b.s_addr = htonl(addr | ~mask);
      char bc[INET_ADDRSTRLEN] = {0};
      inet_ntop(AF_INET, &b, bc, sizeof(bc));
      ni.broadcast.push_back(bc);
    }
    if (!ni.ipv4.empty()) out.push_back(std::move(ni));
  }
  return out;
}

std::string Hostname() {
  wchar_t buf[256];
  DWORD size = 256;
  if (GetComputerNameExW(ComputerNameDnsHostname, buf, &size)) return Utf8(buf);
  return "PC";
}

std::string OsDescription() {
  const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
  std::string product = RegString(HKEY_LOCAL_MACHINE, key, L"ProductName");
  std::string display = RegString(HKEY_LOCAL_MACHINE, key, L"DisplayVersion");
  std::string build = RegString(HKEY_LOCAL_MACHINE, key, L"CurrentBuild");
  // O registro do Windows 11 ainda diz "Windows 10".
  if (!build.empty() && std::atoi(build.c_str()) >= 22000) {
    auto pos = product.find("Windows 10");
    if (pos != std::string::npos) product.replace(pos, 10, "Windows 11");
  }
  std::string out = product.empty() ? "Windows" : product;
  if (!display.empty()) out += " " + display;
  if (!build.empty()) out += " (build " + build + ")";
  return out;
}

std::string ConsoleState(std::string* user, std::string* domain, DWORD* sessionOut) {
  DWORD session = ConsoleSessionId();
  SessionInfo s = QuerySession(session);
  if (user) *user = s.user;
  if (domain) *domain = s.domain;
  if (sessionOut) *sessionOut = session;
  if (s.user.empty()) return "logon_screen";
  if (s.locked == 1) return "locked";
  if (s.locked == 0) return "unlocked";
  return "unknown";
}

json ProcessJson(const ProcInfo& p) {
  json j = {{"pid", p.pid},
            {"parent_pid", p.parentPid},
            {"session", p.session},
            {"exe", p.exe},
            {"memory_mb", double(p.memoryBytes) / (1024.0 * 1024.0)},
            {"start_time", p.startTime}};
  j["cpu_percent"] = p.cpuPercent >= 0 ? json(p.cpuPercent) : json(nullptr);
  return j;
}

json TrackedJson(const Config& cfg, const std::vector<ProcInfo>& procs) {
  json arr = json::array();
  for (const auto& t : cfg.tracked) {
    json pids = json::array();
    double mem = 0, cpu = 0;
    bool anyCpu = false;
    int64_t started = 0;
    for (const auto& p : procs) {
      if (!SameExe(p.exe, t.exe)) continue;
      pids.push_back(p.pid);
      mem += double(p.memoryBytes) / (1024.0 * 1024.0);
      if (p.cpuPercent >= 0) {
        cpu += p.cpuPercent;
        anyCpu = true;
      }
      if (p.startTime && (started == 0 || p.startTime < started)) started = p.startTime;
    }
    arr.push_back({{"name", t.name},
                   {"exe", t.exe},
                   {"running", !pids.empty()},
                   {"count", pids.size()},
                   {"pids", pids},
                   {"memory_mb", mem},
                   {"cpu_percent", anyCpu ? json(cpu) : json(nullptr)},
                   {"started_at", started}});
  }
  return arr;
}

json StatusJson(const Config& cfg) {
  json j;
  j["version"] = RC_VERSION;
  j["hostname"] = Hostname();
  j["os"] = OsDescription();
  j["server_time"] = UnixNow();
  j["uptime_seconds"] = GetTickCount64() / 1000;
  double cpu = SystemCpuPercent();
  j["cpu_percent"] = cpu >= 0 ? json(cpu) : json(nullptr);

  MEMORYSTATUSEX ms{};
  ms.dwLength = sizeof(ms);
  if (GlobalMemoryStatusEx(&ms)) {
    double total = double(ms.ullTotalPhys) / (1024.0 * 1024.0);
    double avail = double(ms.ullAvailPhys) / (1024.0 * 1024.0);
    j["memory"] = {{"total_mb", total}, {"used_mb", total - avail}, {"percent", ms.dwMemoryLoad}};
  }

  std::string user, domain;
  DWORD session = 0;
  std::string state = ConsoleState(&user, &domain, &session);
  j["console"] = {{"session_id", session}, {"user", user}, {"domain", domain}, {"state", state}};

  json sessions = json::array();
  WTS_SESSION_INFOW* list = nullptr;
  DWORD count = 0;
  if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &count)) {
    for (DWORD i = 0; i < count; ++i) {
      SessionInfo s = QuerySession(list[i].SessionId);
      if (s.user.empty()) continue;
      sessions.push_back({{"id", s.id},
                          {"user", s.user},
                          {"domain", s.domain},
                          {"state", s.connectState},
                          {"locked", s.locked == 1}});
    }
    WTSFreeMemory(list);
  }
  j["sessions"] = sessions;

  // Usuários que podem entrar, e como cada um pode entrar pelo celular.
  std::string lockSid = LockScreenUserSid();
  bool module = cfg.credential_provider && CredentialProviderRegistered();
  json users = json::array();
  for (const auto& u : ListWindowsUsers()) {
    const UserSecrets* sec = SecretsFor(cfg, u.sid);
    bool hasPassword = sec && !sec->password_protected.empty();
    bool hasPin = (sec && !sec->pin_protected.empty()) || (u.sid == lockSid && !cfg.pin_protected.empty());
    bool helloBio = UsesWindowsHelloBiometrics(u.sid);
    json methods = json::array();
    if (hasPassword && cfg.credential_provider) methods.push_back("password");
    // Com digital/rosto no Windows, a tela não mostra a caixa do PIN: digitar não adianta.
    if (hasPin && u.sid == lockSid && !helloBio) methods.push_back("pin");
    users.push_back({{"sid", u.sid},
                     {"name", u.name},
                     {"display_name", DisplayName(u)},
                     {"kind", u.kind},
                     {"logged_in", u.loggedIn},
                     {"locked", u.locked},
                     {"on_screen", u.onScreen},
                     {"lock_screen", u.sid == lockSid},
                     {"has_password", hasPassword},
                     {"has_pin", hasPin},
                     {"windows_hello_biometrics", helloBio},
                     {"methods", methods}});
  }
  j["users"] = users;
  j["logon_module"] = module;

  json net = json::array();
  for (const auto& n : NetworkInterfaces()) {
    net.push_back({{"name", n.name}, {"mac", n.mac}, {"ipv4", n.ipv4}, {"broadcast", n.broadcast}});
  }
  j["network"] = net;

  auto procs = SnapshotProcesses();
  j["tracked"] = TrackedJson(cfg, procs);
  json apps = json::array();
  for (const auto& a : cfg.apps) {
    bool running = false;
    if (!a.process.empty()) {
      for (const auto& p : procs) {
        if (SameExe(p.exe, a.process)) {
          running = true;
          break;
        }
      }
    }
    apps.push_back({{"id", a.id}, {"name", a.name}, {"running", running}, {"can_close", !a.process.empty()}});
  }
  j["apps"] = apps;
  // Alguém consegue entrar pelo celular? (nome antigo do campo, mantido para apps antigos)
  bool anyLogin = !cfg.pin_protected.empty();
  for (const auto& u : j["users"]) anyLogin = anyLogin || !u["methods"].empty();
  j["pin_configured"] = anyLogin;
  UpdateInfo up = LastUpdateCheck();
  j["update"] = {{"available", up.available},
                 {"latest", up.latest},
                 {"checked_at", up.checkedAt},
                 {"auto", cfg.auto_update}};
  return j;
}

double SystemCpuPercent() { return g_systemCpu.load(); }

void StartMonitor(ConfigStore* store) {
  if (g_monitorRun.exchange(true)) return;
  g_monitor = std::thread([store] {
    FILETIME idle0, kern0, user0;
    GetSystemTimes(&idle0, &kern0, &user0);
    std::map<std::string, bool> lastRunning;
    bool first = true;
    while (g_monitorRun.load()) {
      for (int i = 0; i < 30 && g_monitorRun.load(); ++i) Sleep(100);
      FILETIME idle1, kern1, user1;
      if (GetSystemTimes(&idle1, &kern1, &user1)) {
        uint64_t idle = FtToU64(idle1) - FtToU64(idle0);
        uint64_t total = (FtToU64(kern1) - FtToU64(kern0)) + (FtToU64(user1) - FtToU64(user0));
        if (total > 0) g_systemCpu = std::clamp(100.0 * double(total - idle) / double(total), 0.0, 100.0);
        idle0 = idle1;
        kern0 = kern1;
        user0 = user1;
      }

      // Avisa quando um processo acompanhado abre ou fecha.
      Config cfg = store->Get();
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
      if (snap == INVALID_HANDLE_VALUE) continue;
      std::set<std::string> running;
      PROCESSENTRY32W pe{};
      pe.dwSize = sizeof(pe);
      for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        running.insert(LowerAscii(Utf8(pe.szExeFile)));
      }
      CloseHandle(snap);
      for (const auto& t : cfg.tracked) {
        bool now = false;
        for (const auto& r : running) {
          if (SameExe(r, t.exe)) {
            now = true;
            break;
          }
        }
        auto it = lastRunning.find(t.exe);
        if (!first && it != lastRunning.end() && it->second != now) {
          AddEvent("process", t.name + (now ? " abriu" : " fechou"));
        }
        lastRunning[t.exe] = now;
      }
      first = false;
    }
  });
}

void StopMonitor() {
  if (!g_monitorRun.exchange(false)) return;
  if (g_monitor.joinable()) g_monitor.join();
}

}  // namespace rc
