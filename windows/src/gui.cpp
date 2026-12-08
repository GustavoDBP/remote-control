#include "gui.h"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <functional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../third_party/qrcodegen.hpp"
#include "config.h"
#include "service.h"
#include "session.h"
#include "setup.h"
#include "updater.h"
#include "users.h"
#include "util.h"
#include "version.h"

namespace rc {

namespace {

const wchar_t kMainClass[] = L"RemoteControlGui";
const wchar_t kPanelClass[] = L"RcPanel";
const wchar_t kQrClass[] = L"RcQr";
const wchar_t kDialogClass[] = L"RcDialog";
const UINT WM_APP_TASKDONE = WM_APP + 1;
const UINT WM_APP_UPDATECHECK = WM_APP + 2;  // lParam = UpdateInfo*, wParam = 1 se foi pedido pelo botão
const UINT WM_APP_UPDATED = WM_APP + 3;      // lParam = std::string* (erro), wParam = sucesso
const UINT_PTR kTimerId = 1;

enum Id {
  IDC_TAB = 100,
  IDC_INSTALL = 110, IDC_UNINSTALL, IDC_NETFIX, IDC_COPYKEY, IDC_NEWKEY, IDC_UPDATE, IDC_AUTOUPDATE,
  IDC_USERS = 130, IDC_USER_PW, IDC_USER_PIN, IDC_USER_CLEAR, IDC_USER_REFRESH,
  IDC_APPS = 140, IDC_APP_ADD, IDC_APP_EDIT, IDC_APP_DEL,
  IDC_PROCS = 150, IDC_PROC_ADD, IDC_PROC_DEL,
  IDC_LOG = 160, IDC_LOG_REFRESH, IDC_LOG_FOLDER,
};

enum Page { kPageConnect, kPageUsers, kPageApps, kPageProcs, kPageLog, kPageCount };

HINSTANCE g_inst = nullptr;
HWND g_main = nullptr;
HWND g_tab = nullptr;
HWND g_pages[kPageCount] = {};
HFONT g_font = nullptr, g_bold = nullptr, g_mono = nullptr;
int g_dpi = 96;
std::string g_qrText;
bool g_busy = false;
HANDLE g_mutex = nullptr;
UpdateInfo g_update;
bool g_updating = false;

enum class SvcLook { kBad, kGood, kWarn };
SvcLook g_svcLook = SvcLook::kBad;

struct Controls {
  HWND svcStatus, install, uninstall, netWarn, netFix, qr, addr, port, key, version, update, autoUpdate;
  HWND users, usersNote;
  HWND apps, procs, log;
} c{};

int S(int v) { return MulDiv(v, g_dpi, 96); }

std::wstring W(const std::string& s) { return Wide(s); }

HWND Ctl(HWND parent, const wchar_t* cls, const std::wstring& text, DWORD style, int x, int y, int w, int h,
         int id = 0, DWORD ex = 0, HFONT font = nullptr) {
  HWND hwnd = CreateWindowExW(ex, cls, text.c_str(), WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), parent,
                              (HMENU)(INT_PTR)id, g_inst, nullptr);
  SendMessageW(hwnd, WM_SETFONT, (WPARAM)(font ? font : g_font), TRUE);
  return hwnd;
}

HWND Label(HWND p, const std::wstring& t, int x, int y, int w, int h, HFONT f = nullptr) {
  return Ctl(p, L"STATIC", t, SS_LEFT | SS_NOPREFIX, x, y, w, h, 0, 0, f);
}

HWND Button(HWND p, const std::wstring& t, int x, int y, int w, int h, int id, bool def = false) {
  return Ctl(p, L"BUTTON", t, WS_TABSTOP | (def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON), x, y, w, h, id);
}

HWND Edit(HWND p, const std::wstring& t, int x, int y, int w, int h, int id, DWORD extra = 0) {
  return Ctl(p, L"EDIT", t, WS_TABSTOP | ES_AUTOHSCROLL | extra, x, y, w, h, id, WS_EX_CLIENTEDGE);
}

std::string GetText(HWND h) {
  int n = GetWindowTextLengthW(h);
  std::wstring w(n + 1, L'\0');
  GetWindowTextW(h, w.data(), n + 1);
  w.resize(n);
  return Utf8(w);
}

void SetText(HWND h, const std::string& s) { SetWindowTextW(h, W(s).c_str()); }

int Ask(HWND owner, const std::string& text, UINT flags) {
  return MessageBoxW(owner, W(text).c_str(), L"Remote Control", flags);
}

void CopyToClipboard(const std::string& s) {
  std::wstring w = W(s);
  if (!OpenClipboard(g_main)) return;
  EmptyClipboard();
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
  if (mem) {
    memcpy(GlobalLock(mem), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    SetClipboardData(CF_UNICODETEXT, mem);
  }
  CloseClipboard();
}

// ---------- config.json ----------

bool LoadCfg(json* j) {
  std::string err;
  if (!EnsureConfigFile(&err) || !LoadConfigJson(j, &err)) {
    Ask(g_main, "Não consegui ler a configuração: " + err, MB_ICONERROR);
    return false;
  }
  if (!(*j)["apps"].is_array()) (*j)["apps"] = json::array();
  if (!(*j)["tracked_processes"].is_array()) (*j)["tracked_processes"] = json::array();
  return true;
}

bool SaveCfg(const json& j) {
  std::string err;
  if (!SaveConfigJson(j, &err)) {
    Ask(g_main, "Não consegui salvar: " + err, MB_ICONERROR);
    return false;
  }
  return true;
}

// ---------- ListView ----------

void LvColumns(HWND lv, const std::vector<std::pair<std::wstring, int>>& cols) {
  for (size_t i = 0; i < cols.size(); ++i) {
    LVCOLUMNW col{};
    col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.pszText = const_cast<wchar_t*>(cols[i].first.c_str());
    col.cx = S(cols[i].second);
    SendMessageW(lv, LVM_INSERTCOLUMNW, i, (LPARAM)&col);
  }
}

void LvAdd(HWND lv, const std::vector<std::string>& cells) {
  int row = (int)SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0);
  for (size_t i = 0; i < cells.size(); ++i) {
    std::wstring t = W(cells[i]);
    LVITEMW it{};
    it.mask = LVIF_TEXT;
    it.iItem = row;
    it.iSubItem = (int)i;
    it.pszText = t.data();
    SendMessageW(lv, i == 0 ? LVM_INSERTITEMW : LVM_SETITEMTEXTW, i == 0 ? 0 : row, (LPARAM)&it);
  }
}

int LvSelected(HWND lv) { return (int)SendMessageW(lv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED); }

HWND MakeListView(HWND parent, int x, int y, int w, int h, int id) {
  HWND lv = Ctl(parent, WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, x, y, w, h,
                id, WS_EX_CLIENTEDGE);
  SendMessageW(lv, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
  return lv;
}

// ---------- janelas modais simples ----------

struct DialogCtx {
  std::function<void(HWND)> onCreate;
  // Devolve true para fechar a janela.
  std::function<bool(HWND, int id, int code)> onCommand;
  bool done = false;
  bool ok = false;
};

LRESULT CALLBACK DialogProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  auto* ctx = reinterpret_cast<DialogCtx*>(GetWindowLongPtrW(h, GWLP_USERDATA));
  switch (msg) {
    case WM_NCCREATE:
      SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
      break;
    case WM_CREATE:
      if (ctx && ctx->onCreate) ctx->onCreate(h);
      return 0;
    case WM_COMMAND:
      if (!ctx) break;
      if (LOWORD(wp) == IDCANCEL) {
        ctx->done = true;
        return 0;
      }
      if (ctx->onCommand && ctx->onCommand(h, LOWORD(wp), HIWORD(wp))) {
        ctx->ok = true;
        ctx->done = true;
      }
      return 0;
    case WM_CTLCOLORSTATIC:
      SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW));
      return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_CLOSE:
      if (ctx) ctx->done = true;
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

bool RunModal(HWND owner, const std::wstring& title, int w, int h, DialogCtx& ctx) {
  RECT client{0, 0, S(w), S(h)};
  DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
  DWORD ex = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
  AdjustWindowRectEx(&client, style, FALSE, ex);
  int ww = client.right - client.left, wh = client.bottom - client.top;
  RECT o;
  GetWindowRect(owner, &o);
  int x = o.left + ((o.right - o.left) - ww) / 2, y = o.top + ((o.bottom - o.top) - wh) / 2;
  HWND dlg = CreateWindowExW(ex, kDialogClass, title.c_str(), style, x, y, ww, wh, owner, nullptr, g_inst, &ctx);
  if (!dlg) return false;
  EnableWindow(owner, FALSE);
  ShowWindow(dlg, SW_SHOW);
  MSG msg;
  while (!ctx.done) {
    BOOL r = GetMessageW(&msg, nullptr, 0, 0);
    if (r <= 0) {
      PostQuitMessage(0);
      break;
    }
    if (!IsDialogMessageW(dlg, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  EnableWindow(owner, TRUE);
  SetActiveWindow(owner);
  DestroyWindow(dlg);
  return ctx.ok;
}

// Escolher um app do menu Iniciar.
bool PickStartApp(HWND owner, StartApp* out) {
  std::vector<StartApp> apps = ListStartMenuApps();
  if (apps.empty()) {
    Ask(owner, "Não consegui ler a lista do menu Iniciar.", MB_ICONWARNING);
    return false;
  }
  HWND search = nullptr, list = nullptr;
  auto fill = [&](const std::string& filter) {
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    std::string f = NormalizeText(filter);
    for (size_t i = 0; i < apps.size(); ++i) {
      if (!f.empty() && NormalizeText(apps[i].name).find(Trim(f)) == std::string::npos) continue;
      int pos = (int)SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)W(apps[i].name).c_str());
      SendMessageW(list, LB_SETITEMDATA, pos, (LPARAM)i);
    }
  };
  DialogCtx ctx;
  ctx.onCreate = [&](HWND d) {
    Label(d, L"Buscar:", 15, 18, 60, 20);
    search = Edit(d, L"", 80, 15, 325, 24, 301);
    list = Ctl(d, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 15, 50, 390, 300, 302,
               WS_EX_CLIENTEDGE);
    Button(d, L"OK", 215, 362, 90, 30, IDOK, true);
    Button(d, L"Cancelar", 315, 362, 90, 30, IDCANCEL);
    fill("");
    SetFocus(search);
  };
  ctx.onCommand = [&](HWND d, int id, int code) {
    if (id == 301 && code == EN_CHANGE) fill(GetText(search));
    bool pick = id == IDOK || (id == 302 && code == LBN_DBLCLK);
    if (!pick) return false;
    int sel = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) {
      Ask(d, "Escolha um app da lista.", MB_ICONINFORMATION);
      return false;
    }
    *out = apps[(size_t)SendMessageW(list, LB_GETITEMDATA, sel, 0)];
    return true;
  };
  return RunModal(owner, L"Escolher do menu Iniciar", 420, 405, ctx);
}

struct AppForm {
  std::string name, words, path, process;
};

std::string ExeName(const std::string& path) {
  size_t slash = path.find_last_of("\\/");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool EndsWithExe(const std::string& s) {
  std::string l = LowerAscii(s);
  return l.size() > 4 && l.compare(l.size() - 4, 4, ".exe") == 0;
}

bool EditAppDialog(HWND owner, AppForm* f, const std::wstring& title) {
  HWND name = nullptr, words = nullptr, path = nullptr, proc = nullptr;
  auto fillDefaults = [&](const std::string& n, const std::string& p, const std::string& exe) {
    SetText(path, p);
    if (GetText(name).empty()) SetText(name, n);
    if (GetText(words).empty()) SetText(words, LowerAscii(Trim(n)));
    SetText(proc, exe);
  };
  DialogCtx ctx;
  ctx.onCreate = [&](HWND d) {
    Label(d, L"Nome:", 15, 18, 110, 20);
    name = Edit(d, W(f->name), 130, 15, 335, 24, 201);
    Label(d, L"Palavras:", 15, 53, 110, 20);
    words = Edit(d, W(f->words), 130, 50, 335, 24, 202);
    Label(d, L"Separe por vírgula. Ex.: claude, cloud", 130, 77, 335, 18);
    Label(d, L"Programa:", 15, 105, 110, 20);
    path = Edit(d, W(f->path), 130, 102, 335, 24, 203);
    Button(d, L"Procurar .exe…", 130, 132, 160, 28, 204);
    Button(d, L"Escolher do menu Iniciar…", 295, 132, 170, 28, 205);
    Label(d, L"Processo (.exe):", 15, 177, 110, 20);
    proc = Edit(d, W(f->process), 130, 174, 200, 24, 206);
    Label(d, L"Opcional. Serve para fechar o app e saber se está aberto.", 130, 201, 335, 18);
    Button(d, L"OK", 275, 235, 90, 30, IDOK, true);
    Button(d, L"Cancelar", 375, 235, 90, 30, IDCANCEL);
    SetFocus(name);
  };
  ctx.onCommand = [&](HWND d, int id, int) {
    if (id == 204) {
      wchar_t file[MAX_PATH] = {0};
      OPENFILENAMEW ofn{};
      ofn.lStructSize = sizeof(ofn);
      ofn.hwndOwner = d;
      ofn.lpstrFilter = L"Programas (*.exe)\0*.exe\0Todos os arquivos\0*.*\0";
      ofn.lpstrFile = file;
      ofn.nMaxFile = MAX_PATH;
      ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
      if (GetOpenFileNameW(&ofn)) {
        std::string p = Utf8(file);
        std::string exe = ExeName(p);
        std::string stem = EndsWithExe(exe) ? exe.substr(0, exe.size() - 4) : exe;
        fillDefaults(stem, p, EndsWithExe(exe) ? exe : "");
      }
      return false;
    }
    if (id == 205) {
      StartApp a;
      if (PickStartApp(d, &a)) fillDefaults(a.name, a.target, a.process);
      return false;
    }
    if (id != IDOK) return false;
    f->name = Trim(GetText(name));
    f->words = Trim(GetText(words));
    f->path = Trim(GetText(path));
    f->process = Trim(GetText(proc));
    if (f->name.empty() || f->path.empty()) {
      Ask(d, "Preencha pelo menos o nome e o programa.", MB_ICONINFORMATION);
      return false;
    }
    return true;
  };
  return RunModal(owner, title, 480, 280, ctx);
}

std::vector<std::string> RunningExeNames() {
  static const std::set<std::string> skip = {"[system process]", "system", "registry", "smss.exe", "csrss.exe",
                                             "wininit.exe", "services.exe", "lsass.exe", "svchost.exe",
                                             "winlogon.exe", "fontdrvhost.exe", "dwm.exe", "memory compression"};
  std::set<std::string> names;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap != INVALID_HANDLE_VALUE) {
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
      std::string n = Utf8(pe.szExeFile);
      if (!skip.count(LowerAscii(n))) names.insert(n);
    }
    CloseHandle(snap);
  }
  std::vector<std::string> out(names.begin(), names.end());
  std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
    return LowerAscii(a) < LowerAscii(b);
  });
  return out;
}

bool AddProcessDialog(HWND owner, std::string* displayName, std::string* exe) {
  std::vector<std::string> running = RunningExeNames();
  HWND name = nullptr, exeEdit = nullptr, list = nullptr;
  DialogCtx ctx;
  ctx.onCreate = [&](HWND d) {
    Label(d, L"Escolha um programa aberto ou digite o nome do .exe.", 15, 12, 390, 20);
    list = Ctl(d, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 15, 38, 390, 230,
               301, WS_EX_CLIENTEDGE);
    for (const auto& n : running) SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)W(n).c_str());
    Label(d, L"Executável:", 15, 283, 100, 20);
    exeEdit = Edit(d, L"", 120, 280, 285, 24, 302);
    Label(d, L"Nome:", 15, 315, 100, 20);
    name = Edit(d, L"", 120, 312, 285, 24, 303);
    Button(d, L"OK", 215, 352, 90, 30, IDOK, true);
    Button(d, L"Cancelar", 315, 352, 90, 30, IDCANCEL);
  };
  ctx.onCommand = [&](HWND d, int id, int code) {
    if (id == 301 && (code == LBN_SELCHANGE || code == LBN_DBLCLK)) {
      int sel = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
      if (sel != LB_ERR) {
        std::string n = running[(size_t)sel];
        SetText(exeEdit, n);
        std::string stem = EndsWithExe(n) ? n.substr(0, n.size() - 4) : n;
        if (!stem.empty()) stem[0] = (char)toupper((unsigned char)stem[0]);
        SetText(name, stem);
      }
      return code == LBN_DBLCLK;
    }
    if (id != IDOK) return false;
    *exe = Trim(GetText(exeEdit));
    *displayName = Trim(GetText(name));
    if (exe->empty()) {
      Ask(d, "Escolha ou digite o nome do .exe.", MB_ICONINFORMATION);
      return false;
    }
    if (!EndsWithExe(*exe)) *exe += ".exe";
    if (displayName->empty()) *displayName = *exe;
    return true;
  };
  return RunModal(owner, L"Acompanhar processo", 420, 395, ctx) && !exe->empty();
}

// ---------- páginas ----------

void FillApps() {
  json j;
  if (!LoadCfg(&j)) return;
  SendMessageW(c.apps, LVM_DELETEALLITEMS, 0, 0);
  for (const auto& a : j["apps"]) {
    std::string words;
    if (a.contains("aliases") && a["aliases"].is_array()) {
      for (const auto& w : a["aliases"]) {
        if (w.is_string()) words += (words.empty() ? "" : ", ") + w.get<std::string>();
      }
    }
    LvAdd(c.apps, {a.value("name", a.value("id", std::string())), words, a.value("path", std::string())});
  }
}

void FillProcs() {
  json j;
  if (!LoadCfg(&j)) return;
  SendMessageW(c.procs, LVM_DELETEALLITEMS, 0, 0);
  for (const auto& t : j["tracked_processes"]) {
    LvAdd(c.procs, {t.value("name", std::string()), t.value("exe", std::string())});
  }
}

void LoadLog() {
  std::string text;
  if (!ReadWholeFile(DataDir() + L"\\service.log", &text)) text = "Ainda não há log. Ele aparece depois que o serviço roda.";
  if (text.size() > 60000) text = text.substr(text.size() - 60000);
  std::string fixed;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) fixed += '\r';
    fixed += text[i];
  }
  SetText(c.log, fixed);
  int len = GetWindowTextLengthW(c.log);
  SendMessageW(c.log, EM_SETSEL, len, len);
  SendMessageW(c.log, EM_SCROLLCARET, 0, 0);
}

std::vector<std::string> SplitWordsComma(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char ch : s + ",") {
    if (ch == ',' || ch == ';') {
      std::string t = Trim(cur);
      if (!t.empty()) out.push_back(t);
      cur.clear();
    } else {
      cur += ch;
    }
  }
  return out;
}

std::string MakeId(const std::string& name, const json& apps) {
  std::string base;
  for (char ch : NormalizeText(name)) {
    if (std::isalnum((unsigned char)ch)) base += ch;
    else if (!base.empty() && base.back() != '-') base += '-';
  }
  while (!base.empty() && base.back() == '-') base.pop_back();
  if (base.empty()) base = "app";
  std::string id = base;
  for (int n = 2;; ++n) {
    bool used = false;
    for (const auto& a : apps) used = used || a.value("id", std::string()) == id;
    if (!used) return id;
    id = base + "-" + std::to_string(n);
  }
}

void ApplyForm(json& a, const AppForm& f) {
  a["name"] = f.name;
  auto words = SplitWordsComma(f.words);
  if (words.empty()) words.push_back(LowerAscii(f.name));
  a["aliases"] = words;
  a["path"] = f.path;
  std::string process = f.process;
  if (process.empty() && EndsWithExe(f.path)) process = ExeName(f.path);
  a["process"] = process;
  a["shell"] = !EndsWithExe(f.path);  // atalhos do menu Iniciar, URIs e documentos abrem pelo Explorer
}

void AddApp() {
  AppForm f;
  if (!EditAppDialog(g_main, &f, L"Adicionar app")) return;
  json j;
  if (!LoadCfg(&j)) return;
  json a;
  a["id"] = MakeId(f.name, j["apps"]);
  ApplyForm(a, f);
  j["apps"].push_back(a);
  if (SaveCfg(j)) FillApps();
}

void EditApp() {
  int sel = LvSelected(c.apps);
  if (sel < 0) return;
  json j;
  if (!LoadCfg(&j) || sel >= (int)j["apps"].size()) return;
  json& a = j["apps"][(size_t)sel];
  AppForm f;
  f.name = a.value("name", std::string());
  if (a.contains("aliases") && a["aliases"].is_array()) {
    for (const auto& w : a["aliases"]) {
      if (w.is_string()) f.words += (f.words.empty() ? "" : ", ") + w.get<std::string>();
    }
  }
  f.path = a.value("path", std::string());
  f.process = a.value("process", std::string());
  if (!EditAppDialog(g_main, &f, L"Editar app")) return;
  ApplyForm(a, f);
  if (SaveCfg(j)) FillApps();
}

void DeleteSelected(HWND lv, const char* key) {
  int sel = LvSelected(lv);
  if (sel < 0) return;
  json j;
  if (!LoadCfg(&j) || sel >= (int)j[key].size()) return;
  if (Ask(g_main, "Remover este item?", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
  j[key].erase((size_t)sel);
  if (SaveCfg(j)) {
    FillApps();
    FillProcs();
  }
}

void AddProc() {
  std::string name, exe;
  if (!AddProcessDialog(g_main, &name, &exe)) return;
  json j;
  if (!LoadCfg(&j)) return;
  j["tracked_processes"].push_back({{"name", name}, {"exe", exe}});
  if (SaveCfg(j)) FillProcs();
}

void UpdatePairing() {
  std::string uri = PairingUri();
  if (uri == g_qrText) return;
  g_qrText = uri;
  InvalidateRect(c.qr, nullptr, TRUE);
  json j;
  std::string err;
  if (!LoadConfigJson(&j, &err)) return;
  Config cfg = ParseConfig(j);
  std::string addrs;
  for (const auto& a : LocalAddresses()) addrs += (addrs.empty() ? "" : "  ") + a;
  SetText(c.addr, addrs.empty() ? "nenhuma rede" : addrs);
  SetText(c.port, std::to_string(cfg.port));
  SetText(c.key, cfg.key);
}

void RefreshStatus() {
  if (g_busy) return;
  std::string state = ServiceStateText();
  bool installed = state != "não instalado";
  if (!installed) {
    g_svcLook = SvcLook::kBad;
    SetText(c.svcStatus, "Não instalado. Clique em Instalar para o PC aceitar comandos do celular.");
  } else if (state == "rodando") {
    g_svcLook = SvcLook::kGood;
    SetText(c.svcStatus, "Rodando. Ele inicia sozinho junto com o Windows.");
  } else {
    g_svcLook = SvcLook::kWarn;
    SetText(c.svcStatus, "Serviço " + state + ". Clique em Reinstalar para ligar de novo.");
  }
  SetWindowTextW(c.install, installed ? L"Reinstalar" : L"Instalar");
  EnableWindow(c.install, TRUE);
  EnableWindow(c.uninstall, installed);

  std::vector<std::string> pub = PublicNetworks();
  if (pub.empty()) {
    ShowWindow(c.netWarn, SW_HIDE);
    ShowWindow(c.netFix, SW_HIDE);
  } else {
    SetText(c.netWarn, "A rede \"" + pub[0] + "\" está como Pública. O firewall bloqueia o celular nela.");
    ShowWindow(c.netWarn, SW_SHOW);
    ShowWindow(c.netFix, SW_SHOW);
  }

  UpdatePairing();
}

bool AnySecretSaved() {
  json j;
  if (!LoadCfg(&j)) return false;
  Config cfg = ParseConfig(j);
  if (!cfg.pin_protected.empty()) return true;
  for (const auto& [sid, u] : cfg.users) {
    if (!u.password_protected.empty() || !u.pin_protected.empty()) return true;
  }
  return false;
}

void StartServiceTask(bool install) {
  g_busy = true;
  EnableWindow(c.install, FALSE);
  EnableWindow(c.uninstall, FALSE);
  g_svcLook = SvcLook::kWarn;
  SetText(c.svcStatus, install ? "Instalando…" : "Removendo…");
  std::thread([install] {
    std::string err;
    bool ok = install ? InstallAll(&err) : UninstallAll(&err);
    std::string msg;
    if (!ok) {
      msg = (install ? "Não consegui instalar: " : "Não consegui remover: ") + err;
    } else if (install) {
      msg = "Pronto! O serviço está rodando e vai iniciar junto com o Windows.";
      if (!AnySecretSaved()) msg += "\n\nAgora salve a senha (ou o PIN) de quem vai entrar pelo celular na aba \"Usuários\".";
      msg += "\n\nNo celular, abra o app e leia o QR code desta tela.";
    } else {
      msg = "Serviço removido. Suas configurações ficaram guardadas.";
    }
    PostMessageW(g_main, WM_APP_TASKDONE, ok ? 1 : 0, (LPARAM) new std::string(msg));
  }).detach();
}

std::vector<WinUser> g_users;
bool g_usersWarn = false;

// O PIN antigo (de antes da lista de usuários) passa a ser do usuário da tela de bloqueio.
void MigrateOldPin() {
  json j;
  if (!LoadCfg(&j)) return;
  std::string old = j.value("pin_protected", std::string());
  std::string sid = LockScreenUserSid();
  if (old.empty() || sid.empty()) return;
  if (!j.contains("users") || !j["users"].is_object()) j["users"] = json::object();
  json& entry = j["users"][sid];
  if (!entry.is_object()) entry = json::object();
  if (entry.value("pin_protected", std::string()).empty()) entry["pin_protected"] = old;
  for (const auto& u : g_users) {
    if (u.sid == sid) entry["name"] = DisplayName(u);
  }
  j["pin_protected"] = "";
  SaveCfg(j);
}

void FillUsers() {
  g_users = ListWindowsUsers();
  MigrateOldPin();
  json j;
  if (!LoadCfg(&j)) return;
  Config cfg = ParseConfig(j);
  SendMessageW(c.users, LVM_DELETEALLITEMS, 0, 0);
  std::string pinOnlyBio;
  for (const auto& u : g_users) {
    const UserSecrets* sec = SecretsFor(cfg, u.sid);
    bool bio = UsesWindowsHelloBiometrics(u.sid);
    bool hasPw = sec && !sec->password_protected.empty();
    if (bio && !hasPw && pinOnlyBio.empty()) pinOnlyBio = DisplayName(u);
    std::string account = u.kind == "microsoft" ? u.email : u.kind == "domain" ? u.logonDomain + "\\" + u.name : u.name;
    std::string session = !u.loggedIn ? "" : u.locked ? "bloqueada" : u.onScreen ? "na tela" : "aberta";
    std::string pinCell = sec && !sec->pin_protected.empty() ? (bio ? "salvo, não serve*" : "salvo") : "—";
    LvAdd(c.users, {DisplayName(u), account, hasPw ? "salva" : "—", pinCell, session});
  }
  g_usersWarn = !pinOnlyBio.empty();
  SetText(c.usersNote,
          g_usersWarn
              ? "* " + pinOnlyBio + " entra com a digital ou o rosto no PC, e aí o PIN digitado não funciona. "
                "Clique em \"Salvar senha…\" para entrar pela digital do celular. "
                "Conta Microsoft: é a senha do e-mail."
              : std::string("Conta Microsoft: use a senha da conta (a do e-mail), não o PIN.\n"
                            "Se o login por senha não funcionar, veja em Configurações › Contas › Opções de entrada "
                            "se está ligado \"permitir apenas o Windows Hello\" e desligue."));
  InvalidateRect(c.usersNote, nullptr, TRUE);
  if (!g_users.empty()) {
    LVITEMW it{};
    it.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
    it.state = LVIS_SELECTED | LVIS_FOCUSED;
    SendMessageW(c.users, LVM_SETITEMSTATE, 0, (LPARAM)&it);
  }
}

// Pede senha/PIN duas vezes. Senha é conferida com o Windows antes de salvar.
void SaveSecretDialog(bool pin) {
  int sel = LvSelected(c.users);
  if (sel < 0 || sel >= (int)g_users.size()) {
    Ask(g_main, "Escolha um usuário na lista.", MB_ICONINFORMATION);
    return;
  }
  const WinUser u = g_users[(size_t)sel];
  HWND e1 = nullptr, e2 = nullptr;
  DialogCtx ctx;
  ctx.onCreate = [&](HWND d) {
    std::string head = (pin ? "PIN do Windows de " : "Senha do Windows de ") + DisplayName(u);
    if (u.kind == "microsoft" && !pin) head += " (a senha da conta Microsoft " + u.email + ")";
    Label(d, W(head), 15, 12, 390, 40);
    Label(d, pin ? L"PIN:" : L"Senha:", 15, 63, 100, 20);
    e1 = Edit(d, L"", 120, 60, 285, 24, 401, ES_PASSWORD);
    Label(d, L"Repita:", 15, 97, 100, 20);
    e2 = Edit(d, L"", 120, 94, 285, 24, 402, ES_PASSWORD);
    Button(d, L"Salvar", 215, 136, 90, 30, IDOK, true);
    Button(d, L"Cancelar", 315, 136, 90, 30, IDCANCEL);
    SetFocus(e1);
  };
  ctx.onCommand = [&](HWND d, int id, int) {
    if (id != IDOK) return false;
    std::string a = GetText(e1), b = GetText(e2);
    auto wipe = [&] {
      SecureZeroMemory(a.data(), a.size());
      SecureZeroMemory(b.data(), b.size());
    };
    if (a.empty()) {
      Ask(d, "Digite " + std::string(pin ? "o PIN." : "a senha."), MB_ICONINFORMATION);
      return false;
    }
    if (a != b) {
      wipe();
      Ask(d, std::string(pin ? "Os PINs" : "As senhas") + " não são iguais.", MB_ICONWARNING);
      return false;
    }
    std::string err;
    if (!pin && !VerifyWindowsPassword(u, a, &err)) {
      wipe();
      Ask(d, "O Windows não aceitou esta senha: " + err + ".", MB_ICONWARNING);
      return false;
    }
    bool ok = SaveUserSecret(u, pin ? "pin" : "password", a, &err);
    wipe();
    if (!ok) {
      Ask(d, "Não consegui salvar: " + err, MB_ICONERROR);
      return false;
    }
    return true;
  };
  if (RunModal(g_main, pin ? L"Salvar PIN" : L"Salvar senha", 420, 180, ctx)) {
    FillUsers();
    Ask(g_main, (pin ? "PIN de " : "Senha de ") + DisplayName(u) + (pin ? " salvo." : " salva."), MB_ICONINFORMATION);
  }
}

void ClearSecrets() {
  int sel = LvSelected(c.users);
  if (sel < 0 || sel >= (int)g_users.size()) return;
  const WinUser& u = g_users[(size_t)sel];
  if (Ask(g_main, "Apagar a senha e o PIN salvos de " + DisplayName(u) + "?", MB_YESNO | MB_ICONQUESTION) != IDYES) {
    return;
  }
  std::string err;
  if (!ClearUserSecret(u.sid, "password", &err) || !ClearUserSecret(u.sid, "pin", &err)) {
    Ask(g_main, "Erro: " + err, MB_ICONERROR);
  }
  FillUsers();
}

void ShowPage(int page) {
  for (int i = 0; i < kPageCount; ++i) ShowWindow(g_pages[i], i == page ? SW_SHOW : SW_HIDE);
  if (page == kPageLog) LoadLog();
}

void BuildConnectPage(HWND p) {
  Label(p, L"Serviço", 10, 10, 300, 22, g_bold);
  c.svcStatus = Label(p, L"", 10, 36, 400, 40);
  c.install = Button(p, L"Instalar", 420, 34, 90, 30, IDC_INSTALL);
  c.uninstall = Button(p, L"Remover", 515, 34, 80, 30, IDC_UNINSTALL);
  c.netWarn = Label(p, L"", 10, 82, 400, 36);
  c.netFix = Button(p, L"Tornar a rede privada", 420, 82, 175, 30, IDC_NETFIX);

  Label(p, L"Conectar o celular", 10, 130, 300, 22, g_bold);
  c.qr = Ctl(p, kQrClass, L"", 0, 10, 156, 260, 260);
  Label(p,
        L"1. Instale o app Remote Control no celular.\n2. Toque em \"Ler QR code\" e aponte para o código.\n\n"
        L"O celular precisa estar na mesma rede Wi-Fi do PC.",
        290, 156, 305, 80);
  Label(p, L"Endereço:", 290, 251, 70, 20);
  c.addr = Edit(p, L"", 365, 248, 230, 24, 0, ES_READONLY);
  Label(p, L"Porta:", 290, 283, 70, 20);
  c.port = Edit(p, L"", 365, 280, 80, 24, 0, ES_READONLY);
  Label(p, L"Chave:", 290, 315, 70, 20);
  c.key = Edit(p, L"", 365, 312, 230, 24, 0, ES_READONLY);
  Button(p, L"Copiar chave", 365, 344, 112, 28, IDC_COPYKEY);
  Button(p, L"Nova chave", 483, 344, 112, 28, IDC_NEWKEY);
  Label(p, L"Fora de casa: instale o Tailscale no PC e no celular. O endereço do Tailscale entra no QR code.", 290,
        384, 305, 40);
  c.version = Label(p, W(std::string("Versão ") + RC_VERSION), 10, 440, 230, 20);
  c.update = Button(p, L"Buscar atualizações", 245, 434, 180, 30, IDC_UPDATE);
  c.autoUpdate = Ctl(p, L"BUTTON", L"Atualizar sozinho", WS_TABSTOP | BS_AUTOCHECKBOX, 440, 439, 160, 22,
                     IDC_AUTOUPDATE);
}

void BuildUsersPage(HWND p) {
  Label(p, L"Quem pode entrar pelo celular", 10, 10, 400, 22, g_bold);
  Label(p,
        L"Senha: entra como qualquer usuário, mesmo com outra pessoa na tela. É o melhor jeito.\n"
        L"PIN: só entra como quem já aparece na tela de bloqueio (o PC digita o PIN).\n"
        L"Tudo fica guardado só neste PC, cifrado pelo Windows.",
        10, 36, 585, 52);
  c.users = MakeListView(p, 10, 94, 585, 250, IDC_USERS);
  LvColumns(c.users, {{L"Usuário", 135}, {L"Conta", 160}, {L"Senha", 55}, {L"PIN", 130}, {L"Sessão", 80}});
  Button(p, L"Salvar senha…", 10, 352, 125, 30, IDC_USER_PW);
  Button(p, L"Salvar PIN…", 140, 352, 115, 30, IDC_USER_PIN);
  Button(p, L"Apagar", 260, 352, 90, 30, IDC_USER_CLEAR);
  Button(p, L"Atualizar lista", 485, 352, 110, 30, IDC_USER_REFRESH);
  c.usersNote = Label(p, L"", 10, 396, 585, 66);
}

void BuildAppsPage(HWND p) {
  Label(p,
        L"Apps que o celular pode abrir e fechar. As palavras são o que você fala ou digita, "
        L"como \"abre o claude\".",
        10, 10, 585, 36);
  c.apps = MakeListView(p, 10, 50, 585, 370, IDC_APPS);
  LvColumns(c.apps, {{L"Nome", 130}, {L"Palavras", 170}, {L"Programa", 260}});
  Button(p, L"Adicionar…", 10, 430, 110, 30, IDC_APP_ADD);
  Button(p, L"Editar…", 125, 430, 110, 30, IDC_APP_EDIT);
  Button(p, L"Remover", 240, 430, 110, 30, IDC_APP_DEL);
}

void BuildProcsPage(HWND p) {
  Label(p,
        L"Processos acompanhados aparecem no app com memória e CPU, e geram um aviso quando abrem ou fecham.",
        10, 10, 585, 36);
  c.procs = MakeListView(p, 10, 50, 585, 370, IDC_PROCS);
  LvColumns(c.procs, {{L"Nome", 250}, {L"Executável", 310}});
  Button(p, L"Adicionar…", 10, 430, 110, 30, IDC_PROC_ADD);
  Button(p, L"Remover", 125, 430, 110, 30, IDC_PROC_DEL);
}

void BuildLogPage(HWND p) {
  c.log = Ctl(p, L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 10, 10, 585,
              410, IDC_LOG, WS_EX_CLIENTEDGE, g_mono);
  Button(p, L"Atualizar", 10, 430, 110, 30, IDC_LOG_REFRESH);
  Button(p, L"Abrir pasta", 125, 430, 110, 30, IDC_LOG_FOLDER);
}

void CheckUpdateAsync(bool manual) {
  if (g_updating) return;
  g_updating = true;
  EnableWindow(c.update, FALSE);
  SetWindowTextW(c.update, L"Buscando…");
  std::thread([manual] {
    auto* info = new UpdateInfo(CheckForUpdate());
    PostMessageW(g_main, WM_APP_UPDATECHECK, manual ? 1 : 0, (LPARAM)info);
  }).detach();
}

void ShowUpdateState() {
  EnableWindow(c.update, TRUE);
  if (g_update.available) {
    SetText(c.version, std::string("Versão ") + RC_VERSION + " → nova: " + g_update.latest);
    SetText(c.update, "Atualizar para " + g_update.latest);
  } else {
    SetText(c.version, std::string("Versão ") + RC_VERSION);
    SetWindowTextW(c.update, L"Buscar atualizações");
  }
}

void InstallUpdateAsync() {
  std::string question = "Atualizar para a versão " + g_update.latest + "?";
  if (IsServiceInstalled()) question += "\n\nO serviço para por alguns segundos.";
  if (Ask(g_main, question, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
  g_updating = true;
  EnableWindow(c.update, FALSE);
  SetWindowTextW(c.update, L"Baixando…");
  UpdateInfo info = g_update;
  std::thread([info] {
    std::wstring downloaded;
    std::string err;
    bool ok = DownloadUpdate(info, &downloaded, &err);
    if (ok) {
      std::wstring target = IsServiceInstalled() ? InstalledExe() : SelfPath();
      ok = ReplaceExecutable(downloaded, target, &err);
      if (ok) err = Utf8(target);  // em caso de sucesso, leva o caminho do .exe novo
    }
    PostMessageW(g_main, WM_APP_UPDATED, ok ? 1 : 0, (LPARAM) new std::string(err));
  }).detach();
}

void SetAutoUpdate(bool on) {
  json j;
  if (!LoadCfg(&j)) return;
  j["auto_update"] = on;
  SaveCfg(j);
}

void OnCommand(int id) {
  switch (id) {
    case IDC_INSTALL: StartServiceTask(true); break;
    case IDC_UNINSTALL:
      if (Ask(g_main, "Remover o serviço? O celular deixa de controlar este PC.", MB_YESNO | MB_ICONQUESTION) ==
          IDYES) {
        StartServiceTask(false);
      }
      break;
    case IDC_NETFIX: {
      std::string err;
      if (!MakeNetworksPrivate(&err)) Ask(g_main, "Não consegui mudar a rede: " + err, MB_ICONERROR);
      RefreshStatus();
      break;
    }
    case IDC_COPYKEY: CopyToClipboard(GetText(c.key)); break;
    case IDC_UPDATE:
      if (g_update.available) InstallUpdateAsync();
      else CheckUpdateAsync(true);
      break;
    case IDC_AUTOUPDATE:
      SetAutoUpdate(SendMessageW(c.autoUpdate, BM_GETCHECK, 0, 0) == BST_CHECKED);
      break;
    case IDC_NEWKEY: {
      if (Ask(g_main, "Gerar uma chave nova? O celular vai precisar ler o QR code de novo.",
              MB_YESNO | MB_ICONQUESTION) != IDYES) {
        break;
      }
      std::string err;
      if (!RegenerateKey(&err)) Ask(g_main, "Erro: " + err, MB_ICONERROR);
      RefreshStatus();
      break;
    }
    case IDC_USER_PW: SaveSecretDialog(false); break;
    case IDC_USER_PIN: SaveSecretDialog(true); break;
    case IDC_USER_CLEAR: ClearSecrets(); break;
    case IDC_USER_REFRESH: FillUsers(); break;
    case IDC_APP_ADD: AddApp(); break;
    case IDC_APP_EDIT: EditApp(); break;
    case IDC_APP_DEL: DeleteSelected(c.apps, "apps"); break;
    case IDC_PROC_ADD: AddProc(); break;
    case IDC_PROC_DEL: DeleteSelected(c.procs, "tracked_processes"); break;
    case IDC_LOG_REFRESH: LoadLog(); break;
    case IDC_LOG_FOLDER: ShellExecuteW(g_main, L"open", DataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
  }
}

LRESULT CALLBACK QrProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_PAINT) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    FillRect(dc, &rc, (HBRUSH)GetStockObject(WHITE_BRUSH));
    if (!g_qrText.empty()) {
      try {
        auto qr = qrcodegen::QrCode::encodeText(g_qrText.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
        int n = qr.getSize();
        int side = std::min<int>(rc.right, rc.bottom);
        int cell = side / (n + 8);  // 4 módulos de margem de cada lado
        int origin = (side - cell * n) / 2;
        HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
        for (int y = 0; y < n; ++y) {
          for (int x = 0; x < n; ++x) {
            if (!qr.getModule(x, y)) continue;
            RECT m{origin + x * cell, origin + y * cell, origin + (x + 1) * cell, origin + (y + 1) * cell};
            FillRect(dc, &m, black);
          }
        }
      } catch (...) {
      }
    }
    EndPaint(h, &ps);
    return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

// Os painéis só repassam as mensagens dos controles para a janela principal.
LRESULT CALLBACK PanelProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_COMMAND:
    case WM_NOTIFY:
    case WM_CTLCOLORSTATIC:
      return SendMessageW(g_main, msg, wp, lp);
  }
  return DefWindowProcW(h, msg, wp, lp);
}

void CreateUi(HWND h) {
  HDC dc = GetDC(h);
  g_dpi = GetDeviceCaps(dc, LOGPIXELSY);
  ReleaseDC(h, dc);

  NONCLIENTMETRICSW ncm{};
  ncm.cbSize = sizeof(ncm);
  SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
  g_font = CreateFontIndirectW(&ncm.lfMessageFont);
  LOGFONTW bold = ncm.lfMessageFont;
  bold.lfWeight = FW_SEMIBOLD;
  bold.lfHeight = MulDiv(bold.lfHeight, 115, 100);
  g_bold = CreateFontIndirectW(&bold);
  LOGFONTW mono = ncm.lfMessageFont;
  wcscpy_s(mono.lfFaceName, L"Consolas");
  g_mono = CreateFontIndirectW(&mono);

  const int pageW = 605, pageH = 470;
  g_tab = Ctl(h, WC_TABCONTROLW, L"", WS_TABSTOP | WS_CLIPSIBLINGS, 10, 10, pageW + 20, pageH + 40, IDC_TAB);
  const wchar_t* names[kPageCount] = {L"Conexão", L"Usuários", L"Apps", L"Processos", L"Log"};
  for (int i = 0; i < kPageCount; ++i) {
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = const_cast<wchar_t*>(names[i]);
    SendMessageW(g_tab, TCM_INSERTITEMW, i, (LPARAM)&item);
  }

  // Ajusta a aba para caber exatamente as páginas.
  RECT display{S(10), S(10), S(10) + S(pageW), S(10) + S(pageH)};
  RECT tabRect = display;
  SendMessageW(g_tab, TCM_ADJUSTRECT, TRUE, (LPARAM)&tabRect);
  int shiftX = S(10) - tabRect.left, shiftY = S(10) - tabRect.top;
  OffsetRect(&tabRect, shiftX, shiftY);
  OffsetRect(&display, shiftX, shiftY);
  SetWindowPos(g_tab, nullptr, tabRect.left, tabRect.top, tabRect.right - tabRect.left, tabRect.bottom - tabRect.top,
               SWP_NOZORDER);

  for (int i = 0; i < kPageCount; ++i) {
    g_pages[i] = CreateWindowExW(WS_EX_CONTROLPARENT, kPanelClass, L"", WS_CHILD | WS_CLIPSIBLINGS, display.left,
                                 display.top, display.right - display.left, display.bottom - display.top, h, nullptr,
                                 g_inst, nullptr);
  }
  BuildConnectPage(g_pages[kPageConnect]);
  BuildUsersPage(g_pages[kPageUsers]);
  BuildAppsPage(g_pages[kPageApps]);
  BuildProcsPage(g_pages[kPageProcs]);
  BuildLogPage(g_pages[kPageLog]);
  SetWindowPos(g_tab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);

  // Tamanho da janela = aba + margem.
  RECT client{0, 0, tabRect.right + S(10), tabRect.bottom + S(10)};
  DWORD style = (DWORD)GetWindowLongPtrW(h, GWL_STYLE);
  AdjustWindowRectEx(&client, style, FALSE, 0);
  int w = client.right - client.left, hh = client.bottom - client.top;
  RECT work;
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  SetWindowPos(h, nullptr, work.left + ((work.right - work.left) - w) / 2,
               work.top + ((work.bottom - work.top) - hh) / 2, w, hh, SWP_NOZORDER);

  ShowPage(kPageConnect);
  RefreshStatus();
  FillUsers();
  FillApps();
  FillProcs();
  SetTimer(h, kTimerId, 3000, nullptr);

  json j;
  if (LoadCfg(&j)) SendMessageW(c.autoUpdate, BM_SETCHECK, j.value("auto_update", false) ? BST_CHECKED : BST_UNCHECKED, 0);
  CheckUpdateAsync(false);  // olha em silêncio se há versão nova
}

LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_CREATE:
      g_main = h;
      CreateUi(h);
      return 0;
    case WM_COMMAND:
      OnCommand(LOWORD(wp));
      return 0;
    case WM_NOTIFY: {
      auto* nm = reinterpret_cast<NMHDR*>(lp);
      if (nm->hwndFrom == g_tab && nm->code == TCN_SELCHANGE) ShowPage(TabCtrl_GetCurSel(g_tab));
      if (nm->hwndFrom == c.apps && nm->code == NM_DBLCLK) EditApp();
      if (nm->hwndFrom == c.users && nm->code == NM_DBLCLK) SaveSecretDialog(false);
      return 0;
    }
    case WM_CTLCOLORSTATIC: {
      HDC dc = (HDC)wp;
      HWND ctl = (HWND)lp;
      SetBkColor(dc, GetSysColor(COLOR_WINDOW));
      if (ctl == c.svcStatus) {
        SetTextColor(dc, g_svcLook == SvcLook::kGood ? RGB(20, 130, 60)
                         : g_svcLook == SvcLook::kWarn ? RGB(170, 110, 0)
                                                       : RGB(190, 30, 30));
      } else if (ctl == c.netWarn || (ctl == c.usersNote && g_usersWarn)) {
        SetTextColor(dc, RGB(190, 30, 30));
      }
      return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    case WM_TIMER:
      RefreshStatus();
      return 0;
    case WM_APP_TASKDONE: {
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lp));
      g_busy = false;
      RefreshStatus();
      Ask(h, *text, wp ? MB_ICONINFORMATION : MB_ICONERROR);
      return 0;
    }
    case WM_APP_UPDATECHECK: {
      std::unique_ptr<UpdateInfo> info(reinterpret_cast<UpdateInfo*>(lp));
      g_updating = false;
      g_update = *info;
      ShowUpdateState();
      if (wp) {
        if (!info->ok) Ask(h, "Não consegui buscar atualizações: " + info->error, MB_ICONWARNING);
        else if (!info->available) Ask(h, std::string("Você já tem a versão mais nova (") + RC_VERSION + ").", MB_ICONINFORMATION);
        else InstallUpdateAsync();
      }
      return 0;
    }
    case WM_APP_UPDATED: {
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lp));
      g_updating = false;
      if (!wp) {
        ShowUpdateState();
        Ask(h, "Não consegui atualizar: " + *text, MB_ICONERROR);
        return 0;
      }
      Ask(h, "Atualizado para a versão " + g_update.latest + ". A janela vai abrir de novo.", MB_ICONINFORMATION);
      // Abre a versão nova e fecha esta.
      if (g_mutex) {
        CloseHandle(g_mutex);
        g_mutex = nullptr;
      }
      std::wstring exe = W(*text);
      STARTUPINFOW si{};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi{};
      std::wstring cmd = L"\"" + exe + L"\"";
      if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
      }
      DestroyWindow(h);
      return 0;
    }
    case WM_DESTROY:
      KillTimer(h, kTimerId);
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

void RegisterClasses() {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.hInstance = g_inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(1));
  if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);

  wc.lpfnWndProc = MainProc;
  wc.lpszClassName = kMainClass;
  wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
  RegisterClassExW(&wc);

  wc.lpfnWndProc = PanelProc;
  wc.lpszClassName = kPanelClass;
  wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
  wc.hIcon = nullptr;
  RegisterClassExW(&wc);

  wc.lpfnWndProc = QrProc;
  wc.lpszClassName = kQrClass;
  wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
  RegisterClassExW(&wc);

  wc.lpfnWndProc = DialogProc;
  wc.lpszClassName = kDialogClass;
  wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
  RegisterClassExW(&wc);
}

}  // namespace

int RunGui() {
  g_inst = GetModuleHandleW(nullptr);

  // Configurar o serviço exige administrador: pede uma vez pelo UAC.
  if (!IsElevated()) {
    std::wstring self = SelfPath();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = self.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
      if (GetLastError() == ERROR_CANCELLED) {
        MessageBoxW(nullptr, L"O Remote Control precisa de permissão de administrador para configurar o serviço.",
                    L"Remote Control", MB_ICONINFORMATION);
      }
      return 1;
    }
    return 0;
  }

  // Uma janela só: se já estiver aberta, traz para a frente.
  g_mutex = CreateMutexW(nullptr, TRUE, L"Local\\RemoteControlGui");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND other = FindWindowW(kMainClass, nullptr);
    if (other) {
      ShowWindow(other, SW_RESTORE);
      SetForegroundWindow(other);
    }
    return 0;
  }

  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
  InitCommonControlsEx(&icc);
  RegisterClasses();

  HWND h = CreateWindowExW(WS_EX_CONTROLPARENT, kMainClass, L"Remote Control",
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT,
                           640, 600, nullptr, nullptr, g_inst, nullptr);
  if (!h) return 1;
  ShowWindow(h, SW_SHOWNORMAL);
  UpdateWindow(h);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(h, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  CoUninitialize();
  if (g_mutex) CloseHandle(g_mutex);
  return 0;
}

}  // namespace rc
