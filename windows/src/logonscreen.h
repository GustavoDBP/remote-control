#pragma once
#include <string>
#include <vector>

namespace rc {

// Lê e mexe na tela de bloqueio pelo UI Automation (o mesmo que leitores de tela usam).
// Roda dentro do auxiliar, como SYSTEM, no desktop Winlogon.
class LogonScreen {
 public:
  LogonScreen();
  ~LogonScreen();
  bool ok() const { return uia_ != nullptr; }

  enum class UserPick { kAlready, kSelected, kNotFound };
  // Clica no usuário (nomes aceitos: nome bonito e nome da conta).
  UserPick SelectUser(const std::vector<std::string>& names);

  // Deixa a caixa do PIN na tela e com foco. Se a tela estiver pedindo digital, rosto ou senha,
  // abre "Opções de entrada" e escolhe PIN. Devolve false se não achar a caixa.
  bool FocusPinBox();

  // Grava o que a tela mostra (tipos e nomes dos elementos) para achar problemas.
  void Dump(const std::wstring& path);

 private:
  struct Elem;
  std::vector<Elem> Snapshot();
  bool Activate(const Elem& e);
  void Release(std::vector<Elem>& list);

  void* uia_ = nullptr;  // IUIAutomation*
  bool comInit_ = false;
};

}  // namespace rc
