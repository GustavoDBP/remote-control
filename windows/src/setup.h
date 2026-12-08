#pragma once
#include <string>
#include <vector>

namespace rc {

// Tudo que a janela e a linha de comando fazem para instalar e configurar.

bool IsElevated();
std::wstring InstallDir();    // C:\Program Files\RemoteControl
std::wstring InstalledExe();  // ...\RemoteControl.exe

// Copia o programa, cria o serviço, libera o firewall, cria atalho no menu Iniciar e inicia.
bool InstallAll(std::string* error);
bool UninstallAll(std::string* error);
bool IsServiceInstalled();

// Remove o módulo da tela de login que as versões 1.2.8 e 1.2.9 instalavam.
void RemoveLegacyLogonModule();

// Libera no firewall a porta da API e a do streaming (API + 1). O serviço chama ao iniciar.
void RefreshFirewall();

bool RegenerateKey(std::string* error);

// Texto do QR code que o app do celular lê.
std::string PairingUri();
std::vector<std::string> LocalAddresses();

// Redes conectadas marcadas como "Pública" (o firewall bloqueia o celular nelas).
std::vector<std::string> PublicNetworks();
bool MakeNetworksPrivate(std::string* error);

struct StartApp {
  std::string name;
  std::string target;   // "shell:AppsFolder\..." (abre qualquer app do menu Iniciar)
  std::string process;  // nome do .exe, se der para descobrir
};
std::vector<StartApp> ListStartMenuApps();

}  // namespace rc
