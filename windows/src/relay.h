#pragma once
#include <string>

namespace rc {

class ConfigStore;

// Conexão do PC com a ponte na nuvem (pasta relay/ do repositório).
//
// O PC abre um WebSocket (wss://.../agent) e fica conectado. Quando o celular abre um canal pela ponte,
// o PC liga esse canal na própria API (porta 8765) ou no streaming (8766) pelo 127.0.0.1.
// Assim tudo que já existe (assinatura HMAC, streaming, ações) funciona igual pela nuvem.
//
// Mensagens binárias: [op:1][canal:4, big-endian][dados]. 1 abrir (dados: porta 0 = API, 1 = streaming),
// 2 dados, 3 fechar. Texto: {"t":"info",...} ao conectar e {"t":"ping"} a cada 25 s.
class RelayClient {
 public:
  explicit RelayClient(ConfigStore* store);
  ~RelayClient();
  void Start();
  void Stop();

 private:
  ConfigStore* store_;
};

// Segredo do PC na ponte: HMAC-SHA256(chave, "relay-agent") em hex. O endereço é sha256(segredo).
std::string RelayAgentSecret(const std::string& pairingKey);

// Estado da conexão com a ponte, gravado pelo serviço para a janela mostrar.
struct RelayState {
  std::string state;  // "online", "offline", "off" ou "" (desconhecido)
  std::string error;
};
RelayState ReadRelayState();

}  // namespace rc
