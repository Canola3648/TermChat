# termchatd: protocolo local (v1)

O `termchatd` roda a libtermchat em segundo plano e deixa outra interface (o Lobby, por exemplo) usar o
TermChat sem linkar a biblioteca. Por enquanto só existe para Linux/macOS.

```
termchatd [--socket <caminho>] [--tor <caminho do tor>]
systemctl --user enable --now termchatd     # serviço de usuário (daemon/termchatd.service)
```

- Socket Unix em `$XDG_RUNTIME_DIR/termchat/termchatd.sock` (pasta 0700, socket 0600). Sem
  `XDG_RUNTIME_DIR`: `/tmp/termchat-<uid>/`. Um segundo termchatd no mesmo socket sai com código 3.
- Até 8 clientes ao mesmo tempo. Cada linha é um objeto JSON. Os eventos vão para todos os clientes.
- Um cofre aberto por vez. `SIGTERM` fecha o cofre (os contatos recebem `BYE`) e encerra o tor.

## Pedidos e respostas

Pedido: `{"id": <número ou texto>, "op": "<operação>", ...}` (objeto plano: texto, número, true/false/null).
Resposta: `{"id": <o mesmo>, "ok": true, ...}` ou
`{"id": ..., "ok": false, "error": "<código>", "message": "<texto em português>"}`.

Códigos de erro: `password`, `not_found`, `exists`, `tor_missing`, `tor`, `invalid`, `io`, `no_vault`,
`state` (ex.: cofre trancado), `weak_password`, `error`.

| op | Campos | Resposta |
|---|---|---|
| `hello` | | `proto`, `version` |
| `profiles` | | `profiles`: nomes dos cofres deste usuário |
| `check` | `profile`? | `tor_ok`, `tor_path`, `data_ok`, `vault_exists` |
| `create` | `profile`, `password`, `nick`? | cria o cofre e já abre (como `unlock`) |
| `unlock` | `profile`, `password`, `nick`? | `profile`, `contact_id`, `my_id` (pode ser null até o onion existir), e `net_error`/`net_message` se o tor não subiu |
| `status` | | `state` (`locked`, `offline`, `starting`, `bootstrap`, `online`, `error`), `progress`, `profile`, `contact_id`, `my_id` |
| `lock` | | fecha o cofre |
| `friends` | | `friends`: lista de contatos (abaixo) |
| `friend` | `contact` | `friend` |
| `add` | `tc_id`, `nick`?, `note`? | `friend` (estado `pending_out`) |
| `accept`, `reject`, `remove`, `mark_read` | `contact` | |
| `rename` | `contact`, `nick` | |
| `safety_code` | `contact` | `code` |
| `send` | `contact`, `text` (até 4 KB UTF-8) | `msg_id` |
| `history` | `contact`, `max`? (1..500, padrão 50) | `messages`: `msg_id`, `outgoing`, `time`, `state`, `text` |
| `clear_history` | `contact` | |
| `get_setting` / `set_setting` | `key`, `value` | `value` |
| `change_password` | `old`, `new` | |

`contact` aceita o id (64 hex), um prefixo dele ou o apelido.

Contato: `{"id", "nick", "tc_id", "state": "pending_out"|"pending_in"|"accepted"|"blocked", "online",
"ephemeral", "unread", "queued"}`.

## Eventos

| ev | Campos |
|---|---|
| `net` | `state`, `progress`, `text`; `my_id` quando fica `online`; `state: "locked"` ao trancar |
| `friend_online` | `id` |
| `friend_offline` | `id`, `reason` |
| `friend_request` | `id`, `note`, `friend` |
| `friend_updated` | `id`, `friend` |
| `message` | `id` (contato), `msg_id`, `time`, `text` |
| `message_state` | `id`, `msg_id`, `state` (`sent`, `delivered`) |
| `log` | `text` |

## Exemplo

```
-> {"id":1,"op":"unlock","profile":"maou","password":"..."}
<- {"ev":"net","state":"starting","progress":0,"text":"/usr/bin/tor"}
<- {"id":1,"ok":true,"profile":"maou","contact_id":"f90c...","my_id":"tc1:...:..."}
<- {"ev":"net","state":"bootstrap","progress":45,"text":"Loading relay descriptors"}
<- {"ev":"net","state":"online","progress":100,"text":"conectado à rede Tor","my_id":"tc1:..."}
<- {"ev":"friend_online","id":"9f3a..."}
```

Testado em `tests/test_daemon.c` (dois daemons em modo direto: pedido, aceite, presença, mensagem com
acentos e aspas, ACK, trancar, senha errada, socket duplicado).
