# Remote Control

Controle o PC com Windows pelo celular Android: fazer login (digita o seu PIN), bloquear, desligar, reiniciar, suspender, abrir e fechar programas, ver quem está logado e acompanhar processos.

Duas partes:

| Parte | Pasta | O que é |
|---|---|---|
| Serviço do Windows | `windows/` | C++17, sem interface. Roda como serviço do Windows e inicia junto com o sistema. |
| App Android | `android/` | Kotlin + Jetpack Compose. Fala com o serviço pela rede. |

## Como funciona

```
Celular ──HTTP + assinatura HMAC──► rcservice.exe (serviço, conta SYSTEM)
                                        ├─ "fazer login": abre um auxiliar na tela de bloqueio e digita o PIN
                                        ├─ "bloquear":    abre um auxiliar como você e chama LockWorkStation
                                        ├─ "abre o claude": abre o programa como você (sem admin)
                                        └─ desligar, reiniciar, suspender, status, processos, eventos
```

**Por que serviço?** Só um serviço roda antes do login e consegue mexer na tela de bloqueio. O serviço roda como SYSTEM, abre um processo auxiliar na sessão da tela (desktop `Winlogon`) e envia as teclas do PIN com `SendInput`. É a mesma técnica que programas de acesso remoto usam.

**Segurança**
- O PIN fica no PC, cifrado com DPAPI, numa pasta que só administradores leem (`C:\ProgramData\RemoteControl`). O celular nunca envia o PIN.
- Cada pedido do celular vai assinado com HMAC-SHA256 usando a chave de pareamento. A chave não trafega. Pedidos repetidos e com horário errado são recusados. 10 assinaturas erradas em 1 minuto bloqueiam o IP por 5 minutos.
- O auxiliar só digita se a tela de bloqueio estiver na frente. O PIN nunca cai num programa aberto.
- O tráfego não é cifrado (HTTP). Quem estiver na sua rede vê a lista de processos, mas não consegue mandar comandos. Para usar fora de casa, use [Tailscale](https://tailscale.com) em vez de abrir porta no roteador.

## Instalar no PC

1. Baixe o `rcservice.exe` (veja [Compilar](#compilar)).
2. Abra o **Terminal como administrador** na pasta do arquivo e rode:

   ```bash
   .\rcservice.exe install
   ```

   Isso copia o programa para `C:\Program Files\RemoteControl`, cria o serviço (início automático), libera a porta 8765 no firewall (redes Privada e Domínio) e mostra o **endereço**, a **porta** e a **chave**.
3. Salve o seu PIN do Windows:

   ```bash
   & "C:\Program Files\RemoteControl\rcservice.exe" set-pin
   ```

4. Se a rede do PC estiver como **Pública**, mude para **Privada** (Configurações › Rede › propriedades da rede). Senão o firewall bloqueia o celular.

Outros comandos (como administrador):

| Comando | Faz |
|---|---|
| `rcservice show-key` | Mostra endereço, porta, chave e se o PIN está salvo |
| `rcservice new-key` | Gera chave nova (o celular antigo para de funcionar) |
| `rcservice uninstall` | Remove o serviço e a regra do firewall |
| `rcservice run` | Roda no terminal para testes (Ctrl+C sai). Desbloquear não funciona nesse modo. |
| `rcservice parse "abre o claude"` | Mostra como uma frase seria entendida, sem executar |

Log: `C:\ProgramData\RemoteControl\service.log`.

## Configurar apps e processos

Edite `C:\ProgramData\RemoteControl\config.json` (como administrador). O serviço relê o arquivo sozinho.

```json
{
  "port": 8765,
  "shutdown_delay_seconds": 5,
  "unlock": { "wake_delay_ms": 1500, "key_delay_ms": 50, "press_enter": "auto", "wake_key": "space" },
  "apps": [
    {
      "id": "claude",
      "name": "Claude",
      "aliases": ["claude", "cloud"],
      "path": "%LOCALAPPDATA%\\AnthropicClaude\\claude.exe",
      "process": "claude.exe"
    },
    {
      "id": "spotify",
      "name": "Spotify",
      "aliases": ["spotify", "musica"],
      "path": "shell:AppsFolder\\<AppID que o Get-StartApps mostrar>",
      "shell": true,
      "process": "Spotify.exe"
    }
  ],
  "tracked_processes": [
    { "name": "Claude", "exe": "claude.exe" },
    { "name": "Chrome", "exe": "chrome.exe" }
  ]
}
```

- `path` aceita variáveis do seu usuário (`%LOCALAPPDATA%`, `%USERPROFILE%`...).
- `aliases` são as palavras que você fala ou digita ("abre o **cloud**").
- `process` é o nome do `.exe`. Serve para mostrar se está aberto e para "fecha o claude".
- **App da Microsoft Store ou qualquer app do menu Iniciar:** no PowerShell rode `Get-StartApps claude`, copie o `AppID` e use `"path": "shell:AppsFolder\\<AppID>"` com `"shell": true`.
- Se o Claude não abrir pelo caminho padrão, use o `AppID` do `Get-StartApps claude` do mesmo jeito.
- `tracked_processes` aparecem no app com memória, CPU e há quanto tempo estão abertos. Quando um deles abre ou fecha, vira um evento.

### Ajustes do desbloqueio

| Opção | Padrão | Para que serve |
|---|---|---|
| `wake_delay_ms` | 1500 | Espera depois de acordar a tela, antes de digitar. Aumente se o PC for lento para mostrar a caixa do PIN. |
| `key_delay_ms` | 50 | Pausa entre as teclas. |
| `press_enter` | `auto` | `auto` aperta Enter só se o PIN não entrar sozinho. `never` nunca aperta. |
| `wake_key` | `space` | Tecla que tira a imagem da tela de bloqueio: `space`, `ctrl`, `enter`, `esc` ou `none`. |

O desbloqueio usa o **PIN do Windows Hello**. Se a tela pedir senha em vez de PIN, salve a senha com `set-pin` e use `"press_enter": "auto"`.

## Comandos de texto e voz

No app, digite ou fale (botão do microfone). Exemplos que o PC entende:

| Frase | Ação |
|---|---|
| "fazer login", "entrar", "desbloquear" | Digita o PIN |
| "bloquear", "trava o pc" | Bloqueia a tela |
| "abre o claude", "claude" | Abre o app |
| "fecha o chrome" | Fecha o app (à força) |
| "desligar", "reiniciar", "suspender", "hibernar" | Energia (adicione "forçado" para fechar programas à força) |
| "cancelar o desligamento" | Cancela dentro do tempo de espera |
| "status", "quem está logado" | Resumo do PC |

## App Android

- **Início:** online/offline, usuário e se a tela está bloqueada, CPU, RAM, tempo ligado, botões de ação, apps e processos acompanhados.
- **Processos:** todos os processos, com busca e ordem por memória ou CPU. Toque para encerrar.
- **Eventos:** logins, bloqueios, comandos recebidos, apps que abriram ou fecharam.
- **Ligar o PC:** quando o PC está offline aparece o botão de Wake-on-LAN. O app aprende o MAC na primeira conexão. Precisa estar ativado na BIOS e na placa de rede.

Na primeira vez, preencha endereço, porta e chave mostrados por `rcservice show-key`.

## Compilar

**Mais fácil:** a cada push, o GitHub Actions compila os dois. Baixe em *Actions › Build › Artifacts*: `rcservice-windows` (o `.exe`) e `remote-control-android` (o `.apk`).

**Serviço (Windows, Visual Studio 2022 com C++):**

```bash
cmake -S windows -B build -A x64
```

```bash
cmake --build build --config Release
```

O `.exe` sai em `build\Release\rcservice.exe`. Também compila com MinGW. As dependências (`cpp-httplib` e `nlohmann/json`, licença MIT) já estão em `windows/third_party`.

**App (Android Studio):** abra a pasta `android/` e rode. Ou pela linha de comando:

```bash
cd android && ./gradlew assembleDebug
```

## Testar sem o celular

`tools/rcctl.py` é um cliente em Python que fala o mesmo protocolo:

```bash
python tools/rcctl.py --host 192.168.0.10 --key ABCD-EFGH-... status
```

```bash
python tools/rcctl.py --host 192.168.0.10 --key ABCD-EFGH-... cmd "abre o claude"
```

## API

Todas as rotas, menos `/api/ping`, exigem os cabeçalhos `X-RC-Time` (unix, segundos), `X-RC-Nonce` (16 a 64 caracteres aleatórios) e `X-RC-Signature`:

```
assinatura = hex(HMAC-SHA256(chave sem traços e em maiúsculas,
             MÉTODO + "\n" + CAMINHO + "\n" + X-RC-Time + "\n" + X-RC-Nonce + "\n" + hex(SHA256(corpo))))
```

| Rota | Retorna |
|---|---|
| `GET /api/ping` | Versão e hora do PC (sem autenticação) |
| `GET /api/status` | Nome, Windows, tempo ligado, CPU, RAM, usuário e estado da tela, sessões, rede, apps, processos acompanhados |
| `GET /api/processes` | Todos os processos (PID, memória, CPU, sessão) |
| `GET /api/events` | Últimos eventos |
| `POST /api/action` | `{"action": "unlock\|lock\|shutdown\|restart\|sleep\|hibernate\|cancel_shutdown\|open_app\|close_app\|kill_process\|status", "target": "...", "force": false}` |
| `POST /api/command` | `{"text": "abre o claude"}` |

## Limitações conhecidas

- Desbloquear só funciona com o serviço instalado (conta SYSTEM).
- Se o PC estiver dormindo ou desligado, só o Wake-on-LAN acorda. O resto precisa do PC ligado.
- Se a tela de login mostrar outra opção (rosto, senha, outro usuário), o PIN pode cair no lugar errado. Deixe o PIN como opção padrão.
