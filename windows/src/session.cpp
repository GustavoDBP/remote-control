#include "session.h"

#include <userenv.h>
#include <wtsapi32.h>

#include <vector>

#include "util.h"

namespace rc {

namespace {

// Estruturas de WTSSessionInfoEx (nem todo SDK traz; o layout é o oficial).
const int kWtsSessionInfoEx = 25;
struct RcWtsInfoExLevel1 {
  ULONG SessionId;
  WTS_CONNECTSTATE_CLASS SessionState;
  LONG SessionFlags;
  WCHAR WinStationName[33];
  WCHAR UserName[21];
  WCHAR DomainName[18];
  LARGE_INTEGER LogonTime;
  LARGE_INTEGER ConnectTime;
  LARGE_INTEGER DisconnectTime;
  LARGE_INTEGER LastInputTime;
  LARGE_INTEGER CurrentTime;
  DWORD IncomingBytes;
  DWORD OutgoingBytes;
  DWORD IncomingFrames;
  DWORD OutgoingFrames;
  DWORD IncomingCompressedBytes;
  DWORD OutgoingCompressedBytes;
};
struct RcWtsInfoEx {
  DWORD Level;
  union {
    RcWtsInfoExLevel1 Level1;
  } Data;
};

std::string QueryString(DWORD session, WTS_INFO_CLASS cls) {
  LPWSTR buf = nullptr;
  DWORD bytes = 0;
  std::string out;
  if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, cls, &buf, &bytes) && buf) {
    out = Utf8(buf);
  }
  if (buf) WTSFreeMemory(buf);
  return out;
}

const char* StateName(WTS_CONNECTSTATE_CLASS s) {
  switch (s) {
    case WTSActive: return "active";
    case WTSConnected: return "connected";
    case WTSConnectQuery: return "connect_query";
    case WTSShadow: return "shadow";
    case WTSDisconnected: return "disconnected";
    case WTSIdle: return "idle";
    case WTSListen: return "listen";
    case WTSReset: return "reset";
    case WTSDown: return "down";
    case WTSInit: return "init";
  }
  return "unknown";
}

std::wstring Quote(const std::wstring& s) { return L"\"" + s + L"\""; }

struct Handle {
  HANDLE h = nullptr;
  ~Handle() {
    if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
  }
};

LaunchResult WaitFor(PROCESS_INFORMATION& pi, bool wait, DWORD timeoutMs) {
  LaunchResult r;
  r.ok = true;
  if (wait) {
    DWORD w = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (w == WAIT_TIMEOUT) {
      r.timedOut = true;
      r.ok = false;
      r.error = "o processo auxiliar demorou demais";
      TerminateProcess(pi.hProcess, 1);
    } else {
      GetExitCodeProcess(pi.hProcess, &r.exitCode);
    }
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return r;
}

}  // namespace

std::wstring SelfPath() {
  std::vector<wchar_t> buf(MAX_PATH);
  for (;;) {
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
    if (n < buf.size()) return std::wstring(buf.data(), n);
    buf.resize(buf.size() * 2);
  }
}

bool IsLocalSystem() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
  BYTE buf[256];
  DWORD len = 0;
  bool result = false;
  if (GetTokenInformation(tok, TokenUser, buf, sizeof(buf), &len)) {
    PSID sid = reinterpret_cast<TOKEN_USER*>(buf)->User.Sid;
    BYTE sysSid[SECURITY_MAX_SID_SIZE];
    DWORD sz = sizeof(sysSid);
    if (CreateWellKnownSid(WinLocalSystemSid, nullptr, sysSid, &sz)) result = EqualSid(sid, sysSid);
  }
  CloseHandle(tok);
  return result;
}

DWORD ConsoleSessionId() { return WTSGetActiveConsoleSessionId(); }

SessionInfo QuerySession(DWORD id) {
  SessionInfo s;
  s.id = id;
  if (id == 0xFFFFFFFF) return s;
  s.user = QueryString(id, WTSUserName);
  s.domain = QueryString(id, WTSDomainName);
  RcWtsInfoEx* info = nullptr;
  DWORD bytes = 0;
  if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, id, (WTS_INFO_CLASS)kWtsSessionInfoEx,
                                  reinterpret_cast<LPWSTR*>(&info), &bytes) &&
      info) {
    if (info->Level == 1) {
      s.connectState = StateName(info->Data.Level1.SessionState);
      LONG f = info->Data.Level1.SessionFlags;
      s.locked = f == 0 ? 1 : (f == 1 ? 0 : -1);  // WTS_SESSIONSTATE_LOCK = 0, UNLOCK = 1
    }
    WTSFreeMemory(info);
  }
  return s;
}

bool EnablePrivilege(const wchar_t* name) {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
  TOKEN_PRIVILEGES tp{};
  tp.PrivilegeCount = 1;
  tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  bool ok = LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid) &&
            AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr) &&
            GetLastError() == ERROR_SUCCESS;
  CloseHandle(tok);
  return ok;
}

LaunchResult RunSelfAsSystem(DWORD session, const std::wstring& args, const std::wstring& desktop,
                             const std::string& stdinData, DWORD timeoutMs) {
  LaunchResult r;
  if (!IsLocalSystem()) {
    r.error = "esta ação só funciona com o programa rodando como serviço (conta SYSTEM)";
    return r;
  }
  Handle self, tok;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &self.h)) {
    r.error = LastErrorMessage("OpenProcessToken");
    return r;
  }
  if (!DuplicateTokenEx(self.h, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &tok.h)) {
    r.error = LastErrorMessage("DuplicateTokenEx");
    return r;
  }
  if (!SetTokenInformation(tok.h, TokenSessionId, &session, sizeof(session))) {
    r.error = LastErrorMessage("SetTokenInformation(TokenSessionId)");
    return r;
  }

  // Pipe para mandar o segredo pela entrada padrão (nunca pela linha de comando).
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  Handle rd, wr;
  if (!CreatePipe(&rd.h, &wr.h, &sa, 0)) {
    r.error = LastErrorMessage("CreatePipe");
    return r;
  }
  SetHandleInformation(wr.h, HANDLE_FLAG_INHERIT, 0);

  // Herda só o lado de leitura do pipe (e não os sockets do servidor).
  SIZE_T attrSize = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
  std::vector<BYTE> attrBuf(attrSize);
  auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
  if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize)) {
    r.error = LastErrorMessage("InitializeProcThreadAttributeList");
    return r;
  }
  HANDLE inherit[1] = {rd.h};
  UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr,
                            nullptr);

  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  std::wstring desk = desktop;
  si.StartupInfo.lpDesktop = desk.data();
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.StartupInfo.wShowWindow = SW_HIDE;
  si.StartupInfo.hStdInput = rd.h;
  si.lpAttributeList = attrs;

  std::wstring exe = SelfPath();
  std::wstring cmd = Quote(exe) + L" " + args;
  PROCESS_INFORMATION pi{};
  BOOL created = CreateProcessAsUserW(tok.h, exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                      &si.StartupInfo, &pi);
  DWORD createErr = GetLastError();
  DeleteProcThreadAttributeList(attrs);
  if (!created) {
    SetLastError(createErr);
    r.error = LastErrorMessage("CreateProcessAsUser");
    return r;
  }
  CloseHandle(rd.h);
  rd.h = nullptr;
  DWORD written = 0;
  if (!stdinData.empty()) WriteFile(wr.h, stdinData.data(), (DWORD)stdinData.size(), &written, nullptr);
  CloseHandle(wr.h);
  wr.h = nullptr;
  return WaitFor(pi, true, timeoutMs);
}

void PipedProcess::Close() {
  if (input) CloseHandle(input);
  if (output) CloseHandle(output);
  if (process) CloseHandle(process);
  input = output = process = nullptr;
}

bool StartSelfPiped(bool asSystem, DWORD session, const std::wstring& args, const std::wstring& desktop,
                    PipedProcess* out, std::string* error) {
  auto failWith = [&](const std::string& msg) {
    if (error) *error = msg;
    return false;
  };
  Handle tok;
  if (asSystem) {
    Handle self;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &self.h)) {
      return failWith(LastErrorMessage("OpenProcessToken"));
    }
    if (!DuplicateTokenEx(self.h, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &tok.h)) {
      return failWith(LastErrorMessage("DuplicateTokenEx"));
    }
    if (!SetTokenInformation(tok.h, TokenSessionId, &session, sizeof(session))) {
      return failWith(LastErrorMessage("SetTokenInformation(TokenSessionId)"));
    }
  }

  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  Handle inRd, inWr, outRd, outWr;
  if (!CreatePipe(&inRd.h, &inWr.h, &sa, 64 * 1024) || !CreatePipe(&outRd.h, &outWr.h, &sa, 256 * 1024)) {
    return failWith(LastErrorMessage("CreatePipe"));
  }
  SetHandleInformation(inWr.h, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(outRd.h, HANDLE_FLAG_INHERIT, 0);

  SIZE_T attrSize = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
  std::vector<BYTE> attrBuf(attrSize);
  auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
  if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize)) {
    return failWith(LastErrorMessage("InitializeProcThreadAttributeList"));
  }
  HANDLE inherit[2] = {inRd.h, outWr.h};
  UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr,
                            nullptr);

  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  std::wstring desk = desktop;
  if (asSystem) si.StartupInfo.lpDesktop = desk.data();
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.StartupInfo.wShowWindow = SW_HIDE;
  si.StartupInfo.hStdInput = inRd.h;
  si.StartupInfo.hStdOutput = outWr.h;
  si.StartupInfo.hStdError = outWr.h;  // não usado; só para não herdar outra coisa
  si.lpAttributeList = attrs;

  std::wstring exe = SelfPath();
  std::wstring cmd = Quote(exe) + L" " + args;
  PROCESS_INFORMATION pi{};
  DWORD flags = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
  BOOL created = asSystem ? CreateProcessAsUserW(tok.h, exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags,
                                                 nullptr, nullptr, &si.StartupInfo, &pi)
                          : CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr,
                                           &si.StartupInfo, &pi);
  DWORD createErr = GetLastError();
  DeleteProcThreadAttributeList(attrs);
  if (!created) {
    SetLastError(createErr);
    return failWith(LastErrorMessage(asSystem ? "CreateProcessAsUser" : "CreateProcess"));
  }
  CloseHandle(pi.hThread);
  out->process = pi.hProcess;
  out->input = inWr.h;
  out->output = outRd.h;
  inWr.h = nullptr;
  outRd.h = nullptr;
  return true;
}

LaunchResult RunAsUser(DWORD session, const std::wstring& path, const std::wstring& args, bool wait,
                       DWORD timeoutMs, bool hidden) {
  LaunchResult r;
  Handle userTok, primary;
  bool asService = WTSQueryUserToken(session, &userTok.h) != FALSE;
  if (!asService) {
    DWORD err = GetLastError();
    DWORD mySession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mySession);
    if (IsLocalSystem() || mySession != session) {
      SetLastError(err);
      r.error = err == ERROR_NO_TOKEN ? "ninguém está logado no PC" : LastErrorMessage("WTSQueryUserToken");
      return r;
    }
    // Modo console (testes): roda como o próprio usuário.
  } else if (!DuplicateTokenEx(userTok.h, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary,
                               &primary.h)) {
    r.error = LastErrorMessage("DuplicateTokenEx");
    return r;
  }

  wchar_t expanded[4096];
  bool expandedOk = asService
                        ? ExpandEnvironmentStringsForUserW(primary.h, path.c_str(), expanded, 4096) != FALSE
                        : ExpandEnvironmentStringsW(path.c_str(), expanded, 4096) != 0;
  std::wstring exe = expandedOk ? expanded : path;

  std::wstring workDir;
  size_t slash = exe.find_last_of(L"\\/");
  if (slash != std::wstring::npos) workDir = exe.substr(0, slash);
  if (workDir.empty() || GetFileAttributesW(workDir.c_str()) == INVALID_FILE_ATTRIBUTES) {
    wchar_t prof[MAX_PATH];
    if (asService && ExpandEnvironmentStringsForUserW(primary.h, L"%USERPROFILE%", prof, MAX_PATH)) {
      workDir = prof;
    } else {
      workDir.clear();
    }
  }

  std::wstring cmd = Quote(exe);
  if (!args.empty()) cmd += L" " + args;

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  wchar_t desk[] = L"winsta0\\default";
  si.lpDesktop = desk;
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_SHOWNORMAL;
  PROCESS_INFORMATION pi{};

  DWORD consoleFlag = hidden ? CREATE_NO_WINDOW : CREATE_NEW_CONSOLE;
  BOOL created;
  if (asService) {
    LPVOID env = nullptr;
    CreateEnvironmentBlock(&env, primary.h, FALSE);
    created = CreateProcessAsUserW(primary.h, nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                   CREATE_UNICODE_ENVIRONMENT | consoleFlag, env,
                                   workDir.empty() ? nullptr : workDir.c_str(), &si, &pi);
    DWORD err = GetLastError();
    if (env) DestroyEnvironmentBlock(env);
    SetLastError(err);
  } else {
    created = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, consoleFlag, nullptr,
                             workDir.empty() ? nullptr : workDir.c_str(), &si, &pi);
  }
  if (!created) {
    DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      r.error = "programa não encontrado: " + Utf8(exe);
    } else {
      r.error = LastErrorMessage("CreateProcessAsUser");
    }
    return r;
  }
  return WaitFor(pi, wait, timeoutMs);
}

}  // namespace rc
