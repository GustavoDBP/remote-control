// Remote Control: serviço do Windows que recebe comandos do celular.
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cstdio>
#include <string>
#include <vector>

#include "actions.h"
#include "config.h"
#include "crypto.h"
#include "helpers.h"
#include "service.h"
#include "session.h"
#include "sysinfo.h"
#include "util.h"
#include "version.h"

using namespace rc;

namespace {

void Print(const std::string& s) {
  std::string line = s + "\n";
  HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode = 0, written = 0;
  if (GetConsoleMode(out, &mode)) {
    std::wstring w = Wide(line);
    WriteConsoleW(out, w.data(), (DWORD)w.size(), &written, nullptr);
  } else {
    WriteFile(out, line.data(), (DWORD)line.size(), &written, nullptr);
  }
}

std::string ReadLine(bool hidden) {
  HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
  DWORD mode = 0;
  bool console = GetConsoleMode(in, &mode) != FALSE;
  if (console && hidden) SetConsoleMode(in, mode & ~ENABLE_ECHO_INPUT);
  std::wstring w;
  if (console) {
    wchar_t buf[256];
    DWORD n = 0;
    if (ReadConsoleW(in, buf, 255, &n, nullptr)) w.assign(buf, n);
    SecureZeroMemory(buf, sizeof(buf));
  } else {
    char buf[256];
    if (fgets(buf, sizeof(buf), stdin)) w = Wide(buf);
  }
  if (console && hidden) {
    SetConsoleMode(in, mode);
    Print("");
  }
  while (!w.empty() && (w.back() == L'\n' || w.back() == L'\r')) w.pop_back();
  return Utf8(w);
}

bool IsElevated() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
  TOKEN_ELEVATION el{};
  DWORD len = 0;
  bool ok = GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &len) && el.TokenIsElevated;
  CloseHandle(tok);
  return ok;
}

bool RequireAdmin() {
  if (IsElevated()) return true;
  Print("Este comando precisa de administrador. Abra o terminal com \"Executar como administrador\".");
  return false;
}

std::wstring ProgramFilesDir() {
  PWSTR p = nullptr;
  std::wstring dir = L"C:\\Program Files";
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &p))) dir = p;
  if (p) CoTaskMemFree(p);
  return dir + L"\\RemoteControl";
}

DWORD RunHidden(const std::wstring& cmdline) {
  std::wstring cmd = cmdline;
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    return (DWORD)-1;
  }
  WaitForSingleObject(pi.hProcess, 30000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code;
}

void ConfigureFirewall(const std::wstring& exe, int port) {
  std::wstring rule = std::wstring(L"name=\"") + RC_FIREWALL_RULE + L"\"";
  RunHidden(L"netsh advfirewall firewall delete rule " + rule);
  DWORD rc = RunHidden(L"netsh advfirewall firewall add rule " + rule + L" dir=in action=allow enable=yes program=\"" +
                       exe + L"\" protocol=TCP localport=" + std::to_wstring(port) + L" profile=private,domain");
  if (rc == 0) {
    Print("Firewall: liberada a porta " + std::to_string(port) + " nas redes Privada e Domínio.");
  } else {
    Print("Aviso: não consegui criar a regra do firewall (código " + std::to_string(rc) + ").");
  }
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
  Print("Dados para o app do celular:");
  bool any = false;
  for (const auto& n : NetworkInterfaces()) {
    for (const auto& ip : n.ipv4) {
      Print("  Endereço: " + ip + "   (" + n.name + (n.mac.empty() ? "" : ", MAC " + n.mac) + ")");
      any = true;
    }
  }
  if (!any) Print("  Endereço: (nenhuma rede encontrada)");
  Print("  Porta:    " + std::to_string(cfg.port));
  Print("  Chave:    " + cfg.key);
  Print("");
  Print("PIN configurado: " + std::string(cfg.pin_protected.empty() ? "não (rode: rcservice set-pin)" : "sim"));
  Print("Serviço: " + ServiceStateText());
  Print("Configuração: " + Utf8(ConfigPath()));
}

int CmdInstall() {
  if (!RequireAdmin()) return 1;
  std::string err;
  std::wstring dir = ProgramFilesDir();
  std::wstring dest = dir + L"\\rcservice.exe";
  std::wstring self = SelfPath();

  StopServiceIfRunning(nullptr);
  CreateDirectoryW(dir.c_str(), nullptr);
  if (_wcsicmp(self.c_str(), dest.c_str()) != 0) {
    // O serviço roda como SYSTEM: o .exe precisa ficar numa pasta que só administradores alteram.
    if (!CopyFileW(self.c_str(), dest.c_str(), FALSE)) {
      Print(LastErrorMessage("copiar o programa para Arquivos de Programas"));
      return 1;
    }
    Print("Programa copiado para " + Utf8(dest));
  }
  if (!EnsureConfigFile(&err)) {
    Print("Erro na configuração: " + err);
    return 1;
  }
  json j;
  LoadConfigJson(&j, &err);
  ConfigureFirewall(dest, ParseConfig(j).port);
  if (!InstallService(dest, &err)) {
    Print("Erro ao instalar o serviço: " + err);
    return 1;
  }
  Print("Serviço instalado. Ele inicia junto com o Windows.");
  PrintConnectionInfo();
  return 0;
}

int CmdUninstall() {
  if (!RequireAdmin()) return 1;
  std::string err;
  if (!UninstallService(&err)) {
    Print("Erro: " + err);
    return 1;
  }
  RunHidden(std::wstring(L"netsh advfirewall firewall delete rule name=\"") + RC_FIREWALL_RULE + L"\"");
  Print("Serviço removido.");
  Print("A configuração ficou em " + Utf8(DataDir()) + " (apague a pasta se quiser).");
  Print("O programa ficou em " + Utf8(ProgramFilesDir()) + ".");
  return 0;
}

int CmdSetPin() {
  if (!RequireAdmin()) return 1;
  std::string err;
  if (!EnsureConfigFile(&err)) {
    Print("Erro: " + err);
    return 1;
  }
  Print("Digite o PIN do Windows (não aparece na tela):");
  std::string pin = ReadLine(true);
  Print("Digite de novo:");
  std::string again = ReadLine(true);
  if (pin.empty() || pin != again) {
    Print("Os PINs não conferem (ou ficaram vazios). Nada foi alterado.");
    return 1;
  }
  std::string protectedPin;
  bool ok = ProtectSecret(pin, &protectedPin, &err);
  SecureZeroMemory(pin.data(), pin.size());
  SecureZeroMemory(again.data(), again.size());
  if (!ok) {
    Print("Erro ao cifrar o PIN: " + err);
    return 1;
  }
  json j;
  if (!LoadConfigJson(&j, &err)) {
    Print("Erro: " + err);
    return 1;
  }
  j["pin_protected"] = protectedPin;
  if (!SaveConfigJson(j, &err)) {
    Print("Erro: " + err);
    return 1;
  }
  Print("PIN salvo (cifrado com DPAPI). O serviço já usa o novo PIN.");
  return 0;
}

int CmdNewKey() {
  if (!RequireAdmin()) return 1;
  std::string err;
  json j;
  if (!EnsureConfigFile(&err) || !LoadConfigJson(&j, &err)) {
    Print("Erro: " + err);
    return 1;
  }
  j["key"] = GeneratePairingKey();
  if (!SaveConfigJson(j, &err)) {
    Print("Erro: " + err);
    return 1;
  }
  Print("Chave nova gerada. Atualize a chave no app do celular.");
  PrintConnectionInfo();
  return 0;
}

int CmdShowKey() {
  if (!RequireAdmin()) return 1;
  PrintConnectionInfo();
  return 0;
}

int CmdParse(const std::string& text) {
  json j;
  std::string err;
  Config cfg;
  if (LoadConfigJson(&j, &err)) {
    cfg = ParseConfig(j);
  } else {
    cfg = ParseConfig(DefaultConfigJson());
  }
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
  Print(std::string("Remote Control ") + RC_VERSION + " - controle o PC pelo celular");
  Print("");
  Print("Uso (no terminal como administrador):");
  Print("  rcservice install     instala o serviço (inicia com o Windows) e mostra a chave");
  Print("  rcservice set-pin     salva o PIN do Windows usado em \"fazer login\"");
  Print("  rcservice show-key    mostra endereço, porta e chave para o app");
  Print("  rcservice new-key     gera uma chave nova (o app precisa ser atualizado)");
  Print("  rcservice uninstall   remove o serviço");
  Print("  rcservice run         roda no terminal, para testes (Ctrl+C sai)");
  Print("  rcservice parse \"abre o claude\"   mostra como um comando seria entendido");
}

}  // namespace

int main() {
  SetConsoleOutputCP(CP_UTF8);
  int argc = 0;
  LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(Utf8(wargv[i]));
  LocalFree(wargv);

  if (args.empty()) {
    Help();
    return 0;
  }
  const std::string& cmd = args[0];
  if (cmd == "--service") return RunAsService();
  if (cmd == "--type-pin" && args.size() >= 5) {
    return RunTypePinHelper(std::atoi(args[1].c_str()), std::atoi(args[2].c_str()), args[3], args[4]);
  }
  if (cmd == "--lock") return RunLockHelper();
  if (cmd == "install") return CmdInstall();
  if (cmd == "uninstall") return CmdUninstall();
  if (cmd == "set-pin") return CmdSetPin();
  if (cmd == "show-key" || cmd == "info") return CmdShowKey();
  if (cmd == "new-key") return CmdNewKey();
  if (cmd == "run") {
    if (!RequireAdmin()) return 1;
    return RunInConsole();
  }
  if (cmd == "parse" && args.size() >= 2) {
    std::string text;
    for (size_t i = 1; i < args.size(); ++i) text += (i > 1 ? " " : "") + args[i];
    return CmdParse(text);
  }
  Help();
  return 1;
}
