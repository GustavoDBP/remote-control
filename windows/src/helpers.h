#pragma once
#include <string>

namespace rc {

// Códigos de saída do auxiliar que digita o PIN.
enum TypePinExit {
  kPinUnlocked = 0,        // digitou e o PC desbloqueou
  kPinNotLocked = 10,      // a tela não estava bloqueada: nada foi digitado
  kPinStillLocked = 11,    // digitou, mas continua bloqueado
  kPinNoDesktop = 12,      // não conseguiu acessar a tela de login
  kPinInputFailed = 13,    // SendInput falhou
  kPinEmpty = 14,          // não recebeu PIN
};

// Roda como SYSTEM na sessão do console. Lê o PIN da entrada padrão.
int RunTypePinHelper(int wakeDelayMs, int keyDelayMs, const std::string& pressEnter,
                     const std::string& wakeKey);

// Roda como SYSTEM na tela de login: acende o monitor mexendo o mouse (não digita nada).
int RunWakeHelper();

// Roda como o usuário logado: bloqueia a tela.
int RunLockHelper();

}  // namespace rc
