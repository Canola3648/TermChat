/* Comandos da UI (aceita os nomes em português e os da especificação em inglês). */
#include "ui.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#endif

const char *ui_nick(ui_t *ui, const char *id)
{
    for (int i = 0; i < ui->ncontacts; i++)
        if (!strcmp(ui->contacts[i].id, id)) return ui->contacts[i].nickname;
    return "?";
}

void ui_reload_contacts(ui_t *ui)
{
    ui->ncontacts = tc_contacts_list(ui->ctx, ui->contacts, UI_MAX_CONTACTS);
    if (ui->cur[0]) {
        int found = 0;
        for (int i = 0; i < ui->ncontacts; i++) if (!strcmp(ui->contacts[i].id, ui->cur)) found = 1;
        if (!found) { ui->cur[0] = 0; ui->nhist = 0; }
    }
    ui->dirty = 1;
}

void ui_reload_history(ui_t *ui)
{
    ui->nhist = ui->cur[0] ? tc_history(ui->ctx, ui->cur, ui->hist, UI_MAX_HIST) : 0;
    if (ui->nhist < 0) ui->nhist = 0;
    ui->dirty = 1;
}

void ui_open_chat(ui_t *ui, const char *id)
{
    if (id) snprintf(ui->cur, sizeof ui->cur, "%s", id);
    else ui->cur[0] = 0;
    ui->scroll = 0;
    if (ui->cur[0]) tc_mark_read(ui->ctx, ui->cur);
    ui_reload_contacts(ui);
    ui_reload_history(ui);
}

static int copy_clipboard(const char *s)
{
#ifdef _WIN32
    int wl = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (wl <= 0 || !OpenClipboard(NULL)) return -1;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (size_t)wl * sizeof(WCHAR));
    if (!h) { CloseClipboard(); return -1; }
    WCHAR *w = GlobalLock(h);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, wl);
    GlobalUnlock(h);
    if (!SetClipboardData(CF_UNICODETEXT, h)) { GlobalFree(h); CloseClipboard(); return -1; }
    CloseClipboard();
    return 0;
#else
    /* Wayland (wl-copy), X11 (xclip/xsel) ou, sem nenhum, a sequência OSC 52 do terminal. */
    static const char *cmds[] = { "wl-copy 2>/dev/null", "xclip -selection clipboard 2>/dev/null",
                                  "xsel --clipboard --input 2>/dev/null" };
    int first = getenv("WAYLAND_DISPLAY") ? 0 : 1;
    for (int i = first; i < 3; i++) {
        if (i > 0 && !getenv("DISPLAY")) break;
        FILE *p = popen(cmds[i], "w");
        if (!p) continue;
        fputs(s, p);
        if (pclose(p) == 0) return 0;
    }
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(s);
    char *o = malloc(n / 3 * 4 + 16);
    if (!o) return -1;
    size_t j = 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned char)s[i] << 16;
        if (i + 1 < n) v |= (unsigned char)s[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned char)s[i + 2];
        o[j++] = b64[(v >> 18) & 63];
        o[j++] = b64[(v >> 12) & 63];
        o[j++] = i + 1 < n ? b64[(v >> 6) & 63] : '=';
        o[j++] = i + 2 < n ? b64[v & 63] : '=';
    }
    o[j] = 0;
    printf("\x1b]52;c;%s\x07", o);
    fflush(stdout);
    free(o);
    return 1;   /* enviado ao terminal, mas sem confirmação */
#endif
}

void ui_help(ui_t *ui)
{
    static const char *lines[] = {
        "COMANDOS",
        "  /id                         mostra e copia o seu ID do TermChat",
        "  /add <id> [apelido] [recado] pede para adicionar um contato (Ctrl+V cola o ID)",
        "  /aceitar [apelido]          aceita um pedido de contato (/accept)",
        "  /recusar [apelido]          recusa e bloqueia o pedido (/reject)",
        "  /chat <apelido>             abre a conversa (ou use Tab)",
        "  /contatos                   lista os contatos (/contacts)",
        "  /verificar [apelido]        código de segurança para conferir por outro canal",
        "  /limpar                     apaga o histórico da conversa (/clear)",
        "  /efemero on|off             não guardar o histórico desta conversa",
        "  /renomear <apelido> <novo>  muda o apelido local de um contato",
        "  /remover <apelido>          apaga o contato e a conversa",
        "  /apelido <nome>             o nome que você sugere ao pedir contato",
        "  /tema [nome]                troca o tema; sem nome, lista",
        "  /senha                      troca a senha do cofre",
        "  /backup <arquivo>           cópia do cofre (continua cifrada)",
        "  /tor <caminho>              define onde está o executável do tor",
        "  /sair                       fecha o TermChat (/quit)",
        "",
        "Texto sem barra vai para a conversa aberta. Para começar com '/', escreva '//'.",
        "Sem recuperação de senha: se esquecer, os dados ficam ilegíveis. Faça /backup.",
    };
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) ui_log(ui, i == 0 ? LV_OK : LV_INFO, "%s", lines[i]);
}

static const char *state_name(int st)
{
    switch (st) {
    case TC_CONTACT_PENDING_OUT: return "pedido enviado";
    case TC_CONTACT_PENDING_IN: return "pedido recebido";
    case TC_CONTACT_ACCEPTED: return "contato";
    default: return "bloqueado";
    }
}

/* Contato do argumento; sem argumento, a conversa aberta (ou o único pedido pendente). */
static int pick_contact(ui_t *ui, const char *arg, tc_contact *out, int want_pending_in)
{
    if (arg && *arg) {
        if (tc_contact_find(ui->ctx, arg, out) == TC_OK) return 0;
        ui_status(ui, LV_ERR, "Contato '%s' não encontrado.", arg);
        return -1;
    }
    if (ui->cur[0] && tc_contact_find(ui->ctx, ui->cur, out) == TC_OK) return 0;
    if (want_pending_in) {
        int n = 0;
        for (int i = 0; i < ui->ncontacts; i++)
            if (ui->contacts[i].state == TC_CONTACT_PENDING_IN) { *out = ui->contacts[i]; n++; }
        if (n == 1) return 0;
    }
    ui_status(ui, LV_WARN, "Diga qual contato (apelido).");
    return -1;
}

static char *next_word(char **s)
{
    while (**s == ' ') (*s)++;
    if (!**s) return NULL;
    char *w = *s;
    while (**s && **s != ' ') (*s)++;
    if (**s) *(*s)++ = 0;
    return w;
}

static void cmd(ui_t *ui, char *line)
{
    char *p = line + 1;
    char *name = next_word(&p);
    if (!name) return;
    for (char *q = name; *q; q++) *q = (char)tolower((unsigned char)*q);
    while (*p == ' ') p++;
    char *rest = p;
    tc_contact c;
    int rc;

    if (!strcmp(name, "ajuda") || !strcmp(name, "help") || !strcmp(name, "?")) {
        ui_open_chat(ui, NULL);
        ui_help(ui);
    } else if (!strcmp(name, "id")) {
        const char *id = tc_my_id(ui->ctx);
        if (!id) { ui_status(ui, LV_WARN, "Seu ID aparece quando o Tor publicar o seu endereço (aguarde ficar online)."); return; }
        ui_open_chat(ui, NULL);
        ui_log(ui, LV_OK, "Seu ID do TermChat (passe só para quem você quer que fale com você):");
        ui_log(ui, LV_INFO, "%s", id);
        {
            int cr = copy_clipboard(id);
            ui_status(ui, LV_OK, cr == 0 ? "ID copiado para a área de transferência." :
                                 cr > 0  ? "ID mostrado no console (e enviado à área de transferência do terminal, se ele aceitar)." :
                                           "ID mostrado no console.");
        }
    } else if (!strcmp(name, "add")) {
        char *id = next_word(&p);
        char *nick = next_word(&p);
        while (*p == ' ') p++;
        if (!id) { ui_status(ui, LV_WARN, "Uso: /add <id tc1:...> [apelido] [recado]  (cole o ID com Ctrl+V)"); return; }
        char autonick[TC_MAX_NICK + 1];
        if (!nick) {   /* apelido é opcional: "contato", "contato-2"... (depois dá para /renomear) */
            snprintf(autonick, sizeof autonick, "contato");
            for (int i = 2; tc_contact_find(ui->ctx, autonick, NULL) == TC_OK && i < 1000; i++)
                snprintf(autonick, sizeof autonick, "contato-%d", i);
            nick = autonick;
        }
        if (tc_my_id(ui->ctx) && !strcmp(id, tc_my_id(ui->ctx))) {
            ui_status(ui, LV_ERR, "Esse é o SEU ID. Cole o ID do outro cofre (o que aparece com /id lá).");
            return;
        }
        rc = tc_contact_add(ui->ctx, id, nick, *p ? p : NULL);
        if (rc == TC_OK) {
            ui_reload_contacts(ui);
            if (tc_contact_find(ui->ctx, nick, &c) == TC_OK) ui_open_chat(ui, c.id);
            ui_log(ui, LV_OK, "Pedido de contato para '%s' criado.", nick);
            ui_status(ui, LV_OK, "Pedido para '%s' na fila: chega quando os dois estiverem online (pode levar 1 min).", nick);
        } else if (rc == TC_ERR_INVALID) {
            ui_status(ui, LV_ERR, "ID inválido (%d caracteres). Ele começa com tc1: e tem 113 caracteres. Use /id no outro cofre e cole aqui.",
                      (int)strlen(id));
        } else if (rc == TC_ERR_EXISTS) {
            ui_status(ui, LV_ERR, "Esse contato ou esse apelido já existe. Veja /contatos.");
        } else {
            ui_status(ui, LV_ERR, "Não deu para adicionar: %s.", tc_strerror(rc));
        }
    } else if (!strcmp(name, "aceitar") || !strcmp(name, "accept")) {
        if (pick_contact(ui, rest, &c, 1)) return;
        rc = tc_contact_accept(ui->ctx, c.id);
        if (rc == TC_OK) { ui_open_chat(ui, c.id); ui_status(ui, LV_OK, "'%s' agora é seu contato.", c.nickname); }
        else ui_status(ui, LV_ERR, "%s não tem pedido pendente.", c.nickname);
    } else if (!strcmp(name, "recusar") || !strcmp(name, "reject")) {
        if (pick_contact(ui, rest, &c, 1)) return;
        rc = tc_contact_reject(ui->ctx, c.id);
        if (rc == TC_OK) { ui_open_chat(ui, NULL); ui_status(ui, LV_OK, "Pedido recusado. Novos pedidos dessa pessoa serão ignorados."); }
        else ui_status(ui, LV_ERR, "%s não tem pedido pendente.", c.nickname);
    } else if (!strcmp(name, "chat") || !strcmp(name, "conversa")) {
        if (!*rest) { ui_status(ui, LV_WARN, "Uso: /chat <apelido>"); return; }
        if (tc_contact_find(ui->ctx, rest, &c) != TC_OK) { ui_status(ui, LV_ERR, "Contato '%s' não encontrado.", rest); return; }
        ui_open_chat(ui, c.id);
        ui_status(ui, LV_INFO, "");
    } else if (!strcmp(name, "contatos") || !strcmp(name, "contacts")) {
        ui_open_chat(ui, NULL);
        ui_log(ui, LV_OK, "CONTATOS");
        if (!ui->ncontacts) ui_log(ui, LV_DIM, "  nenhum. Use /add <id> <apelido>.");
        for (int i = 0; i < ui->ncontacts; i++) {
            tc_contact *x = &ui->contacts[i];
            ui_log(ui, LV_INFO, "  %s %-16s %-16s%s%s", x->online ? "●" : "○", x->nickname, state_name(x->state),
                   x->queued ? "  (mensagens na fila)" : "", x->ephemeral ? "  efêmero" : "");
        }
    } else if (!strcmp(name, "verificar") || !strcmp(name, "verify")) {
        if (pick_contact(ui, rest, &c, 0)) return;
        char code[64];
        if (tc_safety_code(ui->ctx, c.id, code, sizeof code) != TC_OK) return;
        ui_open_chat(ui, NULL);
        ui_log(ui, LV_OK, "Código de segurança com %s:", c.nickname);
        ui_log(ui, LV_INFO, "  %s", code);
        ui_log(ui, LV_DIM, "Confiram por outro canal (pessoalmente, ligação). Se for igual nos dois, ninguém está no meio.");
    } else if (!strcmp(name, "limpar") || !strcmp(name, "clear")) {
        if (!ui->cur[0]) { ui->ncon = 0; ui->dirty = 1; return; }
        tc_history_clear(ui->ctx, ui->cur);
        ui_reload_history(ui);
        ui_status(ui, LV_OK, "Histórico apagado (mensagens ainda na fila foram mantidas).");
    } else if (!strcmp(name, "efemero") || !strcmp(name, "efêmero") || !strcmp(name, "ephemeral")) {
        if (!ui->cur[0]) { ui_status(ui, LV_WARN, "Abra a conversa primeiro."); return; }
        int on = !strcmp(rest, "on") || !strcmp(rest, "sim");
        if (!on && strcmp(rest, "off") && strcmp(rest, "nao") && strcmp(rest, "não")) { ui_status(ui, LV_WARN, "Uso: /efemero on|off"); return; }
        tc_contact_set_ephemeral(ui->ctx, ui->cur, on);
        ui_reload_contacts(ui);
        ui_status(ui, LV_OK, on ? "Histórico desta conversa será apagado ao fechar o TermChat." : "Histórico volta a ser salvo.");
    } else if (!strcmp(name, "renomear") || !strcmp(name, "rename")) {
        char *a = next_word(&p), *b = next_word(&p);
        if (!a || !b) { ui_status(ui, LV_WARN, "Uso: /renomear <apelido> <novo>"); return; }
        if (tc_contact_find(ui->ctx, a, &c) != TC_OK) { ui_status(ui, LV_ERR, "Contato '%s' não encontrado.", a); return; }
        rc = tc_contact_rename(ui->ctx, c.id, b);
        ui_reload_contacts(ui);
        ui_status(ui, rc ? LV_ERR : LV_OK, rc ? "Não deu: %s." : "Renomeado.", tc_strerror(rc));
    } else if (!strcmp(name, "remover") || !strcmp(name, "remove")) {
        if (pick_contact(ui, rest, &c, 0)) return;
        snprintf(ui->pending_id, sizeof ui->pending_id, "%s", c.id);
        ui->prompt = PR_CONFIRM_REMOVE;
        ui_status(ui, LV_WARN, "Apagar '%s' e toda a conversa? Isso não tem volta.", c.nickname);
    } else if (!strcmp(name, "apelido") || !strcmp(name, "nick")) {
        tc_setting_set(ui->ctx, "apelido", rest);
        ui_status(ui, LV_OK, *rest ? "Seu apelido sugerido agora é '%s'." : "Apelido sugerido removido.%s", rest);
    } else if (!strcmp(name, "tema") || !strcmp(name, "theme")) {
        if (!*rest) {
            char names[32][32];
            int n = theme_list(ui->themes_dir, names, 32);
            ui_open_chat(ui, ui->cur[0] ? ui->cur : NULL);
            char all[1024] = "";
            for (int i = 0; i < n; i++) { strcat(all, i ? ", " : ""); strncat(all, names[i], sizeof all - strlen(all) - 3); }
            ui_status(ui, LV_INFO, "Temas: %s (atual: %s)", all, ui->th.name);
            return;
        }
        theme_t t;
        if (theme_load(&t, ui->themes_dir, rest) != 0) { ui_status(ui, LV_ERR, "Tema '%s' não encontrado.", rest); return; }
        ui->th = t;
        tc_setting_set(ui->ctx, "tema", rest);
        term_write("\x1b[2J", 4);
        ui_status(ui, LV_OK, "Tema '%s': %s", t.name, t.desc);
    } else if (!strcmp(name, "senha") || !strcmp(name, "password")) {
        ui->prompt = PR_OLD_PW;
        ui_status(ui, LV_INFO, "Trocar senha do cofre (Esc cancela).");
    } else if (!strcmp(name, "backup")) {
        if (!*rest) { ui_status(ui, LV_WARN, "Uso: /backup <arquivo>"); return; }
        rc = tc_backup(ui->ctx, rest);
        if (rc == TC_OK) ui_status(ui, LV_OK, "Backup salvo em %s. Para restaurar: termchat --restaurar <arquivo>.", rest);
        else ui_status(ui, LV_ERR, "Backup falhou: %s.", tc_strerror(rc));
    } else if (!strcmp(name, "tor")) {
        tc_setting_set(ui->ctx, "tor", rest);
        ui_status(ui, LV_OK, "Caminho do tor salvo. Vale na próxima vez que abrir o TermChat.");
    } else if (!strcmp(name, "sair") || !strcmp(name, "quit") || !strcmp(name, "exit")) {
        ui->running = 0;
    } else {
        ui_status(ui, LV_WARN, "Comando desconhecido: /%s (veja /ajuda)", name);
    }
}

static void wipe(char *s, size_t n) { volatile char *v = s; while (n--) *v++ = 0; }

static void handle_prompt(ui_t *ui, const char *line)
{
    switch (ui->prompt) {
    case PR_OLD_PW:
        snprintf(ui->prompt_buf[0], sizeof ui->prompt_buf[0], "%s", line);
        ui->prompt = PR_NEW_PW;
        ui_status(ui, LV_INFO, "Agora a nova senha (mínimo %d caracteres).", TC_MIN_PASSWORD);
        return;
    case PR_NEW_PW:
        if (strlen(line) < TC_MIN_PASSWORD) { ui_status(ui, LV_ERR, "Curta demais. Digite de novo."); return; }
        snprintf(ui->prompt_buf[1], sizeof ui->prompt_buf[1], "%s", line);
        ui->prompt = PR_NEW_PW2;
        return;
    case PR_NEW_PW2: {
        ui->prompt = PR_NONE;
        if (strcmp(line, ui->prompt_buf[1]) != 0) { ui_status(ui, LV_ERR, "As senhas não batem. Nada mudou."); break; }
        ui_status(ui, LV_INFO, "Trocando a senha...");
        ui_render(ui);
        int rc = tc_change_password(ui->ctx, ui->prompt_buf[0], ui->prompt_buf[1]);
        if (rc == TC_OK) ui_status(ui, LV_OK, "Senha trocada.");
        else ui_status(ui, LV_ERR, "Não trocou: %s.", tc_strerror(rc));
        break;
    }
    case PR_CONFIRM_REMOVE:
        ui->prompt = PR_NONE;
        if (line[0] == 's' || line[0] == 'S') {
            tc_contact_remove(ui->ctx, ui->pending_id);
            ui_open_chat(ui, NULL);
            ui_status(ui, LV_OK, "Contato apagado.");
        } else {
            ui_status(ui, LV_INFO, "Nada foi apagado.");
        }
        break;
    default:
        break;
    }
    for (int i = 0; i < 3; i++) wipe(ui->prompt_buf[i], sizeof ui->prompt_buf[i]);
}

void ui_submit(ui_t *ui, const char *line)
{
    if (ui->prompt != PR_NONE) { handle_prompt(ui, line); return; }
    size_t n = strlen(line);
    while (n && line[n - 1] == ' ') n--;
    const char *s = line;
    while (*s == ' ') { s++; n--; }
    if (!n) return;
    if (ui->nihist == UI_INPUT_HIST) { memmove(ui->ihist, ui->ihist + 1, sizeof ui->ihist[0] * (UI_INPUT_HIST - 1)); ui->nihist--; }
    snprintf(ui->ihist[ui->nihist++], sizeof ui->ihist[0], "%.*s", (int)n, s);
    ui->ihist_pos = ui->nihist;

    if (s[0] == '/' && s[1] != '/') {
        char buf[TC_MAX_TEXT + 1];
        snprintf(buf, sizeof buf, "%.*s", (int)n, s);
        cmd(ui, buf);
        return;
    }
    if (s[0] == '/') { s++; n--; }
    if (!ui->cur[0]) { ui_status(ui, LV_WARN, "Abra uma conversa com /chat <apelido> ou Tab para enviar mensagens."); return; }
    char buf[TC_MAX_TEXT + 1];
    snprintf(buf, sizeof buf, "%.*s", (int)n, s);
    int rc = tc_send(ui->ctx, ui->cur, buf, NULL);
    if (rc == TC_ERR_STATE) ui_status(ui, LV_WARN, "Aceite o pedido (/aceitar) antes de mandar mensagens.");
    else if (rc != TC_OK) ui_status(ui, LV_ERR, "Não enviou: %s.", tc_strerror(rc));
    ui->scroll = 0;
    ui_reload_contacts(ui);
    ui_reload_history(ui);
}
