/* TermChat: retro terminal UI.
 *
 *   termchat [--profile name] [--data dir] [--theme name] [--tor path] [--restore file] [--lang en|pt]
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <time.h>
#  include <unistd.h>
#endif

static void usage(void)
{
    printf(_("TermChat %s - end-to-end encrypted 1:1 chat over Tor, with no server.\n\n"
             "Usage: termchat [options]\n"
             "  --profile <name>      open this vault directly (skips the vault list)\n"
             "  --data <dir>          explicit data folder (ignores --profile)\n"
             "  --theme <name>        green-phosphor, amber, dos-blue or your own themes/<name>.ini\n"
             "  --lang en|pt          interface language (default: the system language)\n"
             "  --tor <path>          path to the tor executable\n"
             "  --restore <file>      restore a /backup into an empty profile\n"
             "  --check               only check that everything is installed (tor, themes, data folder)\n"
             "  --script <file>       demo mode: the app types the file's commands by itself\n"
             "  --help, --version\n"), TC_VERSION);
}

static void exe_dir(char *out, size_t n)
{
#ifdef _WIN32
    DWORD l = GetModuleFileNameA(NULL, out, (DWORD)n);
    if (l == 0 || l >= n) { snprintf(out, n, "."); return; }
#else
    ssize_t l = readlink("/proc/self/exe", out, n - 1);
    if (l <= 0) { snprintf(out, n, "."); return; }
    out[l] = 0;
#endif
    char *a = strrchr(out, '/'), *b = strrchr(out, '\\');
    char *s = a > b ? a : b;
    if (s) *s = 0;
}

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

/* ------------------------------------------------------------ login screen */
static int header_width(const theme_t *T)
{
    int w = 0;
    for (int i = 0; i < T->nheader; i++) if (utf8_len(T->header[i]) > w) w = utf8_len(T->header[i]);
    return w;
}

static void login_draw(ui_t *ui, const char **msg, int nmsg, const char *label, const char *input, int masked,
                       const char *err)
{
    theme_t *T = &ui->th;
    int W, H;
    term_size(&W, &H);
    char buf[8192];
    size_t o = 0;
#define P(...) do { int _n = snprintf(buf + o, sizeof buf - o, __VA_ARGS__); if (_n > 0) o += (size_t)_n; if (o >= sizeof buf) o = sizeof buf - 1; } while (0)
    P("\x1b[?25l\x1b[48;2;%u;%u;%um\x1b[2J", T->bg.r, T->bg.g, T->bg.b);
    int top = H / 2 - (T->nheader + nmsg + 6) / 2;
    if (top < 0) top = 0;
    int row = top;
    P("\x1b[38;2;%u;%u;%um", T->hi.r, T->hi.g, T->hi.b);
    for (int i = 0; i < T->nheader; i++) {
        int col = (W - header_width(T)) / 2;
        if (col < 0) col = 0;
        P("\x1b[%d;%dH%s", ++row, col + 1, T->header[i]);
    }
    row++;
    P("\x1b[38;2;%u;%u;%um", T->fg.r, T->fg.g, T->fg.b);
    for (int i = 0; i < nmsg; i++) {
        int col = (W - utf8_len(msg[i])) / 2;
        P("\x1b[%d;%dH%s", ++row, (col < 0 ? 0 : col) + 1, msg[i]);
    }
    row += 2;
    int col = (W - 44) / 2;
    if (col < 0) col = 0;
    P("\x1b[%d;%dH\x1b[38;2;%u;%u;%um%s", row, col + 1, T->hi.r, T->hi.g, T->hi.b, label);
    P("\x1b[38;2;%u;%u;%um", T->fg.r, T->fg.g, T->fg.b);
    int n = utf8_len(input);
    if (masked) for (int i = 0; i < n && i < 40; i++) P("*");
    else P("%s", input);
    if (err && *err) {
        int ec = (W - utf8_len(err)) / 2;
        P("\x1b[%d;%dH\x1b[38;2;%u;%u;%um%s", row + 2, (ec < 0 ? 0 : ec) + 1, T->err.r, T->err.g, T->err.b, err);
    }
    P("\x1b[%d;%dH", row, col + 1 + utf8_len(label) + (n < 40 ? n : 40));
    P("\x1b[?25h");
    term_write(buf, o);
#undef P
}

/* Reads one line on the login screen. Returns 0 ok, -1 Esc, -2 quit. */
static int login_read(ui_t *ui, const char **msg, int nmsg, const char *label, char *out, size_t outlen,
                      int masked, const char *err)
{
    size_t len = 0;
    out[0] = 0;
    login_draw(ui, msg, nmsg, label, out, masked, err);
    for (;;) {
        int k = term_key();
        if (k == K_NONE) { sleep_ms(20); continue; }
        if (k == K_ENTER) return 0;
        if (k == K_ESC) return -1;
        if (k == K_CTRL_C || k == K_CTRL_Q) return -2;
        if (k == K_BACKSPACE && len) { len = utf8_prev(out, len); out[len] = 0; }
        else if (k == K_CTRL_U) { len = 0; out[0] = 0; }
        else if (k == K_PASTE) {
            const char *p = term_paste_text();
            for (; *p && *p != '\r' && *p != '\n' && len + 1 < outlen; p++) out[len++] = *p;
            out[len] = 0;
        }
        else if (k >= 0x20 && k < 0x110000) {
            char e[4];
            size_t n = utf8_encode((uint32_t)k, e);
            if (len + n < outlen) { memcpy(out + len, e, n); len += n; out[len] = 0; }
        }
        login_draw(ui, msg, nmsg, label, out, masked, err);
    }
}

static void wipe(char *s, size_t n) { volatile char *v = s; while (n--) *v++ = 0; }

/* Opens (or creates) the vault in ui->data_dir. 0 = open, 1 = back to the list, -1 = quit. */
static int do_login(ui_t *ui)
{
    char pw[256], pw2[256];
    const char *err = "";
    int r;
    if (!tc_vault_exists(ui->data_dir)) {
        char title[160];
        snprintf(title, sizeof title, _("New vault: %s"), ui->profile);
        const char *msg[] = {
            title,
            _("The password protects your identity, contacts and conversations on this computer."),
            _("There is no recovery: if you forget the password, the data is unreadable."),
            _("Use /backup later to keep a copy (it stays encrypted)."),
            _("(Esc goes back)"),
        };
        if (ui->auto_pw[0]) { snprintf(pw, sizeof pw, "%s", ui->auto_pw); snprintf(pw2, sizeof pw2, "%s", ui->auto_pw); }
        else
        for (;;) {
            if ((r = login_read(ui, msg, 5, _("create a password: "), pw, sizeof pw, 1, err))) return r == -1 ? 1 : -1;
            if (strlen(pw) < TC_MIN_PASSWORD) { err = _("At least 8 characters. A long phrase is even better."); continue; }
            if ((r = login_read(ui, msg, 5, _("repeat the password: "), pw2, sizeof pw2, 1, ""))) { wipe(pw, sizeof pw); return r == -1 ? 1 : -1; }
            if (strcmp(pw, pw2) != 0) { err = _("The two passwords do not match. Try again."); continue; }
            break;
        }
        const char *wait[] = { _("Creating the vault and your identity...") };
        login_draw(ui, wait, 1, "", "", 0, "");
        int rc = tc_vault_create(ui->data_dir, pw);
        if (rc != TC_OK) {
            wipe(pw, sizeof pw); wipe(pw2, sizeof pw2);
            term_restore();
            fprintf(stderr, _("Could not create the vault in %s: %s\n"), ui->data_dir, _(tc_strerror(rc)));
            exit(1);
        }
        int orc = tc_open(&ui->ctx, ui->data_dir, pw);
        wipe(pw, sizeof pw); wipe(pw2, sizeof pw2);
        return orc == TC_OK ? 0 : -1;
    }
    char who[200];
    snprintf(who, sizeof who, _("Vault: %s"), ui->profile);
    const char *msg[] = { who, _("(Esc goes back)") };
    for (int tries = 0; tries < 5; tries++) {
        if (ui->auto_pw[0] && tries == 0) snprintf(pw, sizeof pw, "%s", ui->auto_pw);
        else if ((r = login_read(ui, msg, 2, _("password: "), pw, sizeof pw, 1, err))) return r == -1 ? 1 : -1;
        const char *wait[] = { _("Opening the vault...") };
        login_draw(ui, wait, 1, "", "", 0, "");
        int rc = tc_open(&ui->ctx, ui->data_dir, pw);
        wipe(pw, sizeof pw);
        if (rc == TC_OK) return 0;
        err = rc == TC_ERR_PASSWORD ? _("Wrong password.") : _(tc_strerror(rc));
    }
    return -1;
}

static void set_profile(ui_t *ui, const char *name)
{
    snprintf(ui->profile, sizeof ui->profile, "%s", name);
    tc_default_data_dir(name, ui->data_dir, sizeof ui->data_dir);
}

/* ------------------------------------------------------------ vault picker */
static void pick_draw(ui_t *ui, char names[][TC_PROFILE_MAX], int n, int sel, const char *typed, const char *err)
{
    theme_t *T = &ui->th;
    int W, H;
    term_size(&W, &H);
    char buf[16384];
    size_t o = 0;
#define P(...) do { int _n = snprintf(buf + o, sizeof buf - o, __VA_ARGS__); if (_n > 0) o += (size_t)_n; if (o >= sizeof buf) o = sizeof buf - 1; } while (0)
#define C(c) P("\x1b[38;2;%u;%u;%um", (c).r, (c).g, (c).b)
#define BG(c) P("\x1b[48;2;%u;%u;%um", (c).r, (c).g, (c).b)
    P("\x1b[?25l");
    BG(T->bg);
    P("\x1b[2J");
    int items = n + 1;
    int top = H / 2 - (T->nheader + items + 8) / 2;
    if (top < 0) top = 0;
    int row = top;
    C(T->hi);
    for (int i = 0; i < T->nheader; i++) {
        int col = (W - header_width(T)) / 2;
        P("\x1b[%d;%dH%s", ++row, (col < 0 ? 0 : col) + 1, T->header[i]);
    }
    row += 2;
    int col = (W - 40) / 2;
    if (col < 1) col = 1;
    C(T->fg);
    P("\x1b[%d;%dH%s", row++, col, _("Choose a vault:"));
    row++;
    int maxshow = H - row - 6;
    if (maxshow < 3) maxshow = 3;
    int first = sel >= maxshow ? sel - maxshow + 1 : 0;
    for (int i = first; i < items && i < first + maxshow; i++) {
        P("\x1b[%d;%dH", row++, col);
        if (i == sel) { BG(T->sel); C(T->hi); P(" > "); }
        else { C(T->fg); P("   "); }
        if (i < n) P("%-34s", names[i]);
        else {
            if (i != sel) C(T->dim);
            const char *nv = _("+ create a new vault");
            P("%s%*s", nv, 34 - utf8_len(nv) > 0 ? 34 - utf8_len(nv) : 0, "");
        }
        BG(T->bg);
    }
    row++;
    C(T->dim);
    P("\x1b[%d;%dH%s", row++, col, _("Up/Down choose, Enter opens, or type the name. Esc quits."));
    if (err && *err) { C(T->err); P("\x1b[%d;%dH%s", row, col, err); }
    row++;
    C(T->hi);
    P("\x1b[%d;%dH%s", row, col, _("name: "));
    C(T->fg);
    P("%s\x1b[?25h", typed);
    term_write(buf, o);
#undef P
#undef C
#undef BG
}

/* 0 = chosen (ui->profile/data_dir set), -1 = quit. */
static int pick_profile(ui_t *ui)
{
    char names[64][TC_PROFILE_MAX];
    int n = tc_profiles_list(names, 64);
    int sel = 0;
    char typed[TC_PROFILE_MAX] = "";
    const char *err = "";
    int creating = (n == 0);
    for (;;) {
        if (creating) {
            char nm[64];
            const char *msg[] = {
                n == 0 ? _("No vault on this computer yet. Let's create the first one.") : _("Create a new vault."),
                _("Give it a name (letters, digits, - and _). E.g.: personal, work."),
                n == 0 ? "" : _("(Esc goes back to the list)"),
            };
            int r = login_read(ui, msg, 3, _("vault name: "), nm, sizeof nm, 0, err);
            if (r == -2 || (r == -1 && n == 0)) return -1;
            if (r == -1) { creating = 0; err = ""; continue; }
            if (!tc_profile_name_valid(nm)) { err = _("Invalid name: use only letters, digits, - and _ (up to 32)."); continue; }
            char dir[1024];
            tc_default_data_dir(nm, dir, sizeof dir);
            if (tc_vault_exists(dir)) { err = _("A vault with that name already exists."); continue; }
            set_profile(ui, nm);
            return 0;
        }
        pick_draw(ui, names, n, sel, typed, err);
        int k;
        while ((k = term_key()) == K_NONE) sleep_ms(20);
        err = "";
        if (k == K_UP) { sel = (sel + n) % (n + 1); typed[0] = 0; }
        else if (k == K_DOWN || k == K_TAB) { sel = (sel + 1) % (n + 1); typed[0] = 0; }
        else if (k == K_ESC) { if (typed[0]) typed[0] = 0; else return -1; }
        else if (k == K_CTRL_C || k == K_CTRL_Q) return -1;
        else if (k == K_BACKSPACE) { size_t l = strlen(typed); if (l) typed[l - 1] = 0; }
        else if (k == K_ENTER) {
            if (typed[0]) {
                int hit = -1;
                for (int i = 0; i < n; i++) if (!strcmp(names[i], typed)) hit = i;
                if (hit < 0) { err = _("No vault with that name. To create one, choose \"+ create a new vault\"."); continue; }
                sel = hit;
            }
            if (sel == n) { creating = 1; err = ""; continue; }
            set_profile(ui, names[sel]);
            return 0;
        } else if (k > 0x20 && k < 0x80 && strlen(typed) + 1 < sizeof typed) {
            size_t l = strlen(typed);
            typed[l] = (char)k;
            typed[l + 1] = 0;
            /* jump to the first name that starts with what was typed */
            for (int i = 0; i < n; i++) if (!strncmp(names[i], typed, l + 1)) { sel = i; break; }
        }
    }
}

/* ------------------------------------------------------------ startup check */
typedef struct { int lv; char text[1200]; } chk_item;
enum { CHK_OK, CHK_INFO, CHK_WARN, CHK_FAIL };

static int file_ok(const char *dir, const char *name)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}

/* Returns the worst level found. */
static int basecheck(ui_t *ui, const char *tor_hint, chk_item *it, int *n)
{
    tc_env_report r;
    int worst = CHK_OK;
    *n = 0;
#define ADD(lv_, ...) do { it[*n].lv = (lv_); snprintf(it[*n].text, sizeof it[0].text, __VA_ARGS__); \
                           if ((lv_) > worst) { worst = (lv_); } (*n)++; } while (0)
    tc_check_environment(ui->data_dir, tor_hint, &r);
    if (r.tor_ok) ADD(CHK_OK, _("Tor found: %s"), r.tor_path);
    else {
        ADD(CHK_WARN, "%s", _("Tor NOT found. Without it TermChat cannot connect (it only opens the history and the queue)."));
        ADD(CHK_INFO, "%s", _(tc_tor_help()));
#ifdef _WIN32
        ADD(CHK_INFO, "%s", _("In the TermChat folder it lives in tools\\tor\\tor\\tor.exe."));
#endif
    }
    int themes = file_ok(ui->themes_dir, "green-phosphor.ini") + file_ok(ui->themes_dir, "amber.ini") +
                 file_ok(ui->themes_dir, "dos-blue.ini");
    if (themes == 3) ADD(CHK_OK, _("Themes found in %s"), ui->themes_dir);
    else ADD(CHK_WARN, _("Theme folder incomplete (%s). Using the built-in themes."), ui->themes_dir);
    if (r.data_ok) ADD(CHK_OK, _("Data folder ok: %s"), ui->data_dir);
    else ADD(CHK_FAIL, _("Cannot write to %s. Check permissions or use --data <dir>."), ui->data_dir);
    if (!ui->profile[0]) {
        char nm[64][TC_PROFILE_MAX];
        int np = tc_profiles_list(nm, 64);
        if (np) ADD(CHK_INFO, _("%d vault(s) on this computer: choose one on the next screen."), np);
        else ADD(CHK_INFO, "%s", _("No vault on this computer yet: create one on the next screen."));
    } else {
        ADD(CHK_INFO, r.vault_exists ? _("Vault '%s' found.") : _("Vault '%s' is new: it will be created now."), ui->profile);
    }
#undef ADD
    return worst;
}

static const char *chk_mark(int lv)
{
    return lv == CHK_OK ? _("[ OK ] ") : lv == CHK_WARN ? _("[WARN] ") : lv == CHK_FAIL ? _("[FAIL] ") : "       ";
}

static void check_draw(ui_t *ui, chk_item *it, int n, int worst)
{
    theme_t *T = &ui->th;
    int W, H;
    term_size(&W, &H);
    char buf[16384];
    size_t o = 0;
#define P(...) do { int _n = snprintf(buf + o, sizeof buf - o, __VA_ARGS__); if (_n > 0) o += (size_t)_n; if (o >= sizeof buf) o = sizeof buf - 1; } while (0)
#define C(c) P("\x1b[38;2;%u;%u;%um", (c).r, (c).g, (c).b)
    P("\x1b[?25l\x1b[48;2;%u;%u;%um\x1b[2J", T->bg.r, T->bg.g, T->bg.b);
    int row = 2, col = 3;
    C(T->hi);
    P("\x1b[%d;%dH%s %s", row, col, _("TERMCHAT STARTUP CHECK"), TC_VERSION);
    row += 2;
    for (int i = 0; i < n && row < H - 3; i++) {
        rgb c = it[i].lv == CHK_OK ? T->hi : it[i].lv == CHK_WARN ? T->warn : it[i].lv == CHK_FAIL ? T->err : T->dim;
        C(c);
        P("\x1b[%d;%dH%s ", row, col, chk_mark(it[i].lv));
        C(it[i].lv == CHK_INFO ? T->dim : T->fg);
        /* simple wrap at the screen width */
        const char *s = it[i].text;
        int width = W - col - 10;
        if (width < 20) width = 20;
        int first = 1;
        while (*s && row < H - 3) {
            size_t take = utf8_offset(s, width);
            if (s[take]) { size_t sp = take; while (sp > 0 && s[sp] != ' ') sp--; if (sp > 0) take = sp; }
            if (!first) P("\x1b[%d;%dH", row, col + 8);
            P("%.*s", (int)take, s);
            s += take;
            while (*s == ' ') s++;
            row++;
            first = 0;
        }
    }
    row++;
    C(worst == CHK_FAIL ? T->err : T->warn);
    P("\x1b[%d;%dH%s", row, col, worst == CHK_FAIL ? _("Cannot continue. Press any key to quit.")
                                                   : _("Enter continues anyway, Esc quits."));
    P("\x1b[?25h");
    term_write(buf, o);
#undef C
#undef P
}

/* 0 = go on, -1 = quit */
static int basecheck_screen(ui_t *ui, const char *tor_hint)
{
    chk_item it[12];
    int n;
    int worst = basecheck(ui, tor_hint, it, &n);
    if (worst <= CHK_INFO) return 0;
    check_draw(ui, it, n, worst);
    for (;;) {
        int k = term_key();
        if (k == K_NONE) { sleep_ms(30); continue; }
        if (k == K_RESIZE) { check_draw(ui, it, n, worst); continue; }
        if (worst == CHK_FAIL) return -1;
        if (k == K_ENTER) return 0;
        if (k == K_ESC || k == K_CTRL_C || k == K_CTRL_Q) return -1;
    }
}

static int basecheck_print(ui_t *ui, const char *tor_hint)
{
    chk_item it[12];
    int n;
    int worst = basecheck(ui, tor_hint, it, &n);
    printf("%s %s\n\n", _("TermChat startup check"), TC_VERSION);
    for (int i = 0; i < n; i++) printf("%s %s\n", chk_mark(it[i].lv), it[i].text);
    printf("\n%s\n", worst <= CHK_INFO ? _("All good.") : worst == CHK_WARN ? _("Works with limitations (see the warnings).")
                                                                         : _("Something essential is missing."));
    return worst >= CHK_WARN ? 1 : 0;
}

/* ------------------------------------------------------------ core events */
static void on_event(const tc_event *ev, void *user)
{
    ui_t *ui = user;
    const char *nick = ev->contact_id ? ui_nick(ui, ev->contact_id) : "";
    const char *text = ev->text ? _(ev->text) : "";
    switch (ev->type) {
    case TC_EV_STATUS:
        ui->net = ev->state;
        ui->progress = ev->progress;
        snprintf(ui->net_text, sizeof ui->net_text, "%s", text);
        if (ev->state == TC_NET_ONLINE) {
            ui_log(ui, LV_OK, "%s", _("Online on the Tor network. Your address is published; use /id to see your ID."));
            ui_status(ui, LV_OK, "%s", _("Online."));
        } else if (ev->state == TC_NET_ERROR) {
            ui_log(ui, LV_ERR, "Tor: %s", ev->text ? text : _("error"));
            ui_status(ui, LV_ERR, _("No network: %s"), ev->text ? text : _("error"));
        } else if (ev->state == TC_NET_STARTING) {
            ui_log(ui, LV_DIM, _("Starting tor: %s"), text);
        } else if (ev->state == TC_NET_BOOTSTRAP) {
            ui_status(ui, LV_DIM, _("Connecting to the Tor network... %d%% %s"), ev->progress, text);
        }
        break;
    case TC_EV_CONTACT_ONLINE:
        ui_reload_contacts(ui);
        ui_status(ui, LV_OK, _("%s is online."), ui_nick(ui, ev->contact_id));
        break;
    case TC_EV_CONTACT_OFFLINE:
        ui_reload_contacts(ui);
        ui_status(ui, LV_DIM, _("%s left."), nick);
        break;
    case TC_EV_CONTACT_REQUEST:
        ui->ev_requests++;
        ui_reload_contacts(ui);
        nick = ui_nick(ui, ev->contact_id);
        if (ev->text && *ev->text) ui_log(ui, LV_WARN, _("Contact request from '%s': \"%s\""), nick, ev->text);
        else ui_log(ui, LV_WARN, _("Contact request from '%s'."), nick);
        ui_log(ui, LV_WARN, _("  /accept %s  or  /reject %s"), nick, nick);
        ui_status(ui, LV_WARN, _("Contact request from '%s'. /accept %s or /reject %s"), nick, nick, nick);
        term_bell();
        break;
    case TC_EV_CONTACT_UPDATED:
        if (ev->state == TC_CONTACT_ACCEPTED) ui->ev_accepted++;
        ui_reload_contacts(ui);
        if (ev->state == TC_CONTACT_ACCEPTED && ev->text && !strcmp(ev->text, "accepted"))
            ui_status(ui, LV_OK, _("'%s' is now your contact."), ui_nick(ui, ev->contact_id));
        break;
    case TC_EV_MESSAGE:
        ui->ev_messages++;
        if (!strcmp(ui->cur, ev->contact_id)) {
            tc_mark_read(ui->ctx, ev->contact_id);
            ui_reload_history(ui);
        } else {
            ui_status(ui, LV_WARN, _("New message from %s (Tab or /chat %s)."), nick, nick);
            term_bell();
        }
        ui_reload_contacts(ui);
        break;
    case TC_EV_MESSAGE_STATE:
        if (ev->state == TC_MSG_DELIVERED) ui->ev_delivered++;
        if (!strcmp(ui->cur, ev->contact_id)) ui_reload_history(ui);
        ui_reload_contacts(ui);
        break;
    case TC_EV_LOG:
        ui_log(ui, LV_DIM, "%s", text);
        break;
    }
}

/* ------------------------------------------------------------ keyboard */
static void cycle_chat(ui_t *ui, int dir)
{
    if (!ui->ncontacts) return;
    int idx = -1;
    for (int i = 0; i < ui->ncontacts; i++) if (!strcmp(ui->contacts[i].id, ui->cur)) idx = i;
    idx = idx < 0 ? (dir > 0 ? 0 : ui->ncontacts - 1) : (idx + dir + ui->ncontacts) % ui->ncontacts;
    ui_open_chat(ui, ui->contacts[idx].id);
    ui_status(ui, LV_INFO, "");
}

static void on_key(ui_t *ui, int k)
{
    int W, H;
    term_size(&W, &H);
    size_t len = strlen(ui->input);
    ui->dirty = 1;
    switch (k) {
    case K_ENTER: {
        char line[TC_MAX_TEXT + 1];
        memcpy(line, ui->input, len + 1);
        ui->input[0] = 0;
        ui->cursor = 0;
        ui_submit(ui, line);
        wipe(line, sizeof line);
        break;
    }
    case K_BACKSPACE:
        if (ui->cursor) {
            size_t p = utf8_prev(ui->input, ui->cursor);
            memmove(ui->input + p, ui->input + ui->cursor, len - ui->cursor + 1);
            ui->cursor = p;
        }
        break;
    case K_DELETE:
        if (ui->cursor < len) {
            size_t nx = utf8_next(ui->input, ui->cursor);
            memmove(ui->input + ui->cursor, ui->input + nx, len - nx + 1);
        }
        break;
    case K_LEFT: ui->cursor = utf8_prev(ui->input, ui->cursor); break;
    case K_RIGHT: ui->cursor = utf8_next(ui->input, ui->cursor); break;
    case K_HOME: ui->cursor = 0; break;
    case K_END: ui->cursor = len; break;
    case K_CTRL_U: ui->input[0] = 0; ui->cursor = 0; break;
    case K_CTRL_W: {
        size_t p = ui->cursor;
        while (p && ui->input[p - 1] == ' ') p--;
        while (p && ui->input[p - 1] != ' ') p--;
        memmove(ui->input + p, ui->input + ui->cursor, len - ui->cursor + 1);
        ui->cursor = p;
        break;
    }
    case K_UP:
    case K_DOWN:
        if (ui->prompt || !ui->nihist) break;
        ui->ihist_pos += k == K_UP ? -1 : 1;
        if (ui->ihist_pos < 0) ui->ihist_pos = 0;
        if (ui->ihist_pos >= ui->nihist) { ui->ihist_pos = ui->nihist; ui->input[0] = 0; }
        else snprintf(ui->input, sizeof ui->input, "%s", ui->ihist[ui->ihist_pos]);
        ui->cursor = strlen(ui->input);
        break;
    case K_PGUP: ui->scroll += H - 8; break;
    case K_PGDN: ui->scroll -= H - 8; if (ui->scroll < 0) ui->scroll = 0; break;
    case K_TAB: case K_CTRL_N: if (!ui->prompt) cycle_chat(ui, 1); break;
    case K_SHIFT_TAB: case K_CTRL_P: if (!ui->prompt) cycle_chat(ui, -1); break;
    case K_ESC:
        if (ui->prompt) {
            ui->prompt = PR_NONE;
            for (int i = 0; i < 3; i++) wipe(ui->prompt_buf[i], sizeof ui->prompt_buf[i]);
            ui->input[0] = 0; ui->cursor = 0;
            ui_status(ui, LV_INFO, "%s", _("Cancelled."));
        } else {
            ui_open_chat(ui, NULL);
        }
        break;
    case K_F1: ui_open_chat(ui, NULL); ui_help(ui); break;
    case K_CTRL_C: case K_CTRL_Q: ui->running = 0; break;
    case K_CTRL_L: case K_RESIZE: term_write("\x1b[2J", 4); break;
    case K_PASTE: {
        /* paste at the cursor; line breaks and tabs become spaces */
        const char *p = term_paste_text();
        size_t pl = strlen(p);
        while (pl && (p[pl - 1] == '\n' || p[pl - 1] == '\r' || p[pl - 1] == ' ')) pl--;
        if (len + pl > TC_MAX_TEXT) { ui_status(ui, LV_WARN, _("Pasted text too long (limit of %d bytes)."), TC_MAX_TEXT); break; }
        memmove(ui->input + ui->cursor + pl, ui->input + ui->cursor, len - ui->cursor + 1);
        for (size_t i = 0; i < pl; i++) {
            unsigned char c = (unsigned char)p[i];
            ui->input[ui->cursor + i] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
        }
        ui->cursor += pl;
        break;
    }
    default:
        if (k >= 0x20 && k < 0x110000) {
            char e[4];
            size_t n = utf8_encode((uint32_t)k, e);
            if (len + n <= TC_MAX_TEXT) {
                memmove(ui->input + ui->cursor + n, ui->input + ui->cursor, len - ui->cursor + 1);
                memcpy(ui->input + ui->cursor, e, n);
                ui->cursor += n;
            } else {
                ui_status(ui, LV_WARN, _("Limit of %d bytes per message."), TC_MAX_TEXT);
            }
        }
        break;
    }
}

/* ------------------------------------------------------------ script mode (demos) */
/* --script <file>: the app "types by itself" each line of the file, on screen, as if it
 * were the user. Special lines (the Portuguese names also work):
 *   #password <password>      vault password (creates it if the profile is new)
 *   #pause <seconds>
 *   #wait online              until Tor is online
 *   #wait requests|accepted|messages|delivered <n>   until the counter reaches n
 *   #wait file <path>         until the file exists
 *   #save-id <path>           write my TermChat ID to the file
 * In a text line, "@<path>" is replaced by the file's content (e.g. the other side's ID). */
static struct {
    char  **lines;
    int     n, i;
    char    typing[TC_MAX_TEXT + 1];
    size_t  tpos;
    int     active, typing_on;
    int64_t next_ms;
    char    wait_kind[32], wait_arg[1024];
    int     wait_n;
} R;

static int64_t now_ms(void)
{
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

/* Returns the argument after a "#keyword " (either name), or NULL. */
static const char *kw(const char *line, const char *en, const char *pt)
{
    size_t a = strlen(en), b = strlen(pt);
    if (!strncmp(line, en, a) && line[a] == ' ') return line + a + 1;
    if (!strncmp(line, pt, b) && line[b] == ' ') return line + b + 1;
    return NULL;
}

static int script_load(ui_t *ui, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char line[TC_MAX_TEXT + 64];
    while (fgets(line, sizeof line, f)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) {
            memmove(line, line + 3, l - 2);   /* drop the UTF-8 BOM */
            l -= 3;
        }
        const char *pw = kw(line, "#password", "#senha");
        if (pw) { snprintf(ui->auto_pw, sizeof ui->auto_pw, "%s", pw); continue; }
        if (!l || !strncmp(line, "##", 2)) continue;   /* empty or comment */
        char **nl = realloc(R.lines, (size_t)(R.n + 1) * sizeof *nl);
        if (!nl) break;
        R.lines = nl;
        R.lines[R.n++] = strdup(line);
    }
    fclose(f);
    R.active = 1;
    return 0;
}

static void read_file_trim(const char *path, char *out, size_t n)
{
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t got = fread(out, 1, n - 1, f);
    fclose(f);
    out[got] = 0;
    while (got && (out[got - 1] == '\n' || out[got - 1] == '\r' || out[got - 1] == ' ')) out[--got] = 0;
}

/* Replaces "@path" with the file's content. */
static void expand(const char *in, char *out, size_t n)
{
    size_t o = 0;
    while (*in && o + 1 < n) {
        if (*in == '@' && (in[1] == '/' || in[1] == '\\' || (in[1] && in[2] == ':'))) {
            char path[1024];
            size_t k = 0;
            in++;
            while (*in && *in != ' ' && k + 1 < sizeof path) path[k++] = *in++;
            path[k] = 0;
            char val[512];
            read_file_trim(path, val, sizeof val);
            for (const char *v = val; *v && o + 1 < n; v++) out[o++] = *v;
            continue;
        }
        out[o++] = *in++;
    }
    out[o] = 0;
}

static int wait_done(ui_t *ui)
{
    const char *k = R.wait_kind;
    if (!strcmp(k, "online")) return ui->net == TC_NET_ONLINE;
    if (!strcmp(k, "requests") || !strcmp(k, "pedidos")) return ui->ev_requests >= R.wait_n;
    if (!strcmp(k, "accepted") || !strcmp(k, "aceitos")) return ui->ev_accepted >= R.wait_n;
    if (!strcmp(k, "messages") || !strcmp(k, "mensagens")) return ui->ev_messages >= R.wait_n;
    if (!strcmp(k, "delivered") || !strcmp(k, "entregues")) return ui->ev_delivered >= R.wait_n;
    if (!strcmp(k, "file") || !strcmp(k, "arquivo")) { FILE *f = fopen(R.wait_arg, "rb"); if (f) fclose(f); return f != NULL; }
    return 1;
}

static void script_step(ui_t *ui)
{
    if (!R.active) return;
    int64_t t = now_ms();
    if (t < R.next_ms) return;
    if (R.typing_on) {
        if (!R.typing[R.tpos]) {
            on_key(ui, K_ENTER);
            R.typing_on = 0;
            R.next_ms = t + 900;
            return;
        }
        const unsigned char *p = (const unsigned char *)R.typing + R.tpos;
        int len = *p < 0x80 ? 1 : *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : 2;
        uint32_t cp = len == 1 ? *p : (uint32_t)(*p & (0x3F >> (len - 1)));
        for (int i = 1; i < len; i++) cp = (cp << 6) | (p[i] & 0x3F);
        on_key(ui, (int)cp);
        R.tpos += (size_t)len;
        R.next_ms = t + (R.tpos < 12 ? 45 : 18);   /* types fast, but visibly */
        return;
    }
    if (R.wait_kind[0]) {
        if (!wait_done(ui)) { R.next_ms = t + 200; return; }
        R.wait_kind[0] = 0;
        R.next_ms = t + 600;
        return;
    }
    if (R.i >= R.n) {
        R.active = 0;
        ui_status(ui, LV_OK, "%s", _("Demo script finished. You can use the app normally."));
        return;
    }
    const char *line = R.lines[R.i++];
    const char *arg;
    if ((arg = kw(line, "#pause", "#pausa"))) { R.next_ms = t + (int64_t)(atof(arg) * 1000); return; }
    if ((arg = kw(line, "#wait", "#aguarde"))) {
        char kind[32] = "", rest[1024] = "";
        sscanf(arg, "%31s %1023[^\n]", kind, rest);
        snprintf(R.wait_kind, sizeof R.wait_kind, "%s", kind);
        snprintf(R.wait_arg, sizeof R.wait_arg, "%s", rest);
        R.wait_n = atoi(rest);
        ui_status(ui, LV_DIM, _("[script] waiting: %s %s"), kind, rest);
        return;
    }
    if ((arg = kw(line, "#save-id", "#salvar-id"))) {
        const char *id = tc_my_id(ui->ctx);
        FILE *f = id ? fopen(arg, "wb") : NULL;
        if (f) { fputs(id, f); fclose(f); }
        else { R.i--; R.next_ms = t + 500; }   /* no ID yet: try again */
        return;
    }
    if (line[0] == '#') return;
    expand(line, R.typing, sizeof R.typing);
    R.tpos = 0;
    R.typing_on = 1;
}

/* ------------------------------------------------------------ main */
static int is_opt(const char *a, const char *en, const char *pt) { return !strcmp(a, en) || (pt && !strcmp(a, pt)); }

int main(int argc, char **argv)
{
    static ui_t ui_s;
    ui_t *ui = &ui_s;
    const char *profile = NULL, *data = NULL, *theme = NULL, *tor = NULL, *restore = NULL, *script = NULL, *lang = NULL;
    int check_only = 0;
    ui_lang_set(ui_lang_detect());
    for (int i = 1; i < argc; i++)   /* --lang first, so the messages below come out in the right language */
        if ((is_opt(argv[i], "--lang", "--idioma")) && i + 1 < argc) lang = argv[i + 1];
    if (lang) {
        int l = ui_lang_parse(lang);
        if (l < 0) { fprintf(stderr, "--lang: use en or pt\n"); return 2; }
        ui_lang_set(l);
    }
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (is_opt(a, "--help", "--ajuda") || !strcmp(a, "-h")) { usage(); return 0; }
        if (is_opt(a, "--version", "--versao")) { printf("TermChat %s\n", TC_VERSION); return 0; }
        if (is_opt(a, "--check", "--verificar")) { check_only = 1; continue; }
        if (!v) { fprintf(stderr, _("Missing value for %s (see --help)\n"), a); return 2; }
        if (is_opt(a, "--profile", "--perfil")) profile = v;
        else if (is_opt(a, "--data", "--dados")) data = v;
        else if (is_opt(a, "--theme", "--tema")) theme = v;
        else if (is_opt(a, "--tor", NULL)) tor = v;
        else if (is_opt(a, "--restore", "--restaurar")) restore = v;
        else if (is_opt(a, "--script", "--roteiro")) script = v;
        else if (is_opt(a, "--lang", "--idioma")) { /* already handled */ }
        else { fprintf(stderr, _("Unknown option: %s (see --help)\n"), a); return 2; }
        i++;
    }
    int choose = !profile && !data && !restore;   /* no profile on the command line: show the list */
    if (restore && !profile && !data) profile = "default";
    snprintf(ui->profile, sizeof ui->profile, "%s", data ? _("(folder)") : choose ? "" : profile);
    if (data) snprintf(ui->data_dir, sizeof ui->data_dir, "%s", data);
    else if (choose) {
        tc_default_data_dir("x", ui->data_dir, sizeof ui->data_dir);
        ui->data_dir[strlen(ui->data_dir) - 2] = 0;   /* base folder of the vaults */
    } else if (tc_default_data_dir(profile, ui->data_dir, sizeof ui->data_dir) != TC_OK) {
        fprintf(stderr, "%s\n", _("Invalid profile name: use letters, digits, - and _."));
        return 2;
    }
    if (restore) {
        int rc = tc_restore(restore, ui->data_dir);
        if (rc != TC_OK) {
            fprintf(stderr, _("Not restored: %s%s\n"), _(tc_strerror(rc)),
                    rc == TC_ERR_EXISTS ? _(" (the profile already has a vault; use --profile with a new name)") : "");
            return 1;
        }
        printf(_("Backup restored to %s. Open it with the password that was valid when the backup was made.\n"), ui->data_dir);
    }
    char ed[1024];
    exe_dir(ed, sizeof ed);
#ifdef _WIN32
    snprintf(ui->themes_dir, sizeof ui->themes_dir, "%.1000s\\themes", ed);
#else
    snprintf(ui->themes_dir, sizeof ui->themes_dir, "%.1000s/themes", ed);
    {
        /* Installed (make install / package): bin/termchat and share/termchat/themes. */
        char probe[1200];
        snprintf(probe, sizeof probe, "%s/green-phosphor.ini", ui->themes_dir);
        if (access(probe, R_OK) != 0) {
            snprintf(probe, sizeof probe, "%.1000s/../share/termchat/themes/green-phosphor.ini", ed);
            if (access(probe, R_OK) == 0)
                snprintf(ui->themes_dir, sizeof ui->themes_dir, "%.1000s/../share/termchat/themes", ed);
        }
    }
#endif
    theme_load(&ui->th, ui->themes_dir, theme ? theme : "green-phosphor");
    if (check_only) return basecheck_print(ui, tor);
    if (script && script_load(ui, script) != 0) { fprintf(stderr, _("Could not read the script %s\n"), script); return 2; }

#ifdef _WIN32
    SetConsoleTitleA("TermChat");
#endif
    if (term_init() != 0) {
        fprintf(stderr, "%s\n", _("This terminal does not support the required mode (Windows 10 or newer, or a VT terminal)."));
        return 1;
    }
    if (basecheck_screen(ui, tor) != 0) { term_restore(); return 1; }
    for (;;) {
        if (choose && pick_profile(ui) != 0) { term_restore(); return 1; }
        int lr = do_login(ui);
        if (lr == 0 && ui->ctx) break;
        if (lr == 1 && choose) continue;   /* Esc at the password: back to the list */
        term_restore();
        return 1;
    }

    char saved[64];
    if (!theme && tc_setting_get(ui->ctx, "tema", saved, sizeof saved) == TC_OK)
        theme_load(&ui->th, ui->themes_dir, saved);
    if (!lang && tc_setting_get(ui->ctx, "lang", saved, sizeof saved) == TC_OK && ui_lang_parse(saved) >= 0)
        ui_lang_set(ui_lang_parse(saved));

    ui->hist = calloc(UI_MAX_HIST, sizeof *ui->hist);
    if (!ui->hist) { term_restore(); return 1; }
    ui->running = 1;
    ui_reload_contacts(ui);
    ui_log(ui, LV_INFO, "%s", _("Vault open. Press F1 or type /help to see the commands."));
    if (!ui->ncontacts) ui_log(ui, LV_DIM, "%s", _("No contacts yet: give your /id to someone, or use /add with their ID."));
    term_write("\x1b[2J", 4);
    ui_render(ui);

    if (tor) tc_set_tor_path(ui->ctx, tor);
    int rc = tc_start(ui->ctx, on_event, ui);
    if (rc == TC_ERR_TOR_MISSING) {
        ui_log(ui, LV_ERR, "%s", _("tor was not found. TermChat needs it to talk to the network."));
        ui_log(ui, LV_WARN, "%s", _(tc_tor_help()));
        ui_log(ui, LV_DIM, "%s", _("You can still read the history and write: messages wait in the queue."));
    }
    ui->dirty = 1;

    while (ui->running) {
        tc_poll(ui->ctx, 30);
        int k;
        while (ui->running && (k = term_key()) != K_NONE) on_key(ui, k);
        script_step(ui);
        if (ui->dirty) { ui->dirty = 0; ui_render(ui); }
    }
    term_restore();
    printf("%s\n", _("Closing..."));
    tc_close(ui->ctx);
    for (int i = 0; i < UI_MAX_HIST; i++) wipe(ui->hist[i].text, sizeof ui->hist[i].text);
    free(ui->hist);
    wipe(ui->input, sizeof ui->input);
    printf("%s\n", _("TermChat closed. See you."));
    return 0;
}
