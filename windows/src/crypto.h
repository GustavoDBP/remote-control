#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace rc {

std::vector<uint8_t> RandomBytes(size_t n);
std::vector<uint8_t> Sha256(const std::string& data);
std::vector<uint8_t> HmacSha256(const std::string& key, const std::string& data);
// Comparação em tempo constante.
bool ConstantTimeEquals(const std::string& a, const std::string& b);

// Cifra/decifra com DPAPI no escopo da máquina. Resultado em base64.
bool ProtectSecret(const std::string& plain, std::string* base64Out, std::string* error);
bool UnprotectSecret(const std::string& base64, std::string* plainOut, std::string* error);

// Chave de pareamento: 16 bytes aleatórios em base32, em grupos de 4 ("ABCD-EFGH-...").
std::string GeneratePairingKey();
// Tira traços/espaços e deixa maiúsculo. É esse texto que vira a chave do HMAC.
std::string NormalizePairingKey(const std::string& key);

}  // namespace rc
