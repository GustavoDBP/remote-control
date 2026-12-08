#pragma once
#include <windows.h>

#include <string>

namespace rc {

struct LaunchResult {
  bool ok = false;        // processo criado (e, se esperou, terminou)
  bool timedOut = false;
  DWORD exitCode = 0;
  std::string error;
};

struct SessionInfo {
  DWORD id = 0xFFFFFFFF;
  std::string user;    // vazio = ninguém logado
  std::string domain;
  std::string connectState;  // active, disconnected, ...
  int locked = -1;           // 1 bloqueado, 0 desbloqueado, -1 desconhecido
};

std::wstring SelfPath();
bool IsLocalSystem();
DWORD ConsoleSessionId();
SessionInfo QuerySession(DWORD id);

// Roda este executável como SYSTEM dentro da sessão indicada, no desktop indicado
// (ex.: L"winsta0\\winlogon"). stdinData é entregue pela entrada padrão.
LaunchResult RunSelfAsSystem(DWORD session, const std::wstring& args, const std::wstring& desktop,
                             const std::string& stdinData, DWORD timeoutMs);

// Auxiliar que fica rodando e conversa pelo stdin/stdout (streaming da tela).
struct PipedProcess {
  HANDLE process = nullptr;
  HANDLE input = nullptr;   // escrever aqui = stdin do auxiliar
  HANDLE output = nullptr;  // ler daqui = stdout do auxiliar
  void Close();
};

// Roda este executável com stdin/stdout ligados a pipes. asSystem = como SYSTEM na sessão/desktop
// indicados (serviço); senão, como o próprio usuário (modo de teste).
bool StartSelfPiped(bool asSystem, DWORD session, const std::wstring& args, const std::wstring& desktop,
                    PipedProcess* out, std::string* error);

// Abre um programa como o usuário logado na sessão (sem privilégios elevados).
// path aceita variáveis de ambiente do usuário, como %LOCALAPPDATA%.
// hidden = true: sem janela de console (para o auxiliar interno).
LaunchResult RunAsUser(DWORD session, const std::wstring& path, const std::wstring& args, bool wait,
                       DWORD timeoutMs, bool hidden = false);

bool EnablePrivilege(const wchar_t* name);

}  // namespace rc
