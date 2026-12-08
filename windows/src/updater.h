#pragma once
#include <cstdint>
#include <string>

#include "config.h"

namespace rc {

struct UpdateInfo {
  bool ok = false;         // conseguiu consultar
  bool available = false;  // existe versão mais nova
  std::string current;
  std::string latest;
  std::string exeUrl;
  std::string shaUrl;
  std::string notes;
  std::string error;
  int64_t checkedAt = 0;
};

// "1.2.10" > "1.2.9"
int CompareVersions(const std::string& a, const std::string& b);

// Consulta a última versão publicada no GitHub.
UpdateInfo CheckForUpdate();

// Baixa o .exe novo e confere o SHA-256. Devolve o caminho do arquivo baixado.
bool DownloadUpdate(const UpdateInfo& info, std::wstring* downloaded, std::string* error);

// Troca o .exe em "target" pelo baixado e reinicia o serviço (se estiver instalado).
bool ReplaceExecutable(const std::wstring& downloaded, const std::wstring& target, std::string* error);

// Modo "--apply-update <novo> <destino>": roda separado do serviço para poder trocar o arquivo.
int RunApplyUpdate(const std::wstring& downloaded, const std::wstring& target);

// Apaga sobras de atualizações anteriores.
void CleanupUpdateFiles();

// Serviço: confere atualizações de vez em quando (e instala sozinho se auto_update estiver ligado).
void StartUpdateChecker(class ConfigStore* store);
void StopUpdateChecker();
UpdateInfo LastUpdateCheck();
// Serviço: baixa e instala agora (em segundo plano). Devolve a mensagem para o celular.
json StartServiceUpdate();

}  // namespace rc
