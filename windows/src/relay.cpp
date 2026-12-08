// Conexão do PC com a ponte na nuvem. Veja relay.h e relay/server.js.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include "relay.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "crypto.h"
#include "log.h"
#include "setup.h"
#include "sysinfo.h"
#include "util.h"
#include "version.h"

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

namespace rc {

namespace {

const uint8_t kOpOpen = 1, kOpData = 2, kOpClose = 3;
const size_t kMaxQueueBytes = 2 * 1024 * 1024;  // acima disso, quem lê do PC espera
const size_t kChunk = 64 * 1024;
const int kPingSeconds = 25;
const int kDeadSeconds = 75;  // sem nada da ponte por esse tempo: conexão morta

std::wstring StatePath() { return DataDir() + L"\\relay-state.json"; }

void WriteState(const std::string& state, const std::string& error) {
  static std::mutex m;
  static std::string last;
  std::string text = json({{"state", state}, {"error", error}, {"time", UnixNow()}}).dump();
  std::lock_guard<std::mutex> lock(m);
  if (text.substr(0, text.find("\"time\"")) == last.substr(0, last.find("\"time\""))) return;
  last = text;
  WriteWholeFile(StatePath(), text);
}

std::string Frame(uint8_t op, uint32_t ch, const char* data = nullptr, size_t len = 0) {
  std::string f;
  f.reserve(5 + len);
  f.push_back((char)op);
  for (int s = 24; s >= 0; s -= 8) f.push_back((char)((ch >> s) & 0xff));
  if (len) f.append(data, len);
  return f;
}

struct Channel {
  uint32_t id = 0;
  SOCKET sock = INVALID_SOCKET;
  std::atomic<bool> closedByRelay{false};
};

// Uma conexão com a ponte. Vive até cair; aí o laço principal cria outra.
class Session {
 public:
  Session(HINTERNET ws, const Config& cfg) : ws_(ws), cfg_(cfg) {}

  // Recebe até a conexão cair. Devolve o motivo.
  std::string Run(const std::atomic<bool>& stopping, ConfigStore* store) {
    lastRecv_ = Now();
    writer_ = std::thread([this] { WriteLoop(); });
    SendInfo();
    std::thread watch([this, &stopping, store] { Watchdog(stopping, store); });

    std::string why = ReceiveLoop();

    Kill();
    watch.join();
    writer_.join();
    // Fecha os canais e espera as threads deles terminarem.
    {
      std::unique_lock<std::mutex> lock(mu_);
      for (auto& kv : chans_) {
        kv.second->closedByRelay = true;
        shutdown(kv.second->sock, SD_BOTH);
      }
      cv_.wait(lock, [this] { return active_ == 0; });
    }
    return why;
  }

 private:
  static int64_t Now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  // Derruba a conexão (destrava a leitura e a escrita). Pode ser chamado mais de uma vez.
  void Kill() {
    {
      std::lock_guard<std::mutex> lock(mu_);
      dead_ = true;
    }
    cv_.notify_all();
    if (!closed_.exchange(true)) {
      WinHttpWebSocketClose(ws_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
      WinHttpCloseHandle(ws_);
    }
  }

  // Põe uma mensagem na fila de envio. Dados esperam se a fila estiver cheia; controle nunca espera.
  bool Enqueue(bool text, std::string msg, bool wait) {
    std::unique_lock<std::mutex> lock(mu_);
    if (wait) cv_.wait(lock, [this] { return dead_ || queued_ < kMaxQueueBytes; });
    if (dead_) return false;
    queued_ += msg.size();
    queue_.emplace_back(text, std::move(msg));
    cv_.notify_all();
    return true;
  }

  void WriteLoop() {
    for (;;) {
      std::pair<bool, std::string> m;
      {
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [this] { return dead_ || !queue_.empty(); });
        if (dead_) return;
        m = std::move(queue_.front());
        queue_.pop_front();
        queued_ -= m.second.size();
        cv_.notify_all();
      }
      DWORD err = WinHttpWebSocketSend(
          ws_, m.first ? WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
          m.second.empty() ? nullptr : (PVOID)m.second.data(), (DWORD)m.second.size());
      if (err != NO_ERROR) {
        Kill();
        return;
      }
    }
  }

  std::string InfoText() {
    json lan = json::array();
    for (const auto& ip : LocalAddresses()) lan.push_back(ip);
    return json({{"t", "info"}, {"lan", lan}, {"port", cfg_.port}, {"name", Hostname()}, {"version", RC_VERSION}})
        .dump();
  }

  void SendInfo() {
    info_ = InfoText();
    Enqueue(true, info_, false);
  }

  void Watchdog(const std::atomic<bool>& stopping, ConfigStore* store) {
    int64_t lastPing = Now();
    int64_t lastCheck = Now();
    for (;;) {
      {
        std::unique_lock<std::mutex> lock(mu_);
        if (cv_.wait_for(lock, std::chrono::seconds(1), [this] { return dead_; })) return;
      }
      int64_t now = Now();
      if (stopping) return Kill();
      if (now - lastRecv_ > kDeadSeconds) {
        Log("Nuvem: sem resposta da ponte, reconectando");
        return Kill();
      }
      if (now - lastPing >= kPingSeconds) {
        lastPing = now;
        Enqueue(true, R"({"t":"ping"})", false);
      }
      if (now - lastCheck >= 5) {
        lastCheck = now;
        // Chave ou ponte mudaram: reconecta com os dados novos.
        Config cfg = store->Get();
        if (cfg.key != cfg_.key || cfg.relay.url != cfg_.relay.url || cfg.relay.token != cfg_.relay.token ||
            !cfg.relay.enabled) {
          return Kill();
        }
        // Rede do PC mudou: avisa os IPs novos (o celular tenta a conexão direta com eles).
        std::string info = InfoText();
        if (info != info_) {
          info_ = info;
          Enqueue(true, info, false);
        }
      }
    }
  }

  std::string ReceiveLoop() {
    std::vector<char> buf(256 * 1024);
    std::string msg;
    for (;;) {
      if (closed_) return "fechada";
      DWORD n = 0;
      WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
      DWORD err = WinHttpWebSocketReceive(ws_, buf.data(), (DWORD)buf.size(), &n, &type);
      if (err != NO_ERROR) return closed_ ? "fechada" : WinErrorText(err);
      lastRecv_ = Now();
      if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) return "a ponte fechou a conexão";
      msg.append(buf.data(), n);
      if (msg.size() > 4 * 1024 * 1024) return "mensagem grande demais";
      if (type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
        continue;
      }
      if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) HandleBinary(msg);
      msg.clear();  // texto: pong e afins, nada a fazer
    }
  }

  void HandleBinary(const std::string& m) {
    if (m.size() < 5) return;
    uint8_t op = (uint8_t)m[0];
    uint32_t ch = ((uint32_t)(uint8_t)m[1] << 24) | ((uint32_t)(uint8_t)m[2] << 16) | ((uint32_t)(uint8_t)m[3] << 8) |
                  (uint32_t)(uint8_t)m[4];
    if (op == kOpOpen) {
      int which = m.size() > 5 ? (uint8_t)m[5] : 0;
      Open(ch, which);
      return;
    }
    std::shared_ptr<Channel> c;
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto it = chans_.find(ch);
      if (it != chans_.end()) c = it->second;
    }
    if (!c) {
      if (op != kOpClose) Enqueue(false, Frame(kOpClose, ch), false);
      return;
    }
    if (op == kOpData) {
      const char* p = m.data() + 5;
      size_t len = m.size() - 5;
      while (len > 0) {
        int sent = send(c->sock, p, (int)std::min<size_t>(len, 1 << 20), 0);
        if (sent <= 0) {
          shutdown(c->sock, SD_BOTH);  // a thread do canal avisa a ponte
          break;
        }
        p += sent;
        len -= (size_t)sent;
      }
    } else if (op == kOpClose) {
      c->closedByRelay = true;
      shutdown(c->sock, SD_BOTH);
    }
  }

  // Liga o canal na API (0) ou no streaming (1) deste PC.
  void Open(uint32_t ch, int which) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)(cfg_.port + (which == 1 ? 1 : 0)));
    if (cfg_.bind == "0.0.0.0" || inet_pton(AF_INET, cfg_.bind.c_str(), &a.sin_addr) != 1) {
      a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    if (s == INVALID_SOCKET || connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
      if (s != INVALID_SOCKET) closesocket(s);
      Enqueue(false, Frame(kOpClose, ch), false);
      return;
    }
    BOOL one = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    DWORD sendMs = 15000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendMs), sizeof(sendMs));
    auto c = std::make_shared<Channel>();
    c->id = ch;
    c->sock = s;
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto old = chans_.find(ch);
      if (old != chans_.end()) {
        old->second->closedByRelay = true;
        shutdown(old->second->sock, SD_BOTH);
      }
      chans_[ch] = c;
      ++active_;
    }
    std::thread([this, c] { ChannelLoop(c); }).detach();
  }

  // PC -> ponte: lê o que a API ou o streaming responderam e manda pelo túnel.
  void ChannelLoop(std::shared_ptr<Channel> c) {
    std::vector<char> buf(kChunk);
    for (;;) {
      int n = recv(c->sock, buf.data(), (int)buf.size(), 0);
      if (n <= 0) break;
      if (!Enqueue(false, Frame(kOpData, c->id, buf.data(), (size_t)n), true)) break;
    }
    if (!c->closedByRelay) Enqueue(false, Frame(kOpClose, c->id), false);
    closesocket(c->sock);
    std::lock_guard<std::mutex> lock(mu_);
    auto it = chans_.find(c->id);
    if (it != chans_.end() && it->second == c) chans_.erase(it);
    --active_;
    cv_.notify_all();
  }

  HINTERNET ws_;
  Config cfg_;
  std::thread writer_;
  std::atomic<bool> closed_{false};
  std::atomic<int64_t> lastRecv_{0};
  std::string info_;

  std::mutex mu_;
  std::condition_variable cv_;
  bool dead_ = false;
  std::deque<std::pair<bool, std::string>> queue_;
  size_t queued_ = 0;
  std::map<uint32_t, std::shared_ptr<Channel>> chans_;
  int active_ = 0;
};

struct UrlParts {
  bool secure = true;
  std::wstring host;
  INTERNET_PORT port = 0;
  std::wstring path;
};

bool ParseUrl(const std::string& url, UrlParts* out, std::string* err) {
  std::string u = Trim(url);
  // A WinHTTP só entende http/https; o WebSocket é pedido à parte.
  if (u.rfind("wss://", 0) == 0) u = "https://" + u.substr(6);
  else if (u.rfind("ws://", 0) == 0) u = "http://" + u.substr(5);
  std::wstring w = Wide(u);
  URL_COMPONENTS c{};
  c.dwStructSize = sizeof(c);
  wchar_t host[256] = L"", path[1024] = L"";
  c.lpszHostName = host;
  c.dwHostNameLength = 256;
  c.lpszUrlPath = path;
  c.dwUrlPathLength = 1024;
  if (!WinHttpCrackUrl(w.c_str(), 0, 0, &c)) {
    *err = "endereço da ponte inválido: " + url;
    return false;
  }
  out->secure = c.nScheme == INTERNET_SCHEME_HTTPS;
  out->host = host;
  out->port = c.nPort;
  out->path = path;
  while (!out->path.empty() && out->path.back() == L'/') out->path.pop_back();
  out->path += L"/agent";
  return true;
}

// Abre o WebSocket. Devolve nullptr e o motivo se não der.
HINTERNET Connect(const Config& cfg, HINTERNET* sessionOut, std::string* err) {
  UrlParts u;
  if (!ParseUrl(cfg.relay.url, &u, err)) return nullptr;
  std::wstring agent = L"RemoteControl/" + Wide(RC_VERSION);
  HINTERNET ses = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
  if (!ses) {
    ses = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                      WINHTTP_NO_PROXY_BYPASS, 0);
  }
  if (!ses) return *err = LastErrorMessage("WinHttpOpen"), nullptr;
  *sessionOut = ses;
  WinHttpSetTimeouts(ses, 10000, 10000, 15000, 15000);
  HINTERNET con = WinHttpConnect(ses, u.host.c_str(), u.port, 0);
  if (!con) return *err = LastErrorMessage("WinHttpConnect"), nullptr;
  HINTERNET req = WinHttpOpenRequest(con, L"GET", u.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, u.secure ? WINHTTP_FLAG_SECURE : 0);
  HINTERNET ws = nullptr;
  if (!req) {
    *err = LastErrorMessage("WinHttpOpenRequest");
  } else {
    std::wstring headers = L"X-Agent-Secret: " + Wide(RelayAgentSecret(cfg.key)) + L"\r\n";
    if (!cfg.relay.token.empty()) headers += L"X-Relay-Token: " + Wide(cfg.relay.token) + L"\r\n";
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
      *err = LastErrorMessage("WebSocket");
    } else if (!WinHttpSendRequest(req, headers.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
               !WinHttpReceiveResponse(req, nullptr)) {
      *err = "sem conexão com a ponte (" + WinErrorText(GetLastError()) + ")";
    } else if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) {
      *err = LastErrorMessage("status");
    } else if (status != 101) {
      *err = status == 401 ? "a ponte recusou o token" : "a ponte respondeu " + std::to_string(status);
    } else {
      ws = WinHttpWebSocketCompleteUpgrade(req, 0);
      if (!ws) *err = LastErrorMessage("WebSocket");
    }
    WinHttpCloseHandle(req);
  }
  WinHttpCloseHandle(con);
  return ws;
}

struct Runner {
  std::atomic<bool> stopping{false};
  std::thread thread;
  std::mutex mu;
  std::condition_variable cv;
};
Runner& R() {
  static Runner* r = new Runner();
  return *r;
}

// Espera ms ou até pedirem para parar.
bool Pause(int ms) {
  std::unique_lock<std::mutex> lock(R().mu);
  return !R().cv.wait_for(lock, std::chrono::milliseconds(ms), [] { return R().stopping.load(); });
}

void MainLoop(ConfigStore* store) {
  int backoff = 1000;
  std::string lastError;
  while (!R().stopping) {
    Config cfg = store->Get();
    if (!cfg.relay.enabled || cfg.relay.url.empty() || cfg.key.empty() ||
        cfg.relay.url.find("PLACEHOLDER") != std::string::npos) {
      WriteState("off", "");
      if (!Pause(5000)) break;
      continue;
    }
    std::string err;
    HINTERNET ses = nullptr;
    HINTERNET ws = Connect(cfg, &ses, &err);
    if (ws) {
      Log("Nuvem: conectado em " + cfg.relay.url);
      WriteState("online", "");
      lastError.clear();
      auto t0 = std::chrono::steady_clock::now();
      Session s(ws, cfg);
      err = s.Run(R().stopping, store);
      if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(60)) backoff = 1000;
      if (!R().stopping) Log("Nuvem: desconectado (" + err + ")");
    }
    if (ses) WinHttpCloseHandle(ses);
    if (R().stopping) break;
    WriteState("offline", err);
    if (!ws && err != lastError) {
      Log("Nuvem: " + err);
      lastError = err;
    }
    if (!Pause(backoff)) break;
    backoff = std::min(backoff * 2, 30000);
  }
}

}  // namespace

std::string RelayAgentSecret(const std::string& pairingKey) {
  return ToHex(HmacSha256(NormalizePairingKey(pairingKey), "relay-agent"));
}

RelayState ReadRelayState() {
  RelayState st;
  std::string text;
  if (!ReadWholeFile(StatePath(), &text)) return st;
  json j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return st;
  st.state = j.value("state", std::string());
  st.error = j.value("error", std::string());
  return st;
}

RelayClient::RelayClient(ConfigStore* store) : store_(store) {}

RelayClient::~RelayClient() { Stop(); }

void RelayClient::Start() {
  if (R().thread.joinable()) return;
  R().stopping = false;
  ConfigStore* store = store_;
  R().thread = std::thread([store] { MainLoop(store); });
}

void RelayClient::Stop() {
  if (!R().thread.joinable()) return;
  {
    std::lock_guard<std::mutex> lock(R().mu);
    R().stopping = true;
  }
  R().cv.notify_all();
  R().thread.join();
}

}  // namespace rc
