# TermChat: specification and architecture (v0.4)

> v0.4 (2026-12-10): the project is now officially in English, with a Portuguese (Brazil) interface;
> GPL-3.0 license. v0.3 (2026-12-06): open decisions closed, password-protected local vault, profiles
> and backup, handshake defined, UI without curses. The reference implementation lives in this
> repository (`core/`, `ui/terminal/`, `daemon/`).

**1:1** chat over **Tor**, with **end-to-end encryption**, **no server**, and history stored **only on
each user's computer**. Written in **C**, cross-platform (Linux, Windows, macOS). First interface: a
retro terminal. Custom interfaces can be plugged in.

---

## 1. Goals and non-goals

**Goals**
- Direct conversation between two computers, each with its own `.onion` address.
- Nobody but the two participants can read the messages (neither Tor nor the network).
- Messages to an offline contact wait in a local queue and are delivered when both are online.
- A core that is independent from the interface: anyone can write another UI.

**Non-goals (for now)**
- Groups, voice/video calls, large file transfers.
- Syncing the same user across several devices.
- A relay ("mailbox") server for offline messages.

---

## 2. Threat model

| Protects against | Does not protect against |
|---|---|
| The ISP / network seeing who you talk to or the content | A compromised computer on either side (malware, keylogger) |
| Finding out any participant's real IP address | The contact deciding to leak the conversation |
| Reading messages copied from the disk without the password | Someone who already knows your `.onion` seeing **when** you are online |
| Someone impersonating a contact (mutual key authentication) | Global traffic-correlation attacks against Tor |
| Reading old conversations if a session key leaks (per-session forward secrecy) | A weak local password |

Practical consequence: a user's address should only be shared with people they want to hear from.

---

## 3. Architecture overview

```
+---------------------------+      +---------------------------+
|  UI (terminal, Spartanos, |      |  custom UI                |
|  other...)                |      |  (any language)           |
+-------------+-------------+      +-------------+-------------+
              | C API (libtermchat.h)            | local IPC (termchatd)
+-------------v----------------------------------v-------------+
|                      libtermchat (core)                      |
|  contacts | sessions | outbox | cryptography | storage       |
+-------------+-----------------------------------+------------+
              | control port + SOCKS5             | encrypted file
        +-----v------+                      +-----v------+
        |  tor       |  <== Tor network ==> |  disk      |
        +------------+                      +------------+
```

- **libtermchat**: a C library with no screen code at all.
- **tor**: the official executable, **installed on the user's system** or shipped next to the program
  (`tools/tor/`). The app starts and controls that `tor`; we do not reimplement Tor.
- **UI**: uses the core's public API and only draws and reads the keyboard.

---

## 4. Identity and contacts

Each user has:
- An Ed25519 **identity key** (libsodium), generated on first run.
- A permanent **v3 onion service**, created with `ADD_ONION` on Tor's control port. The onion key is
  kept in the encrypted storage and reused on every start.

**TermChat ID** (what you give to the other person, 113 characters):
```
tc1:<56-char-onion-address>:<base32-identity-key>
```
Example in the UI: `/add tc1:abcd...xyz:mfrgg...`

**Adding a contact**
1. A types B's ID and, optionally, a local nickname. B shows up as "request sent" on A's side.
2. When both are online, A connects to B's onion and sends `CONTACT_REQ`.
3. B sees the request in the UI (with A's ID) and accepts or rejects it.
4. Accepted: both become contacts. Rejected or ignored: A learns nothing beyond "pending".
5. Connections from non-contacts may only send `CONTACT_REQ`; anything else drops the connection.
   Requests are rate-limited per hour to prevent spam.

Optional verification: the UI shows a short **safety code** (a hash of both identity keys) for both
sides to compare over another channel.

---

## 5. Network and Tor

- On startup the app looks for `tor` in this order: `--tor <path>`, the `/tor` setting saved in the
  vault, the `TERMCHAT_TOR` variable, `PATH`, and finally a `tools/tor/` folder next to the program
  (portable install). If none is found it shows per-system install instructions and stays offline:
  the history can be read and messages can be written, and they wait in the queue.
- The app starts `tor` with its own `DataDirectory` (`<profile>/tor`), `ControlPort auto` and
  `SocksPort auto` on localhost, cookie authentication and `TAKEOWNERSHIP` (if TermChat exits or
  crashes, tor exits with it).
- Publishing the onion: the first time `ADD_ONION NEW:ED25519-V3`, and the returned key goes into the
  vault; afterwards `ADD_ONION ED25519-V3:<key> Flags=DiscardPK Port=7777,127.0.0.1:<local-port>`.
  The onion lives as long as the control connection is open.
- Outgoing connection to a contact: SOCKS5 to `<onion>.onion:7777`.
- One connection per pair of contacts. If both connect at the same time, the one started by the side
  with the smaller identity key wins (a deterministic rule).
- **Reconnection**: while the app is open it tries to connect to every contact with a pending queue or
  an unknown status, with growing delays (30 s, 1 min, 2 min... up to 15 min). When a contact connects,
  their queue is sent immediately.
- A thin socket layer hides the differences between POSIX and Winsock.

---

## 6. Peer-to-peer protocol

### 6.1 Frames
Each frame on the wire: `[length: u16 big-endian][encrypted data]`.
After the handshake the encrypted content of every frame is always a multiple of **1024 bytes** (the
real text carries a length prefix and zero padding) to hide message sizes. During the handshake frames
have a fixed size.

### 6.2 Handshake (mutual authentication + session key)
**Decided:** a handshake on top of libsodium following **SIGMA-I** (the model used by IKEv2), with the
same three-message pattern as Noise XX. No home-made cryptography: only X25519, Ed25519, BLAKE2b and
XChaCha20-Poly1305. No extra dependency (Noise-C was dropped to keep the Windows build simple).

```
1. I -> R : version | e_i
2. R -> I : e_r | AEAD_r2i( id_r | Sig_r("TC1-R" | h | id_r) )
3. I -> R : AEAD_i2r( id_i | Sig_i("TC1-I" | h | id_i) )
   h = BLAKE2b("TermChat-hs-v1" | version | e_i | e_r)
```
- The handshake AEAD keys come from `crypto_kx` (X25519 + BLAKE2b) between the ephemeral keys. Only
  whoever did the DH exchange can open or produce the identities, which plays the role of the SIGMA MAC
  and prevents a man in the middle from swapping identities.
- Each side signs the transcript with its long-term Ed25519 key: mutual authentication. The initiator
  checks that the identity matches the contact it called **before** revealing its own. The responder
  looks the identity up in its contact list (unknown = `CONTACT_REQ` only).
- Transport keys = BLAKE2b(kx output, "TC1-transport" | h | id_r | id_i). Fresh ephemerals on every
  connection: **per-session forward secrecy**.
- Transport: `crypto_secretstream_xchacha20poly1305`, one stream per direction, rekeyed every 128
  frames. Any tampered frame drops the connection.
- Tested in `tests/test_proto.c` (happy path, swapped identity and tampering on every message).

### 6.3 Messages (inside the session)
| Type | Content |
|---|---|
| `CONTACT_REQ` | sender's onion address, suggested nickname, optional short note |
| `CONTACT_ACCEPT` | empty (sent on every connection between contacts; idempotent) |
| `CONTACT_REJECT` | reserved: in practice whoever rejects sends nothing, and the other side only sees "pending" |
| `MSG` | id (random 128 bits), sender's time, UTF-8 text (max. 4 KB) |
| `ACK` | id of the message received and stored |
| `PING` / `PONG` | keep the connection alive |
| `BYE` | clean close |

Delivery: the sender only removes a message from the outbox when it gets the `ACK`. The receiver
ignores a repeated `id` (no duplicates on resend).

If both add each other at the same time, one side's `CONTACT_REQ` reaches a side that is already in
"request sent" and both become contacts right away. Whoever rejects a request blocks that identity:
new requests from it are ignored without an answer.

---

## 7. Offline queue

- A message to an offline contact is stored in the encrypted **outbox** with the "queued" state.
- When the connection opens, the queue is sent in order; the state becomes "sent" and, with the `ACK`,
  "delivered".
- In the UI: `[queued]`, `[sent]`, `[delivered]`.
- Queued messages survive closing the app.
- **Decided: no expiry.** A message stays in the queue until it is delivered or the user deletes the
  conversation or the contact. You can write to someone who has not accepted the request yet: it goes
  out once they accept.
- Connection attempts: 30 s, 1 min, 2 min... up to 15 min, for every accepted contact or pending
  request. Sending a new message tries right away.

---

## 8. Local storage, vault and profiles

**Logging in = unlocking the local vault.** There is no account and no server: "logging in" means
unlocking the files on this computer.

- One folder per profile: `%APPDATA%\TermChat\<profile>\` (Windows) and `~/.termchat/<profile>/`
  (Linux/macOS). `--profile work` opens another identity, other contacts and another vault directly.
  `--data <dir>` points to any folder (e.g. a USB stick).
- **Choosing the vault on startup:** without `--profile`, the app lists the vaults on this computer
  (arrow keys or typing the name) and offers "+ create a new vault", where the user names the vault.
  Only then does it ask for the password (Esc goes back to the list). The list shows vault names to
  whoever opens the app; the content stays protected by the password (accepted by the user).
- **Mandatory password** (decided), at least 8 characters. When a vault is created the app asks for the
  password twice.
- `vault.tcv`: a random 256-bit **master key**, wrapped (XChaCha20-Poly1305) by a key derived from the
  password with **Argon2id** (`crypto_pwhash`, MODERATE level: 256 MB, 3 passes). Changing the password
  (`/password`) only rewraps the master key; the data is not re-encrypted.
- **No recovery.** If the password is forgotten, the data is unreadable. The app says so when creating
  the vault.
- `termchat.db`: **SQLite** (bundled amalgamation). Every record is encrypted with XChaCha20-Poly1305
  under a subkey of the master key, with associated data that binds the record to its table and key
  (records cannot be swapped around). Lookup keys are keyed BLAKE2b hashes (blind index). Without the
  password the file reveals neither content, nicknames nor the contact list (only how many records
  exist). `secure_delete` is on.
- Tables: `kv` (identity, onion key, settings), `contacts`, `messages` (the outbox is the sent messages
  in the "queued" or "sent" state).
- **Backup:** `/backup <file>` writes a single file with the vault and the database, still encrypted
  with the current password. `termchat --restore <file> [--profile name]` restores it into an empty
  profile. Restoring the same backup on two computers at the same time is not supported (the same
  identity in two places).
- Options: delete a conversation (`/clear`), delete a contact (`/remove`), ephemeral history per
  contact (`/ephemeral on`: the conversation is deleted when the app opens and closes; anything still
  queued is kept).
- Tested in `tests/test_store.c` (wrong password, password change, backup and restore, and a check that
  no text appears in clear in the file).

---

## 9. Core API for UIs

The UI never touches the network, Tor or the disk. It only calls the API and reacts to events. The
full, commented API is in [`include/libtermchat.h`](../include/libtermchat.h). Summary:

```c
/* vault and profiles */
int  tc_default_data_dir(const char *profile, char *out, size_t outlen);
int  tc_vault_exists(const char *data_dir);
int  tc_profiles_list(char names[][TC_PROFILE_MAX], int max);
int  tc_vault_create(const char *data_dir, const char *password);
int  tc_restore(const char *backup_file, const char *data_dir);
int  tc_open(tc_ctx **out, const char *data_dir, const char *password);
void tc_close(tc_ctx *ctx);
int  tc_change_password(tc_ctx *ctx, const char *old_pw, const char *new_pw);
int  tc_backup(tc_ctx *ctx, const char *dest_file);

/* network */
int  tc_start(tc_ctx *ctx, tc_event_cb cb, void *user);  /* starts tor and publishes the onion */
int  tc_poll(tc_ctx *ctx, int timeout_ms);                /* runs the event loop */
const char *tc_my_id(tc_ctx *ctx);                        /* "tc1:<onion>:<key>" */

/* contacts */
int  tc_contact_add(tc_ctx *ctx, const char *tc_id, const char *nickname, const char *note);
int  tc_contact_accept / tc_contact_reject / tc_contact_remove(tc_ctx *ctx, const char *contact_id);
int  tc_contact_rename, tc_contact_set_ephemeral, tc_contacts_list, tc_contact_find, tc_safety_code;

/* messages */
int  tc_send(tc_ctx *ctx, const char *contact_id, const char *text, char out_msg_id[33]);
int  tc_history(tc_ctx *ctx, const char *contact_id, tc_message *out, int max);
int  tc_history_clear(tc_ctx *ctx, const char *contact_id);
```

Events: `TC_EV_STATUS` (tor starting / connecting with % / online / error), `TC_EV_CONTACT_ONLINE`,
`TC_EV_CONTACT_OFFLINE`, `TC_EV_CONTACT_REQUEST`, `TC_EV_CONTACT_UPDATED`, `TC_EV_MESSAGE`,
`TC_EV_MESSAGE_STATE` (queued → sent → delivered) and `TC_EV_LOG`.

- Event loop with `tc_poll`, on a single thread, with no mandatory threads. That way any UI (terminal,
  GUI, Spartanos) fits into its own loop. The terminal UI calls `tc_poll(ctx, 30)` and then reads the
  keyboard.
- A contact is identified by the hex of its identity key (`contact_id`); the nickname is only local.
- The core speaks English (`tc_strerror`, event texts); UIs translate them if they want.
- **UIs in other processes:** `termchatd` (Linux/macOS) exposes the same API over a local Unix socket
  with one JSON message per line. Protocol in [DAEMON.md](DAEMON.md). This is how the Lobby uses
  TermChat.

---

## 10. Terminal UI (reference)

- **Decided:** no ncurses/PDCurses. A small layer of its own (`ui/terminal/term.c`) uses ANSI/VT codes
  with 24-bit color and raw keyboard input. It works in the Windows 10/11 console, Windows Terminal,
  and Linux/macOS terminals, with no extra dependency.
- **Languages:** English is the source language; every string goes through `_()` and
  `ui/terminal/i18n.c` holds the Portuguese (Brazil) translation. The language follows the system
  (Windows UI language, or `LC_ALL`/`LC_MESSAGES`/`LANG`), and can be set with `--lang en|pt` or
  `/lang en|pt` (saved in the vault).
- Startup: vault list, then the login screen, which creates the vault (password twice, with the
  no-recovery warning) or asks for the password (5 attempts).
- Layout: a border with the title, profile and Tor status; contacts on the left (`●` online, `○`
  offline, `?` pending, `(n)` unread); conversation or console on the right; a status line; the command
  line at the bottom.
- Sent messages show `[queued]`, `[sent]` or `[delivered]`.
- Keys: `Enter` sends, `Tab`/`Shift+Tab` switch conversation, `Esc` goes back to the console,
  `PgUp`/`PgDn` scroll, `↑`/`↓` recall commands, `F1` help, `Ctrl+V`/`Shift+Insert` paste, `Ctrl+Q`
  quits.
- Commands: `/id` (shows and copies), `/add <id> [nick] [note]`, `/accept`, `/reject`, `/chat <nick>`,
  `/contacts`, `/verify`, `/clear`, `/ephemeral on|off`, `/rename`, `/remove`, `/nick <name>`,
  `/theme [name]`, `/lang en|pt`, `/password`, `/backup <file>`, `/tor <path>`, `/quit`. The
  Portuguese names from earlier versions (`/aceitar`, `/contatos`, ...) are still accepted.
- **Themes** in `themes/*.ini` (`#RRGGBB` colors, the 10 border characters and the lines of the ASCII
  header). `green-phosphor`, `amber` and `dos-blue` ship with it and are also built into the program in
  case the folder is missing. The chosen theme is saved in the vault. The old names (`fosforo-verde`,
  `ambar`, `dos-azul`) and the Portuguese `.ini` keys still work.
- **Startup check:** on launch it checks that tor is found, the themes are there and the data folder is
  writable; if something is missing it says what and how to fix it before the login. `termchat --check`
  only prints the report.
- **Script mode** (`--script <file>`): the app types the file's lines by itself, for demos and tests.
- The terminal UI is the official example of how to use the API.

---

## 11. Project layout

```
TermChat/
  CMakeLists.txt
  LICENSE                    GPL-3.0
  README.md, README.pt-BR.md
  QUICKSTART.txt, QUICKSTART.pt-BR.txt
  docs/SPEC.md, docs/DAEMON.md
  include/libtermchat.h      public API
  core/                      libtermchat: util, sock, store, proto, tor, api (+ compat.c)
  ui/terminal/               main, term, view, commands, theme, i18n
  daemon/                    termchatd (Linux/macOS) + systemd user service
  themes/                    .ini themes (read next to the executable)
  termchat.exe               written to the root by the build: copying the folder = taking the app
  tests/                     test_store, test_proto, test_e2e, test_daemon (ctest) and tor_smoke (manual)
  third_party/               libsodium (prebuilt MinGW) and sqlite (amalgamation), verified
  tools/tor/                 official tor.exe + licenses (found automatically; not in the repository)
```

Dependencies: **libsodium**, **SQLite**. Runtime requirement: **tor**. Built with **CMake** (Windows:
GCC MinGW-w64 + Ninja; Linux: GCC/Clang).

---

## 12. Implementation order

1. ✓ CMake skeleton + socket layer + encrypted storage (with tests).
2. ✓ Tor control: start, publish the onion, connect through SOCKS5.
3. ✓ Handshake and encrypted frames, tested between instances on the same machine.
4. ✓ Contacts, messages, ACK and offline queue.
5. ✓ Public API + terminal UI with themes.
6. Real test between two different computers over Tor (`tor_smoke` already tests two instances over
   Tor on one machine).
7. ✓ Linux: builds and passes the tests (Dec 2026); `termchatd` with `test_daemon`.
8. ✓ English as the official language, Portuguese interface, GPL-3.0.

---

## 13. Decisions

Closed:
- Own handshake on top of libsodium (SIGMA-I), no Noise-C.
- Mandatory password on open.
- Queue without expiry.
- UI without curses, with its own ANSI layer.
- English is the project's official language; the interface also speaks Portuguese (Brazil).
- License: GPL-3.0-or-later.

Still open:
- Spartanos integration comes after stage 3.
- A Windows installer.
- An external security audit.
