#pragma once
#include <cstdint>
#include <string>

namespace rc {

// Conversa do serviço com o módulo da tela de login (RemoteControlCP.dll).
void StartLogonBridge();
void StopLogonBridge();

// Há uma tela de login/bloqueio conectada agora? scenario = "logon" ou "unlock".
bool LogonScreenConnected(std::string* scenario = nullptr);

struct LogonAttempt {
  uint64_t id = 0;
  bool delivered = false;  // a tela recebeu o pedido
  bool submitted = false;  // a tela entregou usuário e senha ao Windows
  bool hasResult = false;  // o Windows respondeu
  long status = 0;         // NTSTATUS (0 = ok)
  long substatus = 0;
};

// Manda o pedido de login e espera até a tela entregar ao Windows (ou o tempo acabar).
// Se nenhuma tela estiver conectada, o pedido fica guardado por 30 s.
LogonAttempt SendLogonToScreen(const std::string& sid, const std::string& display, const std::string& user,
                               const std::string& domain, const std::string& password, int waitMs);
// Estado atual de um pedido (para saber se o Windows recusou depois).
LogonAttempt GetLogonAttempt(uint64_t id);
void CancelLogonOnScreen();

// Instalação do módulo: extrai a DLL que vem dentro do .exe para a pasta e registra no Windows.
bool InstallCredentialProvider(const std::wstring& dir, std::string* error);
bool UninstallCredentialProvider(const std::wstring& dir, std::string* error);
bool CredentialProviderRegistered();

}  // namespace rc
