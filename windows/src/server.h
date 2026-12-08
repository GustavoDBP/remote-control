#pragma once
#include <memory>
#include <string>
#include <thread>

namespace httplib {
class Server;
}

namespace rc {

struct Config;

// Confere a assinatura HMAC de um pedido (o mesmo esquema da API HTTP).
// Quando recusa, preenche why e status (401 = assinatura ruim, 429 = IP bloqueado).
bool CheckSignature(const Config& cfg, const std::string& ip, const std::string& method, const std::string& path,
                    const std::string& ts, const std::string& nonce, const std::string& sig,
                    const std::string& body, std::string* why, int* status);

class ConfigStore;

class ApiServer {
 public:
  explicit ApiServer(ConfigStore* store);
  ~ApiServer();
  bool Start(std::string* error);
  void Stop();

 private:
  ConfigStore* store_;
  std::unique_ptr<httplib::Server> svr_;
  std::thread thread_;
};

}  // namespace rc
