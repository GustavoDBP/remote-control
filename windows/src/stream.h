#pragma once
#include <string>

namespace rc {

class ConfigStore;

// Streaming da tela com controle remoto (mouse e teclado).
//
// Porta: a da API + 1 (8766 por padrão), TCP.
// 1. O app manda uma linha JSON: {"ts","nonce","sig","max","fps","kbps","ack"}. A assinatura é a mesma da API
//    (HMAC-SHA256 da chave de pareamento), com método "STREAM", caminho "/stream" e corpo vazio.
// 2. PC -> app: mensagens [tipo:1][tamanho:4, big-endian][dados].
//      1 vídeo:  [flags:1 (bit0 = quadro-chave)][pts em microssegundos:8][H.264 Annex-B]
//      2 info:   JSON {"width","height","screen_width","screen_height","desktop"}
//      3 erro:   JSON {"message"}
//      4 pong:   devolve os dados do ping
//      5 cursor: x:2, y:2 (0..65535 sobre a tela inteira). Vem quando o cursor do PC se mexe.
// 3. app -> PC: mensagens [tipo:1][tamanho:2, big-endian][dados].
//      1 mouse absoluto: x:2, y:2 (0..65535 sobre a tela inteira)
//      2 mouse relativo: dx:2, dy:2 (com sinal, em pixels do PC)
//      3 botão: botão:1 (0 esquerdo, 1 direito, 2 meio), apertado:1
//      4 rolagem: delta:2 (com sinal, 120 = um "dente"), horizontal:1
//      5 tecla: vk:2, scancode:2, flags:1 (bit0 apertada, bit1 estendida, bit2 usar scancode)
//      6 texto: UTF-8
//      7 pedir quadro-chave
//      8 ping: dados quaisquer (voltam no pong)
//      9 recebido: total de quadros de vídeo recebidos até agora (4 bytes). Só com "ack":1 no início.
//        O PC não manda quadro novo se muitos ainda estão a caminho: em rede lenta (nuvem) o vídeo
//        perde quadros em vez de atrasar.
namespace stream {
const int kVideo = 1, kInfo = 2, kError = 3, kPong = 4, kCursor = 5;
const int kMouseAbs = 1, kMouseRel = 2, kButton = 3, kWheel = 4, kKey = 5, kText = 6, kKeyframe = 7, kPing = 8, kAck = 9;
}  // namespace stream

// Auxiliar (--stream): captura, codifica e injeta mouse/teclado. Fala pelo stdin/stdout.
int RunStreamHelper(int maxWidth, int fps, int kbps, bool ack);

// Teste (stream-test): grava alguns segundos de vídeo H.264 num arquivo e mostra os tempos.
int RunStreamSelfTest(const std::wstring& outPath, int seconds);

// Servidor do streaming, dentro do serviço.
class StreamServer {
 public:
  explicit StreamServer(ConfigStore* store);
  ~StreamServer();
  bool Start(std::string* error);
  void Stop();

 private:
  ConfigStore* store_;
};

}  // namespace rc
