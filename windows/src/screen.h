#pragma once
#include <string>

namespace rc {

// Foto da tela do PC em JPEG (inclusive da tela de bloqueio), com o cursor desenhado.
// No serviço, quem tira a foto é um auxiliar que roda como SYSTEM na sessão do console.
// maxWidth: a imagem é reduzida para no máximo essa largura. quality: 30 a 90.
bool CaptureScreen(int maxWidth, int quality, std::string* jpeg, std::string* error);

// Auxiliar (--screenshot): tira a foto da tela que está na frente e grava em outPath.
int RunScreenshotHelper(int maxWidth, int quality, const std::wstring& outPath);

}  // namespace rc
