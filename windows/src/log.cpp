#include "log.h"

#include <windows.h>

#include <mutex>

#include "config.h"
#include "util.h"

namespace rc {

namespace {
std::mutex g_mu;
bool g_console = false;
}  // namespace

void LogInit(bool toConsole) { g_console = toConsole; }

void Log(const std::string& msg) {
  std::lock_guard<std::mutex> lock(g_mu);
  std::string line = "[" + IsoTime(UnixNow()) + "] " + msg + "\r\n";
  if (g_console) {
    static HANDLE out =
        CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    std::wstring w = Wide(line);
    DWORD written = 0;
    if (out != INVALID_HANDLE_VALUE) WriteConsoleW(out, w.data(), (DWORD)w.size(), &written, nullptr);
  }
  std::wstring path = DataDir() + L"\\service.log";
  // Rotação simples: acima de 1 MB vira service.old.log.
  WIN32_FILE_ATTRIBUTE_DATA attr{};
  if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attr) && attr.nFileSizeLow > 1024 * 1024) {
    std::wstring old = DataDir() + L"\\service.old.log";
    MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
  }
  HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    WriteFile(f, line.data(), (DWORD)line.size(), &written, nullptr);
    CloseHandle(f);
  }
}

}  // namespace rc
