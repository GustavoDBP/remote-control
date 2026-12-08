#include "service.h"

#include <windows.h>
#include <wtsapi32.h>

#include <vector>

#include "config.h"
#include "events.h"
#include "log.h"
#include "logonbridge.h"
#include "server.h"
#include "session.h"
#include "sysinfo.h"
#include "updater.h"
#include "util.h"
#include "version.h"

namespace rc {

namespace {

SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_status{};
HANDLE g_stopEvent = nullptr;

void SetState(DWORD state, DWORD exitCode = NO_ERROR) {
  g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  g_status.dwCurrentState = state;
  g_status.dwWin32ExitCode = exitCode;
  g_status.dwServiceSpecificExitCode = exitCode == ERROR_SERVICE_SPECIFIC_ERROR ? 1 : 0;
  g_status.dwControlsAccepted =
      state == SERVICE_RUNNING ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE) : 0;
  g_status.dwWaitHint = state == SERVICE_RUNNING ? 0 : 5000;
  SetServiceStatus(g_statusHandle, &g_status);
}

void ReportSessionChange(DWORD eventType, DWORD session) {
  SessionInfo s = QuerySession(session);
  std::string who = s.user.empty() ? "sessão " + std::to_string(session) : s.user;
  switch (eventType) {
    case WTS_SESSION_LOGON: AddEvent("session", who + " fez login"); break;
    case WTS_SESSION_LOGOFF: AddEvent("session", who + " saiu (logoff)"); break;
    case WTS_SESSION_LOCK: AddEvent("session", who + ": tela bloqueada"); break;
    case WTS_SESSION_UNLOCK: AddEvent("session", who + ": tela desbloqueada"); break;
    case WTS_REMOTE_CONNECT: AddEvent("session", who + ": conexão remota iniciada"); break;
    case WTS_REMOTE_DISCONNECT: AddEvent("session", who + ": conexão remota encerrada"); break;
    default: break;
  }
}

DWORD WINAPI Handler(DWORD control, DWORD eventType, LPVOID eventData, LPVOID) {
  switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      SetState(SERVICE_STOP_PENDING);
      SetEvent(g_stopEvent);
      return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE:
      if (eventData) ReportSessionChange(eventType, reinterpret_cast<WTSSESSION_NOTIFICATION*>(eventData)->dwSessionId);
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
      return NO_ERROR;
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

int RunServer(HANDLE stopEvent, bool service) {
  ConfigStore store;
  std::string err;
  if (!store.Init(&err)) {
    Log("Erro ao carregar configuração: " + err);
    return 1;
  }
  ApiServer server(&store);
  if (!server.Start(&err)) {
    Log("Erro ao iniciar a API: " + err);
    return 2;
  }
  StartMonitor(&store);
  StartLogonBridge();
  if (service) {
    // Mantém o módulo da tela de login igual ao deste .exe (importante depois de atualizar).
    std::wstring dir = SelfPath();
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    std::string cpErr;
    if (store.Get().credential_provider) {
      if (!InstallCredentialProvider(dir, &cpErr)) Log("Módulo da tela de login: " + cpErr);
    } else if (CredentialProviderRegistered()) {
      UninstallCredentialProvider(dir, &cpErr);
    }
  }
  CleanupUpdateFiles();
  StartUpdateChecker(&store);
  AddEvent("service", std::string("Remote Control ") + RC_VERSION + " iniciado");
  if (service) SetState(SERVICE_RUNNING);
  WaitForSingleObject(stopEvent, INFINITE);
  AddEvent("service", "Remote Control parando");
  StopUpdateChecker();
  StopLogonBridge();
  StopMonitor();
  server.Stop();
  return 0;
}

void WINAPI ServiceMain(DWORD, LPWSTR*) {
  g_statusHandle = RegisterServiceCtrlHandlerExW(RC_SERVICE_NAME, Handler, nullptr);
  if (!g_statusHandle) return;
  SetState(SERVICE_START_PENDING);
  g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  int rc = RunServer(g_stopEvent, true);
  SetState(SERVICE_STOPPED, rc == 0 ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR);
}

HANDLE g_consoleStop = nullptr;
BOOL WINAPI ConsoleCtrl(DWORD) {
  SetEvent(g_consoleStop);
  return TRUE;
}

struct ScHandle {
  SC_HANDLE h = nullptr;
  ~ScHandle() {
    if (h) CloseServiceHandle(h);
  }
};

}  // namespace

int RunAsService() {
  LogInit(false);
  wchar_t name[] = RC_SERVICE_NAME;
  SERVICE_TABLE_ENTRYW table[] = {{name, ServiceMain}, {nullptr, nullptr}};
  if (!StartServiceCtrlDispatcherW(table)) {
    Log(LastErrorMessage("StartServiceCtrlDispatcher"));
    return 1;
  }
  return 0;
}

int RunInConsole() {
  LogInit(true);
  g_consoleStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  SetConsoleCtrlHandler(ConsoleCtrl, TRUE);
  Log("Modo console. Ctrl+C para sair. (Desbloquear a tela só funciona como serviço.)");
  return RunServer(g_consoleStop, false);
}

bool StopServiceIfRunning(std::string* error) {
  ScHandle scm, svc;
  scm.h = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm.h) {
    if (error) *error = LastErrorMessage("OpenSCManager");
    return false;
  }
  svc.h = OpenServiceW(scm.h, RC_SERVICE_NAME, SERVICE_STOP | SERVICE_QUERY_STATUS);
  if (!svc.h) return true;  // não instalado
  SERVICE_STATUS st{};
  if (QueryServiceStatus(svc.h, &st) && st.dwCurrentState != SERVICE_STOPPED) {
    ControlService(svc.h, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 60 && QueryServiceStatus(svc.h, &st) && st.dwCurrentState != SERVICE_STOPPED; ++i) {
      Sleep(250);
    }
  }
  return true;
}

bool StartServiceNow(std::string* error) {
  ScHandle scm, svc;
  scm.h = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm.h) {
    if (error) *error = LastErrorMessage("OpenSCManager");
    return false;
  }
  svc.h = OpenServiceW(scm.h, RC_SERVICE_NAME, SERVICE_START);
  if (!svc.h || (!StartServiceW(svc.h, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)) {
    if (error) *error = LastErrorMessage("iniciar o serviço");
    return false;
  }
  return true;
}

bool InstallService(const std::wstring& exePath, std::string* error) {
  ScHandle scm, svc;
  scm.h = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (!scm.h) {
    if (error) *error = LastErrorMessage("OpenSCManager");
    return false;
  }
  std::wstring bin = L"\"" + exePath + L"\" --service";
  svc.h = OpenServiceW(scm.h, RC_SERVICE_NAME, SERVICE_ALL_ACCESS);
  if (svc.h) {
    if (!ChangeServiceConfigW(svc.h, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                              bin.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, RC_SERVICE_DISPLAY)) {
      if (error) *error = LastErrorMessage("ChangeServiceConfig");
      return false;
    }
  } else {
    svc.h = CreateServiceW(scm.h, RC_SERVICE_NAME, RC_SERVICE_DISPLAY, SERVICE_ALL_ACCESS,
                           SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, bin.c_str(),
                           nullptr, nullptr, nullptr, nullptr /* LocalSystem */, nullptr);
    if (!svc.h) {
      if (error) *error = LastErrorMessage("CreateService");
      return false;
    }
  }
  wchar_t desc[] = L"Recebe comandos do app Remote Control no celular (login, desligar, abrir apps).";
  SERVICE_DESCRIPTIONW sd{desc};
  ChangeServiceConfig2W(svc.h, SERVICE_CONFIG_DESCRIPTION, &sd);

  // Se cair, o Windows reinicia o serviço.
  SC_ACTION actions[3] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 10000}, {SC_ACTION_RESTART, 30000}};
  SERVICE_FAILURE_ACTIONSW fa{};
  fa.dwResetPeriod = 24 * 3600;
  fa.cActions = 3;
  fa.lpsaActions = actions;
  ChangeServiceConfig2W(svc.h, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);

  if (!StartServiceW(svc.h, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
    if (error) *error = LastErrorMessage("StartService");
    return false;
  }
  return true;
}

bool UninstallService(std::string* error) {
  StopServiceIfRunning(nullptr);
  ScHandle scm, svc;
  scm.h = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (!scm.h) {
    if (error) *error = LastErrorMessage("OpenSCManager");
    return false;
  }
  svc.h = OpenServiceW(scm.h, RC_SERVICE_NAME, DELETE);
  if (!svc.h) {
    if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) return true;
    if (error) *error = LastErrorMessage("OpenService");
    return false;
  }
  if (!DeleteService(svc.h)) {
    if (error) *error = LastErrorMessage("DeleteService");
    return false;
  }
  return true;
}

std::string ServiceStateText() {
  ScHandle scm, svc;
  scm.h = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm.h) return "desconhecido";
  svc.h = OpenServiceW(scm.h, RC_SERVICE_NAME, SERVICE_QUERY_STATUS);
  if (!svc.h) return "não instalado";
  SERVICE_STATUS st{};
  if (!QueryServiceStatus(svc.h, &st)) return "desconhecido";
  switch (st.dwCurrentState) {
    case SERVICE_RUNNING: return "rodando";
    case SERVICE_STOPPED: return "parado";
    case SERVICE_START_PENDING: return "iniciando";
    case SERVICE_STOP_PENDING: return "parando";
    default: return "outro (" + std::to_string(st.dwCurrentState) + ")";
  }
}

}  // namespace rc
