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

// PIN salvo (cifrado) de um usuário.
const UserSecrets* SecretsFor(const Config& cfg, const std::string& sid);

// Grava/apaga o PIN de um usuário no config.json.
bool SaveUserPin(const WinUser& u, const std::string& pin, std::string* error);
bool ClearUserPin(const std::string& sid, std::string* error);

// Apaga senhas salvas por versões anteriores (o login agora é só por PIN).
void PurgeSavedPasswords();

}  // namespace rc
