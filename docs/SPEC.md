# TermChat: especificação e arquitetura (v0.3)

> v0.3 (06/12/2026): decisões em aberto fechadas, cofre local com senha, perfis e backup, handshake definido e UI sem curses. A implementação de referência está neste repositório (`core/`, `ui/terminal/`).


Chat **1 para 1**, via **Tor**, com **criptografia de ponta a ponta**, **sem servidor** e com histórico salvo **só no PC de cada usuário**. Escrito em **C**, multiplataforma (Linux, Windows, macOS). Primeira interface: terminal retrô. Interfaces personalizadas podem ser trocadas.

---

## 1. Objetivos e não objetivos

**Objetivos**
- Conversa direta entre dois PCs, cada um com seu próprio endereço `.onion`.
- Ninguém além dos dois participantes lê as mensagens (nem o Tor, nem a rede).
- Mensagens para um contato offline ficam na fila local e são entregues quando os dois estiverem online.
- Núcleo independente da interface: qualquer pessoa pode escrever outra UI.

**Não objetivos (por enquanto)**
- Grupos, chamadas de voz/vídeo, envio de arquivos grandes.
- Sincronizar o mesmo usuário em vários dispositivos.
- Servidor de retransmissão ("caixa postal") para mensagens offline.

---

## 2. Modelo de ameaça

| Protege contra | Não protege contra |
|---|---|
| Provedor de internet / rede vendo com quem você fala ou o conteúdo | PC de um dos lados comprometido (malware, keylogger) |
| Descobrir o IP real de qualquer participante | O próprio contato decidir vazar a conversa |
| Ler mensagens copiadas do disco sem a senha | Alguém que já conhece seu `.onion` ver **quando** você está online |
| Alguém se passar por um contato (autenticação mútua por chave) | Ataques globais de correlação de tráfego contra o Tor |
| Ler conversas antigas se uma chave de sessão vazar (sigilo futuro por sessão) | Senha local fraca |

Consequência prática: o endereço do usuário deve ser compartilhado só com quem ele quer que fale com ele.

---

## 3. Visão geral da arquitetura

```
+---------------------------+      +---------------------------+
|  UI (terminal, Spartanos, |      |  UI personalizada         |
|  outra...)                |      |  (qualquer linguagem)     |
+-------------+-------------+      +-------------+-------------+
              | API C (libtermchat.h)            | IPC local (fase 2)
+-------------v----------------------------------v-------------+
|                     libtermchat (núcleo)                     |
|  contatos | sessões | fila de saída | criptografia | storage |
+-------------+-----------------------------------+------------+
              | porta de controle + SOCKS5        | arquivo cifrado
        +-----v------+                      +-----v------+
        |  tor       |  <== rede Tor ==>    |  disco     |
        +------------+                      +------------+
```

- **libtermchat**: biblioteca C, sem nenhum código de tela.
- **tor**: o executável oficial, **já instalado no sistema do usuário** (pré-requisito, para o app ficar leve). O app inicia e controla esse `tor`; não reimplementamos nem distribuímos Tor.
- **UI**: usa a API pública do núcleo e só desenha e lê teclado.

---

## 4. Identidade e contatos

Cada usuário tem:
- **Chave de identidade** Ed25519 (libsodium), gerada na primeira execução.
- **Serviço onion v3** permanente, criado via `ADD_ONION` na porta de controle do Tor. A chave do onion fica guardada no armazenamento cifrado e é reusada a cada início.

**ID do TermChat** (o que você passa para a outra pessoa):
```
tc1:<endereço-onion-56-chars>:<chave-identidade-base32>
```
Exemplo de uso na UI: `/add tc1:abcd...xyz:MFRGG...`

**Adicionar contato**
1. A digita o ID de B e um apelido local. B fica como "pendente (enviado)" em A.
2. Quando os dois estão online, A conecta no onion de B e envia `CONTACT_REQ`.
3. B vê o pedido na UI (com o ID de A) e aceita ou recusa.
4. Aceito: os dois passam a ser contatos. Recusado ou ignorado: A não fica sabendo de nada além de "pendente".
5. Conexões de quem não é contato só podem mandar `CONTACT_REQ`; qualquer outra coisa derruba a conexão. Limite de pedidos por hora para evitar spam.

Verificação opcional: a UI mostra um **código de segurança** curto (hash das duas chaves de identidade) para os dois conferirem por outro canal.

---

## 5. Rede e Tor

- Na inicialização o app procura o `tor` nesta ordem: `--tor <caminho>`, configuração `/tor` salva no cofre, variável `TERMCHAT_TOR`, `PATH`, e por fim uma pasta `tools/tor/` ao lado do programa (instalação portátil). Se não encontrar, mostra instruções de instalação por sistema e fica em modo offline: dá para ler o histórico e escrever, e as mensagens ficam na fila.
- O app inicia o `tor` com `DataDirectory` próprio (`<perfil>/tor`), `ControlPort auto` e `SocksPort auto` em localhost, autenticação por cookie e `TAKEOWNERSHIP` (se o TermChat fechar ou travar, o tor encerra junto).
- Publica o onion: na primeira vez `ADD_ONION NEW:ED25519-V3`, e a chave devolvida vai para o cofre; depois `ADD_ONION ED25519-V3:<chave> Flags=DiscardPK Port=7777,127.0.0.1:<porta-local>`. O onion vive enquanto a conexão de controle estiver aberta.
- Conexão de saída para um contato: SOCKS5 para `<onion>.onion:7777`.
- Uma conexão por par de contatos. Se os dois conectarem ao mesmo tempo, fica a iniciada pelo lado com a chave de identidade menor (regra determinística).
- **Reconexão**: enquanto o app está aberto, tenta conectar em cada contato com fila pendente ou status desconhecido, com espera crescente (30 s, 1 min, 2 min... até 15 min). Ao receber conexão de um contato, a fila dele é enviada na hora.
- Camada de sockets fina para esconder diferenças entre POSIX e Winsock.

---

## 6. Protocolo entre dois pares

### 6.1 Quadros
Cada quadro no fio: `[tamanho: u16 big-endian][dados cifrados]`.
Depois do handshake, o conteúdo cifrado de cada quadro ocupa sempre um múltiplo de **1024 bytes** (o texto real vai com um prefixo de tamanho e zeros de preenchimento), para esconder o tamanho das mensagens. Durante o handshake os quadros têm tamanho fixo.

### 6.2 Handshake (autenticação mútua + chave de sessão)
**Decidido:** handshake próprio sobre libsodium, no modelo **SIGMA-I** (o mesmo usado no IKEv2), com a mesma troca de três mensagens do Noise XX. Nada de criptografia inventada: só X25519, Ed25519, BLAKE2b e XChaCha20-Poly1305. Sem dependência extra (Noise-C descartado para manter o build simples em Windows).

```
1. I -> R : versão | e_i
2. R -> I : e_r | AEAD_r2i( id_r | Assin_r("TC1-R" | h | id_r) )
3. I -> R : AEAD_i2r( id_i | Assin_i("TC1-I" | h | id_i) )
   h = BLAKE2b("TermChat-hs-v1" | versão | e_i | e_r)
```
- As chaves AEAD do handshake saem do `crypto_kx` (X25519 + BLAKE2b) entre as chaves efêmeras. Só quem fez a troca DH abre ou produz as identidades, o que faz o papel do MAC do SIGMA e impede que alguém no meio troque a identidade.
- Cada lado assina a transcrição com a sua chave Ed25519 de longo prazo: autenticação mútua. O iniciador confere se a identidade bate com o contato que ele chamou **antes** de revelar a dele. O respondedor procura a identidade na lista de contatos (desconhecida = só `CONTACT_REQ`).
- Chaves de transporte = BLAKE2b(saída do kx, "TC1-transport" | h | id_r | id_i). Efêmeras novas a cada conexão: **sigilo futuro por sessão**.
- Transporte: `crypto_secretstream_xchacha20poly1305`, um fluxo por sentido, com rekey a cada 128 quadros. Qualquer quadro adulterado derruba a conexão.
- Testado em `tests/test_proto.c` (caminho feliz, identidade trocada e adulteração em cada mensagem).

### 6.3 Mensagens (dentro da sessão)
| Tipo | Conteúdo |
|---|---|
| `CONTACT_REQ` | endereço onion do remetente, apelido sugerido, recado curto opcional |
| `CONTACT_ACCEPT` | vazio (mandado a cada conexão entre contatos; é idempotente) |
| `CONTACT_REJECT` | reservado: na prática quem recusa não manda nada, e o outro só vê "pendente" |
| `MSG` | id (128 bits aleatório), horário do remetente, texto UTF-8 (máx. 4 KB) |
| `ACK` | id da mensagem recebida e salva |
| `PING` / `PONG` | manter conexão viva |
| `BYE` | fechamento limpo |

Entrega: o remetente só apaga da fila de saída quando recebe o `ACK`. O receptor ignora `id` repetido (sem duplicar se reenviar).

Se os dois se adicionam ao mesmo tempo, o `CONTACT_REQ` de um chega para quem já está "pedido enviado" e os dois viram contato direto. Quem recusa um pedido fica com a identidade bloqueada: pedidos novos dela são ignorados sem resposta.

---

## 7. Fila offline

- `/msg` para contato offline grava a mensagem na **fila de saída** cifrada, status "na fila".
- Quando a conexão abre: envia a fila em ordem, status vira "enviado" e, com o `ACK`, "entregue".
- Exibição na UI: `[fila]`, `[enviado]`, `[entregue]`.
- Mensagens na fila sobrevivem a fechar o app.
- **Decidido: sem expiração.** A mensagem fica na fila até ser entregue ou até o usuário apagar a conversa ou o contato. Dá para escrever para quem ainda não aceitou o pedido: sai quando aceitar.
- Tentativas de conexão: 30 s, 1 min, 2 min... até 15 min, para cada contato aceito ou com pedido pendente. Mandar uma mensagem nova tenta na hora.

---

## 8. Armazenamento local, cofre e perfis

**Login = cofre local.** Não existe conta nem servidor: "entrar" é destrancar os arquivos deste PC.

- Pasta por perfil: `%APPDATA%\\TermChat\\<perfil>\\` (Windows) e `~/.termchat/<perfil>/` (Linux/macOS). Perfil padrão: `padrao`. `termchat --perfil trabalho` usa outra identidade, outros contatos e outro cofre. `--dados <pasta>` aponta uma pasta qualquer (ex.: pendrive).
- **Escolha do cofre ao abrir:** sem `--perfil`, o app lista os cofres existentes neste PC (setas ou digitando o nome) e oferece "+ criar novo cofre", em que a pessoa dá o nome do cofre. Só depois pede a senha (Esc volta para a lista). A lista mostra os nomes dos cofres a quem abrir o app; o conteúdo continua protegido pela senha (aceito pelo usuário). `--perfil nome` abre direto.
- **Senha obrigatória** (decidido), mínimo de 8 caracteres. Na primeira execução o app cria o cofre e pede a senha duas vezes.
- `vault.tcv`: uma **chave mestra** aleatória de 256 bits, embrulhada (XChaCha20-Poly1305) por uma chave derivada da senha com **Argon2id** (`crypto_pwhash`, nível MODERATE: 256 MB, 3 passadas). Trocar a senha (`/senha`) só reembrulha a chave mestra; os dados não são recifrados.
- **Sem recuperação.** Se a senha for esquecida, os dados ficam ilegíveis. O app avisa isso ao criar o cofre.
- `termchat.db`: **SQLite** (amálgama embutido). Cada registro é cifrado com XChaCha20-Poly1305 por uma subchave da chave mestra, com dados associados que prendem o registro à tabela e à chave dele (não dá para trocar registros de lugar). As chaves de busca são hashes BLAKE2b com chave (índice cego). Sem a senha, o arquivo não revela conteúdo, apelidos nem a lista de contatos (vê-se só quantos registros existem). `secure_delete` ligado.
- Tabelas: `kv` (identidade, chave do onion, configurações), `contacts`, `messages` (a fila de saída são as mensagens enviadas com estado "na fila" ou "enviado").
- **Backup:** `/backup <arquivo>` gera um arquivo único com o cofre e o banco, ainda cifrados pela senha atual. `termchat --restaurar <arquivo> [--perfil nome]` restaura num perfil vazio. Restaurar o mesmo backup em dois PCs ao mesmo tempo não é suportado (mesma identidade em dois lugares).
- Opções: apagar conversa (`/limpar`), apagar contato (`/remover`), histórico efêmero por contato (`/efemero on`: a conversa é apagada ao abrir e ao fechar o app; o que ainda está na fila é mantido).
- Testado em `tests/test_store.c` (senha errada, troca de senha, backup e restauração, e conferência de que nenhum texto aparece em claro no arquivo).

---

## 9. API do núcleo para UIs

A UI nunca fala com rede, Tor ou disco. Ela só chama a API e reage a eventos. A API completa e comentada está em [`include/libtermchat.h`](../include/libtermchat.h). Resumo:

```c
/* cofre e perfis */
int  tc_default_data_dir(const char *profile, char *out, size_t outlen);
int  tc_vault_exists(const char *data_dir);
int  tc_vault_create(const char *data_dir, const char *password);
int  tc_restore(const char *backup_file, const char *data_dir);
int  tc_open(tc_ctx **out, const char *data_dir, const char *password);
void tc_close(tc_ctx *ctx);
int  tc_change_password(tc_ctx *ctx, const char *old_pw, const char *new_pw);
int  tc_backup(tc_ctx *ctx, const char *dest_file);

/* rede */
int  tc_start(tc_ctx *ctx, tc_event_cb cb, void *user);  /* sobe o tor e publica o onion */
int  tc_poll(tc_ctx *ctx, int timeout_ms);                /* roda o laço de eventos */
const char *tc_my_id(tc_ctx *ctx);                        /* "tc1:<onion>:<chave>" */

/* contatos */
int  tc_contact_add(tc_ctx *ctx, const char *tc_id, const char *nickname, const char *note);
int  tc_contact_accept / tc_contact_reject / tc_contact_remove(tc_ctx *ctx, const char *contact_id);
int  tc_contact_rename, tc_contact_set_ephemeral, tc_contacts_list, tc_contact_find, tc_safety_code;

/* mensagens */
int  tc_send(tc_ctx *ctx, const char *contact_id, const char *text, char out_msg_id[33]);
int  tc_history(tc_ctx *ctx, const char *contact_id, tc_message *out, int max);
int  tc_history_clear(tc_ctx *ctx, const char *contact_id);
```

Eventos: `TC_EV_STATUS` (tor iniciando / conectando com % / online / erro), `TC_EV_CONTACT_ONLINE`, `TC_EV_CONTACT_OFFLINE`, `TC_EV_CONTACT_REQUEST`, `TC_EV_CONTACT_UPDATED`, `TC_EV_MESSAGE`, `TC_EV_MESSAGE_STATE` (fila → enviado → entregue) e `TC_EV_LOG`.

- Laço de eventos com `tc_poll`, numa thread só, sem threads obrigatórias. Assim qualquer UI (terminal, GUI, Spartanos) encaixa no próprio laço. A UI de terminal chama `tc_poll(ctx, 30)` e depois lê o teclado.
- O contato é identificado pelo hex da chave de identidade (`contact_id`); o apelido é só local.
- **UIs em outros processos:** o `termchatd` (Linux/macOS) expõe a mesma API por socket Unix local com mensagens JSON por linha. Protocolo em [DAEMON.md](DAEMON.md). É por ele que o Lobby usa o TermChat.

---

## 10. UI de terminal (referência)

- **Decidido:** sem ncurses/PDCurses. Uma camada própria e pequena (`ui/terminal/term.c`) usa códigos ANSI/VT com cor de 24 bits e leitura crua do teclado. Funciona no console do Windows 10/11, no Windows Terminal, e em terminais Linux/macOS, sem dependência extra.
- Tela de entrada: cria o cofre (senha duas vezes, com o aviso de que não há recuperação) ou pede a senha (5 tentativas).
- Layout: borda com título, perfil e estado do Tor; contatos à esquerda (`●` online, `○` offline, `?` pendente, `(n)` não lidas); conversa ou console à direita; linha de status; linha de comando embaixo.
- Mensagens enviadas mostram `[fila]`, `[enviado]` ou `[entregue]`.
- Teclas: `Enter` envia, `Tab`/`Shift+Tab` troca de conversa, `Esc` volta ao console, `PgUp`/`PgDn` rolam, `↑`/`↓` repetem comandos, `F1` ajuda, `Ctrl+Q` sai.
- Comandos (em português, com os nomes em inglês da v0.2 como sinônimos): `/id` (mostra e copia), `/add <id> <apelido> [recado]`, `/aceitar`, `/recusar`, `/chat <apelido>`, `/contatos`, `/verificar`, `/limpar`, `/efemero on|off`, `/renomear`, `/remover`, `/apelido <nome>`, `/tema [nome]`, `/senha`, `/backup <arquivo>`, `/tor <caminho>`, `/sair`.
- **Temas** em `themes/*.ini` (cores `#RRGGBB`, os 10 caracteres de borda e as linhas do cabeçalho ASCII). Vêm `fosforo-verde`, `ambar` e `dos-azul`, também embutidos no programa caso a pasta suma. O tema escolhido fica salvo no cofre.
- **Verificação inicial:** ao abrir, confere se acha o tor, os temas e se consegue gravar na pasta de dados; se faltar algo, mostra o quê e como resolver antes do login. `termchat --verificar` só imprime o relatório.
- A UI de terminal é o exemplo oficial de como usar a API.

---

## 11. Estrutura do projeto

```
TermChat/
  CMakeLists.txt
  docs/SPEC.md
  include/libtermchat.h      API pública
  core/                      libtermchat: util, sock, store, proto, tor, api (+ compat.c)
  ui/terminal/               main, term, view, commands, theme
  themes/                    temas .ini (lidos ao lado do termchat.exe)
  termchat.exe               gerado pelo build na raiz: copiar a pasta = levar o app
  tests/                     test_store, test_proto, test_e2e (ctest) e tor_smoke (manual)
  third_party/               libsodium (pré-compilado MinGW) e sqlite (amálgama), conferidos
  tools/tor/                 tor.exe oficial + licenças (achado automaticamente)
```

Dependências: **libsodium**, **SQLite**. Pré-requisito em tempo de execução: **tor** instalado pelo usuário. Build com **CMake** (Windows: GCC MinGW-w64 + Ninja).

---

## 12. Ordem de implementação

1. ✓ Esqueleto CMake + camada de sockets + armazenamento cifrado (com testes).
2. ✓ Controle do Tor: iniciar, publicar onion, conectar via SOCKS5.
3. ✓ Handshake e quadros cifrados, testados entre instâncias na mesma máquina.
4. ✓ Contatos, mensagens, ACK e fila offline.
5. ✓ API pública + UI de terminal com temas.
6. Teste real entre dois PCs diferentes pelo Tor (o `tor_smoke` já testa duas instâncias pelo Tor no mesmo PC).
7. ✓ Linux: compila e passa nos testes (dez/2026); `termchatd` com `test_daemon`.

---

## 13. Decisões

Fechadas na v0.3:
- Handshake próprio sobre libsodium (SIGMA-I), sem Noise-C.
- Senha obrigatória ao abrir.
- Fila sem expiração.
- UI sem curses, com camada ANSI própria.

Ainda abertas:
- Integração com o Spartanos fica para depois da etapa 3.
- Instalador para Windows (empacotar o `termchat.exe` com `themes/` e instruções do Tor).
