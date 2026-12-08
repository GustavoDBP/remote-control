#include "util.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <sstream>

namespace rc {

std::string Utf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring Wide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring out(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
  return out;
}

std::string WinErrorText(DWORD code) {
  wchar_t* buf = nullptr;
  DWORD len = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
  std::wstring msg = len ? std::wstring(buf, len) : L"";
  if (buf) LocalFree(buf);
  while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n' || msg.back() == L' ')) msg.pop_back();
  return "erro " + std::to_string(code) + (msg.empty() ? "" : ": " + Utf8(msg));
}

std::string LastErrorMessage(const char* what) {
  DWORD code = GetLastError();
  return std::string("Falha em ") + what + " (" + WinErrorText(code) + ")";
}

std::string ToHex(const uint8_t* data, size_t len) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(digits[data[i] >> 4]);
    out.push_back(digits[data[i] & 0xF]);
  }
  return out;
}

std::string ToHex(const std::vector<uint8_t>& data) { return ToHex(data.data(), data.size()); }

std::string Base32(const uint8_t* data, size_t len) {
  static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
  std::string out;
  uint32_t buffer = 0;
  int bits = 0;
  for (size_t i = 0; i < len; ++i) {
    buffer = (buffer << 8) | data[i];
    bits += 8;
    while (bits >= 5) {
      out.push_back(alphabet[(buffer >> (bits - 5)) & 0x1F]);
      bits -= 5;
    }
  }
  if (bits > 0) out.push_back(alphabet[(buffer << (5 - bits)) & 0x1F]);
  return out;
}

std::string Trim(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace((unsigned char)s[b])) ++b;
  while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
  return s.substr(b, e - b);
}

std::string LowerAscii(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

std::string NormalizeText(const std::string& input) {
  // Trabalha em UTF-16 para tratar os acentos do português com facilidade.
  std::wstring w = Wide(input);
  std::string out;
  out.reserve(w.size());
  for (wchar_t c : w) {
    wchar_t lc = (wchar_t)towlower(c);
    char r = 0;
    switch (lc) {
      case L'á': case L'à': case L'â': case L'ã': case L'ä': r = 'a'; break;
      case L'é': case L'è': case L'ê': case L'ë': r = 'e'; break;
      case L'í': case L'ì': case L'î': case L'ï': r = 'i'; break;
      case L'ó': case L'ò': case L'ô': case L'õ': case L'ö': r = 'o'; break;
      case L'ú': case L'ù': case L'û': case L'ü': r = 'u'; break;
      case L'ç': r = 'c'; break;
      case L'ñ': r = 'n'; break;
      default:
        if (lc < 128 && (std::isalnum((int)lc) || lc == L'.' || lc == L'_' || lc == L'-')) {
          r = (char)lc;
        } else {
          r = ' ';
        }
    }
    out.push_back(r);
  }
  return out;
}

std::vector<std::string> SplitWords(const std::string& s) {
  std::vector<std::string> words;
  std::istringstream in(s);
  std::string w;
  while (in >> w) words.push_back(w);
  return words;
}

bool ReadWholeFile(const std::wstring& path, std::string* out) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  out->clear();
  char buf[8192];
  DWORD n = 0;
  bool ok = true;
  while ((ok = ReadFile(f, buf, sizeof(buf), &n, nullptr) != FALSE) && n > 0) out->append(buf, n);
  CloseHandle(f);
  return ok;
}

bool WriteWholeFile(const std::wstring& path, const std::string& data) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &written, nullptr) && written == data.size();
  CloseHandle(f);
  return ok;
}

int64_t UnixNow() {
  using namespace std::chrono;
  return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string IsoTime(int64_t t) {
  std::time_t tt = (std::time_t)t;
  std::tm tmv{};
  localtime_s(&tmv, &tt);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
  return buf;
}

}  // namespace rc
