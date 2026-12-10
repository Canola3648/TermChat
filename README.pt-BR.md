# TermChat (português)

**Chat 1 para 1 pela rede Tor, cifrado de ponta a ponta, sem servidor, num terminal retrô.**

Cada pessoa tem o próprio endereço `.onion` e fala direto com os contatos pela rede Tor. As mensagens
são cifradas de ponta a ponta, o histórico fica só no computador de cada um, dentro de um cofre com
senha, e mensagens para quem está offline esperam numa fila local até os dois estarem online.

A documentação oficial do projeto está em inglês: [README.md](README.md), [especificação](docs/SPEC.md).
O aplicativo fala português: ele segue o idioma do sistema, e dá para trocar com `--lang pt` ou `/lang pt`.

## Começo rápido (Windows)

Copie a pasta inteira para o computador e abra o `termchat.exe`. Ela já traz o Tor oficial em
`tools\tor\`. Passo a passo: [QUICKSTART.pt-BR.txt](QUICKSTART.pt-BR.txt).

1. Crie um cofre e uma senha (não existe recuperação de senha).
2. Espere aparecer `tor: online` no topo e digite `/id`: o seu ID aparece e é copiado.
3. Mande o seu ID para a outra pessoa por um canal de confiança. Um dos dois usa `/add <ID do outro>`;
   o outro recebe o pedido e usa `/accept` (ou `/aceitar`).
4. Tecle `Tab` para abrir a conversa e escreva. `/verify` mostra um código de segurança para conferir.

`/help` (ou F1) lista todos os comandos. Os nomes antigos em português (`/aceitar`, `/contatos`,
`--perfil`, ...) continuam funcionando. Para só conferir a instalação: `termchat --check`.

## Compilar

Veja a seção *Building* do [README.md](README.md): no Windows, GCC MinGW-w64, CMake e Ninja; no Linux,
`libsodium-dev`, `cmake`, `ninja-build` e `tor`.

## Licença

Software livre sob a [GNU GPL v3.0 ou posterior](LICENSE).
