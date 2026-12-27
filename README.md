# Remote Control

Controle o PC com Windows pelo celular Android: fazer login com o PIN de qualquer usuário do PC, bloquear, desligar, reiniciar, suspender, abrir e fechar programas, ver quem está logado e acompanhar processos.

Duas partes:

| Parte | Pasta | O que é |
|---|---|---|
| Programa do Windows | `windows/` | C++17. Uma janela para configurar e um serviço que inicia junto com o Windows. |
| App Android | `android/` | Kotlin + Jetpack Compose. Fala com o serviço pela rede. |

## Como funciona

```
Celular ──HTTP + assinatura HMAC──► RemoteControl.exe (serviço, conta SYSTEM)
                                        ├─ "fazer login": escolhe o usuário na tela de bloqueio e digita o PIN
                                        ├─ "bloquear":    abre um auxiliar como você e chama LockWorkStation
                                        ├─ "abre o claude": abre o programa como você (sem admin)
                                        └─ desligar, reiniciar, suspender, status, processos, eventos
```

**De qualquer rede.** O PC fica conectado numa ponte na nuvem (pasta `relay/`, publicada no Railway). O app chega no PC por ela, de qualquer rede, sem IP fixo e sem abrir porta no roteador. Ao abrir, o app testa a rede local e a nuvem ao mesmo tempo: se o PC responde no mesmo Wi-Fi, os pedidos vão direto; senão, vão pela nuvem, sem esperar a tentativa local desistir. Quando o celular troca de rede, ele testa de novo.

```
Celular ──(mesmo Wi-Fi)───────────────────────► PC
   └──── wss ──► ponte (Railway) ◄── wss ────────┘   (o PC liga para a ponte; nada entra pelo roteador)
```

**Por que serviço?** Só um serviço roda antes do login e consegue mexer na tela de bloqueio.

**Como o login funciona.** O serviço abre um auxiliar na tela de bloqueio. O auxiliar lê a tela com UI Automation (a mesma interface que leitores de tela usam) e:
1. Clica no usuário escolhido, se houver mais de um na tela.
2. Se a tela estiver pedindo a digital ou o rosto, clica em **Opções de entrada** e depois em **PIN**.
3. Digita o PIN com `SendInput` e aperta Enter se precisar.

Ele nunca clica em "Esqueci meu PIN". Se outra pessoa estiver usando o PC, o serviço bloqueia a sessão dela antes e depois entra com o usuário pedido.

O Windows não deixa programas usarem a digital do PC por fora: ela fica presa ao chip de segurança. Por isso o celular entra com o PIN.

**Segurança**
- Os PINs ficam no PC, cifrados com DPAPI, numa pasta que só administradores leem (`C:\ProgramData\RemoteControl`). O celular nunca envia nem guarda o PIN.
- Cada pedido do celular vai assinado com HMAC-SHA256 usando a chave de pareamento. A chave não trafega. Pedidos repetidos e com horário errado são recusados. 10 assinaturas erradas em 1 minuto bloqueiam o IP por 5 minutos.
- O auxiliar só digita se a tela de bloqueio estiver na frente. O PIN nunca cai num programa aberto.
- O vídeo e o controle remoto (**Tela do PC**) usam a porta seguinte (8766), também sem cifra. A conexão só abre com a assinatura da chave de pareamento.
- **Ponte na nuvem:** ela só repassa bytes. Quem confere a assinatura de cada pedido continua sendo o PC, e a chave nunca passa pela ponte. O endereço do PC na ponte é derivado da chave (`sha256(HMAC(chave, "relay-agent"))`): sem a chave não dá para achar nem se passar pelo PC. Do celular e do PC até a ponte a conexão é cifrada (wss/TLS); dentro da ponte o tráfego fica aberto, então ela vê o vídeo e as listas, mas não consegue mandar comandos.
- Cada acesso remoto aparece nos Eventos: quem abriu e quanto tempo durou.
- Na rede local o tráfego não é cifrado (HTTP). Quem estiver na sua rede vê a lista de processos, mas não consegue mandar comandos. Não abra porta no roteador: fora de casa a nuvem já resolve.

## Instalar no PC

1. Baixe o `RemoteControl.exe` (veja [Compilar](#compilar)).
2. Abra com dois cliques. O Windows pede permissão de administrador.
3. Na aba **Conexão**, clique em **Instalar**. O programa vai para `C:\Program Files\RemoteControl`, vira um serviço que inicia com o Windows, libera as portas 8765 e 8766 no firewall e ganha um atalho no menu Iniciar.
4. Na aba **Usuários**, escolha quem vai entrar pelo celular e clique em **Salvar PIN…**. É o mesmo PIN que você usa na tela de bloqueio.
5. No celular, abra o app, toque em **Ler QR code do PC** e aponte para o código da aba **Conexão**.

Se aparecer o aviso de rede **Pública**, clique em **Tornar a rede privada**. Senão o firewall bloqueia o celular.

Para abrir a configuração de novo: menu Iniciar › **Remote Control**.

### Abas da janela

| Aba | Para que serve |
|---|---|
| Conexão | Instalar ou remover o serviço, QR code para o celular, endereço, porta e chave |
| Usuários | As contas do PC. Salve o PIN de cada uma |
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
  "relay": { "enabled": true, "url": "wss://relay-production-26615f34.up.railway.app", "token": "" },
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

`relay` é opcional: sem ele vale a ponte padrão. `enabled: false` desliga a nuvem (só rede local). Para usar a sua própria ponte, troque `url`; se ela exigir token (variável `RELAY_TOKEN` no servidor), preencha `token`. O QR code leva esses dados para o app.

Se o Claude não abrir pelo caminho padrão, edite o app na aba **Apps** e use **Escolher do menu Iniciar…**.

### Ajustes do desbloqueio

| Opção | Padrão | Para que serve |
|---|---|---|
| `wake_delay_ms` | 1500 | Espera depois de acordar a tela, antes de digitar. Aumente se o PC for lento para mostrar a caixa do PIN. |
| `key_delay_ms` | 50 | Pausa entre as teclas. |
| `press_enter` | `auto` | `auto` aperta Enter só se o PIN não entrar sozinho. `never` nunca aperta. |
| `wake_key` | `space` | Tecla que tira a imagem da tela de bloqueio: `space`, `ctrl`, `enter`, `esc` ou `none`. |

### Se o login não entrar

Quando o auxiliar não acha o usuário ou a caixa do PIN, ele salva o que viu na tela em `C:\ProgramData\RemoteControl\logon-screen.txt`. Esse arquivo lista os botões e campos da tela de bloqueio (sem o PIN). Mande ele para ajustar o programa ao seu PC.

As versões 1.2.8 e 1.2.9 instalavam um módulo de login por senha (`RemoteControlCP.dll`). A versão nova remove o módulo e apaga as senhas salvas sozinha, na primeira vez que o serviço inicia.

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

- **Início:** online/offline, usuário e se a tela está bloqueada, CPU, RAM, GPU (uso, memória de vídeo e temperatura, quando a placa informa), tempo ligado, botões de ação, apps e processos acompanhados.
- **Usuários:** com mais de uma conta no PC, aparece a lista com quem está na tela, quem tem sessão aberta e o botão **Entrar** de cada um. O botão **Fazer login** também pergunta qual usuário.
- **Tela do PC:** vídeo ao vivo (H.264, até 24 quadros por segundo) da tela do PC, inclusive a de bloqueio, em tela cheia e com controle remoto:
  - **Tela cheia:** as barras do celular somem e a tela gira para paisagem (o botão de girar volta ao normal). A barra de controles some sozinha; toque no puxador no alto, ou em voltar, para ela aparecer. O botão de tela cheia corta as sobras para o vídeo ocupar tudo.
  - **Zoom:** pinça com dois dedos (até 5x). Para mover a imagem, faça a pinça e arraste, ou arraste com três dedos. No modo touchpad a imagem acompanha o cursor do PC. Com zoom, use a qualidade **Nítida** para o texto ficar mais claro.
  - **Mouse ligado no celular** (USB ou Bluetooth): mexe o cursor do PC, clica com os três botões e rola.
  - **Teclado ligado no celular:** digita no PC, inclusive atalhos (Ctrl+C, Alt+Tab, Windows). Vale o layout do PC (ABNT2, por exemplo).
  - **Dedo, modo touchpad:** arraste para mover o cursor, toque para clicar, dois dedos para rolar, toque com dois dedos para o clique direito (três dedos: clique do meio), segure e arraste para arrastar.
  - **Dedo, modo toque** (padrão): o clique cai onde você toca; segure para o clique direito. O app lembra o último modo escolhido.
  - **Teclado do celular e teclas especiais:** o botão de teclado abre o teclado do celular e a barra de teclas: Ctrl, Alt, Shift e Win (acesas, valem para a próxima tecla ou clique, por exemplo Ctrl + clique ou Ctrl + C), Esc, Tab, Enter, apagar, Del, setas, Home/End, PgUp/PgDn, F1 a F12, clique e clique direito, Iniciar, Alt+Tab, Área de trabalho, Copiar, Colar e Desfazer.
  - Qualidade: **Rápida** (960 px), **Normal** (1280 px) ou **Nítida** (1920 px). Em cima aparecem quadros por segundo e a taxa de dados. O botão **?** explica os gestos.
- **Processos:** todos os processos, com busca e ordem por memória ou CPU. Toque para encerrar.
- **Eventos:** logins, bloqueios, comandos recebidos, apps que abriram ou fecharam.
- **Ligar o PC:** quando o PC está offline aparece o botão de Wake-on-LAN. O app aprende o MAC na primeira conexão. Precisa estar ativado na BIOS e na placa de rede.

Na primeira vez, toque em **Ler QR code do PC**. O código traz a chave e os endereços do PC na rede local. O app testa a rede local e a nuvem e usa o que responder. Também dá para digitar a chave à mão (o endereço local é opcional com a nuvem ligada). A tela inicial mostra se está **conectado pela rede local** ou **pela nuvem**.

**Vários PCs:** toque no nome do PC no topo para trocar de PC ou em **Adicionar PC** para parear outro (leia o QR code dele). Cada PC tem a própria chave. Para esquecer um PC, abra as configurações (engrenagem) e toque em **Remover**.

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

Para testar a captura e o vídeo H.264 no PC (grava 3 segundos e mostra os tempos):

```bash
RemoteControl stream-test teste.h264 3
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
| `GET /api/status` | Nome, Windows, tempo ligado, CPU, RAM, GPUs, usuário e estado da tela, sessões, rede, apps, processos acompanhados |
| `GET /api/processes` | Todos os processos (PID, memória, CPU, sessão) |
| `GET /api/events` | Últimos eventos |
| `POST /api/action` | `{"action": "unlock\|lock\|shutdown\|restart\|sleep\|hibernate\|cancel_shutdown\|open_app\|close_app\|kill_process\|status\|update_pc\|check_update", "target": "...", "force": false}`. Em `unlock`, `target` é o SID ou o nome do usuário (vazio = quem está na tela de bloqueio). |
| Porta 8766 (TCP) | Streaming e controle remoto. Protocolo descrito em `windows/src/stream.h` |
| Ponte (`relay/`) | WebSocket com canais: o canal 0 leva a API, o 1 leva o streaming. Protocolo em `relay/server.js` |
| `GET /api/screen?max=1600&q=70` | Foto da tela em JPEG (`max` = largura máxima, `q` = qualidade). A assinatura cobre só o caminho |
| `POST /api/command` | `{"text": "abre o claude"}` |

## Ponte na nuvem (`relay/`)

Servidor Node.js pequeno (`relay/server.js`), em Docker. Está publicado no Railway (projeto `remote-control-relay`) e atualiza sozinho a cada push que mexe em `relay/`.

```bash
cd relay && npm ci && npm test        # testes da ponte
node relay/e2e.js wss://relay-production-26615f34.up.railway.app SUA-CHAVE   # testa API e vídeo de ponta a ponta
```

O CI do Windows roda a ponte local, o programa do PC e o `e2e.js` (API assinada, pedido sem assinatura recusado e alguns segundos de vídeo pelo túnel).

## Limitações conhecidas

- Desbloquear só funciona com o serviço instalado (conta SYSTEM).
- A digital e o rosto do Windows Hello não podem ser usados por fora. O celular sempre entra com o PIN.
- Se o PC estiver dormindo ou desligado, só o Wake-on-LAN acorda (e só na mesma rede). O resto precisa do PC ligado.
- Pela nuvem o vídeo depende da internet dos dois lados e passa pelo servidor do Railway (EUA): espere mais atraso que na rede local. Se a rede não dá conta, o PC pula quadros em vez de acumular atraso.
- A troca para o PIN depende dos nomes dos botões da tela de bloqueio (em português, inglês ou espanhol). Em outro idioma, ou se o Windows mudar a tela, ela pode falhar. Veja [Se o login não entrar](#se-o-login-não-entrar).
