#include "actions.h"

#include <windows.h>
#include <powrprof.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <set>
#include <thread>

#include "crypto.h"
#include "events.h"
#include "helpers.h"
#include "log.h"
#include "logonbridge.h"
#include "session.h"
#include "sysinfo.h"
#include "updater.h"
#include "users.h"
#include "util.h"

namespace rc {

namespace {

std::mutex g_unlockMu;

json Ok(const std::string& msg) { return {{"ok", true}, {"message", msg}}; }
json Fail(const std::string& msg) { return {{"ok", false}, {"message", msg}}; }

const AppEntry* FindApp(const Config& cfg, const std::string& target) {
  std::string t = Trim(NormalizeText(target));
  if (t.empty()) return nullptr;
  for (const auto& a : cfg.apps) {
    if (NormalizeText(a.id) == t || Trim(NormalizeText(a.name)) == t) return &a;
    for (const auto& al : a.aliases) {
      if (Trim(NormalizeText(al)) == t) return &a;
    }
  }
  return nullptr;
}

json TypePin(const Config& cfg, const std::string& pinProtected, DWORD session) {
  std::string pin, err;
  if (!UnprotectSecret(pinProtected, &pin, &err)) return Fail("Não consegui ler o PIN salvo: " + err);

  std::wstring args = L"--type-pin " + std::to_wstring(cfg.unlock.wake_delay_ms) + L" " +
                      std::to_wstring(cfg.unlock.key_delay_ms) + L" " + Wide(cfg.unlock.press_enter) + L" " +
                      Wide(cfg.unlock.wake_key);
  LaunchResult r = RunSelfAsSystem(session, args, L"winsta0\\winlogon", pin + "\n", 30000);
  SecureZeroMemory(pin.data(), pin.size());
  if (!r.ok) return Fail("Não consegui digitar o PIN: " + r.error);

  switch (r.exitCode) {
    case kPinUnlocked: return Ok("PC desbloqueado.");
    case kPinNotLocked: return Ok("A tela não estava bloqueada. Nada foi digitado.");
    case kPinStillLocked:
      return Fail("Digitei o PIN, mas o PC continua bloqueado. Confira o PIN na aba \"Usuários\" do Remote Control "
                  "ou aumente unlock.wake_delay_ms no config.json.");
    case kPinNoDesktop: return Fail("Não consegui acessar a tela de login.");
    case kPinInputFailed: return Fail("O Windows recusou as teclas enviadas.");
    default: return Fail("O auxiliar terminou com código " + std::to_string(r.exitCode) + ".");
  }
}

bool WaitConsoleState(const char* wanted, int timeoutMs) {
  for (int t = 0; t < timeoutMs; t += 250) {
    if (ConsoleState(nullptr, nullptr, nullptr) == wanted) return true;
    Sleep(250);
  }
  return false;
}

// Entra com a senha pelo módulo da tela de login. Funciona para qualquer usuário.
json LogonWithPassword(const Config& cfg, const WinUser& target, const UserSecrets& sec) {
  std::string name = DisplayName(target);
  DWORD session = 0;
  std::string state = ConsoleState(nullptr, nullptr, &session);
  if (state == "unlocked") {
    // Outra pessoa está usando: bloqueia e entra como o usuário pedido (troca de usuário).
    LaunchResult r = RunAsUser(session, SelfPath(), L"--lock", true, 10000, /*hidden=*/true);
    if (!r.ok || r.exitCode != 0 || !WaitConsoleState("locked", 6000)) {
      return Fail("Outra pessoa está usando o PC e não consegui bloquear para trocar de usuário.");
    }
    Sleep(1500);  // tempo para a tela de bloqueio carregar
    session = ConsoleSessionId();
  }
  // Acende a tela (sem digitar nada).
  RunSelfAsSystem(session, L"--wake", L"winsta0\\winlogon", "", 5000);

  std::string pw, err;
  if (!UnprotectSecret(sec.password_protected, &pw, &err)) return Fail("Não consegui ler a senha salva: " + err);
  LogonAttempt a = SendLogonToScreen(target.sid, name, target.logonUser, target.logonDomain, pw, 15000);
  SecureZeroMemory(pw.data(), pw.size());

  if (!a.delivered) {
    CancelLogonOnScreen();
    if (!cfg.credential_provider || !CredentialProviderRegistered()) {
      return Fail("O módulo da tela de login está desligado. Abra o Remote Control no PC e clique em Reinstalar.");
    }
    return Fail("A tela de login não respondeu. Se você acabou de instalar ou atualizar, bloqueie e desbloqueie "
                "o PC uma vez pelo teclado (ou reinicie) para o Windows carregar o módulo.");
  }
  if (a.hasResult && a.status != 0) return Fail("Não entrou como " + name + ": " + LogonStatusText(a.status, a.substatus) + ".");
  if (!a.submitted) {
    CancelLogonOnScreen();
    return Fail("A tela de login recebeu o pedido, mas não entrou. Toque na tela do PC ou tente de novo.");
  }
  for (int t = 0; t < 20000; t += 500) {
    LogonAttempt now = GetLogonAttempt(a.id);
    if (now.hasResult && now.status != 0) {
      return Fail("Não entrou como " + name + ": " + LogonStatusText(now.status, now.substatus) + ".");
    }
    for (const auto& u : ListWindowsUsers()) {
      if (u.sid == target.sid && u.onScreen && !u.locked) return Ok("Entrou como " + name + ".");
    }
    Sleep(500);
  }
  return Ok("Login enviado como " + name + ". O Windows ainda está abrindo a sessão.");
}

json Unlock(const Config& cfg, const std::string& who, const std::string& method) {
  std::unique_lock<std::mutex> lock(g_unlockMu, std::try_to_lock);
  if (!lock.owns_lock()) return Fail("Já estou entrando, aguarde.");

  std::vector<WinUser> users = ListWindowsUsers();
  std::string lockSid = LockScreenUserSid();
  const WinUser* target = nullptr;
  if (!who.empty()) {
    target = FindWindowsUser(users, who);
    if (!target) return Fail("Não achei o usuário \"" + who + "\" neste PC.");
  } else {
    for (const auto& u : users) {
      if (u.sid == lockSid) target = &u;
    }
    if (!target && users.size() == 1) target = &users[0];
  }

  DWORD session = 0;
  std::string consoleUser;
  std::string state = ConsoleState(&consoleUser, nullptr, &session);
  if (state == "unlocked" && (!target || target->onScreen)) {
    return Ok("O PC já está desbloqueado (" + consoleUser + ").");
  }

  std::string name = target ? DisplayName(*target) : "o usuário da tela";
  const UserSecrets* sec = target ? SecretsFor(cfg, target->sid) : nullptr;
  bool hasPassword = sec && !sec->password_protected.empty();
  bool isLockScreenUser = !target || target->sid == lockSid;
  std::string pin = sec ? sec->pin_protected : "";
  if (pin.empty() && isLockScreenUser) pin = cfg.pin_protected;  // PIN salvo antes de existir a lista de usuários

  bool usePassword;
  if (method == "password") {
    if (!hasPassword) return Fail("A senha de " + name + " não está salva. No PC, abra o Remote Control › Usuários.");
    usePassword = true;
  } else if (method == "pin") {
    if (pin.empty()) return Fail("O PIN de " + name + " não está salvo. No PC, abra o Remote Control › Usuários.");
    usePassword = false;
  } else {
    // Com a senha salva, sempre vai pela senha: escolhe o usuário certo e não depende da tela.
    usePassword = hasPassword && cfg.credential_provider;
  }

  if (usePassword) {
    if (!cfg.credential_provider) {
      return Fail("O login por senha está desligado (credential_provider = false no config.json).");
    }
    if (!CredentialProviderRegistered()) {
      // Instala agora (o serviço roda como SYSTEM). A tela de login carrega na próxima vez que aparecer.
      std::wstring dir = SelfPath();
      dir = dir.substr(0, dir.find_last_of(L"\\/"));
      std::string err;
      if (!InstallCredentialProvider(dir, &err)) {
        return Fail("Não consegui instalar o módulo da tela de login: " + err + ". Abra o Remote Control no PC e clique em Reinstalar.");
      }
      Log("módulo da tela de login instalado na hora do login");
    }
    Log("login como " + name + " pela senha");
    return LogonWithPassword(cfg, *target, *sec);
  }
  if (pin.empty()) {
    return Fail("Não tenho a senha de " + name + ". No PC, abra o Remote Control › Usuários e clique em \"Salvar senha…\". "
                "Depois disso, a digital do celular desbloqueia o PC.");
  }
  if (!isLockScreenUser || state == "unlocked") {
    return Fail("Com PIN só dá para entrar como quem já aparece na tela de bloqueio. Para entrar como " + name +
                ", salve a senha dele na aba \"Usuários\" do Remote Control.");
  }
  if (method != "pin" && target && UsesWindowsHelloBiometrics(target->sid)) {
    return Fail("A tela de bloqueio deste PC pede a digital ou o rosto, então o PIN digitado não entra. "
                "No PC, abra o Remote Control › Usuários e clique em \"Salvar senha…\" (para conta Microsoft, a senha do e-mail). "
                "Depois disso, a digital do celular desbloqueia o PC.");
  }
  Log("login como " + name + " digitando o PIN");
  return TypePin(cfg, pin, session);
}

json Lock() {
  std::string user;
  DWORD session = 0;
  std::string state = ConsoleState(&user, nullptr, &session);
  if (state == "locked") return Ok("O PC já está bloqueado.");
  if (state == "logon_screen") return Ok("Ninguém está logado; o PC já está na tela de login.");
  LaunchResult r = RunAsUser(session, SelfPath(), L"--lock", true, 10000, /*hidden=*/true);
  if (!r.ok) return Fail("Não consegui bloquear: " + r.error);
  if (r.exitCode != 0) return Fail("O Windows recusou o bloqueio.");
  return Ok("PC bloqueado.");
}

json Power(const Config& cfg, bool reboot, bool force) {
  if (!EnablePrivilege(SE_SHUTDOWN_NAME)) return Fail(LastErrorMessage("habilitar o privilégio de desligar"));
  std::wstring msg = reboot ? L"Reinício pedido pelo celular (Remote Control)."
                            : L"Desligamento pedido pelo celular (Remote Control).";
  DWORD delay = (DWORD)std::max(0, cfg.shutdown_delay_seconds);
  if (!InitiateSystemShutdownExW(nullptr, msg.data(), delay, force ? TRUE : FALSE, reboot ? TRUE : FALSE,
                                 SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER |
                                     SHTDN_REASON_FLAG_PLANNED)) {
    return Fail(LastErrorMessage(reboot ? "reiniciar" : "desligar"));
  }
  std::string when = delay ? " em " + std::to_string(delay) + " s" : "";
  return Ok(std::string(reboot ? "Reiniciando" : "Desligando") + when + ". Para cancelar: \"cancelar\".");
}

json CancelShutdown() {
  EnablePrivilege(SE_SHUTDOWN_NAME);
  if (!AbortSystemShutdownW(nullptr)) {
    if (GetLastError() == ERROR_NO_SHUTDOWN_IN_PROGRESS) return Ok("Não havia desligamento agendado.");
    return Fail(LastErrorMessage("cancelar o desligamento"));
  }
  return Ok("Desligamento cancelado.");
}

json Suspend(bool hibernate) {
  if (!EnablePrivilege(SE_SHUTDOWN_NAME)) return Fail(LastErrorMessage("habilitar o privilégio de suspender"));
  // Espera um pouco para a resposta chegar ao celular antes de dormir.
  std::thread([hibernate] {
    Sleep(1500);
    SetSuspendState(hibernate ? TRUE : FALSE, FALSE, FALSE);
  }).detach();
  return Ok(hibernate ? "Hibernando." : "Suspendendo.");
}

json OpenApp(const Config& cfg, const std::string& target) {
  const AppEntry* app = FindApp(cfg, target);
  if (!app) return Fail("Não conheço o app \"" + target + "\". Cadastre em apps no config.json.");
  std::string user;
  DWORD session = 0;
  std::string state = ConsoleState(&user, nullptr, &session);
  if (state == "logon_screen") return Fail("Ninguém está logado. Faça login primeiro.");

  std::wstring path = Wide(app->path);
  std::wstring args = Wide(app->args);
  if (app->shell) {
    args = L"\"" + path + L"\"" + (args.empty() ? L"" : L" " + args);
    path = L"%WINDIR%\\explorer.exe";
  }
  LaunchResult r = RunAsUser(session, path, args, false, 0);
  if (!r.ok) return Fail("Não consegui abrir " + app->name + ": " + r.error);
  std::string msg = "Abrindo " + app->name + ".";
  if (state == "locked") msg += " O PC está bloqueado; o app vai estar lá quando você entrar.";
  return Ok(msg);
}

const std::set<std::string> kProtected = {"system", "smss.exe", "csrss.exe", "wininit.exe", "winlogon.exe",
                                          "services.exe", "lsass.exe", "svchost.exe", "logonui.exe",
                                          "dwm.exe", "fontdrvhost.exe", "registry", "memory compression"};

json KillProcesses(const std::string& exe, DWORD onlyPid, const std::string& label) {
  int killed = 0, failed = 0;
  DWORD self = GetCurrentProcessId();
  for (const auto& p : SnapshotProcesses()) {
    if (onlyPid ? p.pid != onlyPid : !SameExe(p.exe, exe)) continue;
    if (p.pid == self || p.pid <= 4 || kProtected.count(LowerAscii(p.exe))) {
      return Fail("Não posso fechar " + p.exe + ": é um processo do sistema.");
    }
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, p.pid);
    if (h && TerminateProcess(h, 1)) {
      ++killed;
    } else {
      ++failed;
    }
    if (h) CloseHandle(h);
  }
  if (killed == 0 && failed == 0) return Ok(label + " não estava aberto.");
  if (killed == 0) return Fail("Não consegui fechar " + label + ".");
  std::string msg = label + " fechado (" + std::to_string(killed) + " processo" + (killed > 1 ? "s" : "") + ")";
  if (failed) msg += ", " + std::to_string(failed) + " não fecharam";
  return Ok(msg + ".");
}

json CloseApp(const Config& cfg, const std::string& target) {
  const AppEntry* app = FindApp(cfg, target);
  if (app) {
    if (app->process.empty()) return Fail(app->name + " não tem \"process\" no config.json.");
    return KillProcesses(app->process, 0, app->name);
  }
  for (const auto& t : cfg.tracked) {
    if (Trim(NormalizeText(t.name)) == Trim(NormalizeText(target)) || SameExe(t.exe, target)) {
      return KillProcesses(t.exe, 0, t.name);
    }
  }
  return KillProcesses(target, 0, target);
}

json Summary(const Config& cfg) {
  std::string user;
  std::string state = ConsoleState(&user, nullptr, nullptr);
  std::string msg;
  if (state == "logon_screen") {
    msg = "Ninguém logado.";
  } else {
    msg = user + (state == "locked" ? " (bloqueado)." : " (desbloqueado).");
  }
  auto procs = SnapshotProcesses();
  std::vector<std::string> open;
  for (const auto& t : TrackedJson(cfg, procs)) {
    if (t["running"].get<bool>()) open.push_back(t["name"].get<std::string>());
  }
  if (!open.empty()) {
    msg += " Abertos:";
    for (size_t i = 0; i < open.size(); ++i) msg += (i ? ", " : " ") + open[i];
    msg += ".";
  }
  return Ok(msg);
}

}  // namespace

json ExecuteAction(const Config& cfg, const ActionRequest& req, const std::string& client) {
  json result;
  const std::string& a = req.action;
  if (a == "unlock") result = Unlock(cfg, req.target, req.method);
  else if (a == "lock") result = Lock();
  else if (a == "shutdown") result = Power(cfg, false, req.force);
  else if (a == "restart") result = Power(cfg, true, req.force);
  else if (a == "cancel_shutdown") result = CancelShutdown();
  else if (a == "sleep") result = Suspend(false);
  else if (a == "hibernate") result = Suspend(true);
  else if (a == "open_app") result = OpenApp(cfg, req.target);
  else if (a == "close_app") result = CloseApp(cfg, req.target);
  else if (a == "kill_process") {
    DWORD pid = (DWORD)std::strtoul(req.target.c_str(), nullptr, 10);
    result = pid ? KillProcesses("", pid, "PID " + req.target) : KillProcesses(req.target, 0, req.target);
  } else if (a == "status") result = Summary(cfg);
  else if (a == "update_pc") result = StartServiceUpdate();
  else if (a == "check_update") {
    UpdateInfo up = CheckForUpdate();
    result = {{"ok", up.ok},
              {"message", !up.ok ? "Não consegui buscar atualizações: " + up.error
                          : up.available ? "Versão nova para o PC: " + up.latest + " (instalada: " + up.current + ")."
                                         : "O PC já está na versão mais nova (" + up.current + ")."}};
  }
  else result = Fail("Ação desconhecida: " + a);

  result["action"] = a;
  if (a != "status") {
    std::string what = a + (req.target.empty() ? "" : " " + req.target);
    AddEvent("command", client + " pediu " + what + ": " + result["message"].get<std::string>());
  }
  return result;
}

namespace {

bool StartsWithAny(const std::string& word, std::initializer_list<const char*> prefixes) {
  for (const char* p : prefixes) {
    if (word.rfind(p, 0) == 0) return true;
  }
  return false;
}

bool HasPhrase(const std::string& text, const std::string& phrase) {
  std::string t = " " + text + " ";
  return t.find(" " + phrase + " ") != std::string::npos;
}

// Procura um app cujo nome/apelido aparece na frase (o mais longo ganha).
const AppEntry* AppInText(const Config& cfg, const std::string& text) {
  const AppEntry* best = nullptr;
  size_t bestLen = 0;
  for (const auto& a : cfg.apps) {
    std::vector<std::string> names = a.aliases;
    names.push_back(a.id);
    names.push_back(a.name);
    for (const auto& n : names) {
      std::string nn = Trim(NormalizeText(n));
      if (!nn.empty() && HasPhrase(text, nn) && nn.size() > bestLen) {
        best = &a;
        bestLen = nn.size();
      }
    }
  }
  return best;
}

std::string RestAfterVerb(const std::vector<std::string>& words, size_t verbIndex) {
  static const std::set<std::string> filler = {"o", "a", "os", "as", "um", "uma", "app", "aplicativo",
                                               "programa", "processo", "do", "da", "de", "the"};
  std::string rest;
  for (size_t i = verbIndex + 1; i < words.size(); ++i) {
    if (filler.count(words[i])) continue;
    rest += (rest.empty() ? "" : " ") + words[i];
  }
  return rest;
}

}  // namespace

ParsedCommand ParseCommand(const Config& cfg, const std::string& text) {
  ParsedCommand pc;
  std::string t = Trim(NormalizeText(text));
  // Junta espaços repetidos.
  auto words = SplitWords(t);
  t.clear();
  for (const auto& w : words) t += (t.empty() ? "" : " ") + w;
  if (t.empty()) {
    pc.error = "Comando vazio.";
    return pc;
  }
  auto& r = pc.request;
  bool force = HasPhrase(t, "forcado") || HasPhrase(t, "forcar") || HasPhrase(t, "forca");

  if (StartsWithAny(t, {"cancela", "abort", "nao desliga", "para de desligar"}) ||
      (t.find("cancel") != std::string::npos && (t.find("deslig") != std::string::npos ||
                                                 t.find("reinic") != std::string::npos))) {
    r.action = "cancel_shutdown";
    return pc;
  }

  for (size_t i = 0; i < words.size(); ++i) {
    const std::string& w = words[i];
    if (StartsWithAny(w, {"desbloque", "destrav", "login", "logar", "loga", "entra", "unlock"}) ||
        (w == "fazer" && i + 1 < words.size() && StartsWithAny(words[i + 1], {"login", "logon"}))) {
      r.action = "unlock";
      // "entrar como maria", "login do joao": procura um nome de usuário na frase.
      for (const auto& u : ListWindowsUsers()) {
        for (const std::string& n : {u.name, u.fullName}) {
          std::vector<std::string> nw = SplitWords(NormalizeText(n));
          if (nw.empty()) continue;
          for (const auto& word : words) {
            if (word == nw[0] && word.size() > 2) r.target = u.sid;
          }
        }
        if (!r.target.empty()) break;
      }
      return pc;
    }
    if (StartsWithAny(w, {"bloque", "trav", "lock"})) {
      r.action = "lock";
      return pc;
    }
    if (StartsWithAny(w, {"reinic", "restart", "reboot"})) {
      r.action = "restart";
      r.force = force;
      return pc;
    }
    if (StartsWithAny(w, {"deslig", "shutdown"})) {
      r.action = "shutdown";
      r.force = force;
      return pc;
    }
    if (StartsWithAny(w, {"hibern"})) {
      r.action = "hibernate";
      return pc;
    }
    if (StartsWithAny(w, {"suspend", "dorm", "sleep", "repous"})) {
      r.action = "sleep";
      return pc;
    }
    if (StartsWithAny(w, {"abr", "abre", "inici", "execut", "rod", "open", "launch", "liga", "start"})) {
      const AppEntry* app = AppInText(cfg, t);
      if (app) {
        r.action = "open_app";
        r.target = app->id;
      } else {
        std::string rest = RestAfterVerb(words, i);
        pc.error = rest.empty() ? "Abrir o quê?" : "Não conheço o app \"" + rest + "\".";
      }
      return pc;
    }
    if (StartsWithAny(w, {"fech", "mata", "encerr", "close", "kill", "finaliz", "termin"})) {
      const AppEntry* app = AppInText(cfg, t);
      r.action = "close_app";
      r.target = app ? app->id : RestAfterVerb(words, i);
      if (r.target.empty()) {
        r.action.clear();
        pc.error = "Fechar o quê?";
      }
      return pc;
    }
    if (StartsWithAny(w, {"atualiz", "update"})) {
      r.action = "update_pc";
      return pc;
    }
    if (StartsWithAny(w, {"status", "quem", "estado", "situac", "info"})) {
      r.action = "status";
      return pc;
    }
  }

  // Só o nome de um app: abre.
  if (const AppEntry* app = AppInText(cfg, t)) {
    r.action = "open_app";
    r.target = app->id;
    return pc;
  }
  pc.error = "Não entendi \"" + text + "\". Exemplos: \"fazer login\", \"bloquear\", \"desligar\", "
             "\"abre o claude\", \"fecha o chrome\".";
  return pc;
}

}  // namespace rc
