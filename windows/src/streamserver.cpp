// Porta do streaming (API + 1). Confere a assinatura, abre o auxiliar na sessão do console e
// passa os dados: vídeo do auxiliar para o celular; mouse e teclado do celular para o auxiliar.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "config.h"
#include "events.h"
#include "log.h"
#include "server.h"
#include "session.h"
#include "stream.h"
#include "util.h"

namespace rc {

namespace {

// Estado global (uma porta, uma sessão por vez). Fica vivo até o processo acabar,
// para as threads das conexões nunca apontarem para algo já destruído.
struct State {
  std::mutex mu;
  ConfigStore* store = nullptr;
  SOCKET listen = INVALID_SOCKET;
  std::thread acceptThread;
  std::atomic<bool> stopping{false};
  SOCKET active = INVALID_SOCKET;  // conexão com sessão aberta
  uint64_t activeId = 0;
};
State& S() {
  static State* s = new State();
  return *s;
}

void SetTimeouts(SOCKET s, DWORD recvMs, DWORD sendMs) {
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recvMs), sizeof(recvMs));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendMs), sizeof(sendMs));
}

bool SendAll(SOCKET s, const char* p, size_t len) {
  while (len > 0) {
    int n = send(s, p, (int)std::min<size_t>(len, 1 << 20), 0);
    if (n <= 0) return false;
    p += n;
    len -= (size_t)n;
  }
  return true;
}

void SendError(SOCKET s, const std::string& msg) {
  std::string body = json({{"message", msg}}).dump();
  std::string m;
  m.push_back((char)stream::kError);
  uint32_t len = (uint32_t)body.size();
  for (int sh = 24; sh >= 0; sh -= 8) m.push_back((char)((len >> sh) & 0xff));
  m += body;
  SendAll(s, m.data(), m.size());
}

bool ReadLine(SOCKET s, std::string* line) {
  line->clear();
  char c = 0;
  while (line->size() < 4096) {
    int n = recv(s, &c, 1, 0);
    if (n <= 0) return false;
    if (c == '\n') return true;
    line->push_back(c);
  }
  return false;
}

std::string PeerIp(const sockaddr_storage& a) {
  char buf[INET6_ADDRSTRLEN] = "";
  if (a.ss_family == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in&>(a).sin_addr, buf, sizeof(buf));
  } else if (a.ss_family == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6&>(a).sin6_addr, buf, sizeof(buf));
  }
  return buf;
}

// Pela nuvem, a conexão chega do próprio PC (127.0.0.1).
std::string PeerLabel(const std::string& ip) { return ip == "127.0.0.1" ? "celular (pela nuvem)" : ip; }

void Serve(SOCKET s, std::string ip) {
  SetTimeouts(s, 8000, 8000);
  Config cfg = S().store->Get();
  std::string line;
  if (!ReadLine(s, &line)) {
    closesocket(s);
    return;
  }
  json hello = json::parse(line, nullptr, false);
  if (hello.is_discarded() || !hello.is_object()) {
    SendError(s, "Pedido inválido.");
    closesocket(s);
    return;
  }
  auto str = [&](const char* k) { return hello.contains(k) && hello[k].is_string() ? hello[k].get<std::string>() : ""; };
  auto num = [&](const char* k, int def) { return hello.contains(k) && hello[k].is_number_integer() ? hello[k].get<int>() : def; };
  std::string why;
  int status = 401;
  if (!CheckSignature(cfg, ip, "STREAM", "/stream", str("ts"), str("nonce"), str("sig"), "", &why, &status)) {
    SendError(s, why);
    closesocket(s);
    return;
  }

  // Só uma sessão por vez: a nova derruba a anterior.
  uint64_t myId;
  {
    std::lock_guard<std::mutex> lock(S().mu);
    if (S().active != INVALID_SOCKET) shutdown(S().active, SD_BOTH);
    S().active = s;
    myId = ++S().activeId;
  }

  int maxWidth = num("max", 1280), fps = num("fps", 20), kbps = num("kbps", 4000);
  // ack = o app confirma cada quadro recebido; o PC segura os próximos se muitos estiverem a caminho.
  int ack = num("ack", 0) ? 1 : 0;
  std::wstring args = L"--stream " + std::to_wstring(maxWidth) + L" " + std::to_wstring(fps) + L" " +
                      std::to_wstring(kbps) + L" " + std::to_wstring(ack);
  PipedProcess proc;
  std::string err;
  bool asSystem = IsLocalSystem();
  DWORD session = ConsoleSessionId();
  if (asSystem && session == 0xFFFFFFFF) {
    err = "nenhuma tela ativa no PC";
  } else if (!StartSelfPiped(asSystem, session, args, L"winsta0\\winlogon", &proc, &err)) {
    // err já preenchido
  }
  if (!proc.process) {
    SendError(s, "Não consegui abrir a tela do PC: " + err);
    Log("Streaming: " + err);
  } else {
    AddEvent("remote", "Acesso remoto aberto por " + PeerLabel(ip));
    auto started = std::chrono::steady_clock::now();
    BOOL one = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    SetTimeouts(s, 20000, 15000);  // o app manda ping a cada 2 s

    // Celular -> auxiliar (mouse e teclado).
    HANDLE toHelper = proc.input;
    std::thread up([s, toHelper] {
      char buf[8192];
      for (;;) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        DWORD w = 0;
        if (!WriteFile(toHelper, buf, (DWORD)n, &w, nullptr)) break;
      }
      shutdown(s, SD_BOTH);
    });

    // Auxiliar -> celular (vídeo).
    std::string buf(256 * 1024, '\0');
    for (;;) {
      DWORD n = 0;
      if (!ReadFile(proc.output, buf.data(), (DWORD)buf.size(), &n, nullptr) || n == 0) break;
      if (!SendAll(s, buf.data(), n)) break;
    }
    shutdown(s, SD_BOTH);
    up.join();

    // Fecha o stdin: o auxiliar percebe e sai sozinho. Se não sair, encerra.
    CloseHandle(proc.input);
    proc.input = nullptr;
    if (WaitForSingleObject(proc.process, 3000) == WAIT_TIMEOUT) TerminateProcess(proc.process, 1);
    DWORD code = 0;
    GetExitCodeProcess(proc.process, &code);
    proc.Close();
    long secs = (long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
    AddEvent("remote", "Acesso remoto de " + PeerLabel(ip) + " encerrado (" + std::to_string(secs) + " s)");
  }

  {
    std::lock_guard<std::mutex> lock(S().mu);
    if (S().activeId == myId) S().active = INVALID_SOCKET;
  }
  closesocket(s);
}

void AcceptLoop() {
  for (;;) {
    sockaddr_storage addr{};
    int len = sizeof(addr);
    SOCKET c = accept(S().listen, reinterpret_cast<sockaddr*>(&addr), &len);
    if (c == INVALID_SOCKET) {
      if (S().stopping) return;
      Sleep(100);
      continue;
    }
    std::thread(Serve, c, PeerIp(addr)).detach();
  }
}

}  // namespace

StreamServer::StreamServer(ConfigStore* store) : store_(store) {}

StreamServer::~StreamServer() { Stop(); }

bool StreamServer::Start(std::string* error) {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
  Config cfg = store_->Get();
  S().store = store_;
  S().stopping = false;
  int port = cfg.port + 1;

  SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (l == INVALID_SOCKET) return *error = LastErrorMessage("socket"), false;
  BOOL excl = TRUE;
  setsockopt(l, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons((u_short)port);
  if (inet_pton(AF_INET, cfg.bind.c_str(), &a.sin_addr) != 1) a.sin_addr.s_addr = INADDR_ANY;
  if (bind(l, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(l, 4) != 0) {
    *error = "porta " + std::to_string(port) + ": " + WinErrorText(WSAGetLastError());
    closesocket(l);
    return false;
  }
  S().listen = l;
  S().acceptThread = std::thread(AcceptLoop);
  Log("Streaming na porta " + std::to_string(port));
  return true;
}

void StreamServer::Stop() {
  if (S().listen == INVALID_SOCKET) return;
  S().stopping = true;
  closesocket(S().listen);
  S().listen = INVALID_SOCKET;
  if (S().acceptThread.joinable()) S().acceptThread.join();
  std::lock_guard<std::mutex> lock(S().mu);
  if (S().active != INVALID_SOCKET) shutdown(S().active, SD_BOTH);
}

}  // namespace rc
