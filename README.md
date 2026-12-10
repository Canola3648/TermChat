# TermChat

**End-to-end encrypted 1:1 chat over Tor, with no server, in a retro terminal.**

Every person gets their own `.onion` address and talks directly to their contacts through the Tor
network. Messages are encrypted end to end, history lives only on each person's computer inside a
password-protected vault, and messages to someone who is offline wait in a local queue until both of
you are online.

[Leia em português](README.pt-BR.md) · [Specification](docs/SPEC.md) · [Daemon protocol](docs/DAEMON.md)

```
┌─ TermChat 0.1.0 ──────────────────────────────── profile: personal ─ tor: online ─┐
│ CONTACTS (2)       │  conversation with alice  ● online                            │
│                    │ [21:04] alice> hi! did it arrive?                             │
│ ● alice            │ [21:04] you> loud and clear, over Tor [delivered]             │
│ ○ bob (1)          │                                                               │
├────────────────────┴───────────────────────────────────────────────────────────────┤
│ alice is online.                                                                   │
│ > _                                                                                │
└─ Tab chat  Esc console  PgUp/PgDn scroll  /help  Ctrl+Q quit ──────────────────────┘
```

## Features

- **Peer to peer over Tor.** No server and no accounts: each vault publishes its own onion service, and
  your ID (`tc1:<onion>:<key>`) is all someone needs to reach you. Your IP address stays hidden.
- **End-to-end encryption.** Mutual authentication with Ed25519 identity keys, a SIGMA-I handshake over
  X25519, fresh keys for every connection (forward secrecy) and XChaCha20-Poly1305 frames padded to
  1024-byte blocks to hide message sizes. Only well-known libsodium constructions.
- **Encrypted local vault.** The password goes through Argon2id and unlocks a random master key; every
  record in the SQLite database is encrypted. There is no recovery, by design. `/backup` makes an
  encrypted copy.
- **Offline queue.** Write to someone who is offline; it is delivered (and acknowledged) when you both
  are online.
- **Several vaults per computer.** Pick one from a list when the app opens, or create a new one with
  its own name.
- **Retro terminal UI** with themes (`green-phosphor`, `amber`, `dos-blue`, or your own `.ini`).
- **English and Portuguese.** The interface follows the system language; change it with `--lang en|pt`
  or `/lang`.
- **Core separated from the UI.** `libtermchat` is a small C library with an event loop; the terminal UI
  is just one client, and `termchatd` exposes the same API to other processes over a local socket.

## Quick start (Windows)

Copy the whole folder to the computer and run `termchat.exe`. It already ships with the official Tor
Expert Bundle in `tools\tor\`. Step by step: [QUICKSTART.txt](QUICKSTART.txt).

1. Create a vault and a password (there is no password recovery).
2. Wait for `tor: online` at the top, then type `/id`: your ID is shown and copied.
3. Send your ID to the other person over a channel you trust. One of you runs `/add <their ID>`;
   the other one gets the request and runs `/accept`.
4. Press `Tab` to open the conversation and type. `/verify` shows a safety code to compare.

`/help` (or F1) lists every command. To only check the installation: `termchat --check`.

## Building

### Windows

GCC MinGW-w64 (e.g. WinLibs), CMake and Ninja. libsodium and SQLite are already in `third_party/`.

```powershell
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
```

`termchat.exe` is written to the project root, next to `themes\` and `tools\tor\`, so the folder can be
copied to another computer as is. The Tor Expert Bundle is not in the repository: download it from
[torproject.org](https://www.torproject.org/download/tor/) and unpack it into `tools\tor\`, or install
tor anywhere on `PATH`.

### Linux (Debian 12/13)

```sh
sudo apt install build-essential cmake ninja-build libsodium-dev tor
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
sudo cmake --install build --prefix /usr/local   # optional: termchat on PATH, themes in share/termchat
```

On Linux the data lives in `~/.termchat/<profile>`. The system tor (`/usr/bin/tor`) is found
automatically; TermChat starts its own tor instance, separate from the system `tor` service. `/id` copies
with `wl-copy`, `xclip` or `xsel`, or falls back to the terminal's OSC 52 sequence.

## Finding tor

TermChat needs **tor**. It looks, in this order, at `--tor <path>`, the path saved with `/tor`, the
`TERMCHAT_TOR` variable, `PATH`, and `tools/tor/tor/tor(.exe)` next to the program.

## Command line

```
termchat [--profile <name>] [--data <dir>] [--theme <name>] [--lang en|pt] [--tor <path>]
         [--restore <file>] [--check] [--script <file>]
```

The Portuguese option and command names from earlier versions (`--perfil`, `/aceitar`, ...) still work.

## Tests

- `test_store`: vault, password, backup, and that nothing is readable on disk.
- `test_proto`: handshake (swapped identity, tampering) and padded frames.
- `test_e2e`: three instances on one machine talking over local TCP (request, acceptance, offline
  queue, rejection, fake identity).
- `test_daemon` (Linux/macOS): two `termchatd` instances over the JSON protocol.
- `tor_smoke` (manual, needs internet): two instances talking for real over the Tor network.

## Security notes

TermChat protects message content and your IP address from the network, and the history from anyone who
copies your files without the password. It does not protect against a compromised computer, a contact
who leaks the conversation, or someone who already knows your ID noticing when you are online. See the
threat model in [docs/SPEC.md](docs/SPEC.md). The code has not been audited yet.

## License

TermChat is free software under the [GNU General Public License v3.0 or later](LICENSE).
Bundled third-party code keeps its own license: libsodium (ISC) and SQLite (public domain) in
`third_party/`, and the Tor Expert Bundle in `tools/tor/` (see `tools/tor/licenses/`).
