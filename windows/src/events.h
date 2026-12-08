#pragma once
#include <string>

#include "config.h"

namespace rc {

// Guarda os últimos eventos (login, bloqueio, comandos, processos que abriram/fecharam...).
void AddEvent(const std::string& type, const std::string& message);
json EventsJson(size_t limit);

}  // namespace rc
