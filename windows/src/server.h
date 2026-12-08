#pragma once
#include <memory>
#include <string>
#include <thread>

namespace httplib {
class Server;
}

namespace rc {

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
