#include "../third_party/httplib.h"

#include "server.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <map>
#include <mutex>

#include "actions.h"
#include "config.h"
#include "crypto.h"
#include "events.h"
#include "log.h"
#include "screen.h"
#include "sysinfo.h"
#include "util.h"
#include "version.h"

namespace rc {

namespace {

// Autenticação: cada pedido leva um HMAC-SHA256 feito com a chave de pareamento.
// A chave nunca trafega pela rede. Texto assinado:
//   MÉTODO \n CAMINHO \n TIMESTAMP \n NONCE \n SHA256(corpo) em hex
const int64_t kMaxSkewSeconds = 120;

std::mutex g_authMu;
std::map<std::string, int64_t> g_nonces;  // nonce -> quando foi visto
struct Failures {
  int count = 0;
  int64_t windowStart = 0;
  int64_t blockedUntil = 0;
};
std::map<std::string, Failures> g_failures;  // por IP

void SendJson(httplib::Response& res, const json& j, int status = 200) {
  res.status = status;
  res.set_content(j.dump(), "application/json; charset=utf-8");
}

void Deny(httplib::Response& res, int status, const std::string& msg) {
  SendJson(res, {{"ok", false}, {"message", msg}, {"server_time", UnixNow()}}, status);
}

}  // namespace

bool CheckSignature(const Config& cfg, const std::string& ip, const std::string& method, const std::string& path,
                    const std::string& ts, const std::string& nonce, const std::string& sigIn,
                    const std::string& body, std::string* why, int* status) {
  int64_t now = UnixNow();
  std::lock_guard<std::mutex> lock(g_authMu);

  auto& f = g_failures[ip];
  if (f.blockedUntil > now) {
    *status = 429;
    *why = "Muitas tentativas inválidas. Tente de novo em alguns minutos.";
    return false;
  }
  auto fail = [&](const std::string& msg) {
    if (now - f.windowStart > 60) {
      f.windowStart = now;
      f.count = 0;
    }
    if (++f.count >= 10) {
      f.blockedUntil = now + 300;
      AddEvent("security", "IP " + ip + " bloqueado por 5 min (muitas assinaturas inválidas)");
    }
    *status = 401;
    *why = msg;
    return false;
  };

  std::string sig = LowerAscii(sigIn);
  if (ts.empty() || nonce.size() < 16 || nonce.size() > 64 || sig.size() != 64) {
    return fail("Pedido sem assinatura. Confira a chave no app.");
  }
  int64_t t = std::strtoll(ts.c_str(), nullptr, 10);
  if (std::llabs(now - t) > kMaxSkewSeconds) {
    return fail("Relógio do celular e do PC muito diferentes.");
  }

  // Limpa nonces antigos e recusa repetidos (evita reenvio de um pedido capturado).
  for (auto it = g_nonces.begin(); it != g_nonces.end();) {
    it = (now - it->second > 2 * kMaxSkewSeconds) ? g_nonces.erase(it) : std::next(it);
  }
  if (g_nonces.count(nonce)) return fail("Pedido repetido recusado.");

  std::string canonical = method + "\n" + path + "\n" + ts + "\n" + nonce + "\n" + ToHex(Sha256(body));
  std::string expected = ToHex(HmacSha256(NormalizePairingKey(cfg.key), canonical));
  if (!ConstantTimeEquals(expected, sig)) return fail("Assinatura inválida. A chave do app está certa?");

  g_nonces[nonce] = now;
  f.count = 0;
  return true;
}

namespace {

bool Authorize(const Config& cfg, const httplib::Request& req, httplib::Response& res) {
  std::string why;
  int status = 401;
  if (CheckSignature(cfg, req.remote_addr, req.method, req.path, req.get_header_value("X-RC-Time"),
                     req.get_header_value("X-RC-Nonce"), req.get_header_value("X-RC-Signature"), req.body, &why,
                     &status)) {
    return true;
  }
  Deny(res, status, why);
  return false;
}

}  // namespace

ApiServer::ApiServer(ConfigStore* store) : store_(store) {}

ApiServer::~ApiServer() { Stop(); }

bool ApiServer::Start(std::string* error) {
  Config cfg = store_->Get();
  svr_ = std::make_unique<httplib::Server>();
  auto& svr = *svr_;
  svr.set_read_timeout(10, 0);
  svr.set_write_timeout(10, 0);
  svr.set_payload_max_length(64 * 1024);

  auto guarded = [this](auto handler) {
    return [this, handler](const httplib::Request& req, httplib::Response& res) {
      Config cfg = store_->Get();
      if (!Authorize(cfg, req, res)) return;
      try {
        handler(cfg, req, res);
      } catch (const std::exception& e) {
        Deny(res, 500, std::string("Erro interno: ") + e.what());
      }
    };
  };

  // Sem autenticação: só para o app achar o PC e acertar o relógio.
  svr.Get("/api/ping", [](const httplib::Request&, httplib::Response& res) {
    SendJson(res, {{"app", "remote-control"}, {"version", RC_VERSION}, {"auth", "hmac-sha256-v1"},
                   {"server_time", UnixNow()}});
  });

  svr.Get("/api/status", guarded([](const Config& cfg, const httplib::Request&, httplib::Response& res) {
    SendJson(res, StatusJson(cfg));
  }));

  svr.Get("/api/processes", guarded([](const Config&, const httplib::Request&, httplib::Response& res) {
    json arr = json::array();
    for (const auto& p : SnapshotProcesses()) {
      if (p.pid == 0) continue;
      arr.push_back(ProcessJson(p));
    }
    SendJson(res, {{"processes", arr}, {"server_time", UnixNow()}});
  }));

  svr.Get("/api/events", guarded([](const Config&, const httplib::Request&, httplib::Response& res) {
    SendJson(res, {{"events", EventsJson(200)}, {"server_time", UnixNow()}});
  }));

  // Foto da tela (JPEG). ?max=largura máxima, ?q=qualidade. O app pede de novo a cada segundo no modo ao vivo.
  svr.Get("/api/screen", guarded([](const Config&, const httplib::Request& req, httplib::Response& res) {
    auto param = [&](const char* name, int def, int lo, int hi) {
      if (!req.has_param(name)) return def;
      return std::clamp(std::atoi(req.get_param_value(name).c_str()), lo, hi);
    };
    int maxWidth = param("max", 1600, 320, 3840);
    int quality = param("q", 70, 30, 90);
    // Registra no máximo um evento a cada 5 minutos (o modo ao vivo pede muitas fotos).
    static std::mutex m;
    static int64_t lastEvent = 0;
    {
      std::lock_guard<std::mutex> lock(m);
      int64_t now = UnixNow();
      if (now - lastEvent > 300) {
        lastEvent = now;
        AddEvent("screen", "Tela vista pelo celular (" + req.remote_addr + ")");
      }
    }
    std::string jpeg, err;
    if (!CaptureScreen(maxWidth, quality, &jpeg, &err)) return Deny(res, 500, "Não consegui ver a tela: " + err);
    res.set_header("Cache-Control", "no-store");
    res.set_content(jpeg, "image/jpeg");
  }));

  svr.Post("/api/action", guarded([](const Config& cfg, const httplib::Request& req, httplib::Response& res) {
    json body = json::parse(req.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return Deny(res, 400, "JSON inválido");
    ActionRequest a;
    a.action = body.value("action", std::string());
    a.target = body.value("target", std::string());
    a.force = body.value("force", false);
    SendJson(res, ExecuteAction(cfg, a, req.remote_addr));
  }));

  svr.Post("/api/command", guarded([](const Config& cfg, const httplib::Request& req, httplib::Response& res) {
    json body = json::parse(req.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return Deny(res, 400, "JSON inválido");
    std::string text = body.value("text", std::string());
    ParsedCommand pc = ParseCommand(cfg, text);
    if (pc.request.action.empty()) {
      return SendJson(res, {{"ok", false}, {"message", pc.error}, {"action", nullptr}});
    }
    json result = ExecuteAction(cfg, pc.request, req.remote_addr);
    result["target"] = pc.request.target;
    SendJson(res, result);
  }));

  svr.set_error_handler([](const httplib::Request&, httplib::Response& res) {
    if (res.body.empty()) {
      res.set_content(json({{"ok", false}, {"message", "Não encontrado"}}).dump(), "application/json");
    }
  });

  if (!svr.bind_to_port(cfg.bind, cfg.port)) {
    if (error) {
      *error = "não consegui abrir a porta " + std::to_string(cfg.port) + " em " + cfg.bind +
               " (outra instância rodando?)";
    }
    return false;
  }
  thread_ = std::thread([this] { svr_->listen_after_bind(); });
  Log("API ouvindo em " + cfg.bind + ":" + std::to_string(cfg.port));
  return true;
}

void ApiServer::Stop() {
  if (svr_) svr_->stop();
  if (thread_.joinable()) thread_.join();
  svr_.reset();
}

}  // namespace rc
