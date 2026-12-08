// Remote Control: serviço do Windows que recebe comandos do celular.
// Sem argumentos abre a janela de configuração.
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>
#include <vector>

#include "actions.h"
#include "config.h"
#include "gui.h"
#include "helpers.h"
#include "service.h"
#include "setup.h"
#include "sysinfo.h"
#include "updater.h"
#include "util.h"
#include "version.h"
#include "screen.h"
#include "gpu.h"
#include "stream.h"

using namespace rc;

namespace {

HANDLE g_out = INVALID_HANDLE_VALUE;

// O programa é de janela; para os comandos de terminal, usa o console de quem chamou.
void UseParentConsole() {
  if (AttachConsole(ATTACH_PARENT_PROCESS)) {
    g_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  }
}

void Print(const std::string& s) {
  if (g_out == INVALID_HANDLE_VALUE) return;
  std::wstring w = Wide(s + "\n");
  DWORD written = 0;
  WriteConsoleW(g_out, w.data(), (DWORD)w.size(), &written, nullptr);
}

bool RequireAdmin() {
  if (IsElevated()) return true;
  Print("Este comando precisa de administrador. Abra o terminal com \"Executar como administrador\".");
  return false;
}

void PrintConnectionInfo() {
  json j;
  std::string err;
  if (!LoadConfigJson(&j, &err)) {
    Print("Erro: " + err);
    return;
  }
  Config cfg = ParseConfig(j);
  Print("");
  for (const auto& ip : LocalAddresses()) Print("  Endereço: " + ip);
  Print("  Porta:    " + std::to_string(cfg.port));
  Print("  Chave:    " + cfg.key);
  Print("  PIN salvo: " + std::string(cfg.pin_protected.empty() ? "não" : "sim"));
  Print("  Serviço:  " + ServiceStateText());
}

int CmdInstall() {
  if (!RequireAdmin()) return 1;
  std::string err;
  if (!InstallAll(&err)) {
    Print("Erro: " + err);
    return 1;
  }
  Print("Serviço instalado. Ele inicia junto com o Windows.");
  PrintConnectionInfo();
  return 0;
}

int CmdUninstall() {
  if (!RequireAdmin()) return 1;
  std::string err;
  if (!UninstallAll(&err)) {
    Print("Erro: " + err);
    return 1;
  }
  Print("Serviço removido.");
  return 0;
}

int CmdParse(const std::string& text) {
  json j;
  std::string err;
  Config cfg = LoadConfigJson(&j, &err) ? ParseConfig(j) : ParseConfig(DefaultConfigJson());
  ParsedCommand pc = ParseCommand(cfg, text);
  if (pc.request.action.empty()) {
    Print("Não entendi: " + pc.error);
    return 1;
  }
  Print("Ação: " + pc.request.action + (pc.request.target.empty() ? "" : "  alvo: " + pc.request.target) +
        (pc.request.force ? "  (forçado)" : ""));
  return 0;
}

void Help() {
  Print(std::string("Remote Control ") + RC_VERSION);
  Print("Abra o RemoteControl.exe com dois cliques para configurar.");
  Print("");
  Print("Comandos (terminal como administrador):");
  Print("  RemoteControl install     instala o serviço");
  Print("  RemoteControl uninstall   remove o serviço");
  Print("  RemoteControl show-key    mostra endereço, porta e chave");
  Print("  RemoteControl run         roda numa janela de console, para testes");
  Print("  RemoteControl parse \"abre o claude\"   mostra como a frase seria entendida");
  Print("  RemoteControl stream-test [arquivo.h264] [segundos]   testa a captura e o vídeo H.264");
  Print("  RemoteControl gpu         mostra o uso das placas de vídeo");
}

}  // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  int argc = 0;
  LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(Utf8(wargv[i]));
  LocalFree(wargv);

  if (args.empty()) return RunGui();

  const std::string& cmd = args[0];
  // Modos internos (sem console).
  if (cmd == "--service") return RunAsService();
  if (cmd == "--type-pin" && args.size() >= 5) {
    return RunTypePinHelper(std::atoi(args[1].c_str()), std::atoi(args[2].c_str()), args[3], args[4]);
  }
  if (cmd == "--lock") return RunLockHelper();
  if (cmd == "--wake") return RunWakeHelper();
  if (cmd == "--stream" && args.size() >= 4) {
    bool ack = args.size() >= 5 && args[4] == "1";
    return RunStreamHelper(std::atoi(args[1].c_str()), std::atoi(args[2].c_str()), std::atoi(args[3].c_str()), ack);
  }
  if (cmd == "--screenshot" && args.size() >= 4) {
    return RunScreenshotHelper(std::atoi(args[1].c_str()), std::atoi(args[2].c_str()), Wide(args[3]));
  }
  if (cmd == "--apply-update" && args.size() >= 3) return RunApplyUpdate(Wide(args[1]), Wide(args[2]));

  if (cmd == "run") {
    AllocConsole();
    SetConsoleOutputCP(CP_UTF8);
    if (!IsElevated()) {
      MessageBoxW(nullptr, L"Rode como administrador.", L"Remote Control", MB_ICONINFORMATION);
      return 1;
    }
    return RunInConsole();
  }

  UseParentConsole();
  int rc = 1;
  if (cmd == "install") rc = CmdInstall();
  else if (cmd == "uninstall") rc = CmdUninstall();
  else if (cmd == "show-key" || cmd == "info") rc = RequireAdmin() ? (PrintConnectionInfo(), 0) : 1;
  else if (cmd == "stream-test") {
    rc = RunStreamSelfTest(Wide(args.size() >= 2 ? args[1] : std::string("stream-test.h264")),
                           args.size() >= 3 ? std::atoi(args[2].c_str()) : 3);
  }
  else if (cmd == "gpu") {
    SampleGpu();
    Sleep(1000);
    SampleGpu();
    Print(GpuJson().dump(2));
    rc = 0;
  }
  else if (cmd == "parse" && args.size() >= 2) {
    std::string text;
    for (size_t i = 1; i < args.size(); ++i) text += (i > 1 ? " " : "") + args[i];
    rc = CmdParse(text);
  } else {
    Help();
  }
  Print("");
  return rc;
}
