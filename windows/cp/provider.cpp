// RemoteControlCP.dll: "credential provider" do Remote Control.
//
// O Windows carrega este módulo na tela de login/bloqueio (LogonUI.exe, como SYSTEM).
// Ele fica invisível: só mostra um item quando o serviço manda um pedido de login pelo
// canal (named pipe) que apenas SYSTEM abre. Nesse momento ele entrega usuário e senha
// ao Windows e pede login automático. Assim dá para escolher QUAL usuário entra.
//
// Regra de ouro: nada aqui pode travar ou derrubar a tela de login. Toda função pega
// exceções, nunca espera muito e, sem pedido pendente, devolve zero itens.

#include <windows.h>
#include <credentialprovider.h>
#include <ntsecapi.h>
#include <wincred.h>

#include <new>
#include <string>

#include "../src/cp_shared.h"
#include "../third_party/json.hpp"

using json = nlohmann::json;

namespace {

HINSTANCE g_inst = nullptr;

// IIDs das interfaces (aqui para não depender de qual biblioteca do SDK as define).
const IID kIidProvider = {0xd27c3481, 0x5a1c, 0x45b2, {0x8a, 0xaa, 0xc2, 0x0e, 0xbb, 0xe8, 0x22, 0x9e}};
const IID kIidCredential = {0x63913a93, 0x40c1, 0x481a, {0x81, 0x8d, 0x40, 0x72, 0xff, 0x8c, 0x70, 0xcc}};
const IID kIidCredential2 = {0xfd672c54, 0x40ea, 0x4d6e, {0x9b, 0x49, 0xcf, 0xb1, 0xa7, 0x50, 0x7b, 0xd7}};
const IID kIidSetUserArray = {0x095c1484, 0x1c0c, 0x4388, {0x9c, 0x6d, 0x50, 0x0e, 0x61, 0xbf, 0x84, 0xbd}};
LONG g_dllRefs = 0;

const ULONGLONG kPendingTtlMs = 60000;  // pedido não usado expira em 1 minuto

std::wstring Wide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

void Wipe(std::wstring& s) {
  if (!s.empty()) SecureZeroMemory(s.data(), s.size() * sizeof(wchar_t));
  s.clear();
}

void Wipe(std::string& s) {
  if (!s.empty()) SecureZeroMemory(s.data(), s.size());
  s.clear();
}

HRESULT DupString(const std::wstring& s, LPWSTR* out) {
  if (!out) return E_POINTER;
  size_t bytes = (s.size() + 1) * sizeof(wchar_t);
  *out = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
  if (!*out) return E_OUTOFMEMORY;
  memcpy(*out, s.c_str(), bytes);
  return S_OK;
}

// ---------- campos do item ----------

enum FieldId { kFieldTitle = 0, kFieldStatus = 1, kFieldCount = 2 };

const CREDENTIAL_PROVIDER_FIELD_TYPE kFieldTypes[kFieldCount] = {CPFT_LARGE_TEXT, CPFT_SMALL_TEXT};
const wchar_t* const kFieldLabels[kFieldCount] = {L"Remote Control", L"Entrando pelo celular…"};

// ---------- pedido pendente ----------

struct Pending {
  bool has = false;
  uint64_t id = 0;
  std::wstring sid, display, user, domain, password;
  ULONGLONG at = 0;

  void Clear() {
    has = false;
    id = 0;
    Wipe(sid);
    Wipe(display);
    Wipe(user);
    Wipe(domain);
    Wipe(password);
  }
};

class Provider;

// ---------- credencial (o "item" na tela) ----------

class Credential final : public ICredentialProviderCredential2 {
 public:
  Credential(Provider* provider, CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, const Pending& p);
  ~Credential();

  // IUnknown
  IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
  IFACEMETHODIMP_(ULONG) Release() override {
    LONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
  }
  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == kIidCredential ||
        riid == kIidCredential2) {
      *ppv = static_cast<ICredentialProviderCredential2*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  // ICredentialProviderCredential
  IFACEMETHODIMP Advise(ICredentialProviderCredentialEvents*) override { return S_OK; }
  IFACEMETHODIMP UnAdvise() override { return S_OK; }
  IFACEMETHODIMP SetSelected(BOOL* autoLogon) override {
    if (autoLogon) *autoLogon = TRUE;  // se alguém clicar no item, entra na hora
    return S_OK;
  }
  IFACEMETHODIMP SetDeselected() override { return S_OK; }
  IFACEMETHODIMP GetFieldState(DWORD field, CREDENTIAL_PROVIDER_FIELD_STATE* state,
                               CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* istate) override {
    if (field >= kFieldCount || !state || !istate) return E_INVALIDARG;
    *state = CPFS_DISPLAY_IN_BOTH;
    *istate = CPFIS_NONE;
    return S_OK;
  }
  IFACEMETHODIMP GetStringValue(DWORD field, LPWSTR* out) override {
    if (field >= kFieldCount) return E_INVALIDARG;
    try {
      if (field == kFieldStatus) return DupString(L"Entrando como " + (display_.empty() ? user_ : display_) + L" pelo celular…", out);
      return DupString(kFieldLabels[field], out);
    } catch (...) {
      return E_FAIL;
    }
  }
  IFACEMETHODIMP GetBitmapValue(DWORD, HBITMAP*) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetCheckboxValue(DWORD, BOOL*, LPWSTR*) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetSubmitButtonValue(DWORD, DWORD*) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetComboBoxValueCount(DWORD, DWORD*, DWORD*) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetComboBoxValueAt(DWORD, DWORD, LPWSTR*) override { return E_NOTIMPL; }
  IFACEMETHODIMP SetStringValue(DWORD, LPCWSTR) override { return E_NOTIMPL; }
  IFACEMETHODIMP SetCheckboxValue(DWORD, BOOL) override { return E_NOTIMPL; }
  IFACEMETHODIMP SetComboBoxSelectedValue(DWORD, DWORD) override { return E_NOTIMPL; }
  IFACEMETHODIMP CommandLinkClicked(DWORD) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetSerialization(CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* response,
                                  CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* serialization,
                                  LPWSTR* statusText, CREDENTIAL_PROVIDER_STATUS_ICON* statusIcon) override;
  IFACEMETHODIMP ReportResult(NTSTATUS status, NTSTATUS substatus, LPWSTR* statusText,
                              CREDENTIAL_PROVIDER_STATUS_ICON* statusIcon) override;

  // ICredentialProviderCredential2
  IFACEMETHODIMP GetUserSid(LPWSTR* sid) override {
    if (!sid) return E_POINTER;
    *sid = nullptr;
    if (sid_.empty()) return S_FALSE;  // vai para "Outro usuário"
    try {
      return DupString(sid_, sid);
    } catch (...) {
      return E_FAIL;
    }
  }

 private:
  LONG refs_ = 1;
  Provider* provider_;
  CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus_;
  uint64_t id_;
  std::wstring sid_, display_, user_, domain_, password_;
};

// ---------- provider ----------

class Provider final : public ICredentialProvider, public ICredentialProviderSetUserArray {
 public:
  Provider() {
    InterlockedIncrement(&g_dllRefs);
    InitializeCriticalSection(&cs_);
    InitializeCriticalSection(&pipeCs_);
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  }

  // IUnknown
  IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
  IFACEMETHODIMP_(ULONG) Release() override {
    LONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
  }
  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == kIidProvider) {
      *ppv = static_cast<ICredentialProvider*>(this);
    } else if (riid == kIidSetUserArray) {
      *ppv = static_cast<ICredentialProviderSetUserArray*>(this);
    } else {
      *ppv = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }

  // ICredentialProviderSetUserArray: não precisamos da lista, o SID vem do serviço.
  IFACEMETHODIMP SetUserArray(ICredentialProviderUserArray*) override { return S_OK; }

  // ICredentialProvider
  IFACEMETHODIMP SetUsageScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, DWORD) override {
    if (cpus == CPUS_LOGON || cpus == CPUS_UNLOCK_WORKSTATION) {
      cpus_ = cpus;
      return S_OK;
    }
    return E_NOTIMPL;  // troca de senha, CredUI etc.: não participamos
  }
  IFACEMETHODIMP SetSerialization(const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*) override {
    return E_NOTIMPL;
  }
  IFACEMETHODIMP Advise(ICredentialProviderEvents* events, UINT_PTR context) override {
    EnterCriticalSection(&cs_);
    if (events_) events_->Release();
    events_ = events;
    if (events_) events_->AddRef();
    context_ = context;
    LeaveCriticalSection(&cs_);
    StartThread();
    return S_OK;
  }
  IFACEMETHODIMP UnAdvise() override {
    StopThread();
    EnterCriticalSection(&cs_);
    if (events_) events_->Release();
    events_ = nullptr;
    context_ = 0;
    LeaveCriticalSection(&cs_);
    return S_OK;
  }
  IFACEMETHODIMP GetFieldDescriptorCount(DWORD* count) override {
    if (!count) return E_POINTER;
    *count = kFieldCount;
    return S_OK;
  }
  IFACEMETHODIMP GetFieldDescriptorAt(DWORD index, CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (index >= kFieldCount) return E_INVALIDARG;
    auto* d = static_cast<CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR*>(CoTaskMemAlloc(sizeof(CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR)));
    if (!d) return E_OUTOFMEMORY;
    ZeroMemory(d, sizeof(*d));
    d->dwFieldID = index;
    d->cpft = kFieldTypes[index];
    HRESULT hr = DupString(kFieldLabels[index], &d->pszLabel);
    if (FAILED(hr)) {
      CoTaskMemFree(d);
      return hr;
    }
    *out = d;
    return S_OK;
  }
  IFACEMETHODIMP GetCredentialCount(DWORD* count, DWORD* def, BOOL* autoLogon) override {
    if (!count || !def || !autoLogon) return E_POINTER;
    EnterCriticalSection(&cs_);
    ExpireLocked();
    bool has = pending_.has;
    LeaveCriticalSection(&cs_);
    *count = has ? 1 : 0;
    *def = has ? 0 : CREDENTIAL_PROVIDER_NO_DEFAULT;
    *autoLogon = has ? TRUE : FALSE;
    return S_OK;
  }
  IFACEMETHODIMP GetCredentialAt(DWORD index, ICredentialProviderCredential** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    EnterCriticalSection(&cs_);
    HRESULT hr = E_INVALIDARG;
    if (index == 0 && pending_.has) {
      Credential* c = new (std::nothrow) Credential(this, cpus_, pending_);
      if (c) {
        *out = c;
        hr = S_OK;
      } else {
        hr = E_OUTOFMEMORY;
      }
    }
    LeaveCriticalSection(&cs_);
    return hr;
  }

  // Chamados pela credencial.
  void OnSubmitted(uint64_t id) {
    EnterCriticalSection(&cs_);
    if (pending_.has && pending_.id == id) pending_.Clear();
    LeaveCriticalSection(&cs_);
    Send({{"type", "submitted"}, {"id", id}});
  }
  void OnResult(uint64_t id, NTSTATUS status, NTSTATUS substatus) {
    Send({{"type", "result"}, {"id", id}, {"status", (long long)status}, {"substatus", (long long)substatus}});
    if (status != 0) NotifyChanged();  // tira o item da tela
  }

 private:
  ~Provider() {
    // A thread segura uma referência: se chegamos aqui, ela já terminou (ou nunca existiu).
    if (thread_) CloseHandle(thread_);
    thread_ = nullptr;
    EnterCriticalSection(&cs_);
    pending_.Clear();
    if (events_) events_->Release();
    events_ = nullptr;
    LeaveCriticalSection(&cs_);
    if (stop_) CloseHandle(stop_);
    DeleteCriticalSection(&pipeCs_);
    DeleteCriticalSection(&cs_);
    InterlockedDecrement(&g_dllRefs);
  }

  void ExpireLocked() {
    if (pending_.has && GetTickCount64() - pending_.at > kPendingTtlMs) pending_.Clear();
  }

  void NotifyChanged() {
    EnterCriticalSection(&cs_);
    ICredentialProviderEvents* ev = events_;
    UINT_PTR ctx = context_;
    if (ev) ev->AddRef();
    LeaveCriticalSection(&cs_);
    if (ev) {
      ev->CredentialsChanged(ctx);
      ev->Release();
    }
  }

  void StartThread() {
    if (thread_) return;
    ResetEvent(stop_);
    AddRef();  // a thread segura uma referência
    thread_ = CreateThread(nullptr, 0, &Provider::ThreadMain, this, 0, nullptr);
    if (!thread_) Release();
  }

  void StopThread() {
    if (!thread_) return;
    SetEvent(stop_);
    WaitForSingleObject(thread_, 5000);
    CloseHandle(thread_);
    thread_ = nullptr;
  }

  static DWORD WINAPI ThreadMain(LPVOID p) {
    auto* self = static_cast<Provider*>(p);
    try {
      self->Run();
    } catch (...) {
    }
    self->ClosePipe();
    self->Release();
    return 0;
  }

  void ClosePipe() {
    EnterCriticalSection(&pipeCs_);
    if (pipe_ != INVALID_HANDLE_VALUE) CloseHandle(pipe_);
    pipe_ = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&pipeCs_);
  }

  // Escreve uma mensagem (pipe assíncrono; espera no máximo 2 s).
  void Send(const json& msg) {
    std::string data;
    try {
      data = msg.dump();
    } catch (...) {
      return;
    }
    EnterCriticalSection(&pipeCs_);
    if (pipe_ != INVALID_HANDLE_VALUE) {
      OVERLAPPED ov{};
      ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      if (ov.hEvent) {
        DWORD written = 0;
        if (!WriteFile(pipe_, data.data(), (DWORD)data.size(), &written, &ov) &&
            GetLastError() == ERROR_IO_PENDING) {
          if (WaitForSingleObject(ov.hEvent, 2000) != WAIT_OBJECT_0) CancelIoEx(pipe_, &ov);
          GetOverlappedResult(pipe_, &ov, &written, TRUE);
        }
        CloseHandle(ov.hEvent);
      }
    }
    LeaveCriticalSection(&pipeCs_);
  }

  void Handle(const std::string& raw) {
    json m = json::parse(raw, nullptr, false);
    if (!m.is_object()) return;
    std::string type = m.value("type", std::string());
    if (type == "logon") {
      std::string pw = m.value("password", std::string());
      EnterCriticalSection(&cs_);
      pending_.Clear();
      pending_.has = true;
      pending_.id = m.value("id", (uint64_t)0);
      pending_.sid = Wide(m.value("sid", std::string()));
      pending_.display = Wide(m.value("display", std::string()));
      pending_.user = Wide(m.value("user", std::string()));
      pending_.domain = Wide(m.value("domain", std::string()));
      pending_.password = Wide(pw);
      pending_.at = GetTickCount64();
      if (pending_.user.empty()) pending_.Clear();
      LeaveCriticalSection(&cs_);
      Wipe(pw);
      m.clear();
      NotifyChanged();
    } else if (type == "cancel") {
      EnterCriticalSection(&cs_);
      bool had = pending_.has;
      pending_.Clear();
      LeaveCriticalSection(&cs_);
      if (had) NotifyChanged();
    }
  }

  void Run() {
    std::string buf(64 * 1024, '\0');
    while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
      HANDLE h = CreateFileW(rc::kCpPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OVERLAPPED, nullptr);
      if (h == INVALID_HANDLE_VALUE) {
        // Serviço ainda não subiu (ou está atualizando): tenta de novo daqui a pouco.
        if (WaitForSingleObject(stop_, 2000) == WAIT_OBJECT_0) break;
        continue;
      }
      DWORD mode = PIPE_READMODE_MESSAGE;
      SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
      EnterCriticalSection(&pipeCs_);
      pipe_ = h;
      LeaveCriticalSection(&pipeCs_);
      Send({{"type", "hello"}, {"scenario", cpus_ == CPUS_UNLOCK_WORKSTATION ? "unlock" : "logon"}});

      HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      std::string message;
      bool alive = ev != nullptr;
      while (alive) {
        OVERLAPPED ov{};
        ov.hEvent = ev;
        ResetEvent(ev);
        DWORD got = 0;
        BOOL ok = ReadFile(h, buf.data(), (DWORD)buf.size(), &got, &ov);
        DWORD err = ok ? 0 : GetLastError();
        if (!ok && err == ERROR_IO_PENDING) {
          HANDLE waits[2] = {stop_, ev};
          for (;;) {
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, 5000);
            if (w == WAIT_OBJECT_0 + 1) break;
            if (w == WAIT_TIMEOUT) {
              // Aproveita para expirar pedidos esquecidos.
              EnterCriticalSection(&cs_);
              bool had = pending_.has;
              ExpireLocked();
              bool expired = had && !pending_.has;
              LeaveCriticalSection(&cs_);
              if (expired) NotifyChanged();
              continue;
            }
            CancelIoEx(h, &ov);
            GetOverlappedResult(h, &ov, &got, TRUE);
            alive = false;
            break;
          }
          if (!alive) break;
          ok = GetOverlappedResult(h, &ov, &got, FALSE);
          err = ok ? 0 : GetLastError();
        }
        if (ok || err == ERROR_MORE_DATA) {
          message.append(buf.data(), got);
          if (ok) {
            Handle(message);
            Wipe(message);
          }
          continue;
        }
        alive = false;  // serviço fechou o canal
      }
      Wipe(message);
      SecureZeroMemory(buf.data(), buf.size());
      if (ev) CloseHandle(ev);
      ClosePipe();
      if (WaitForSingleObject(stop_, 1000) == WAIT_OBJECT_0) break;
    }
  }

  LONG refs_ = 1;
  CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus_ = CPUS_LOGON;
  CRITICAL_SECTION cs_;      // pending_, events_
  CRITICAL_SECTION pipeCs_;  // pipe_
  ICredentialProviderEvents* events_ = nullptr;
  UINT_PTR context_ = 0;
  Pending pending_;
  HANDLE thread_ = nullptr;
  HANDLE stop_ = nullptr;
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
};

Credential::Credential(Provider* provider, CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, const Pending& p)
    : provider_(provider), cpus_(cpus), id_(p.id), sid_(p.sid), display_(p.display), user_(p.user), domain_(p.domain),
      password_(p.password) {
  provider_->AddRef();
  InterlockedIncrement(&g_dllRefs);
}

Credential::~Credential() {
  Wipe(sid_);
  Wipe(display_);
  Wipe(user_);
  Wipe(domain_);
  Wipe(password_);
  provider_->Release();
  InterlockedDecrement(&g_dllRefs);
}

// Monta o pacote KERB_INTERACTIVE_UNLOCK_LOGON com os textos logo depois da estrutura
// (os ponteiros viram deslocamentos, como o Windows espera).
HRESULT PackLogon(CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus, const std::wstring& domain, const std::wstring& user,
                  const std::wstring& password, BYTE** out, ULONG* outSize) {
  const std::wstring* parts[3] = {&domain, &user, &password};
  size_t total = sizeof(KERB_INTERACTIVE_UNLOCK_LOGON);
  for (auto* s : parts) total += s->size() * sizeof(wchar_t);
  if (total > 0xFFFF * 3) return E_INVALIDARG;
  BYTE* buf = static_cast<BYTE*>(CoTaskMemAlloc(total));
  if (!buf) return E_OUTOFMEMORY;
  ZeroMemory(buf, total);
  auto* kiul = reinterpret_cast<KERB_INTERACTIVE_UNLOCK_LOGON*>(buf);
  KERB_INTERACTIVE_LOGON* kil = &kiul->Logon;
  kil->MessageType = cpus == CPUS_UNLOCK_WORKSTATION ? KerbWorkstationUnlockLogon : KerbInteractiveLogon;
  UNICODE_STRING* targets[3] = {&kil->LogonDomainName, &kil->UserName, &kil->Password};
  size_t offset = sizeof(KERB_INTERACTIVE_UNLOCK_LOGON);
  for (int i = 0; i < 3; ++i) {
    USHORT bytes = (USHORT)(parts[i]->size() * sizeof(wchar_t));
    memcpy(buf + offset, parts[i]->data(), bytes);
    targets[i]->Length = bytes;
    targets[i]->MaximumLength = bytes;
    targets[i]->Buffer = reinterpret_cast<PWSTR>(offset);
    offset += bytes;
  }
  *out = buf;
  *outSize = (ULONG)total;
  return S_OK;
}

HRESULT NegotiatePackage(ULONG* package) {
  HANDLE lsa = nullptr;
  if (LsaConnectUntrusted(&lsa) != 0) return E_FAIL;
  char name[] = "Negotiate";
  LSA_STRING ls;
  ls.Buffer = name;
  ls.Length = (USHORT)strlen(name);
  ls.MaximumLength = ls.Length + 1;
  NTSTATUS st = LsaLookupAuthenticationPackage(lsa, &ls, package);
  LsaDeregisterLogonProcess(lsa);
  return st == 0 ? S_OK : E_FAIL;
}

// Cifra a senha para o processo de login (como o provider de senha do Windows faz).
std::wstring ProtectPassword(const std::wstring& pw) {
  // Carregadas na hora: se faltarem, a senha segue sem essa camada extra (o Windows aceita).
  using IsProtectedFn = BOOL(WINAPI*)(LPWSTR, CRED_PROTECTION_TYPE*);
  using ProtectFn = BOOL(WINAPI*)(BOOL, LPWSTR, DWORD, LPWSTR, DWORD*, CRED_PROTECTION_TYPE*);
  HMODULE adv = GetModuleHandleW(L"advapi32.dll");
  auto isProtected = adv ? reinterpret_cast<IsProtectedFn>(GetProcAddress(adv, "CredIsProtectedW")) : nullptr;
  auto protect = adv ? reinterpret_cast<ProtectFn>(GetProcAddress(adv, "CredProtectW")) : nullptr;
  std::wstring copy = pw;
  if (pw.empty() || !isProtected || !protect) return copy;
  CRED_PROTECTION_TYPE type;
  if (isProtected(copy.data(), &type) && type != CredUnprotected) return copy;
  DWORD needed = 0;
  protect(FALSE, copy.data(), (DWORD)copy.size() + 1, nullptr, &needed, nullptr);
  if (needed == 0) return copy;
  std::wstring out(needed, L'\0');
  if (!protect(FALSE, copy.data(), (DWORD)copy.size() + 1, out.data(), &needed, nullptr)) {
    Wipe(out);
    return copy;
  }
  Wipe(copy);
  out.resize(needed > 0 ? needed - 1 : 0);  // tira o \0 final
  return out;
}

IFACEMETHODIMP Credential::GetSerialization(CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* response,
                                            CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* serialization,
                                            LPWSTR* statusText, CREDENTIAL_PROVIDER_STATUS_ICON* statusIcon) {
  if (!response || !serialization) return E_POINTER;
  if (statusText) *statusText = nullptr;
  if (statusIcon) *statusIcon = CPSI_NONE;
  *response = CPGSR_NO_CREDENTIAL_NOT_FINISHED;
  try {
    std::wstring pw = ProtectPassword(password_);
    BYTE* blob = nullptr;
    ULONG size = 0;
    HRESULT hr = PackLogon(cpus_, domain_, user_, pw, &blob, &size);
    Wipe(pw);
    if (FAILED(hr)) return hr;
    ULONG package = 0;
    hr = NegotiatePackage(&package);
    if (FAILED(hr)) {
      SecureZeroMemory(blob, size);
      CoTaskMemFree(blob);
      return hr;
    }
    serialization->ulAuthenticationPackage = package;
    serialization->clsidCredentialProvider = rc::kCpClsid;
    serialization->rgbSerialization = blob;
    serialization->cbSerialization = size;
    *response = CPGSR_RETURN_CREDENTIAL_FINISHED;
    provider_->OnSubmitted(id_);
    return S_OK;
  } catch (...) {
    return E_FAIL;
  }
}

IFACEMETHODIMP Credential::ReportResult(NTSTATUS status, NTSTATUS substatus, LPWSTR* statusText,
                                        CREDENTIAL_PROVIDER_STATUS_ICON* statusIcon) {
  if (statusText) *statusText = nullptr;
  if (statusIcon) *statusIcon = CPSI_NONE;
  try {
    provider_->OnResult(id_, status, substatus);
  } catch (...) {
  }
  return S_OK;
}

// ---------- fábrica COM ----------

class Factory final : public IClassFactory {
 public:
  IFACEMETHODIMP_(ULONG) AddRef() override { return 2; }
  IFACEMETHODIMP_(ULONG) Release() override { return 1; }
  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IClassFactory) {
      *ppv = static_cast<IClassFactory*>(this);
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (outer) return CLASS_E_NOAGGREGATION;
    Provider* p = new (std::nothrow) Provider();
    if (!p) return E_OUTOFMEMORY;
    HRESULT hr = p->QueryInterface(riid, ppv);
    p->Release();
    return hr;
  }
  IFACEMETHODIMP LockServer(BOOL lock) override {
    if (lock) InterlockedIncrement(&g_dllRefs);
    else InterlockedDecrement(&g_dllRefs);
    return S_OK;
  }
};

Factory g_factory;

}  // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_inst = inst;
    DisableThreadLibraryCalls(inst);
  }
  return TRUE;
}

extern "C" HRESULT __stdcall DllCanUnloadNow() { return g_dllRefs > 0 ? S_FALSE : S_OK; }

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (clsid != rc::kCpClsid) return CLASS_E_CLASSNOTAVAILABLE;
  return g_factory.QueryInterface(riid, ppv);
}
