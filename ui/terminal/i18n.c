/* Interface languages. English is the source language: every UI string is written in English
 * and wrapped in _(). This table holds the Portuguese (Brazil) translations; a string missing
 * here simply shows up in English.
 *
 * To add a language: add a LANG_xx value in ui.h, a column below and a case in ui_lang_parse().
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#endif

static int g_lang = LANG_EN;

typedef struct { const char *en, *pt; } tr_pair;

static const tr_pair PT[] = {
    /* ---- help */
    { "COMMANDS", "COMANDOS" },
    { "  /id                         show and copy your TermChat ID",
      "  /id                         mostra e copia o seu ID do TermChat" },
    { "  /add <id> [nick] [note]     ask to add a contact (Ctrl+V pastes the ID)",
      "  /add <id> [apelido] [recado] pede para adicionar um contato (Ctrl+V cola o ID)" },
    { "  /accept [nick]              accept a contact request",
      "  /accept [apelido]           aceita um pedido de contato (ou /aceitar)" },
    { "  /reject [nick]              reject and block the request",
      "  /reject [apelido]           recusa e bloqueia o pedido (ou /recusar)" },
    { "  /chat <nick>                open the conversation (or use Tab)",
      "  /chat <apelido>             abre a conversa (ou use Tab)" },
    { "  /contacts                   list contacts",
      "  /contacts                   lista os contatos (ou /contatos)" },
    { "  /verify [nick]              safety code to compare over another channel",
      "  /verify [apelido]           código de segurança para conferir por outro canal (ou /verificar)" },
    { "  /clear                      delete the open conversation's history",
      "  /clear                      apaga o histórico da conversa aberta (ou /limpar)" },
    { "  /ephemeral on|off           do not keep this conversation's history",
      "  /ephemeral on|off           não guardar o histórico desta conversa (ou /efemero)" },
    { "  /rename <nick> <new>        change a contact's local nickname",
      "  /rename <apelido> <novo>    muda o apelido local de um contato (ou /renomear)" },
    { "  /remove <nick>              delete the contact and the conversation",
      "  /remove <apelido>           apaga o contato e a conversa (ou /remover)" },
    { "  /nick <name>                the name you suggest when asking to be added",
      "  /nick <nome>                o nome que você sugere ao pedir contato (ou /apelido)" },
    { "  /theme [name]               change the theme; without a name, list them",
      "  /theme [nome]               troca o tema; sem nome, lista (ou /tema)" },
    { "  /lang en|pt                 interface language",
      "  /lang en|pt                 idioma da interface (ou /idioma)" },
    { "  /password                   change the vault password",
      "  /password                   troca a senha do cofre (ou /senha)" },
    { "  /backup <file>              copy of the vault (stays encrypted)",
      "  /backup <arquivo>           cópia do cofre (continua cifrada)" },
    { "  /tor <path>                 set where the tor executable is",
      "  /tor <caminho>              define onde está o executável do tor" },
    { "  /quit                       close TermChat",
      "  /quit                       fecha o TermChat (ou /sair)" },
    { "Text without a slash goes to the open conversation. To start with '/', type '//'.",
      "Texto sem barra vai para a conversa aberta. Para começar com '/', escreva '//'." },
    { "There is no password recovery: if you forget it, the data is unreadable. Use /backup.",
      "Sem recuperação de senha: se esquecer, os dados ficam ilegíveis. Faça /backup." },

    /* ---- commands */
    { "request sent", "pedido enviado" },
    { "request received", "pedido recebido" },
    { "contact", "contato" },
    { "blocked", "bloqueado" },
    { "Contact '%s' not found.", "Contato '%s' não encontrado." },
    { "Say which contact (nickname).", "Diga qual contato (apelido)." },
    { "Your ID appears once Tor publishes your address (wait until you are online).",
      "Seu ID aparece quando o Tor publicar o seu endereço (aguarde ficar online)." },
    { "Your TermChat ID (give it only to people you want to hear from):",
      "Seu ID do TermChat (passe só para quem você quer que fale com você):" },
    { "ID copied to the clipboard.", "ID copiado para a área de transferência." },
    { "ID shown in the console (and sent to the terminal clipboard, if it accepts it).",
      "ID mostrado no console (e enviado à área de transferência do terminal, se ele aceitar)." },
    { "ID shown in the console.", "ID mostrado no console." },
    { "Usage: /add <tc1:... id> [nick] [note]  (paste the ID with Ctrl+V)",
      "Uso: /add <id tc1:...> [apelido] [recado]  (cole o ID com Ctrl+V)" },
    { "That is YOUR ID. Paste the other vault's ID (the one /id shows there).",
      "Esse é o SEU ID. Cole o ID do outro cofre (o que aparece com /id lá)." },
    { "Contact request for '%s' created.", "Pedido de contato para '%s' criado." },
    { "Request for '%s' queued: it arrives when both of you are online (may take a minute).",
      "Pedido para '%s' na fila: chega quando os dois estiverem online (pode levar 1 min)." },
    { "Invalid ID (%d characters). It starts with tc1: and has 113 characters. Use /id on the other vault and paste it here.",
      "ID inválido (%d caracteres). Ele começa com tc1: e tem 113 caracteres. Use /id no outro cofre e cole aqui." },
    { "That contact or nickname already exists. See /contacts.",
      "Esse contato ou esse apelido já existe. Veja /contacts." },
    { "Could not add: %s.", "Não deu para adicionar: %s." },
    { "'%s' is now your contact.", "'%s' agora é seu contato." },
    { "%s has no pending request.", "%s não tem pedido pendente." },
    { "Request rejected. New requests from this person will be ignored.",
      "Pedido recusado. Novos pedidos dessa pessoa serão ignorados." },
    { "Usage: /chat <nick>", "Uso: /chat <apelido>" },
    { "CONTACTS", "CONTATOS" },
    { "  none yet. Use /add <id> [nick].", "  nenhum ainda. Use /add <id> [apelido]." },
    { "  (messages queued)", "  (mensagens na fila)" },
    { "  ephemeral", "  efêmero" },
    { "Safety code with %s:", "Código de segurança com %s:" },
    { "Compare it over another channel (in person, a call). If it matches on both sides, nobody is in the middle.",
      "Confiram por outro canal (pessoalmente, ligação). Se for igual nos dois, ninguém está no meio." },
    { "History deleted (messages still queued were kept).", "Histórico apagado (mensagens ainda na fila foram mantidas)." },
    { "Open the conversation first.", "Abra a conversa primeiro." },
    { "Usage: /ephemeral on|off", "Uso: /ephemeral on|off" },
    { "This conversation's history will be deleted when TermChat closes.",
      "O histórico desta conversa será apagado ao fechar o TermChat." },
    { "History is kept again.", "O histórico volta a ser salvo." },
    { "Usage: /rename <nick> <new>", "Uso: /rename <apelido> <novo>" },
    { "Could not rename: %s.", "Não deu para renomear: %s." },
    { "Renamed.", "Renomeado." },
    { "Delete '%s' and the whole conversation? This cannot be undone.",
      "Apagar '%s' e toda a conversa? Isso não tem volta." },
    { "Your suggested nickname is now '%s'.", "Seu apelido sugerido agora é '%s'." },
    { "Suggested nickname removed.", "Apelido sugerido removido." },
    { "Themes: %s (current: %s)", "Temas: %s (atual: %s)" },
    { "Theme '%s' not found.", "Tema '%s' não encontrado." },
    { "Theme '%s': %s", "Tema '%s': %s" },
    { "Usage: /lang en|pt", "Uso: /lang en|pt" },
    { "Language changed.", "Idioma alterado." },
    { "Change the vault password (Esc cancels).", "Trocar a senha do cofre (Esc cancela)." },
    { "Usage: /backup <file>", "Uso: /backup <arquivo>" },
    { "Backup saved to %s. To restore: termchat --restore <file>.",
      "Backup salvo em %s. Para restaurar: termchat --restore <arquivo>." },
    { "Backup failed: %s.", "O backup falhou: %s." },
    { "Tor path saved. It takes effect the next time you open TermChat.",
      "Caminho do tor salvo. Vale na próxima vez que abrir o TermChat." },
    { "Unknown command: /%s (see /help)", "Comando desconhecido: /%s (veja /help)" },
    { "Now the new password (at least %d characters).", "Agora a nova senha (mínimo de %d caracteres)." },
    { "Too short. Type it again.", "Curta demais. Digite de novo." },
    { "The passwords do not match. Nothing changed.", "As senhas não batem. Nada mudou." },
    { "Changing the password...", "Trocando a senha..." },
    { "Password changed.", "Senha trocada." },
    { "Not changed: %s.", "Não trocou: %s." },
    { "Contact deleted.", "Contato apagado." },
    { "Nothing was deleted.", "Nada foi apagado." },
    { "Open a conversation with /chat <nick> or Tab to send messages.",
      "Abra uma conversa com /chat <apelido> ou Tab para mandar mensagens." },
    { "Accept the request (/accept) before sending messages.", "Aceite o pedido (/accept) antes de mandar mensagens." },
    { "Not sent: %s.", "Não enviou: %s." },

    /* ---- main screen */
    { "you", "você" },
    { "[queued]", "[fila]" },
    { "[sent]", "[enviado]" },
    { "[delivered]", "[entregue]" },
    { "Contact request received. Use /accept or /reject.", "Pedido de contato recebido. Use /accept ou /reject." },
    { "Request sent. The conversation starts when they accept. Messages written now wait in the queue.",
      "Pedido enviado. Quando o contato aceitar, a conversa começa. Mensagens escritas agora ficam na fila." },
    { "No messages yet. Type and press Enter.", "Nenhuma mensagem ainda. Escreva e tecle Enter." },
    { "Window too small (minimum 50x12).", "Janela pequena demais (mínimo 50x12)." },
    { " profile: %s %s %s ", " perfil: %s %s %s " },
    { "no contacts.", "sem contatos." },
    { "use /add", "use /add" },
    { "waiting for acceptance", "aguardando aceite" },
    { "● online", "● online" },
    { "○ offline", "○ offline" },
    { "  queued: %d", "  fila: %d" },
    { "conversation with", "conversa com" },
    { "(Esc comes back here; Tab opens conversations)", "(Esc volta aqui; Tab abre conversas)" },
    { "%s scrolled %d lines (PgDn goes down) ", "%s rolado %d linhas (PgDn desce) " },
    { " current password: ", " senha atual: " },
    { " new password: ", " nova senha: " },
    { " repeat the new password: ", " repita a nova senha: " },
    { " confirm? (y/n): ", " confirma? (s/n): " },
    { " Tab chat  Esc console  PgUp/PgDn scroll  /help  Ctrl+Q quit ",
      " Tab conversa  Esc console  PgUp/PgDn rolar  /help  Ctrl+Q sair " },
    { "tor: starting", "tor: iniciando" },
    { "tor: error", "tor: erro" },
    { "tor: off", "tor: desligado" },

    /* ---- login, vault picker, startup check */
    { "New vault: %s", "Novo cofre: %s" },
    { "The password protects your identity, contacts and conversations on this computer.",
      "A senha protege a sua identidade, os contatos e as conversas neste PC." },
    { "There is no recovery: if you forget the password, the data is unreadable.",
      "Não existe recuperação: se esquecer a senha, os dados ficam ilegíveis." },
    { "Use /backup later to keep a copy (it stays encrypted).",
      "Use /backup depois para guardar uma cópia (que continua cifrada)." },
    { "(Esc goes back)", "(Esc volta)" },
    { "create a password: ", "crie uma senha: " },
    { "At least 8 characters. A long phrase is even better.", "Mínimo de 8 caracteres. Uma frase longa é melhor ainda." },
    { "repeat the password: ", "repita a senha: " },
    { "The two passwords do not match. Try again.", "As duas senhas não batem. Tente de novo." },
    { "Creating the vault and your identity...", "Criando o cofre e a sua identidade..." },
    { "Could not create the vault in %s: %s\n", "Não consegui criar o cofre em %s: %s\n" },
    { "Vault: %s", "Cofre: %s" },
    { "password: ", "senha: " },
    { "Opening the vault...", "Abrindo o cofre..." },
    { "Wrong password.", "Senha incorreta." },
    { "Choose a vault:", "Escolha o cofre:" },
    { "+ create a new vault", "+ criar novo cofre" },
    { "Up/Down choose, Enter opens, or type the name. Esc quits.", "↑/↓ escolhe, Enter abre, ou digite o nome. Esc sai." },
    { "name: ", "nome: " },
    { "No vault on this computer yet. Let's create the first one.", "Nenhum cofre neste PC ainda. Vamos criar o primeiro." },
    { "Create a new vault.", "Criar um cofre novo." },
    { "Give it a name (letters, digits, - and _). E.g.: personal, work.",
      "Dê um nome a ele (letras, números, - e _). Ex.: pessoal, trabalho." },
    { "(Esc goes back to the list)", "(Esc volta para a lista)" },
    { "vault name: ", "nome do cofre: " },
    { "Invalid name: use only letters, digits, - and _ (up to 32).", "Nome inválido: use só letras, números, - e _ (até 32)." },
    { "A vault with that name already exists.", "Já existe um cofre com esse nome." },
    { "No vault with that name. To create one, choose \"+ create a new vault\".",
      "Nenhum cofre com esse nome. Para criar, escolha \"+ criar novo cofre\"." },
    { "Tor found: %s", "Tor encontrado: %s" },
    { "Tor NOT found. Without it TermChat cannot connect (it only opens the history and the queue).",
      "Tor NÃO encontrado. Sem ele o TermChat não conecta (só abre o histórico e a fila)." },
    { "In the TermChat folder it lives in tools\\tor\\tor\\tor.exe.", "Na pasta do TermChat ele fica em tools\\tor\\tor\\tor.exe." },
    { "Themes found in %s", "Temas encontrados em %s" },
    { "Theme folder incomplete (%s). Using the built-in themes.", "Pasta de temas incompleta (%s). Usando os temas embutidos." },
    { "Data folder ok: %s", "Pasta de dados ok: %s" },
    { "Cannot write to %s. Check permissions or use --data <dir>.",
      "Não consigo gravar em %s. Verifique as permissões ou use --data <pasta>." },
    { "%d vault(s) on this computer: choose one on the next screen.", "%d cofre(s) neste PC: escolha na próxima tela." },
    { "No vault on this computer yet: create one on the next screen.", "Nenhum cofre neste PC ainda: crie um na próxima tela." },
    { "Vault '%s' found.", "Cofre '%s' encontrado." },
    { "Vault '%s' is new: it will be created now.", "Cofre '%s' novo: será criado agora." },
    { "[ OK ] ", "[ OK ] " },
    { "[WARN] ", "[AVISO]" },
    { "[FAIL] ", "[FALHA]" },
    { "TERMCHAT STARTUP CHECK", "VERIFICAÇÃO INICIAL DO TERMCHAT" },
    { "TermChat startup check", "Verificação inicial do TermChat" },
    { "Cannot continue. Press any key to quit.", "Não dá para continuar. Tecle qualquer tecla para sair." },
    { "Enter continues anyway, Esc quits.", "Enter continua mesmo assim, Esc sai." },
    { "All good.", "Tudo certo." },
    { "Works with limitations (see the warnings).", "Funciona com limitações (veja os avisos)." },
    { "Something essential is missing.", "Falta algo essencial." },

    /* ---- events */
    { "Online on the Tor network. Your address is published; use /id to see your ID.",
      "Online pela rede Tor. Seu endereço está publicado; use /id para ver o seu ID." },
    { "Online.", "Online." },
    { "error", "erro" },
    { "No network: %s", "Sem rede: %s" },
    { "Starting tor: %s", "Iniciando o tor: %s" },
    { "Connecting to the Tor network... %d%% %s", "Conectando à rede Tor... %d%% %s" },
    { "%s is online.", "%s está online." },
    { "%s left.", "%s saiu." },
    { "Contact request from '%s': \"%s\"", "Pedido de contato de '%s': \"%s\"" },
    { "Contact request from '%s'.", "Pedido de contato de '%s'." },
    { "  /accept %s  or  /reject %s", "  /accept %s  ou  /reject %s" },
    { "Contact request from '%s'. /accept %s or /reject %s", "Pedido de contato de '%s'. /accept %s ou /reject %s" },
    { "New message from %s (Tab or /chat %s).", "Nova mensagem de %s (Tab ou /chat %s)." },

    /* ---- keyboard, script, main */
    { "Cancelled.", "Cancelado." },
    { "Pasted text too long (limit of %d bytes).", "Texto colado grande demais (limite de %d bytes)." },
    { "Limit of %d bytes per message.", "Limite de %d bytes por mensagem." },
    { "[script] waiting: %s %s", "[roteiro] aguardando: %s %s" },
    { "Demo script finished. You can use the app normally.", "Roteiro de demonstração concluído. Pode usar o app normalmente." },
    { "Missing value for %s (see --help)\n", "Falta o valor de %s (veja --help)\n" },
    { "Unknown option: %s (see --help)\n", "Opção desconhecida: %s (veja --help)\n" },
    { "(folder)", "(pasta)" },
    { "Invalid profile name: use letters, digits, - and _.", "Nome de perfil inválido: use letras, números, - e _." },
    { "Not restored: %s%s\n", "Não restaurei: %s%s\n" },
    { " (the profile already has a vault; use --profile with a new name)",
      " (o perfil já tem cofre; use --profile com um nome novo)" },
    { "Backup restored to %s. Open it with the password that was valid when the backup was made.\n",
      "Backup restaurado em %s. Abra com a senha que valia quando o backup foi feito.\n" },
    { "Could not read the script %s\n", "Não consegui ler o roteiro %s\n" },
    { "This terminal does not support the required mode (Windows 10 or newer, or a VT terminal).",
      "Este terminal não suporta o modo necessário (Windows 10 ou mais novo, ou um terminal VT)." },
    { "Vault open. Press F1 or type /help to see the commands.", "Cofre aberto. Tecle F1 ou /help para ver os comandos." },
    { "No contacts yet: give your /id to someone, or use /add with their ID.",
      "Sem contatos ainda: passe o seu /id para alguém, ou use /add com o ID da pessoa." },
    { "tor was not found. TermChat needs it to talk to the network.",
      "O tor não foi encontrado. O TermChat precisa dele para falar com a rede." },
    { "You can still read the history and write: messages wait in the queue.",
      "Você ainda pode ler o histórico e escrever: as mensagens ficam na fila." },
    { "Closing...", "Encerrando..." },
    { "TermChat closed. See you.", "TermChat fechado. Até mais." },
    { "TermChat %s - end-to-end encrypted 1:1 chat over Tor, with no server.\n\n"
      "Usage: termchat [options]\n"
      "  --profile <name>      open this vault directly (skips the vault list)\n"
      "  --data <dir>          explicit data folder (ignores --profile)\n"
      "  --theme <name>        green-phosphor, amber, dos-blue or your own themes/<name>.ini\n"
      "  --lang en|pt          interface language (default: the system language)\n"
      "  --tor <path>          path to the tor executable\n"
      "  --restore <file>      restore a /backup into an empty profile\n"
      "  --check               only check that everything is installed (tor, themes, data folder)\n"
      "  --script <file>       demo mode: the app types the file's commands by itself\n"
      "  --help, --version\n",
      "TermChat %s - chat 1:1 cifrado de ponta a ponta, via Tor, sem servidor.\n\n"
      "Uso: termchat [opções]\n"
      "  --profile <nome>      abre direto este cofre (sem a lista de cofres)\n"
      "  --data <pasta>        pasta de dados explícita (ignora --profile)\n"
      "  --theme <nome>        green-phosphor, amber, dos-blue ou um themes/<nome>.ini seu\n"
      "  --lang en|pt          idioma da interface (padrão: o idioma do sistema)\n"
      "  --tor <caminho>       caminho do executável do tor\n"
      "  --restore <arquivo>   restaura um /backup num perfil vazio\n"
      "  --check               só confere se está tudo instalado (tor, temas, pasta de dados)\n"
      "  --script <arquivo>    modo demonstração: o app digita sozinho os comandos do arquivo\n"
      "  --help, --version     (os nomes em português, como --perfil, também funcionam)\n" },

    /* ---- core texts (libtermchat speaks English) */
    { "wrong password", "senha incorreta" },
    { "not found", "não encontrado" },
    { "already exists", "já existe" },
    { "tor not found", "tor não encontrado" },
    { "failed to control tor", "falha ao controlar o tor" },
    { "invalid data", "dado inválido" },
    { "disk read/write error", "erro de leitura/escrita no disco" },
    { "this profile has no vault yet", "este perfil ainda não tem cofre" },
    { "operation not allowed right now", "operação não permitida agora" },
    { "password too short (minimum 8 characters)", "senha curta demais (mínimo 8 caracteres)" },
    { "Install the Tor Expert Bundle (https://www.torproject.org/download/tor/), "
      "unpack it and put the tor.exe folder on PATH, or run with --tor <path to tor.exe>.",
      "Instale o Tor Expert Bundle (https://www.torproject.org/download/tor/), "
      "descompacte e coloque a pasta do tor.exe no PATH, ou rode com --tor <caminho do tor.exe>." },
    { "Install tor with 'brew install tor' or run with --tor <path>.",
      "Instale o tor com 'brew install tor' ou rode com --tor <caminho>." },
    { "Install tor with your package manager (e.g. 'sudo apt install tor') or run with --tor <path>.",
      "Instale o tor pelo gerenciador de pacotes (ex.: 'sudo apt install tor') ou rode com --tor <caminho>." },
    { "send error", "erro ao enviar" },
    { "encryption error", "erro de cifra" },
    { "malformed message", "mensagem malformada" },
    { "contact left", "o contato saiu" },
    { "invalid frame (possible tampering)", "quadro inválido (possível adulteração)" },
    { "contact identity does not match", "a identidade do contato não confere" },
    { "general SOCKS failure", "falha geral do SOCKS" },
    { "contact unreachable (offline?)", "contato inalcançável (offline?)" },
    { "connection refused", "conexão recusada" },
    { "Tor timed out", "tempo esgotado no Tor" },
    { "failed to connect through Tor", "falha ao conectar pelo Tor" },
    { "SOCKS refused", "o SOCKS recusou" },
    { "invalid SOCKS reply", "resposta SOCKS inválida" },
    { "invalid frame", "quadro inválido" },
    { "tor stopped responding", "o tor parou de responder" },
    { "tor stopped", "o tor parou" },
    { "connected to the Tor network", "conectado à rede Tor" },
    { "timed out", "tempo esgotado" },
    { "no response", "sem resposta" },
    { "could not connect", "não conectou" },
    { "too much data", "excesso de dados" },
    { "connection closed", "conexão encerrada" },
    { "could not open a local port", "não consegui abrir uma porta local" },
    { "tor refused to publish the onion service", "o tor recusou publicar o serviço onion" },
    { "connecting to the Tor network", "conectando à rede Tor" },
    { "direct mode (test)", "modo direto (teste)" },
    { "tor exited during startup (see %s)", "o tor fechou ao iniciar (veja %s)" },
    { "tor did not open its control port", "o tor não abriu a porta de controle" },
    { "tor refused authentication", "o tor recusou a autenticação" },

    /* ---- stock theme descriptions */
    { "Old terminal green phosphor", "Fósforo verde de terminal antigo" },
    { "1980s amber monitor", "Monitor âmbar dos anos 80" },
    { "Blue DOS editor screen", "Tela azul de editor do DOS" },
};

const char *tr(const char *en)
{
    if (!en || g_lang == LANG_EN) return en;
    for (size_t i = 0; i < sizeof PT / sizeof PT[0]; i++)
        if (!strcmp(PT[i].en, en)) return PT[i].pt;
    return en;
}

void ui_lang_set(int lang) { g_lang = lang == LANG_PT ? LANG_PT : LANG_EN; }
int  ui_lang_get(void) { return g_lang; }

int ui_lang_parse(const char *s)
{
    if (!s) return -1;
    char low[8] = "";
    for (int i = 0; s[i] && i < 7; i++) low[i] = (char)tolower((unsigned char)s[i]);
    if (!strncmp(low, "en", 2)) return LANG_EN;
    if (!strncmp(low, "pt", 2)) return LANG_PT;
    return -1;
}

/* System language: Portuguese if Windows/the locale says so, English otherwise. */
int ui_lang_detect(void)
{
#ifdef _WIN32
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE ? LANG_PT : LANG_EN;
#else
    const char *vars[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (int i = 0; i < 3; i++) {
        const char *v = getenv(vars[i]);
        if (v && *v) return !strncmp(v, "pt", 2) ? LANG_PT : LANG_EN;
    }
    return LANG_EN;
#endif
}
