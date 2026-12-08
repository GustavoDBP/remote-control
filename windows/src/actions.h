#pragma once
#include <string>

#include "config.h"

namespace rc {

struct ActionRequest {
  std::string action;  // unlock, lock, shutdown, restart, sleep, hibernate, cancel_shutdown,
                       // open_app, close_app, kill_process, status
  std::string target;  // id do app, nome do .exe, PID ou (unlock) SID/nome do usuário
  bool force = false;  // desligar/reiniciar fechando programas à força
  std::string method;  // unlock: "auto" (padrão), "password" ou "pin"
};

// Executa e devolve {"ok": bool, "message": "..."}.
json ExecuteAction(const Config& cfg, const ActionRequest& req, const std::string& client);

// Interpreta frases como "abre o claude", "desligar", "fazer login".
// Se não entender, action fica vazia e error explica.
struct ParsedCommand {
  ActionRequest request;
  std::string error;
};
ParsedCommand ParseCommand(const Config& cfg, const std::string& text);

}  // namespace rc
