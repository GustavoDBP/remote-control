#include <windows.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>

#include "gpu.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "util.h"

namespace rc {

namespace {

struct Adapter {
  std::string name;
  std::string luid;  // como aparece nos contadores: luid_0x00000000_0x0000D1B4
  LUID rawLuid{};
  bool integrated = false;
  double totalMb = 0;
  // Última leitura
  double percent = -1;
  double usedMb = -1;
  double temperatureC = -1;
};

std::mutex g_mu;
std::vector<Adapter> g_adapters;
ULONGLONG g_lastEnum = 0;

PDH_HQUERY g_query = nullptr;
PDH_HCOUNTER g_engine = nullptr, g_dedicated = nullptr, g_shared = nullptr;
bool g_pdhFailed = false;

std::string LuidText(const LUID& l) {
  char buf[64];
  snprintf(buf, sizeof(buf), "luid_0x%08lX_0x%08lX", (unsigned long)l.HighPart, (unsigned long)l.LowPart);
  return buf;
}

// Placas de vídeo de verdade (sem o "Microsoft Basic Render Driver").
std::vector<Adapter> EnumAdapters() {
  std::vector<Adapter> out;
  IDXGIFactory1* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return out;
  IDXGIAdapter1* a = nullptr;
  for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 d{};
    if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414) {
      Adapter ad;
      ad.name = Trim(Utf8(d.Description));
      ad.rawLuid = d.AdapterLuid;
      ad.luid = LuidText(d.AdapterLuid);
      // Integrada: quase nada de memória própria, usa a RAM do PC.
      ad.integrated = d.DedicatedVideoMemory < 512ull * 1024 * 1024;
      ad.totalMb = double(ad.integrated ? d.SharedSystemMemory : d.DedicatedVideoMemory) / (1024.0 * 1024.0);
      bool dup = false;
      for (const auto& o : out) dup = dup || o.luid == ad.luid;
      if (!dup) out.push_back(ad);
    }
    a->Release();
  }
  factory->Release();
  return out;
}

// ---- Temperatura (D3DKMT, gdi32.dll). Estruturas do WDK, declaradas aqui. ----
typedef UINT D3DKMT_HANDLE;
struct KmtOpenAdapterFromLuid {
  LUID AdapterLuid;
  D3DKMT_HANDLE hAdapter;
};
struct KmtCloseAdapter {
  D3DKMT_HANDLE hAdapter;
};
struct KmtQueryAdapterInfo {
  D3DKMT_HANDLE hAdapter;
  UINT Type;
  VOID* pPrivateDriverData;
  UINT PrivateDriverDataSize;
};
struct KmtAdapterPerfData {
  UINT32 PhysicalAdapterIndex;
  ULONGLONG MemoryFrequency;
  ULONGLONG MaxMemoryFrequency;
  ULONGLONG MaxMemoryFrequencyOC;
  ULONGLONG MemoryBandwidth;
  ULONGLONG PCIEBandwidth;
  ULONG FanRPM;
  ULONG Power;
  ULONG Temperature;  // décimos de grau Celsius
  UCHAR PowerStateOverride;
};
const UINT kKmtAdapterPerfData = 62;  // KMTQAITYPE_ADAPTERPERFDATA
typedef LONG(APIENTRY* OpenFromLuidFn)(KmtOpenAdapterFromLuid*);
typedef LONG(APIENTRY* CloseFn)(KmtCloseAdapter*);
typedef LONG(APIENTRY* QueryFn)(KmtQueryAdapterInfo*);

double Temperature(const LUID& luid) {
  static HMODULE gdi = LoadLibraryW(L"gdi32.dll");
  if (!gdi) return -1;
  static auto open = reinterpret_cast<OpenFromLuidFn>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid"));
  static auto close = reinterpret_cast<CloseFn>(GetProcAddress(gdi, "D3DKMTCloseAdapter"));
  static auto query = reinterpret_cast<QueryFn>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo"));
  if (!open || !close || !query) return -1;
  KmtOpenAdapterFromLuid o{};
  o.AdapterLuid = luid;
  if (open(&o) != 0) return -1;
  KmtAdapterPerfData perf{};
  perf.PhysicalAdapterIndex = 0;
  KmtQueryAdapterInfo q{};
  q.hAdapter = o.hAdapter;
  q.Type = kKmtAdapterPerfData;
  q.pPrivateDriverData = &perf;
  q.PrivateDriverDataSize = sizeof(perf);
  double t = -1;
  if (query(&q) == 0 && perf.Temperature > 0) {
    double c = perf.Temperature / 10.0;
    if (c > 1 && c < 150) t = c;
  }
  KmtCloseAdapter cl{o.hAdapter};
  close(&cl);
  return t;
}

// ---- Contadores ----

bool InitPdh() {
  if (g_query) return true;
  if (g_pdhFailed) return false;
  if (PdhOpenQueryW(nullptr, 0, &g_query) != ERROR_SUCCESS) {
    g_pdhFailed = true;
    return false;
  }
  // Nomes em inglês: funcionam no Windows em qualquer idioma.
  bool ok = PdhAddEnglishCounterW(g_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &g_engine) == ERROR_SUCCESS;
  PdhAddEnglishCounterW(g_query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &g_dedicated);
  PdhAddEnglishCounterW(g_query, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &g_shared);
  if (!ok) {
    PdhCloseQuery(g_query);
    g_query = nullptr;
    g_pdhFailed = true;
    return false;
  }
  PdhCollectQueryData(g_query);  // primeira amostra (a porcentagem precisa de duas)
  return true;
}

// Lê todas as instâncias de um contador: nome -> valor.
std::vector<std::pair<std::string, double>> ReadArray(PDH_HCOUNTER counter) {
  std::vector<std::pair<std::string, double>> out;
  if (!counter) return out;
  DWORD size = 0, count = 0;
  PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, nullptr);
  if (st != (PDH_STATUS)PDH_MORE_DATA || size == 0) return out;
  std::vector<BYTE> buf(size);
  auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
  st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items);
  if (st != ERROR_SUCCESS) return out;
  for (DWORD i = 0; i < count; ++i) {
    if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) {
      continue;
    }
    out.emplace_back(Utf8(items[i].szName), items[i].FmtValue.doubleValue);
  }
  return out;
}

std::string LuidOf(const std::string& instance) {
  size_t p = instance.find("luid_");
  if (p == std::string::npos || instance.size() < p + 26) return {};
  return instance.substr(p, 26);  // luid_0x00000000_0x0000D1B4
}

}  // namespace

void SampleGpu() {
  ULONGLONG now = GetTickCount64();
  std::vector<Adapter> adapters;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_adapters.empty() || now - g_lastEnum > 60000) {
      std::vector<Adapter> fresh = EnumAdapters();
      // Mantém a última leitura de quem continua.
      for (auto& f : fresh) {
        for (const auto& old : g_adapters) {
          if (old.luid == f.luid) {
            f.percent = old.percent;
            f.usedMb = old.usedMb;
            f.temperatureC = old.temperatureC;
          }
        }
      }
      g_adapters = fresh;
      g_lastEnum = now;
    }
    adapters = g_adapters;
  }
  if (adapters.empty() || !InitPdh()) return;
  if (PdhCollectQueryData(g_query) != ERROR_SUCCESS) return;

  // Uso: soma por (placa, tipo de motor); a placa vale o tipo mais ocupado.
  std::map<std::string, std::map<std::string, double>> engines;
  for (const auto& [name, value] : ReadArray(g_engine)) {
    std::string luid = LuidOf(name);
    size_t t = name.find("engtype_");
    if (luid.empty() || t == std::string::npos) continue;
    engines[luid][name.substr(t + 8)] += value;
  }
  std::map<std::string, double> dedicated, shared;
  for (const auto& [name, value] : ReadArray(g_dedicated)) dedicated[LuidOf(name)] += value;
  for (const auto& [name, value] : ReadArray(g_shared)) shared[LuidOf(name)] += value;

  for (auto& a : adapters) {
    double busiest = 0;
    auto e = engines.find(a.luid);
    if (e != engines.end()) {
      for (const auto& [type, v] : e->second) busiest = std::max(busiest, v);
      a.percent = std::clamp(busiest, 0.0, 100.0);
    } else {
      a.percent = 0;
    }
    auto& mem = a.integrated ? shared : dedicated;
    auto m = mem.find(a.luid);
    if (m != mem.end()) a.usedMb = m->second / (1024.0 * 1024.0);
    a.temperatureC = Temperature(a.rawLuid);
  }

  std::lock_guard<std::mutex> lock(g_mu);
  for (auto& g : g_adapters) {
    for (const auto& a : adapters) {
      if (a.luid == g.luid) {
        g.percent = a.percent;
        g.usedMb = a.usedMb;
        g.temperatureC = a.temperatureC;
      }
    }
  }
}

nlohmann::json GpuJson() {
  std::lock_guard<std::mutex> lock(g_mu);
  nlohmann::json arr = nlohmann::json::array();
  // Placa dedicada primeiro.
  std::vector<const Adapter*> list;
  for (const auto& a : g_adapters) list.push_back(&a);
  std::stable_sort(list.begin(), list.end(), [](const Adapter* x, const Adapter* y) { return !x->integrated && y->integrated; });
  for (const Adapter* a : list) {
    auto opt = [](double v) { return v >= 0 ? nlohmann::json(v) : nlohmann::json(nullptr); };
    arr.push_back({{"name", a->name},
                   {"integrated", a->integrated},
                   {"percent", opt(a->percent)},
                   {"memory_used_mb", opt(a->usedMb)},
                   {"memory_total_mb", a->totalMb},
                   {"temperature_c", opt(a->temperatureC)}});
  }
  return arr;
}

}  // namespace rc
