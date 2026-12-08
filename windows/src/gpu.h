#pragma once
#include "../third_party/json.hpp"

namespace rc {

// Uso das placas de vídeo, como o Gerenciador de Tarefas mostra.
// - Uso: contadores "GPU Engine" (soma por tipo de motor: 3D, vídeo, cópia...; vale o maior).
// - Memória: "GPU Adapter Memory" (dedicada; nas integradas, a compartilhada).
// - Temperatura: D3DKMT (Windows 10 1803+), quando o driver informa.
// SampleGpu() é chamada pelo monitor a cada 3 s; GpuJson() devolve a última leitura.
void SampleGpu();
nlohmann::json GpuJson();

}  // namespace rc
