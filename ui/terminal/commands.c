/* UI commands. English names are the official ones; the Portuguese names still work.
 * SPDX-License-Identifier: GPL-3.0-or-later */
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
    /* Wayland (wl-copy), X11 (xclip/xsel) or, with none of them, the terminal's OSC 52 sequence. */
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
    return 1;   /* sent to the terminal, but not confirmed */
#endif
}

void ui_help(ui_t *ui)
{
    static const char *lines[] = {
        "COMMANDS",
        "  /id                         show and copy your TermChat ID",
        "  /add <id> [nick] [note]     ask to add a contact (Ctrl+V pastes the ID)",
        "  /accept [nick]              accept a contact request",
        "  /reject [nick]              reject and block the request",
        "  /chat <nick>                open the conversation (or use Tab)",
        "  /contacts                   list contacts",
        "  /verify [nick]              safety code to compare over another channel",
        "  /clear                      delete the open conversation's history",
        "  /ephemeral on|off           do not keep this conversation's history",
        "  /rename <nick> <new>        change a contact's local nickname",
        "  /remove <nick>              delete the contact and the conversation",
        "  /nick <name>                the name you suggest when asking to be added",
        "  /theme [name]               change the theme; without a name, list them",
        "  /lang en|pt                 interface language",
        "  /password                   change the vault password",
        "  /backup <file>              copy of the vault (stays encrypted)",
        "  /tor <path>                 set where the tor executable is",
        "  /quit                       close TermChat",
        "",
        "Text without a slash goes to the open conversation. To start with '/', type '//'.",
        "There is no password recovery: if you forget it, the data is unreadable. Use /backup.",
    };
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++)
        ui_log(ui, i == 0 ? LV_OK : LV_INFO, "%s", lines[i][0] ? _(lines[i]) : "");
}

static const char *state_name(int st)
{
    switch (st) {
    case TC_CONTACT_PENDING_OUT: return _("request sent");
    case TC_CONTACT_PENDING_IN: return _("request received");
    case TC_CONTACT_ACCEPTED: return _("contact");
    default: return _("blocked");
    }
}

/* Contact named in the argument; with no argument, the open conversation (or the only pending request). */
static int pick_contact(ui_t *ui, const char *arg, tc_contact *out, int want_pending_in)
{
    if (arg && *arg) {
        if (tc_contact_find(ui->ctx, arg, out) == TC_OK) return 0;
        ui_status(ui, LV_ERR, _("Contact '%s' not found."), arg);
        return -1;
    }
    if (ui->cur[0] && tc_contact_find(ui->ctx, ui->cur, out) == TC_OK) return 0;
    if (want_pending_in) {
        int n = 0;
        for (int i = 0; i < ui->ncontacts; i++)
            if (ui->contacts[i].state == TC_CONTACT_PENDING_IN) { *out = ui->contacts[i]; n++; }
        if (n == 1) return 0;
    }
    ui_status(ui, LV_WARN, _("Say which contact (nickname)."));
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

static int is(const char *name, const char *a, const char *b, const char *c)
{
    return !strcmp(name, a) || (b && !strcmp(name, b)) || (c && !strcmp(name, c));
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

    if (is(name, "help", "ajuda", "?")) {
        ui_open_chat(ui, NULL);
        ui_help(ui);
    } else if (is(name, "id", NULL, NULL)) {
        const char *id = tc_my_id(ui->ctx);
        if (!id) { ui_status(ui, LV_WARN, _("Your ID appears once Tor publishes your address (wait until you are online).")); return; }
        ui_open_chat(ui, NULL);
        ui_log(ui, LV_OK, _("Your TermChat ID (give it only to people you want to hear from):"));
        ui_log(ui, LV_INFO, "%s", id);
        int cr = copy_clipboard(id);
        ui_status(ui, LV_OK, cr == 0 ? _("ID copied to the clipboard.") :
                             cr > 0  ? _("ID shown in the console (and sent to the terminal clipboard, if it accepts it).") :
                                       _("ID shown in the console."));
    } else if (is(name, "add", "adicionar", NULL)) {
        char *id = next_word(&p);
        char *nick = next_word(&p);
        while (*p == ' ') p++;
        if (!id) { ui_status(ui, LV_WARN, _("Usage: /add <tc1:... id> [nick] [note]  (paste the ID with Ctrl+V)")); return; }
        char autonick[TC_MAX_NICK + 1];
        if (!nick) {   /* the nickname is optional: "contact", "contact-2"... (use /rename later) */
            snprintf(autonick, sizeof autonick, "%s", _("contact"));
            for (int i = 2; tc_contact_find(ui->ctx, autonick, NULL) == TC_OK && i < 1000; i++)
                snprintf(autonick, sizeof autonick, "%s-%d", _("contact"), i);
            nick = autonick;
        }
        if (tc_my_id(ui->ctx) && !strcmp(id, tc_my_id(ui->ctx))) {
            ui_status(ui, LV_ERR, _("That is YOUR ID. Paste the other vault's ID (the one /id shows there)."));
            return;
        }
        rc = tc_contact_add(ui->ctx, id, nick, *p ? p : NULL);
        if (rc == TC_OK) {
            ui_reload_contacts(ui);
            if (tc_contact_find(ui->ctx, nick, &c) == TC_OK) ui_open_chat(ui, c.id);
            ui_log(ui, LV_OK, _("Contact request for '%s' created."), nick);
            ui_status(ui, LV_OK, _("Request for '%s' queued: it arrives when both of you are online (may take a minute)."), nick);
        } else if (rc == TC_ERR_INVALID) {
            ui_status(ui, LV_ERR, _("Invalid ID (%d characters). It starts with tc1: and has 113 characters. Use /id on the other vault and paste it here."),
                      (int)strlen(id));
        } else if (rc == TC_ERR_EXISTS) {
            ui_status(ui, LV_ERR, _("That contact or nickname already exists. See /contacts."));
        } else {
            ui_status(ui, LV_ERR, _("Could not add: %s."), _(tc_strerror(rc)));
        }
    } else if (is(name, "accept", "aceitar", NULL)) {
        if (pick_contact(ui, rest, &c, 1)) return;
        rc = tc_contact_accept(ui->ctx, c.id);
        if (rc == TC_OK) { ui_open_chat(ui, c.id); ui_status(ui, LV_OK, _("'%s' is now your contact."), c.nickname); }
        else ui_status(ui, LV_ERR, _("%s has no pending request."), c.nickname);
    } else if (is(name, "reject", "recusar", NULL)) {
        if (pick_contact(ui, rest, &c, 1)) return;
        rc = tc_contact_reject(ui->ctx, c.id);
        if (rc == TC_OK) { ui_open_chat(ui, NULL); ui_status(ui, LV_OK, _("Request rejected. New requests from this person will be ignored.")); }
        else ui_status(ui, LV_ERR, _("%s has no pending request."), c.nickname);
    } else if (is(name, "chat", "conversa", NULL)) {
        if (!*rest) { ui_status(ui, LV_WARN, _("Usage: /chat <nick>")); return; }
        if (tc_contact_find(ui->ctx, rest, &c) != TC_OK) { ui_status(ui, LV_ERR, _("Contact '%s' not found."), rest); return; }
        ui_open_chat(ui, c.id);
        ui_status(ui, LV_INFO, "");
    } else if (is(name, "contacts", "contatos", NULL)) {
        ui_open_chat(ui, NULL);
        ui_log(ui, LV_OK, "%s", _("CONTACTS"));
        if (!ui->ncontacts) ui_log(ui, LV_DIM, "%s", _("  none yet. Use /add <id> [nick]."));
        for (int i = 0; i < ui->ncontacts; i++) {
            tc_contact *x = &ui->contacts[i];
            ui_log(ui, LV_INFO, "  %s %-16s %-16s%s%s", x->online ? "●" : "○", x->nickname, state_name(x->state),
                   x->queued ? _("  (messages queued)") : "", x->ephemeral ? _("  ephemeral") : "");
        }
    } else if (is(name, "verify", "verificar", NULL)) {
        if (pick_contact(ui, rest, &c, 0)) return;
        char code[64];
        if (tc_safety_code(ui->ctx, c.id, code, sizeof code) != TC_OK) return;
        ui_open_chat(ui, NULL);
        ui_log(ui, LV_OK, _("Safety code with %s:"), c.nickname);
        ui_log(ui, LV_INFO, "  %s", code);
        ui_log(ui, LV_DIM, "%s", _("Compare it over another channel (in person, a call). If it matches on both sides, nobody is in the middle."));
    } else if (is(name, "clear", "limpar", NULL)) {
        if (!ui->cur[0]) { ui->ncon = 0; ui->dirty = 1; return; }
        tc_history_clear(ui->ctx, ui->cur);
        ui_reload_history(ui);
        ui_status(ui, LV_OK, _("History deleted (messages still queued were kept)."));
    } else if (is(name, "ephemeral", "efemero", "efêmero")) {
        if (!ui->cur[0]) { ui_status(ui, LV_WARN, _("Open the conversation first.")); return; }
        int on = !strcmp(rest, "on") || !strcmp(rest, "yes") || !strcmp(rest, "sim");
        if (!on && strcmp(rest, "off") && strcmp(rest, "no") && strcmp(rest, "nao") && strcmp(rest, "não")) {
            ui_status(ui, LV_WARN, _("Usage: /ephemeral on|off"));
            return;
        }
        tc_contact_set_ephemeral(ui->ctx, ui->cur, on);
        ui_reload_contacts(ui);
        ui_status(ui, LV_OK, on ? _("This conversation's history will be deleted when TermChat closes.") : _("History is kept again."));
    } else if (is(name, "rename", "renomear", NULL)) {
        char *a = next_word(&p), *b = next_word(&p);
        if (!a || !b) { ui_status(ui, LV_WARN, _("Usage: /rename <nick> <new>")); return; }
        if (tc_contact_find(ui->ctx, a, &c) != TC_OK) { ui_status(ui, LV_ERR, _("Contact '%s' not found."), a); return; }
        rc = tc_contact_rename(ui->ctx, c.id, b);
        ui_reload_contacts(ui);
        if (rc) ui_status(ui, LV_ERR, _("Could not rename: %s."), _(tc_strerror(rc)));
        else ui_status(ui, LV_OK, "%s", _("Renamed."));
    } else if (is(name, "remove", "remover", NULL)) {
        if (pick_contact(ui, rest, &c, 0)) return;
        snprintf(ui->pending_id, sizeof ui->pending_id, "%s", c.id);
        ui->prompt = PR_CONFIRM_REMOVE;
        ui_status(ui, LV_WARN, _("Delete '%s' and the whole conversation? This cannot be undone."), c.nickname);
    } else if (is(name, "nick", "apelido", NULL)) {
        tc_setting_set(ui->ctx, "apelido", rest);   /* setting key kept for existing vaults */
        if (*rest) ui_status(ui, LV_OK, _("Your suggested nickname is now '%s'."), rest);
        else ui_status(ui, LV_OK, "%s", _("Suggested nickname removed."));
    } else if (is(name, "theme", "tema", NULL)) {
        if (!*rest) {
            char names[32][32];
            int n = theme_list(ui->themes_dir, names, 32);
            char all[1024] = "";
            for (int i = 0; i < n; i++) { strcat(all, i ? ", " : ""); strncat(all, names[i], sizeof all - strlen(all) - 3); }
            ui_status(ui, LV_INFO, _("Themes: %s (current: %s)"), all, ui->th.name);
            return;
        }
        theme_t t;
        if (theme_load(&t, ui->themes_dir, rest) != 0) { ui_status(ui, LV_ERR, _("Theme '%s' not found."), rest); return; }
        ui->th = t;
        tc_setting_set(ui->ctx, "tema", t.name);
        term_write("\x1b[2J", 4);
        ui_status(ui, LV_OK, _("Theme '%s': %s"), t.name, _(t.desc));
    } else if (is(name, "lang", "idioma", "language")) {
        int l = ui_lang_parse(rest);
        if (l < 0) { ui_status(ui, LV_WARN, "%s", _("Usage: /lang en|pt")); return; }
        ui_lang_set(l);
        tc_setting_set(ui->ctx, "lang", l == LANG_PT ? "pt" : "en");
        ui_status(ui, LV_OK, "%s", _("Language changed."));
    } else if (is(name, "password", "senha", NULL)) {
        ui->prompt = PR_OLD_PW;
        ui_status(ui, LV_INFO, "%s", _("Change the vault password (Esc cancels)."));
    } else if (is(name, "backup", NULL, NULL)) {
        if (!*rest) { ui_status(ui, LV_WARN, "%s", _("Usage: /backup <file>")); return; }
        rc = tc_backup(ui->ctx, rest);
        if (rc == TC_OK) ui_status(ui, LV_OK, _("Backup saved to %s. To restore: termchat --restore <file>."), rest);
        else ui_status(ui, LV_ERR, _("Backup failed: %s."), _(tc_strerror(rc)));
    } else if (is(name, "tor", NULL, NULL)) {
        tc_setting_set(ui->ctx, "tor", rest);
        ui_status(ui, LV_OK, "%s", _("Tor path saved. It takes effect the next time you open TermChat."));
    } else if (is(name, "quit", "sair", "exit")) {
        ui->running = 0;
    } else {
        ui_status(ui, LV_WARN, _("Unknown command: /%s (see /help)"), name);
    }
}

static void wipe(char *s, size_t n) { volatile char *v = s; while (n--) *v++ = 0; }

static void handle_prompt(ui_t *ui, const char *line)
{
    switch (ui->prompt) {
    case PR_OLD_PW:
        snprintf(ui->prompt_buf[0], sizeof ui->prompt_buf[0], "%s", line);
        ui->prompt = PR_NEW_PW;
        ui_status(ui, LV_INFO, _("Now the new password (at least %d characters)."), TC_MIN_PASSWORD);
        return;
    case PR_NEW_PW:
        if (strlen(line) < TC_MIN_PASSWORD) { ui_status(ui, LV_ERR, "%s", _("Too short. Type it again.")); return; }
        snprintf(ui->prompt_buf[1], sizeof ui->prompt_buf[1], "%s", line);
        ui->prompt = PR_NEW_PW2;
        return;
    case PR_NEW_PW2: {
        ui->prompt = PR_NONE;
        if (strcmp(line, ui->prompt_buf[1]) != 0) { ui_status(ui, LV_ERR, "%s", _("The passwords do not match. Nothing changed.")); break; }
        ui_status(ui, LV_INFO, "%s", _("Changing the password..."));
        ui_render(ui);
        int rc = tc_change_password(ui->ctx, ui->prompt_buf[0], ui->prompt_buf[1]);
        if (rc == TC_OK) ui_status(ui, LV_OK, "%s", _("Password changed."));
        else ui_status(ui, LV_ERR, _("Not changed: %s."), _(tc_strerror(rc)));
        break;
    }
    case PR_CONFIRM_REMOVE:
        ui->prompt = PR_NONE;
        if (line[0] == 'y' || line[0] == 'Y' || line[0] == 's' || line[0] == 'S') {
            tc_contact_remove(ui->ctx, ui->pending_id);
            ui_open_chat(ui, NULL);
            ui_status(ui, LV_OK, "%s", _("Contact deleted."));
        } else {
            ui_status(ui, LV_INFO, "%s", _("Nothing was deleted."));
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
    if (!ui->cur[0]) { ui_status(ui, LV_WARN, "%s", _("Open a conversation with /chat <nick> or Tab to send messages.")); return; }
    char buf[TC_MAX_TEXT + 1];
    snprintf(buf, sizeof buf, "%.*s", (int)n, s);
    int rc = tc_send(ui->ctx, ui->cur, buf, NULL);
    if (rc == TC_ERR_STATE) ui_status(ui, LV_WARN, "%s", _("Accept the request (/accept) before sending messages."));
    else if (rc != TC_OK) ui_status(ui, LV_ERR, _("Not sent: %s."), _(tc_strerror(rc)));
    ui->scroll = 0;
    ui_reload_contacts(ui);
    ui_reload_history(ui);
}
