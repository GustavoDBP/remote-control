#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace rc {

std::string Utf8(const std::wstring& w);
std::wstring Wide(const std::string& s);

// Mensagem legível para um código de erro do Windows.
std::string WinErrorText(DWORD code);
// "Falha em X (erro 5: Acesso negado.)"
std::string LastErrorMessage(const char* what);

std::string ToHex(const uint8_t* data, size_t len);
std::string ToHex(const std::vector<uint8_t>& data);
std::string Base32(const uint8_t* data, size_t len);

std::string Trim(const std::string& s);
std::string LowerAscii(std::string s);

// Remove acentos (UTF-8 -> ASCII), deixa minúsculo e troca pontuação por espaço.
std::string NormalizeText(const std::string& s);
std::vector<std::string> SplitWords(const std::string& s);

bool ReadWholeFile(const std::wstring& path, std::string* out);
bool WriteWholeFile(const std::wstring& path, const std::string& data);

int64_t UnixNow();
std::string IsoTime(int64_t unixSeconds);

}  // namespace rc
