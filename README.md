# TermChat

Chat 1 para 1 pela rede Tor, cifrado de ponta a ponta, sem servidor, com cara de terminal antigo.
Cada pessoa tem o próprio endereço `.onion`; o histórico fica só no PC de cada um, dentro de um cofre com senha.

A especificação completa está em [docs/SPEC.md](docs/SPEC.md).

## Compilar (Windows)

Precisa de GCC MinGW-w64 (ex.: WinLibs), CMake e Ninja. libsodium e SQLite já estão em `third_party/`.

```powershell
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
```

O `termchat.exe` é gerado na raiz do projeto, ao lado de `themes\` e `tools\tor\`.
Para levar a outro PC basta copiar a pasta inteira (veja o [LEIAME.txt](LEIAME.txt)).

## Compilar (Linux, Debian 12/13)

```sh
sudo apt install build-essential cmake ninja-build libsodium-dev tor
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
sudo cmake --install build --prefix /usr/local   # opcional: termchat no PATH e temas em share/termchat
```

No Linux o `termchat` também é gerado na raiz do projeto. Os dados ficam em `~/.termchat/<perfil>`.
O tor do sistema (`/usr/bin/tor`) é achado sozinho; o TermChat sobe uma instância própria, separada do
serviço `tor` do sistema. O `/id` copia com `wl-copy`, `xclip` ou `xsel`; sem eles, usa a sequência OSC 52 do terminal.

## Rodar

O TermChat precisa do **tor**. Ele procura nesta ordem: `--tor <caminho>`, o caminho salvo com `/tor`,
a variável `TERMCHAT_TOR`, o `PATH` e `tools\tor\tor\tor.exe` ao lado do programa (já incluso nesta pasta).
Ao abrir, uma verificação inicial avisa se faltar o tor, os temas ou permissão na pasta de dados.

```powershell
.\termchat.exe
.\termchat.exe --perfil trabalho --tema ambar
.\termchat.exe --verificar
```

Na primeira vez ele cria o cofre (a senha não tem recuperação). Depois:

1. `/id` mostra e copia o seu ID (`tc1:...`). Mande para quem vai falar com você.
2. `/add <id da pessoa> <apelido>` pede para adicionar. Ela vê o pedido e usa `/aceitar`.
3. `Tab` abre a conversa. Mensagens para quem está offline ficam na fila e saem quando os dois estiverem online.
4. `/verificar` mostra um código para vocês conferirem por outro canal.

`/ajuda` lista todos os comandos. `/backup <arquivo>` guarda uma cópia do cofre; `--restaurar <arquivo>` devolve.

## Testes

- `test_store`: cofre, senha, backup, e que nada fica legível no disco.
- `test_proto`: handshake (identidade trocada, adulteração) e quadros com preenchimento.
- `test_e2e`: três instâncias no mesmo PC falando direto por TCP local (pedido, aceite, fila offline, recusa, identidade falsa).
- `tor_smoke` (manual, precisa de internet): duas instâncias conversando de verdade pela rede Tor.
