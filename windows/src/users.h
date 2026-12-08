#pragma once
#include <windows.h>

#include <string>
#include <vector>

#include "config.h"

namespace rc {

// Uma conta que pode entrar neste PC.
struct WinUser {
  std::string sid;
  std::string name;       // nome da conta no PC (ex.: "gusta")
  std::string fullName;   // nome bonito (ex.: "Gustavo")
  std::string kind;       // "local", "microsoft" ou "domain"
  std::string email;      // conta Microsoft
  std::string logonUser;  // o que o Windows recebe no login
  std::string logonDomain;
  bool loggedIn = false;  // tem sessão aberta
  bool locked = false;    // a sessão está bloqueada
  bool onScreen = false;  // é a sessão que está no monitor agora
  DWORD session = 0xFFFFFFFF;
};

std::string DisplayName(const WinUser& u);

// Contas ativas do PC (locais, contas Microsoft e de domínio que já entraram aqui).
std::vector<WinUser> ListWindowsUsers();

// Procura por SID, nome da conta, nome bonito ou e-mail (sem acento e sem caixa).
const WinUser* FindWindowsUser(const std::vector<WinUser>& users, const std::string& query);

// Usuário que a tela de bloqueio mostra (o da sessão do monitor ou o último que entrou).
std::string LockScreenUserSid();

// O usuário cadastrou digital ou rosto no Windows Hello? (aí a tela de bloqueio abre pedindo isso, não o PIN)
bool UsesWindowsHelloBiometrics(const std::string& sid);

// Confere a senha com o Windows. Não abre sessão.
bool VerifyWindowsPassword(const WinUser& u, const std::string& password, std::string* error);

// Segredos salvos (cifrados) de um usuário.
const UserSecrets* SecretsFor(const Config& cfg, const std::string& sid);

// Grava/apaga senha ou PIN de um usuário no config.json. kind = "password" ou "pin".
bool SaveUserSecret(const WinUser& u, const std::string& kind, const std::string& value, std::string* error);
bool ClearUserSecret(const std::string& sid, const std::string& kind, std::string* error);

// Texto para um código de erro de login do Windows (NTSTATUS).
std::string LogonStatusText(long status, long substatus);

}  // namespace rc
