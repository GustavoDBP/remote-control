#pragma once
#include <string>

namespace rc {

// Ponto de entrada quando o Windows inicia o serviço.
int RunAsService();
// Roda o servidor no console (para testes). Ctrl+C para sair.
int RunInConsole();

bool InstallService(const std::wstring& exePath, std::string* error);
bool UninstallService(std::string* error);
bool StopServiceIfRunning(std::string* error);
bool StartServiceNow(std::string* error);
std::string ServiceStateText();

}  // namespace rc
