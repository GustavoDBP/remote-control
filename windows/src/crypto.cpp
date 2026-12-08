#include "crypto.h"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <cctype>
#include <cstring>
#include <stdexcept>

#include "util.h"

#ifndef NT_SUCCESS
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#endif

namespace rc {

namespace {

const char kEntropy[] = "RemoteControl.PIN.v1";

std::vector<uint8_t> Hash(const std::string* key, const std::string& data) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  ULONG flags = key ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0;
  if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, flags))) {
    throw std::runtime_error("BCryptOpenAlgorithmProvider falhou");
  }
  BCRYPT_HASH_HANDLE h = nullptr;
  std::vector<uint8_t> out(32);
  NTSTATUS st = BCryptCreateHash(alg, &h, nullptr, 0,
                                 key ? (PUCHAR)key->data() : nullptr,
                                 key ? (ULONG)key->size() : 0, 0);
  if (NT_SUCCESS(st)) st = BCryptHashData(h, (PUCHAR)data.data(), (ULONG)data.size(), 0);
  if (NT_SUCCESS(st)) st = BCryptFinishHash(h, out.data(), (ULONG)out.size(), 0);
  if (h) BCryptDestroyHash(h);
  BCryptCloseAlgorithmProvider(alg, 0);
  if (!NT_SUCCESS(st)) throw std::runtime_error("falha ao calcular SHA-256");
  return out;
}

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string B64Encode(const uint8_t* data, size_t len) {
  std::string out;
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = data[i] << 16;
    if (i + 1 < len) v |= data[i + 1] << 8;
    if (i + 2 < len) v |= data[i + 2];
    out.push_back(kB64[(v >> 18) & 63]);
    out.push_back(kB64[(v >> 12) & 63]);
    out.push_back(i + 1 < len ? kB64[(v >> 6) & 63] : '=');
    out.push_back(i + 2 < len ? kB64[v & 63] : '=');
  }
  return out;
}

bool B64Decode(const std::string& in, std::vector<uint8_t>* out) {
  out->clear();
  uint32_t buf = 0;
  int bits = 0;
  for (char c : in) {
    if (c == '=' || std::isspace((unsigned char)c)) continue;
    const char* p = strchr(kB64, c);
    if (!p || !*p) return false;
    buf = (buf << 6) | (uint32_t)(p - kB64);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out->push_back((uint8_t)((buf >> bits) & 0xFF));
    }
  }
  return true;
}

}  // namespace

std::vector<uint8_t> RandomBytes(size_t n) {
  std::vector<uint8_t> out(n);
  if (!NT_SUCCESS(BCryptGenRandom(nullptr, out.data(), (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
    throw std::runtime_error("BCryptGenRandom falhou");
  }
  return out;
}

std::vector<uint8_t> Sha256(const std::string& data) { return Hash(nullptr, data); }

std::vector<uint8_t> HmacSha256(const std::string& key, const std::string& data) {
  return Hash(&key, data);
}

bool ConstantTimeEquals(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (size_t i = 0; i < a.size(); ++i) diff |= (unsigned char)(a[i] ^ b[i]);
  return diff == 0;
}

bool ProtectSecret(const std::string& plain, std::string* base64Out, std::string* error) {
  DATA_BLOB in{(DWORD)plain.size(), (BYTE*)plain.data()};
  DATA_BLOB entropy{(DWORD)(sizeof(kEntropy) - 1), (BYTE*)kEntropy};
  DATA_BLOB out{};
  if (!CryptProtectData(&in, L"RemoteControl PIN", &entropy, nullptr, nullptr,
                        CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &out)) {
    if (error) *error = LastErrorMessage("CryptProtectData");
    return false;
  }
  *base64Out = B64Encode(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return true;
}

bool UnprotectSecret(const std::string& base64, std::string* plainOut, std::string* error) {
  std::vector<uint8_t> blob;
  if (!B64Decode(base64, &blob) || blob.empty()) {
    if (error) *error = "PIN salvo está corrompido";
    return false;
  }
  DATA_BLOB in{(DWORD)blob.size(), blob.data()};
  DATA_BLOB entropy{(DWORD)(sizeof(kEntropy) - 1), (BYTE*)kEntropy};
  DATA_BLOB out{};
  if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
    if (error) *error = LastErrorMessage("CryptUnprotectData");
    return false;
  }
  plainOut->assign((const char*)out.pbData, out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return true;
}

std::string GeneratePairingKey() {
  auto bytes = RandomBytes(16);
  std::string b32 = Base32(bytes.data(), bytes.size());  // 26 caracteres
  std::string out;
  for (size_t i = 0; i < b32.size(); ++i) {
    if (i > 0 && i % 4 == 0) out.push_back('-');
    out.push_back(b32[i]);
  }
  return out;
}

std::string NormalizePairingKey(const std::string& key) {
  std::string out;
  for (char c : key) {
    if (c == '-' || std::isspace((unsigned char)c)) continue;
    out.push_back((char)std::toupper((unsigned char)c));
  }
  return out;
}

}  // namespace rc
