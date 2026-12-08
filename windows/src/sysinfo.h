#pragma once
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

#include "config.h"

namespace rc {

struct ProcInfo {
  DWORD pid = 0;
  DWORD parentPid = 0;
  DWORD session = 0;
  std::string exe;
  uint64_t memoryBytes = 0;
  double cpuPercent = -1;  // -1 = ainda sem amostra
  int64_t startTime = 0;   // unix
};

struct NetInterface {
  std::string name;
  std::string mac;
  std::vector<std::string> ipv4;
  std::vector<std::string> broadcast;
};

std::vector<ProcInfo> SnapshotProcesses();
std::vector<NetInterface> NetworkInterfaces();
std::string Hostname();
std::string OsDescription();

// Estado da tela no console: "unlocked", "locked" ou "logon_screen" (ninguém logado).
std::string ConsoleState(std::string* user, std::string* domain, DWORD* session);

bool SameExe(const std::string& a, const std::string& b);  // compara sem caixa e com/sem ".exe"

json ProcessJson(const ProcInfo& p);
json TrackedJson(const Config& cfg, const std::vector<ProcInfo>& procs);
json StatusJson(const Config& cfg);

// Monitor em segundo plano: CPU total e eventos de processos acompanhados.
void StartMonitor(class ConfigStore* store);
void StopMonitor();
double SystemCpuPercent();

}  // namespace rc
