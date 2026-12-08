# Remote Control

Controle o PC com Windows pelo celular Android: fazer login com qualquer usuário do PC (confirmando com a digital do celular), bloquear, desligar, reiniciar, suspender, abrir e fechar programas, ver quem está logado e acompanhar processos.

Duas partes:

| Parte | Pasta | O que é |
|---|---|---|
| Programa do Windows | `windows/` | C++17. Uma janela para configurar e um serviço que inicia junto com o Windows. |
| App Android | `android/` | Kotlin + Jetpack Compose. Fala com o serviço pela rede. |

## Como funciona

```
Celular ──HTTP + assinatura HMAC──► RemoteControl.exe (serviço, conta SYSTEM)
                                        ├─ "fazer login": entrega usuário e senha ao módulo da tela de login
                                        │                  (ou digita o PIN, se só o PIN estiver salvo)
                                        ├─ "bloquear":    abre um auxiliar como você e chama LockWorkStation
                                        ├─ "abre o claude": abre o programa como você (sem admin)
                                        └─ desligar, reiniciar, suspender, status, processos, eventos
```

**Por que serviço?** Só um serviço roda antes do login e consegue mexer na tela de bloqueio.

**Como o login funciona.** Há dois jeitos, e cada usuário do PC pode ter um ou os dois:

| Jeito | Como funciona | Quando usar |
|---|---|---|
| **Senha** (recomendado) | O programa instala um *credential provider*: um módulo (`RemoteControlCP.dll`) que a tela de login do Windows carrega. Ele fica invisível. Quando o celular pede, o serviço passa usuário e senha para ele por um canal que só o sistema abre, e o Windows entra sozinho. | Entra como **qualquer** usuário, mesmo com outra pessoa na tela (troca de usuário). |
| **PIN** | O serviço abre um auxiliar na tela de bloqueio e digita o PIN com `SendInput`. | Só entra como quem já aparece na tela de bloqueio. **Não funciona** se o PC usa digital ou rosto do Windows Hello: a tela abre pedindo isso e não mostra a caixa do PIN. |

O Windows não deixa programas usarem o PIN do Windows Hello nem a digital do PC por fora (eles ficam presos ao chip de segurança do PC). Por isso o jeito "Senha" usa a senha da conta. Para uma conta Microsoft, é a senha do e-mail.

**Digital do celular.** Para desbloquear o PC com a digital do celular, salve a **senha** do usuário. Antes de qualquer login, o app pede a digital (ou o rosto, ou o bloqueio do celular). Só depois manda o pedido ao PC. Dá para desligar em Configurações do app.

**Segurança**
- Senhas e PINs ficam no PC, cifrados com DPAPI, numa pasta que só administradores leem (`C:\ProgramData\RemoteControl`). O celular nunca envia nem guarda senha.
- A senha só sai do serviço pelo canal da tela de login, que só a conta SYSTEM abre. O módulo esquece o pedido em 1 minuto se ninguém usar.
- Cada pedido do celular vai assinado com HMAC-SHA256 usando a chave de pareamento. A chave não trafega. Pedidos repetidos e com horário errado são recusados. 10 assinaturas erradas em 1 minuto bloqueiam o IP por 5 minutos.
- O auxiliar só digita se a tela de bloqueio estiver na frente. O PIN nunca cai num programa aberto.
- O tráfego não é cifrado (HTTP). Quem estiver na sua rede vê a lista de processos, mas não consegue mandar comandos. Para usar fora de casa, use [Tailscale](https://tailscale.com) em vez de abrir porta no roteador.

## Instalar no PC

1. Baixe o `RemoteControl.exe` (veja [Compilar](#compilar)).
2. Abra com dois cliques. O Windows pede permissão de administrador.
3. Na aba **Conexão**, clique em **Instalar**. O programa vai para `C:\Program Files\RemoteControl`, vira um serviço que inicia com o Windows, libera a porta no firewall e ganha um atalho no menu Iniciar.
4. Na aba **Usuários**, escolha quem vai entrar pelo celular e clique em **Salvar senha…** (ou **Salvar PIN…**). A senha é conferida com o Windows antes de salvar.
5. No celular, abra o app, toque em **Ler QR code do PC** e aponte para o código da aba **Conexão**.

Se aparecer o aviso de rede **Pública**, clique em **Tornar a rede privada**. Senão o firewall bloqueia o celular.

Para abrir a configuração de novo: menu Iniciar › **Remote Control**.

### Abas da janela

| Aba | Para que serve |
|---|---|
| Conexão | Instalar ou remover o serviço, QR code para o celular, endereço, porta e chave |
| Usuários | As contas do PC. Salve a senha e/ou o PIN de cada uma |
| Apps | Apps que o celular abre e fecha. Dá para escolher um `.exe` ou qualquer app do menu Iniciar |
| Processos | Programas acompanhados (memória, CPU, aviso quando abrem e fecham) |
| Log | O que o serviço registrou, para achar problemas |

### Linha de comando (opcional)

Tudo é feito pela janela. Se preferir o terminal (como administrador):

| Comando | Faz |
|---|---|
| `RemoteControl install` | Instala o serviço |
| `RemoteControl uninstall` | Remove o serviço |
| `RemoteControl show-key` | Mostra endereço, porta e chave |
| `RemoteControl run` | Roda numa janela de console para testes (desbloquear não funciona nesse modo) |
| `RemoteControl parse "abre o claude"` | Mostra como uma frase seria entendida |

## Configuração avançada

Tudo fica em `C:\ProgramData\RemoteControl\config.json`. A janela edita os apps e processos. O resto você pode mudar à mão (como administrador); o serviço relê o arquivo sozinho.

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
    }
  ],
  "tracked_processes": [
    { "name": "Claude", "exe": "claude.exe" }
  ]
}
```

Se o Claude não abrir pelo caminho padrão, edite o app na aba **Apps** e use **Escolher do menu Iniciar…**.

### Ajustes do desbloqueio

| Opção | Padrão | Para que serve |
|---|---|---|
| `wake_delay_ms` | 1500 | Espera depois de acordar a tela, antes de digitar. Aumente se o PC for lento para mostrar a caixa do PIN. |
| `key_delay_ms` | 50 | Pausa entre as teclas. |
| `press_enter` | `auto` | `auto` aperta Enter só se o PIN não entrar sozinho. `never` nunca aperta. |
| `wake_key` | `space` | Tecla que tira a imagem da tela de bloqueio: `space`, `ctrl`, `enter`, `esc` ou `none`. |

Esses ajustes valem para o login por PIN (digitado). O login por senha não usa nenhum deles.

| Opção | Padrão | Para que serve |
|---|---|---|
| `credential_provider` | `true` | Liga o módulo da tela de login. `false` remove o módulo na próxima vez que o serviço iniciar (aí só o PIN funciona). |

### Se a tela de login der problema

O módulo só aparece quando o celular pede um login, então ele não deve atrapalhar. Se mesmo assim a tela de login travar:
1. Entre no **Modo de segurança** (segure Shift e clique em Reiniciar › Solução de problemas › Configurações de inicialização).
2. Abra o Remote Control e clique em **Remover**. Ou apague a chave `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{5A40DCDC-A980-46CA-89FF-CBA0295869E5}` no Editor do Registro.

## Comandos de texto e voz

No app, digite ou fale (botão do microfone). Exemplos que o PC entende:

| Frase | Ação |
|---|---|
| "fazer login", "entrar", "desbloquear" | Entra como quem está na tela de bloqueio |
| "entrar como maria", "login do joão" | Entra como esse usuário (o primeiro nome basta) |
| "bloquear", "trava o pc" | Bloqueia a tela |
| "abre o claude", "claude" | Abre o app |
| "fecha o chrome" | Fecha o app (à força) |
| "desligar", "reiniciar", "suspender", "hibernar" | Energia (adicione "forçado" para fechar programas à força) |
| "cancelar o desligamento" | Cancela dentro do tempo de espera |
| "status", "quem está logado" | Resumo do PC |
| "atualizar o pc" | Baixa e instala a versão nova do programa |

## App Android

- **Início:** online/offline, usuário e se a tela está bloqueada, CPU, RAM, tempo ligado, botões de ação, apps e processos acompanhados.
- **Usuários:** com mais de uma conta no PC, aparece a lista com quem está na tela, quem tem sessão aberta e o botão **Entrar** de cada um. O botão **Fazer login** também pergunta qual usuário.
- **Digital:** o app confirma com a digital antes de entrar no PC. Desligue em Configurações › Segurança se quiser.
- **Processos:** todos os processos, com busca e ordem por memória ou CPU. Toque para encerrar.
- **Eventos:** logins, bloqueios, comandos recebidos, apps que abriram ou fecharam.
- **Ligar o PC:** quando o PC está offline aparece o botão de Wake-on-LAN. O app aprende o MAC na primeira conexão. Precisa estar ativado na BIOS e na placa de rede.

Na primeira vez, toque em **Ler QR code do PC**. O código traz todos os endereços do PC (inclusive o do Tailscale) e o app usa o primeiro que responder. Também dá para digitar endereço, porta e chave.

## Atualizações

Cada push na branch principal gera uma versão nova em *Releases* no GitHub. Ela traz o `.exe`, o `.apk` e um arquivo `.sha256` de cada um, que serve para conferir se o download chegou inteiro.

**No PC:**
- A aba **Conexão** mostra a versão. O botão **Buscar atualizações** procura uma nova. Se houver, ele vira **Atualizar para X** e instala com um clique.
- Marque **Atualizar sozinho** para o serviço instalar a versão nova sem perguntar. Ele procura 1 minuto depois de ligar e depois a cada 6 horas.
- Desmarcado, o serviço só avisa: o aviso aparece em Eventos e no app.

**No celular:**
- Em **Configurações › Versões**, toque em **Buscar atualizações**. O app confere a si mesmo e o PC.
- Quando há versão nova, aparece o cartão **Atualizações** na tela inicial, com **Atualizar app** e **Atualizar PC**.
- Na primeira vez o Android pede para permitir instalar apps deste app. É só aceitar.

**Configurar uma vez (dono do repositório):** o APK precisa sair sempre com a mesma assinatura, senão o Android recusa a atualização. A chave fica no segredo `ANDROID_KEYSTORE_B64` (*Settings › Secrets and variables › Actions*). Sem ele o build funciona, mas o APK não entra na versão publicada. Guarde uma cópia da chave: se ela se perder, o app precisa ser desinstalado e instalado de novo.

## Compilar

**Mais fácil:** baixe a última versão em *Releases*. Cada push também deixa os arquivos em *Actions › Build › Artifacts*. A versão vem do arquivo `VERSION` mais o número do build (ex.: `1.2.7`).

**Serviço (Windows, Visual Studio 2022 com C++):**

```bash
cmake -S windows -B build -A x64
```

```bash
cmake --build build --config Release
```

O `.exe` sai em `build\Release\RemoteControl.exe`. Também compila com MinGW. As dependências (`cpp-httplib`, `nlohmann/json` e `qrcodegen`, licença MIT) já estão em `windows/third_party`.

**App (Android Studio):** abra a pasta `android/` e rode. Ou pela linha de comando:

```bash
cd android && ./gradlew assembleRelease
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
| `POST /api/action` | `{"action": "unlock\|lock\|shutdown\|restart\|sleep\|hibernate\|cancel_shutdown\|open_app\|close_app\|kill_process\|status\|update_pc\|check_update", "target": "...", "force": false}`. Em `unlock`, `target` é o SID ou o nome do usuário e `method` pode ser `password` ou `pin`. |
| `POST /api/command` | `{"text": "abre o claude"}` |

## Limitações conhecidas

- Desbloquear só funciona com o serviço instalado (conta SYSTEM).
- Depois de instalar ou atualizar, a tela de login carrega o módulo novo na próxima vez que aparecer. Se o primeiro login por senha não responder, bloqueie e desbloqueie uma vez pelo teclado.
- Contas sem senha não entram pelo módulo (o Windows proíbe). Se a opção "permitir apenas o Windows Hello" estiver ligada em Configurações › Contas › Opções de entrada, desligue para o login por senha funcionar.
- A digital do PC e o PIN do Windows Hello não podem ser usados por fora. O celular usa a senha da conta.
- Se o PC estiver dormindo ou desligado, só o Wake-on-LAN acorda. O resto precisa do PC ligado.
- No login por PIN, se a tela mostrar outra opção (rosto, senha, outro usuário), o PIN pode cair no lugar errado. O login por senha não tem esse problema.
