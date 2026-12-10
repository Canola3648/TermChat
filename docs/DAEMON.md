# termchatd: local protocol (v1)

`termchatd` runs libtermchat in the background so another interface (the Lobby, for example) can use
TermChat without linking the library. For now it only exists for Linux/macOS.

```
termchatd [--socket <path>] [--tor <path to tor>]
systemctl --user enable --now termchatd     # user service (daemon/termchatd.service)
```

- Unix socket at `$XDG_RUNTIME_DIR/termchat/termchatd.sock` (folder 0700, socket 0600). Without
  `XDG_RUNTIME_DIR`: `/tmp/termchat-<uid>/`. A second termchatd on the same socket exits with code 3.
- Up to 8 clients at the same time. Each line is one JSON object. Events go to every client.
- One open vault at a time. `SIGTERM` closes the vault (contacts receive `BYE`) and stops tor.

## Requests and replies

Request: `{"id": <number or text>, "op": "<operation>", ...}` (flat object: text, number, true/false/null).
Reply: `{"id": <the same>, "ok": true, ...}` or
`{"id": ..., "ok": false, "error": "<code>", "message": "<English text>"}`.

Error codes: `password`, `not_found`, `exists`, `tor_missing`, `tor`, `invalid`, `io`, `no_vault`,
`state` (e.g. vault locked), `weak_password`, `error`. Clients should key on the code and translate the
message themselves if they want another language.

| op | Fields | Reply |
|---|---|---|
| `hello` | | `proto`, `version` |
| `profiles` | | `profiles`: names of this user's vaults |
| `check` | `profile`? | `tor_ok`, `tor_path`, `data_ok`, `vault_exists` |
| `create` | `profile`, `password`, `nick`? | creates the vault and opens it (like `unlock`) |
| `unlock` | `profile`, `password`, `nick`? | `profile`, `contact_id`, `my_id` (may be null until the onion exists), and `net_error`/`net_message` if tor did not start |
| `status` | | `state` (`locked`, `offline`, `starting`, `bootstrap`, `online`, `error`), `progress`, `profile`, `contact_id`, `my_id` |
| `lock` | | closes the vault |
| `friends` | | `friends`: list of contacts (below) |
| `friend` | `contact` | `friend` |
| `add` | `tc_id`, `nick`?, `note`? | `friend` (state `pending_out`) |
| `accept`, `reject`, `remove`, `mark_read` | `contact` | |
| `rename` | `contact`, `nick` | |
| `safety_code` | `contact` | `code` |
| `send` | `contact`, `text` (up to 4 KB of UTF-8) | `msg_id` |
| `history` | `contact`, `max`? (1..500, default 50) | `messages`: `msg_id`, `outgoing`, `time`, `state`, `text` |
| `clear_history` | `contact` | |
| `get_setting` / `set_setting` | `key`, `value` | `value` |
| `change_password` | `old`, `new` | |

`contact` accepts the id (64 hex characters), a prefix of it, or the nickname. When a request names no
`profile`, `default` is used (or the older `padrao`, if that vault exists).

Contact: `{"id", "nick", "tc_id", "state": "pending_out"|"pending_in"|"accepted"|"blocked", "online",
"ephemeral", "unread", "queued"}`.

## Events

| ev | Fields |
|---|---|
| `net` | `state`, `progress`, `text`; `my_id` when it becomes `online`; `state: "locked"` when locking |
| `friend_online` | `id` |
| `friend_offline` | `id`, `reason` |
| `friend_request` | `id`, `note`, `friend` |
| `friend_updated` | `id`, `friend` |
| `message` | `id` (contact), `msg_id`, `time`, `text` |
| `message_state` | `id`, `msg_id`, `state` (`sent`, `delivered`) |
| `log` | `text` |

## Example

```
-> {"id":1,"op":"unlock","profile":"maou","password":"..."}
<- {"ev":"net","state":"starting","progress":0,"text":"/usr/bin/tor"}
<- {"id":1,"ok":true,"profile":"maou","contact_id":"f90c...","my_id":"tc1:...:..."}
<- {"ev":"net","state":"bootstrap","progress":45,"text":"Loading relay descriptors"}
<- {"ev":"net","state":"online","progress":100,"text":"connected to the Tor network","my_id":"tc1:..."}
<- {"ev":"friend_online","id":"9f3a..."}
```

Tested in `tests/test_daemon.c` (two daemons in direct mode: request, acceptance, presence, a message
with accents and quotes, ACK, locking, wrong password, duplicate socket).
