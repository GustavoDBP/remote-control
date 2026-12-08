#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../third_party/json.hpp"

namespace rc {

using json = nlohmann::json;

struct AppEntry {
  std::string id;
  std::string name;
  std::vector<std::string> aliases;
  std::string path;     // pode ter variáveis como %LOCALAPPDATA%
  std::string args;
  std::string process;  // nome do .exe, usado para "fechar" e para saber se está aberto
  bool shell = false;   // true: abre via explorer.exe (URIs, shell:AppsFolder\..., arquivos)
};

struct TrackedProcess {
  std::string name;
  std::string exe;
};

struct UnlockOptions {
  int wake_delay_ms = 1500;
  int key_delay_ms = 50;
  std::string press_enter = "auto";  // "auto" (só se não entrar sozinho) ou "never"
  std::string wake_key = "space";    // tecla que tira a cortina: space, ctrl, enter, esc, none
};

// Ponte na nuvem: o PC fica conectado nela e o celular chega no PC de qualquer rede.
// Sem "relay" no config.json vale o endereço padrão (kDefaultRelayUrl).
struct RelayOptions {
  bool enabled = true;
  std::string url;    // wss://...
  std::string token;  // só se a ponte exigir (variável RELAY_TOKEN no servidor)
};

extern const char kDefaultRelayUrl[];

// PIN de um usuário do Windows, cifrado com DPAPI (base64).
struct UserSecrets {
  std::string name;
  std::string pin_protected;
};

struct Config {
  int port = 8765;
  std::string bind = "0.0.0.0";
  std::string key;            // chave de pareamento (texto)
  std::string pin_protected;  // PIN antigo (um só, sem usuário): vale para quem está na tela de bloqueio
  std::map<std::string, UserSecrets> users;  // por SID
  int shutdown_delay_seconds = 5;
  bool auto_update = false;  // instala versões novas sozinho
  UnlockOptions unlock;
  RelayOptions relay;
  std::vector<AppEntry> apps;
  std::vector<TrackedProcess> tracked;
};

std::wstring DataDir();      // C:\ProgramData\RemoteControl
std::wstring ConfigPath();   // ...\config.json
bool EnsureDataDir(std::string* error);

// Cria um config padrão (com chave nova) se ainda não existir.
bool EnsureConfigFile(std::string* error);

bool LoadConfigJson(json* out, std::string* error);
bool SaveConfigJson(const json& j, std::string* error);
Config ParseConfig(const json& j);

// Guarda a configuração em memória e relê o arquivo quando ele muda.
class ConfigStore {
 public:
  bool Init(std::string* error);
  Config Get();  // relê se o arquivo mudou

 private:
  std::mutex mu_;
  Config cfg_;
  uint64_t mtime_ = 0;
};

json DefaultConfigJson();

}  // namespace rc
