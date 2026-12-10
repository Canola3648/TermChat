/* Draws the whole screen on every change (it is small and fits in a single write). */
#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Color markers inside lines: '\x01' + code. */
#define MK "\x01"
enum { C_FG = 'f', C_HI = 'h', C_DIM = 'd', C_WARN = 'w', C_ERR = 'e', C_OK = 'o', C_BORDER = 'b' };

typedef struct { char *p; size_t len, cap; } obuf;

static void ob_put(obuf *o, const char *s, size_t n)
{
    if (o->len + n + 1 > o->cap) {
        size_t nc = o->cap ? o->cap * 2 : 65536;
        while (nc < o->len + n + 1) nc *= 2;
        char *np = realloc(o->p, nc);
        if (!np) return;
        o->p = np;
        o->cap = nc;
    }
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = 0;
}
static void ob_s(obuf *o, const char *s) { ob_put(o, s, strlen(s)); }
static void ob_f(obuf *o, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0) ob_put(o, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

static const theme_t *T;
static rgb cur_bg;

static rgb color_of(char c)
{
    switch (c) {
    case C_HI: return T->hi;
    case C_DIM: return T->dim;
    case C_WARN: return T->warn;
    case C_ERR: return T->err;
    case C_OK: return T->hi;
    case C_BORDER: return T->border;
    default: return T->fg;
    }
}
static void fg(obuf *o, rgb c) { ob_f(o, "\x1b[38;2;%u;%u;%um", c.r, c.g, c.b); }
static void bg(obuf *o, rgb c) { cur_bg = c; ob_f(o, "\x1b[48;2;%u;%u;%um", c.r, c.g, c.b); }
static void go(obuf *o, int row, int col) { ob_f(o, "\x1b[%d;%dH", row + 1, col + 1); }

/* Writes up to `width` columns (1 per character), honoring markers, and pads with spaces. */
static void put_clip(obuf *o, const char *s, int width, char base)
{
    int used = 0;
    fg(o, color_of(base));
    const unsigned char *p = (const unsigned char *)s;
    while (*p && used < width) {
        if (*p == 1) { if (p[1]) { fg(o, color_of((char)p[1])); p += 2; } else p++; continue; }
        size_t n = *p < 0x80 ? 1 : *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : 2;
        if (*p < 0x20) { ob_put(o, " ", 1); p++; used++; continue; }
        ob_put(o, (const char *)p, n);
        p += n;
        used++;
    }
    for (; used < width; used++) ob_put(o, " ", 1);
}

static void hline(obuf *o, int n)
{
    for (int i = 0; i < n; i++) ob_s(o, T->box[B_H]);
}

/* ------------------------------------------------------------ wrapped lines */
typedef struct { char *s; } dline;
typedef struct { dline *v; int n, cap; } dlines;

static void dl_add(dlines *d, const char *s, size_t n)
{
    if (d->n == d->cap) {
        int nc = d->cap ? d->cap * 2 : 256;
        dline *nv = realloc(d->v, (size_t)nc * sizeof *nv);
        if (!nv) return;
        d->v = nv;
        d->cap = nc;
    }
    char *c = malloc(n + 1);
    if (!c) return;
    memcpy(c, s, n);
    c[n] = 0;
    d->v[d->n++].s = c;
}

static void dl_free(dlines *d)
{
    for (int i = 0; i < d->n; i++) free(d->v[i].s);
    free(d->v);
    d->v = NULL;
    d->n = d->cap = 0;
}

/* Wraps `text` (no markers) into lines of width `w`; the first one gets `prefix`
 * (que pode ter marcadores e ocupa `prefix_w` colunas); as seguintes recuam `indent`. */
static void wrap(dlines *d, const char *prefix, int prefix_w, const char *text, char color, int w, int indent,
                 const char *suffix)
{
    char line[4096];
    size_t ll = 0;
    int col = 0, first = 1;
    if (w < 8) w = 8;
    if (indent > w / 2) indent = w / 2;
#define START_LINE() do { \
        ll = 0; \
        if (first) { size_t pl = strlen(prefix); memcpy(line, prefix, pl); ll = pl; col = prefix_w; } \
        else { memset(line, ' ', (size_t)indent); ll = (size_t)indent; col = indent; } \
        line[ll++] = 1; line[ll++] = color; \
    } while (0)
    START_LINE();
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        if (*p == '\n') { dl_add(d, line, ll); first = 0; START_LINE(); p++; continue; }
        /* length of the next word */
        const unsigned char *q = p;
        int wl = 0;
        while (*q && *q != ' ' && *q != '\n') { q += *q < 0x80 ? 1 : *q >= 0xF0 ? 4 : *q >= 0xE0 ? 3 : 2; wl++; }
        if (wl > 0 && col + wl > w && col > (first ? prefix_w : indent) && wl <= w - indent) {
            dl_add(d, line, ll); first = 0; START_LINE();
        }
        if (*p == ' ' && col >= w) { p++; continue; }
        size_t n = *p < 0x80 ? 1 : *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : 2;
        if (col >= w) { dl_add(d, line, ll); first = 0; START_LINE(); }
        if (ll + n + 8 >= sizeof line) break;
        memcpy(line + ll, p, n);
        ll += n;
        col++;
        p += n;
    }
    if (suffix && *suffix) {
        int sw = utf8_len(suffix);
        if (col + sw + 1 > w) { dl_add(d, line, ll); first = 0; START_LINE(); }
        if (ll + strlen(suffix) + 4 < sizeof line) {
            line[ll++] = ' ';
            line[ll++] = 1;
            line[ll++] = C_DIM;
            memcpy(line + ll, suffix, strlen(suffix));
            ll += strlen(suffix);
        }
    }
    dl_add(d, line, ll);
#undef START_LINE
}

/* ------------------------------------------------------------ log / status */
void ui_log(ui_t *ui, int lv, const char *fmt, ...)
{
    if (ui->ncon == UI_CONSOLE) {
        memmove(ui->console, ui->console + 1, sizeof ui->console[0] * (UI_CONSOLE - 1));
        ui->ncon--;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ui->console[ui->ncon].text, sizeof ui->console[0].text, fmt, ap);
    va_end(ap);
    ui->console[ui->ncon].lv = lv;
    ui->ncon++;
    ui->dirty = 1;
}

void ui_status(ui_t *ui, int lv, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ui->status, sizeof ui->status, fmt, ap);
    va_end(ap);
    ui->status_lv = lv;
    ui->dirty = 1;
}

static char lv_color(int lv)
{
    switch (lv) {
    case LV_OK: return C_HI;
    case LV_WARN: return C_WARN;
    case LV_ERR: return C_ERR;
    case LV_DIM: return C_DIM;
    default: return C_FG;
    }
}

static const char *net_label(ui_t *ui, char *buf, size_t n)
{
    switch (ui->net) {
    case TC_NET_STARTING: return _("tor: starting");
    case TC_NET_BOOTSTRAP: snprintf(buf, n, "tor: %d%%", ui->progress); return buf;
    case TC_NET_ONLINE: return "tor: online";
    case TC_NET_ERROR: return _("tor: error");
    default: return _("tor: off");
    }
}

/* ------------------------------------------------------------ panes */
static void build_chat(ui_t *ui, dlines *d, int w)
{
    const char *nick = ui_nick(ui, ui->cur);
    for (int i = 0; i < ui->nhist; i++) {
        tc_message *m = &ui->hist[i];
        time_t t = (time_t)m->timestamp;
        struct tm tmv;
#ifdef _WIN32
        localtime_s(&tmv, &t);
#else
        localtime_r(&t, &tmv);
#endif
        char pre[160];
        int pw;
        if (m->outgoing)
            pw = snprintf(pre, sizeof pre, MK "d[%02d:%02d] " MK "f%s> ", tmv.tm_hour, tmv.tm_min, _("you"));
        else
            pw = snprintf(pre, sizeof pre, MK "d[%02d:%02d] " MK "h%s> ", tmv.tm_hour, tmv.tm_min, nick);
        (void)pw;
        int prefix_w = 8 + (m->outgoing ? utf8_len(_("you")) : utf8_len(nick)) + 2;
        const char *suf = !m->outgoing ? "" : m->state == TC_MSG_QUEUED ? _("[queued]")
                        : m->state == TC_MSG_SENT ? _("[sent]") : _("[delivered]");
        wrap(d, pre, prefix_w, m->text, m->outgoing ? C_FG : C_HI, w, 8, suf);
    }
    if (ui->nhist == 0) {
        tc_contact c;
        int st = -1;
        for (int i = 0; i < ui->ncontacts; i++) if (!strcmp(ui->contacts[i].id, ui->cur)) { c = ui->contacts[i]; st = c.state; }
        const char *msg = st == TC_CONTACT_PENDING_IN ? _("Contact request received. Use /accept or /reject.")
                        : st == TC_CONTACT_PENDING_OUT ? _("Request sent. The conversation starts when they accept. Messages written now wait in the queue.")
                        : _("No messages yet. Type and press Enter.");
        wrap(d, "", 0, msg, C_DIM, w, 0, NULL);
    }
}

static void build_console(ui_t *ui, dlines *d, int w)
{
    for (int i = 0; i < T->nheader; i++) {
        char tmp[200];
        snprintf(tmp, sizeof tmp, MK "h%s", T->header[i]);
        dl_add(d, tmp, strlen(tmp));   /* the drawing does not wrap: it is cut at the border */
    }
    dl_add(d, "", 0);
    for (int i = 0; i < ui->ncon; i++)
        wrap(d, "", 0, ui->console[i].text, lv_color(ui->console[i].lv), w, 0, NULL);
}

void ui_render(ui_t *ui)
{
    obuf o = {0};
    T = &ui->th;
    int W, H;
    term_size(&W, &H);
    ob_s(&o, "\x1b[?25l\x1b[H");
    bg(&o, T->bg);
    if (W < 50 || H < 12) {
        ob_s(&o, "\x1b[2J");
        go(&o, 0, 0);
        fg(&o, T->warn);
        ob_s(&o, _("Window too small (minimum 50x12)."));
        term_write(o.p, o.len);
        free(o.p);
        return;
    }
    int LW = W / 4;
    if (LW < 18) LW = 18;
    if (LW > 30) LW = 30;
    int RW = W - LW - 3;
    int BH = H - 5;

    /* top border */
    char title[300], nb[32];
    snprintf(title, sizeof title, " TermChat %s " , TC_VERSION);
    char right[120];
    snprintf(right, sizeof right, _(" profile: %s %s %s "), ui->profile, T->box[B_H], net_label(ui, nb, sizeof nb));
    go(&o, 0, 0);
    fg(&o, T->border);
    ob_s(&o, T->box[B_TL]);
    ob_s(&o, T->box[B_H]);
    fg(&o, T->hi);
    ob_s(&o, title);
    fg(&o, T->border);
    int fill = W - 2 - 1 - utf8_len(title) - utf8_len(right) - 1;
    hline(&o, fill > 0 ? fill : 0);
    fg(&o, ui->net == TC_NET_ONLINE ? T->hi : ui->net == TC_NET_ERROR ? T->err : T->warn);
    if (fill > 0) ob_s(&o, right);
    fg(&o, T->border);
    ob_s(&o, T->box[B_H]);
    ob_s(&o, T->box[B_TR]);

    /* contact list */
    dlines left = {0};
    {
        char tmp[200];
        snprintf(tmp, sizeof tmp, MK "h %s (%d)", _("CONTACTS"), ui->ncontacts);
        dl_add(&left, tmp, strlen(tmp));
        dl_add(&left, "", 0);
        for (int i = 0; i < ui->ncontacts; i++) {
            tc_contact *c = &ui->contacts[i];
            const char *mark = c->state == TC_CONTACT_ACCEPTED ? (c->online ? "●" : "○") : "?";
            char col = c->state == TC_CONTACT_PENDING_IN ? C_WARN : c->online ? C_HI : C_FG;
            char extra[32] = "";
            if (c->unread) snprintf(extra, sizeof extra, " (%d)", c->unread);
            snprintf(tmp, sizeof tmp, " \x01%c%s %s\x01" "d%s", col, mark, c->nickname, extra);
            dl_add(&left, tmp, strlen(tmp));
        }
        if (!ui->ncontacts) {
            { char a[64]; snprintf(a, sizeof a, MK "d %s", _("no contacts.")); dl_add(&left, a, strlen(a)); }
            { char b[64]; snprintf(b, sizeof b, MK "d %s", _("use /add")); dl_add(&left, b, strlen(b)); }
        }
    }

    /* right pane */
    dlines rightp = {0};
    char rhead[300];
    if (ui->cur[0]) {
        build_chat(ui, &rightp, RW - 1);
        tc_contact *c = NULL;
        for (int i = 0; i < ui->ncontacts; i++) if (!strcmp(ui->contacts[i].id, ui->cur)) c = &ui->contacts[i];
        const char *st = !c ? "" : c->state == TC_CONTACT_PENDING_IN ? _("request received")
                       : c->state == TC_CONTACT_PENDING_OUT ? _("waiting for acceptance")
                       : c->online ? _("● online") : _("○ offline");
        char q[64] = "";
        if (c && c->queued) snprintf(q, sizeof q, _("  queued: %d"), c->queued);
        snprintf(rhead, sizeof rhead, MK "h %s %s" MK "d  %s%s%s", _("conversation with"), ui_nick(ui, ui->cur), st, q,
                 c && c->ephemeral ? _("  ephemeral") : "");
    } else {
        build_console(ui, &rightp, RW - 1);
        snprintf(rhead, sizeof rhead, MK "h console" MK "d  %s", _("(Esc comes back here; Tab opens conversations)"));
    }
    int area = BH - 1;
    int maxscroll = rightp.n > area ? rightp.n - area : 0;
    if (ui->scroll > maxscroll) ui->scroll = maxscroll;
    if (ui->scroll < 0) ui->scroll = 0;
    int start = rightp.n - area - ui->scroll;
    if (start < 0) start = 0;

    for (int r = 0; r < BH; r++) {
        go(&o, 1 + r, 0);
        fg(&o, T->border);
        ob_s(&o, T->box[B_V]);
        int li = r;
        int is_cur = 0;
        if (li >= 2 && li - 2 < ui->ncontacts && !strcmp(ui->contacts[li - 2].id, ui->cur)) is_cur = 1;
        if (is_cur) bg(&o, T->sel);
        put_clip(&o, li < left.n ? left.v[li].s : "", LW, C_FG);
        if (is_cur) bg(&o, T->bg);
        fg(&o, T->border);
        ob_s(&o, T->box[B_V]);
        ob_s(&o, " ");
        if (r == 0) {
            put_clip(&o, rhead, RW - 1, C_FG);
        } else {
            int idx = start + (r - 1);
            put_clip(&o, idx < rightp.n ? rightp.v[idx].s : "", RW - 1, C_FG);
        }
        fg(&o, T->border);
        ob_s(&o, T->box[B_V]);
    }
    dl_free(&left);

    /* separator */
    go(&o, H - 4, 0);
    fg(&o, T->border);
    ob_s(&o, T->box[B_LT]);
    hline(&o, LW);
    ob_s(&o, T->box[B_BT]);
    if (ui->scroll > 0) {
        char sc[64];
        snprintf(sc, sizeof sc, _("%s scrolled %d lines (PgDn goes down) "), T->box[B_H], ui->scroll);
        fg(&o, T->warn);
        ob_s(&o, sc);
        fg(&o, T->border);
        hline(&o, RW - utf8_len(sc) > 0 ? RW - utf8_len(sc) : 0);
    } else {
        hline(&o, RW);
    }
    ob_s(&o, T->box[B_RT]);
    dl_free(&rightp);

    /* status */
    go(&o, H - 3, 0);
    ob_s(&o, T->box[B_V]);
    {
        char tmp[400];
        snprintf(tmp, sizeof tmp, " %s", ui->status);
        put_clip(&o, tmp, W - 2, lv_color(ui->status_lv));
    }
    fg(&o, T->border);
    ob_s(&o, T->box[B_V]);

    /* input line */
    go(&o, H - 2, 0);
    ob_s(&o, T->box[B_V]);
    const char *label = ui->prompt == PR_OLD_PW ? _(" current password: ") : ui->prompt == PR_NEW_PW ? _(" new password: ")
                      : ui->prompt == PR_NEW_PW2 ? _(" repeat the new password: ")
                      : ui->prompt == PR_CONFIRM_REMOVE ? _(" confirm? (y/n): ")
                      : ui->cur[0] ? " > " : " $ ";
    fg(&o, T->hi);
    ob_s(&o, label);
    int lw = utf8_len(label);
    int avail = W - 2 - lw - 1;
    int cur_chars = 0;
    for (size_t i = 0; i < ui->cursor; i = utf8_next(ui->input, i)) cur_chars++;
    int skip = cur_chars > avail ? cur_chars - avail : 0;
    int masked = ui->prompt == PR_OLD_PW || ui->prompt == PR_NEW_PW || ui->prompt == PR_NEW_PW2;
    fg(&o, T->fg);
    int shown = 0;
    if (masked) {
        int n = utf8_len(ui->input);
        for (int i = skip; i < n && shown < avail; i++, shown++) ob_s(&o, "*");
    } else {
        size_t off = utf8_offset(ui->input, skip);
        const char *s = ui->input + off;
        while (*s && shown < avail) {
            size_t n = utf8_next(s, 0);
            ob_put(&o, s, n);
            s += n;
            shown++;
        }
    }
    for (; shown < avail + 1; shown++) ob_s(&o, " ");
    fg(&o, T->border);
    ob_s(&o, T->box[B_V]);

    /* bottom line with hints */
    go(&o, H - 1, 0);
    ob_s(&o, T->box[B_BL]);
    const char *hint = _(" Tab chat  Esc console  PgUp/PgDn scroll  /help  Ctrl+Q quit ");
    int hw = utf8_len(hint);
    if (hw + 4 <= W) {
        hline(&o, 1);
        fg(&o, T->dim);
        ob_s(&o, hint);
        fg(&o, T->border);
        hline(&o, W - 3 - hw);
    } else {
        hline(&o, W - 2);
    }
    ob_s(&o, T->box[B_BR]);

    /* cursor on the input line */
    go(&o, H - 2, 1 + lw + (cur_chars - skip));
    ob_s(&o, "\x1b[?25h");
    term_write(o.p, o.len);
    free(o.p);
}
