/* termchatd: libtermchat in the background, for UIs in other processes (e.g. the Lobby).
 *
 * Talks over a local Unix socket, one JSON message per line:
 *   request:  {"id":1,"op":"unlock","profile":"maou","password":"..."}
 *   reply:    {"id":1,"ok":true,...}  or  {"id":1,"ok":false,"error":"password","message":"..."}
 *   event:    {"ev":"friend_online","id":"<contact>"}       (sent to every client)
 * The full protocol is in docs/DAEMON.md.
 *
 *   termchatd [--socket path] [--tor path]
 *
 * Linux/macOS only for now. One thread, one open vault at a time.
 */
#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define TCD_PROTO      1
#define MAX_CLIENTS    8
#define MAX_LINE       (64 * 1024)
#define MAX_FIELDS     16
#define MAX_CONTACTS   512

/* ================================================================ minimal JSON */
/* Requests are flat objects: {"key": "text" | number | true | false | null}. */
typedef struct { char *key; char *str; double num; int type; } jfield;   /* type: 's','n','b','z' */
typedef struct { jfield f[MAX_FIELDS]; int n; } jobj;

static void jobj_free(jobj *o)
{
    for (int i = 0; i < o->n; i++) {
        free(o->f[i].key);
        if (o->f[i].str) { sodium_memzero(o->f[i].str, strlen(o->f[i].str)); free(o->f[i].str); }
    }
    o->n = 0;
}

static const char *skip_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++; return p; }

static void put_utf8(tc_buf *b, unsigned cp)
{
    uint8_t u[4]; size_t n;
    if (cp < 0x80) { u[0] = (uint8_t)cp; n = 1; }
    else if (cp < 0x800) { u[0] = 0xC0 | (cp >> 6); u[1] = 0x80 | (cp & 63); n = 2; }
    else if (cp < 0x10000) { u[0] = 0xE0 | (cp >> 12); u[1] = 0x80 | ((cp >> 6) & 63); u[2] = 0x80 | (cp & 63); n = 3; }
    else { u[0] = 0xF0 | (cp >> 18); u[1] = 0x80 | ((cp >> 12) & 63); u[2] = 0x80 | ((cp >> 6) & 63); u[3] = 0x80 | (cp & 63); n = 4; }
    buf_append(b, u, n);
}

static int hex4(const char *p, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i]; v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

/* Reads a JSON string starting at p ('"'). Returns its end or NULL. */
static const char *parse_str(const char *p, char **out)
{
    if (*p != '"') return NULL;
    p++;
    tc_buf b = {0};
    while (*p && *p != '"') {
        if ((unsigned char)*p < 0x20) { buf_free(&b); return NULL; }
        if (*p != '\\') { buf_append(&b, p, 1); p++; continue; }
        p++;
        switch (*p) {
        case '"': case '\\': case '/': buf_append(&b, p, 1); break;
        case 'b': buf_u8(&b, '\b'); break;
        case 'f': buf_u8(&b, '\f'); break;
        case 'n': buf_u8(&b, '\n'); break;
        case 'r': buf_u8(&b, '\r'); break;
        case 't': buf_u8(&b, '\t'); break;
        case 'u': {
            unsigned cp;
            if (hex4(p + 1, &cp)) { buf_free(&b); return NULL; }
            p += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && p[1] == '\\' && p[2] == 'u') {
                unsigned lo;
                if (hex4(p + 3, &lo) == 0 && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    p += 6;
                }
            }
            if (cp == 0) { buf_free(&b); return NULL; }   /* no NUL inside text */
            put_utf8(&b, cp);
            break;
        }
        default: buf_free(&b); return NULL;
        }
        p++;
    }
    if (*p != '"') { buf_free(&b); return NULL; }
    buf_u8(&b, 0);
    *out = (char *)b.p;
    return p + 1;
}

static int jparse(const char *s, jobj *o)
{
    memset(o, 0, sizeof *o);
    const char *p = skip_ws(s);
    if (*p++ != '{') return -1;
    p = skip_ws(p);
    if (*p == '}') return 0;
    for (;;) {
        if (o->n >= MAX_FIELDS) return -1;
        jfield *f = &o->f[o->n];
        memset(f, 0, sizeof *f);
        p = parse_str(skip_ws(p), &f->key);
        if (!p) return -1;
        o->n++;
        p = skip_ws(p);
        if (*p++ != ':') return -1;
        p = skip_ws(p);
        if (*p == '"') { f->type = 's'; p = parse_str(p, &f->str); if (!p) return -1; }
        else if (!strncmp(p, "true", 4)) { f->type = 'b'; f->num = 1; p += 4; }
        else if (!strncmp(p, "false", 5)) { f->type = 'b'; f->num = 0; p += 5; }
        else if (!strncmp(p, "null", 4)) { f->type = 'z'; p += 4; }
        else {
            char *e;
            f->num = strtod(p, &e);
            if (e == p) return -1;
            f->type = 'n';
            p = e;
        }
        p = skip_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') { p = skip_ws(p + 1); return *p ? -1 : 0; }
        return -1;
    }
}

static const jfield *jget(const jobj *o, const char *k)
{
    for (int i = 0; i < o->n; i++) if (!strcmp(o->f[i].key, k)) return &o->f[i];
    return NULL;
}
static const char *jstr(const jobj *o, const char *k) { const jfield *f = jget(o, k); return f && f->type == 's' ? f->str : NULL; }
static int jint(const jobj *o, const char *k, int def) { const jfield *f = jget(o, k); return f && (f->type == 'n' || f->type == 'b') ? (int)f->num : def; }

/* --- escrita */
static void w_raw(tc_buf *b, const char *s) { buf_append(b, s, strlen(s)); }
static void w_str(tc_buf *b, const char *s)
{
    static const char hx[] = "0123456789abcdef";
    buf_u8(b, '"');
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        if (*p == '"' || *p == '\\') { buf_u8(b, '\\'); buf_u8(b, *p); }
        else if (*p == '\n') w_raw(b, "\\n");
        else if (*p == '\r') w_raw(b, "\\r");
        else if (*p == '\t') w_raw(b, "\\t");
        else if (*p < 0x20) { char u[7] = { '\\', 'u', '0', '0', hx[*p >> 4], hx[*p & 15], 0 }; w_raw(b, u); }
        else buf_u8(b, *p);
    }
    buf_u8(b, '"');
}
static void w_kstr(tc_buf *b, const char *k, const char *v) { buf_u8(b, ','); w_str(b, k); buf_u8(b, ':'); if (v) w_str(b, v); else w_raw(b, "null"); }
static void w_kint(tc_buf *b, const char *k, long long v) { char t[32]; snprintf(t, sizeof t, "%lld", v); buf_u8(b, ','); w_str(b, k); buf_u8(b, ':'); w_raw(b, t); }
static void w_kbool(tc_buf *b, const char *k, int v) { buf_u8(b, ','); w_str(b, k); buf_u8(b, ':'); w_raw(b, v ? "true" : "false"); }

/* ================================================================ estado */
typedef struct {
    int    fd;
    tc_buf in, out;
} client_t;

static struct {
    int       listen_fd;
    char      sock_path[512];
    client_t  cl[MAX_CLIENTS];
    tc_ctx   *ctx;
    char      profile[TC_PROFILE_MAX];
    char      tor_hint[1024];
    int       test_direct;      /* --test-direct: no Tor, local TCP (tests only) */
    uint16_t  direct_port;
    volatile sig_atomic_t quit;
} D;

static const char *net_name(int s)
{
    switch (s) {
    case TC_NET_STARTING:  return "starting";
    case TC_NET_BOOTSTRAP: return "bootstrap";
    case TC_NET_ONLINE:    return "online";
    case TC_NET_ERROR:     return "error";
    default:               return "offline";
    }
}
static const char *cstate_name(int s)
{
    switch (s) {
    case TC_CONTACT_PENDING_OUT: return "pending_out";
    case TC_CONTACT_PENDING_IN:  return "pending_in";
    case TC_CONTACT_ACCEPTED:    return "accepted";
    case TC_CONTACT_BLOCKED:     return "blocked";
    default:                     return "unknown";
    }
}
static const char *mstate_name(int s)
{
    switch (s) {
    case TC_MSG_QUEUED:    return "queued";
    case TC_MSG_SENT:      return "sent";
    case TC_MSG_DELIVERED: return "delivered";
    default:               return "received";
    }
}
static const char *err_code(int rc)
{
    switch (rc) {
    case TC_ERR_PASSWORD:    return "password";
    case TC_ERR_NOT_FOUND:   return "not_found";
    case TC_ERR_EXISTS:      return "exists";
    case TC_ERR_TOR_MISSING: return "tor_missing";
    case TC_ERR_TOR:         return "tor";
    case TC_ERR_INVALID:     return "invalid";
    case TC_ERR_IO:          return "io";
    case TC_ERR_NO_VAULT:    return "no_vault";
    case TC_ERR_STATE:       return "state";
    case TC_ERR_WEAK_PASS:   return "weak_password";
    default:                 return "error";
    }
}

static void client_send(client_t *c, tc_buf *line)
{
    if (c->fd < 0) return;
    if (c->out.len > 4 * 1024 * 1024) return;   /* stalled client: drop instead of growing without limit */
    buf_append(&c->out, line->p, line->len);
    buf_u8(&c->out, '\n');
}

static void broadcast(tc_buf *line)
{
    for (int i = 0; i < MAX_CLIENTS; i++) client_send(&D.cl[i], line);
}

static void w_contact(tc_buf *b, const tc_contact *c)
{
    buf_u8(b, '{');
    w_str(b, "id"); buf_u8(b, ':'); w_str(b, c->id);
    w_kstr(b, "nick", c->nickname);
    w_kstr(b, "tc_id", c->tc_id);
    w_kstr(b, "state", cstate_name(c->state));
    w_kbool(b, "online", c->online);
    w_kbool(b, "ephemeral", c->ephemeral);
    w_kint(b, "unread", c->unread);
    w_kint(b, "queued", c->queued);
    buf_u8(b, '}');
}

/* ================================================================ core events */
static void on_event(const tc_event *ev, void *user)
{
    (void)user;
    tc_buf b = {0};
    w_raw(&b, "{\"ev\":");
    switch (ev->type) {
    case TC_EV_STATUS:
        w_str(&b, "net");
        w_kstr(&b, "state", net_name(ev->state));
        w_kint(&b, "progress", ev->progress);
        w_kstr(&b, "text", ev->text);
        if (ev->state == TC_NET_ONLINE) w_kstr(&b, "my_id", tc_my_id(D.ctx));
        break;
    case TC_EV_CONTACT_ONLINE:  w_str(&b, "friend_online");  w_kstr(&b, "id", ev->contact_id); break;
    case TC_EV_CONTACT_OFFLINE: w_str(&b, "friend_offline"); w_kstr(&b, "id", ev->contact_id); w_kstr(&b, "reason", ev->text); break;
    case TC_EV_CONTACT_REQUEST:
    case TC_EV_CONTACT_UPDATED: {
        w_str(&b, ev->type == TC_EV_CONTACT_REQUEST ? "friend_request" : "friend_updated");
        w_kstr(&b, "id", ev->contact_id);
        if (ev->type == TC_EV_CONTACT_REQUEST) w_kstr(&b, "note", ev->text);
        tc_contact c;
        if (ev->contact_id && tc_contact_find(D.ctx, ev->contact_id, &c) == TC_OK) {
            w_raw(&b, ",\"friend\":");
            w_contact(&b, &c);
        }
        break;
    }
    case TC_EV_MESSAGE:
        w_str(&b, "message");
        w_kstr(&b, "id", ev->contact_id);
        w_kstr(&b, "msg_id", ev->message_id);
        w_kint(&b, "time", ev->timestamp);
        w_kstr(&b, "text", ev->text);
        break;
    case TC_EV_MESSAGE_STATE:
        w_str(&b, "message_state");
        w_kstr(&b, "id", ev->contact_id);
        w_kstr(&b, "msg_id", ev->message_id);
        w_kstr(&b, "state", mstate_name(ev->state));
        break;
    default:
        w_str(&b, "log");
        w_kstr(&b, "text", ev->text);
        break;
    }
    buf_u8(&b, '}');
    broadcast(&b);
    buf_free(&b);
}

/* ================================================================ pedidos */
static void reply_err(tc_buf *b, int rc, const char *msg)
{
    w_kbool(b, "ok", 0);
    w_kstr(b, "error", err_code(rc));
    w_kstr(b, "message", msg ? msg : tc_strerror(rc));
}

static void close_vault(void)
{
    if (!D.ctx) return;
    tc_close(D.ctx);
    D.ctx = NULL;
    D.profile[0] = 0;
    tc_buf b = {0};
    w_raw(&b, "{\"ev\":\"net\",\"state\":\"locked\",\"progress\":0}");
    broadcast(&b);
    buf_free(&b);
}

static int profile_dir(const char *profile, char *out, size_t n)
{
    if (!profile || !tc_profile_name_valid(profile)) return TC_ERR_INVALID;
    return tc_default_data_dir(profile, out, n);
}

/* Profile used when a request names none: "default", or the older "padrao" if that one already exists. */
static const char *default_profile(void)
{
    char dir[1100];
    if (tc_default_data_dir("padrao", dir, sizeof dir) == TC_OK && tc_vault_exists(dir)) return "padrao";
    return "default";
}

/* Fills in the reply (after "id"). "create" creates the vault and opens it, like "unlock". */
static void handle_op(const jobj *q, tc_buf *b)
{
    const char *op = jstr(q, "op");
    if (!op) { reply_err(b, TC_ERR_INVALID, "missing \"op\""); return; }
    int rc = TC_OK;
    char dir[1100];

    if (!strcmp(op, "hello")) {
        w_kbool(b, "ok", 1);
        w_kint(b, "proto", TCD_PROTO);
        w_kstr(b, "version", TC_VERSION);
        return;
    }
    if (!strcmp(op, "profiles")) {
        char names[64][TC_PROFILE_MAX];
        int n = tc_profiles_list(names, 64);
        w_kbool(b, "ok", 1);
        w_raw(b, ",\"profiles\":[");
        for (int i = 0; i < n; i++) { if (i) buf_u8(b, ','); w_str(b, names[i]); }
        buf_u8(b, ']');
        return;
    }
    if (!strcmp(op, "check")) {
        const char *profile = jstr(q, "profile");
        if ((rc = profile_dir(profile ? profile : default_profile(), dir, sizeof dir)) != TC_OK) { reply_err(b, rc, NULL); return; }
        tc_env_report r;
        tc_check_environment(dir, D.tor_hint[0] ? D.tor_hint : NULL, &r);
        w_kbool(b, "ok", 1);
        w_kbool(b, "tor_ok", r.tor_ok);
        w_kstr(b, "tor_path", r.tor_path);
        w_kbool(b, "data_ok", r.data_ok);
        w_kbool(b, "vault_exists", r.vault_exists);
        return;
    }
    if (!strcmp(op, "create") || !strcmp(op, "unlock")) {
        const char *profile = jstr(q, "profile"), *pw = jstr(q, "password");
        if (!pw) { reply_err(b, TC_ERR_INVALID, "missing \"password\""); return; }
        if ((rc = profile_dir(profile, dir, sizeof dir)) != TC_OK) { reply_err(b, rc, "invalid profile name"); return; }
        if (!strcmp(op, "create")) {
            if (tc_vault_exists(dir)) { reply_err(b, TC_ERR_EXISTS, "this profile already has a vault"); return; }
            if ((rc = tc_vault_create(dir, pw)) != TC_OK) { reply_err(b, rc, NULL); return; }
        }
        if (D.ctx) close_vault();
        tc_ctx *ctx = NULL;
        if ((rc = tc_open(&ctx, dir, pw)) != TC_OK) { reply_err(b, rc, NULL); return; }
        D.ctx = ctx;
        tc_strcpy(D.profile, profile, sizeof D.profile);
        const char *nick = jstr(q, "nick");
        if (nick) tc_setting_set(ctx, "apelido", nick);
        if (D.test_direct) rc = tc__start_direct(ctx, on_event, NULL, &D.direct_port);
        else {
            if (D.tor_hint[0]) tc_set_tor_path(ctx, D.tor_hint);
            rc = tc_start(ctx, on_event, NULL);
        }
        w_kbool(b, "ok", 1);
        w_kstr(b, "profile", D.profile);
        w_kstr(b, "contact_id", tc_my_contact_id(ctx));
        w_kstr(b, "my_id", tc_my_id(ctx));
        if (D.test_direct) w_kint(b, "direct_port", D.direct_port);
        if (rc != TC_OK) {   /* vault open but no network (e.g. tor missing): reading and queueing still work */
            w_kstr(b, "net_error", err_code(rc));
            w_kstr(b, "net_message", rc == TC_ERR_TOR_MISSING ? tc_tor_help() : tc_strerror(rc));
        }
        return;
    }
    if (!strcmp(op, "status")) {
        w_kbool(b, "ok", 1);
        if (!D.ctx) { w_kstr(b, "state", "locked"); return; }
        int prog = 0, st = tc_net_status_get(D.ctx, &prog);
        w_kstr(b, "state", net_name(st));
        w_kint(b, "progress", prog);
        w_kstr(b, "profile", D.profile);
        w_kstr(b, "contact_id", tc_my_contact_id(D.ctx));
        w_kstr(b, "my_id", tc_my_id(D.ctx));
        return;
    }

    /* ------- from here on an open vault is required */
    if (!D.ctx) { reply_err(b, TC_ERR_STATE, "vault locked"); return; }
    const char *cid = jstr(q, "contact");

    if (!strcmp(op, "lock")) { close_vault(); w_kbool(b, "ok", 1); return; }
    if (!strcmp(op, "friends")) {
        tc_contact *list = calloc(MAX_CONTACTS, sizeof *list);
        if (!list) { reply_err(b, TC_ERR, "out of memory"); return; }
        int n = tc_contacts_list(D.ctx, list, MAX_CONTACTS);
        w_kbool(b, "ok", 1);
        w_raw(b, ",\"friends\":[");
        for (int i = 0; i < n; i++) { if (i) buf_u8(b, ','); w_contact(b, &list[i]); }
        buf_u8(b, ']');
        free(list);
        return;
    }
    if (!strcmp(op, "friend")) {
        tc_contact c;
        if (!cid || (rc = tc_contact_find(D.ctx, cid, &c)) != TC_OK) { reply_err(b, cid ? rc : TC_ERR_INVALID, NULL); return; }
        w_kbool(b, "ok", 1);
        w_raw(b, ",\"friend\":");
        w_contact(b, &c);
        return;
    }
    if (!strcmp(op, "add")) {
        const char *tcid = jstr(q, "tc_id");
        if (!tcid) { reply_err(b, TC_ERR_INVALID, "missing \"tc_id\""); return; }
        rc = tc_contact_add(D.ctx, tcid, jstr(q, "nick"), jstr(q, "note"));
        if (rc != TC_OK) { reply_err(b, rc, NULL); return; }
        tc_contact c;
        w_kbool(b, "ok", 1);
        /* the contact id is the end of tc1:...; the API has no lookup by tc_id: list and compare */
        tc_contact *list = calloc(MAX_CONTACTS, sizeof *list);
        if (list) {
            int n = tc_contacts_list(D.ctx, list, MAX_CONTACTS);
            for (int i = 0; i < n; i++)
                if (!strcmp(list[i].tc_id, tcid)) { c = list[i]; w_raw(b, ",\"friend\":"); w_contact(b, &c); break; }
            free(list);
        }
        return;
    }
    if (!strcmp(op, "accept") || !strcmp(op, "reject") || !strcmp(op, "remove") || !strcmp(op, "mark_read")) {
        if (!cid) { reply_err(b, TC_ERR_INVALID, "missing \"contact\""); return; }
        if (!strcmp(op, "accept")) rc = tc_contact_accept(D.ctx, cid);
        else if (!strcmp(op, "reject")) rc = tc_contact_reject(D.ctx, cid);
        else if (!strcmp(op, "remove")) rc = tc_contact_remove(D.ctx, cid);
        else tc_mark_read(D.ctx, cid);
        if (rc != TC_OK) reply_err(b, rc, NULL); else w_kbool(b, "ok", 1);
        return;
    }
    if (!strcmp(op, "rename")) {
        const char *nick = jstr(q, "nick");
        if (!cid || !nick) { reply_err(b, TC_ERR_INVALID, "missing \"contact\" or \"nick\""); return; }
        rc = tc_contact_rename(D.ctx, cid, nick);
        if (rc != TC_OK) reply_err(b, rc, NULL); else w_kbool(b, "ok", 1);
        return;
    }
    if (!strcmp(op, "safety_code")) {
        char code[128];
        if (!cid || (rc = tc_safety_code(D.ctx, cid, code, sizeof code)) != TC_OK) { reply_err(b, cid ? rc : TC_ERR_INVALID, NULL); return; }
        w_kbool(b, "ok", 1);
        w_kstr(b, "code", code);
        return;
    }
    if (!strcmp(op, "send")) {
        const char *text = jstr(q, "text");
        char mid[TC_MSGID_STRLEN];
        if (!cid || !text) { reply_err(b, TC_ERR_INVALID, "missing \"contact\" or \"text\""); return; }
        if ((rc = tc_send(D.ctx, cid, text, mid)) != TC_OK) { reply_err(b, rc, NULL); return; }
        w_kbool(b, "ok", 1);
        w_kstr(b, "msg_id", mid);
        return;
    }
    if (!strcmp(op, "history")) {
        int max = jint(q, "max", 50);
        if (max < 1) max = 1;
        if (max > 500) max = 500;
        if (!cid) { reply_err(b, TC_ERR_INVALID, "missing \"contact\""); return; }
        tc_message *m = calloc((size_t)max, sizeof *m);
        if (!m) { reply_err(b, TC_ERR, "out of memory"); return; }
        int n = tc_history(D.ctx, cid, m, max);
        if (n < 0) { free(m); reply_err(b, n, NULL); return; }
        w_kbool(b, "ok", 1);
        w_raw(b, ",\"messages\":[");
        for (int i = 0; i < n; i++) {
            if (i) buf_u8(b, ',');
            buf_u8(b, '{');
            w_str(b, "msg_id"); buf_u8(b, ':'); w_str(b, m[i].id);
            w_kbool(b, "outgoing", m[i].outgoing);
            w_kint(b, "time", m[i].timestamp);
            w_kstr(b, "state", mstate_name(m[i].state));
            w_kstr(b, "text", m[i].text);
            buf_u8(b, '}');
        }
        buf_u8(b, ']');
        sodium_memzero(m, (size_t)max * sizeof *m);
        free(m);
        return;
    }
    if (!strcmp(op, "clear_history")) {
        if (!cid) { reply_err(b, TC_ERR_INVALID, "missing \"contact\""); return; }
        rc = tc_history_clear(D.ctx, cid);
        if (rc != TC_OK) reply_err(b, rc, NULL); else w_kbool(b, "ok", 1);
        return;
    }
    if (!strcmp(op, "get_setting") || !strcmp(op, "set_setting")) {
        const char *key = jstr(q, "key");
        if (!key) { reply_err(b, TC_ERR_INVALID, "missing \"key\""); return; }
        if (!strcmp(op, "set_setting")) {
            const char *val = jstr(q, "value");
            rc = tc_setting_set(D.ctx, key, val ? val : "");
            if (rc != TC_OK) reply_err(b, rc, NULL); else w_kbool(b, "ok", 1);
            return;
        }
        char val[1024];
        if (tc_setting_get(D.ctx, key, val, sizeof val) != TC_OK) val[0] = 0;
        w_kbool(b, "ok", 1);
        w_kstr(b, "value", val);
        return;
    }
    if (!strcmp(op, "change_password")) {
        const char *o = jstr(q, "old"), *n = jstr(q, "new");
        if (!o || !n) { reply_err(b, TC_ERR_INVALID, "missing \"old\" or \"new\""); return; }
        rc = tc_change_password(D.ctx, o, n);
        if (rc != TC_OK) reply_err(b, rc, NULL); else w_kbool(b, "ok", 1);
        return;
    }
    if (!strcmp(op, "_direct_port") && D.test_direct) {   /* tests only: where the contact listens */
        if (!cid) { reply_err(b, TC_ERR_INVALID, NULL); return; }
        rc = tc__contact_set_direct_port(D.ctx, cid, (uint16_t)jint(q, "port", 0));
        if (rc != TC_OK) reply_err(b, rc, NULL); else w_kbool(b, "ok", 1);
        return;
    }
    reply_err(b, TC_ERR_INVALID, "unknown operation");
}

static void handle_line(client_t *c, const char *line)
{
    jobj q;
    tc_buf b = {0};
    w_raw(&b, "{\"id\":");
    if (jparse(line, &q) != 0) {
        w_raw(&b, "null");
        reply_err(&b, TC_ERR_INVALID, "invalid JSON");
    } else {
        const jfield *id = jget(&q, "id");
        if (id && id->type == 'n') { char t[32]; snprintf(t, sizeof t, "%.0f", id->num); w_raw(&b, t); }
        else if (id && id->type == 's') w_str(&b, id->str);
        else w_raw(&b, "null");
        handle_op(&q, &b);
    }
    jobj_free(&q);
    buf_u8(&b, '}');
    client_send(c, &b);
    buf_free(&b);
}

/* ================================================================ sockets */
static void client_drop(client_t *c)
{
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    if (c->in.p) sodium_memzero(c->in.p, c->in.cap);
    buf_free(&c->in);
    buf_free(&c->out);
}

static void client_read(client_t *c)
{
    char tmp[8192];
    ssize_t n = read(c->fd, tmp, sizeof tmp);
    if (n <= 0) { if (n == 0 || (errno != EAGAIN && errno != EINTR)) client_drop(c); return; }
    buf_append(&c->in, tmp, (size_t)n);
    sodium_memzero(tmp, sizeof tmp);
    for (;;) {
        uint8_t *nl = memchr(c->in.p, '\n', c->in.len);
        if (!nl) break;
        *nl = 0;
        size_t used = (size_t)(nl - c->in.p) + 1;
        if (nl > c->in.p && nl[-1] == '\r') nl[-1] = 0;
        if (c->in.p[0]) handle_line(c, (const char *)c->in.p);
        if (c->fd < 0) return;
        sodium_memzero(c->in.p, used);
        memmove(c->in.p, c->in.p + used, c->in.len - used);
        c->in.len -= used;
    }
    if (c->in.len > MAX_LINE) client_drop(c);
}

static void client_write(client_t *c)
{
    if (!c->out.len) return;
    ssize_t n = write(c->fd, c->out.p, c->out.len);
    if (n < 0) { if (errno != EAGAIN && errno != EINTR) client_drop(c); return; }
    memmove(c->out.p, c->out.p + n, c->out.len - (size_t)n);
    c->out.len -= (size_t)n;
}

static int default_socket(char *out, size_t n)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char dir[400];
    if (rt && *rt) snprintf(dir, sizeof dir, "%.380s/termchat", rt);
    else snprintf(dir, sizeof dir, "/tmp/termchat-%u", (unsigned)getuid());
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) return -1;
    struct stat st;
    if (stat(dir, &st) != 0 || st.st_uid != getuid() || (st.st_mode & 077)) {
        fprintf(stderr, "termchatd: the folder %s is not private to this user\n", dir);
        return -1;
    }
    snprintf(out, n, "%s/termchatd.sock", dir);
    return 0;
}

static int listen_unix(const char *path)
{
    struct sockaddr_un a;
    if (strlen(path) >= sizeof a.sun_path) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    /* Is another termchatd already serving? Then do not steal the socket. */
    int probe = socket(AF_UNIX, SOCK_STREAM, 0);
    if (probe >= 0) {
        if (connect(probe, (struct sockaddr *)&a, sizeof a) == 0) {
            close(probe); close(fd);
            fprintf(stderr, "termchatd: one is already running on %s\n", path);
            return -2;
        }
        close(probe);
    }
    unlink(path);
    mode_t old = umask(0177);
    int ok = bind(fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(fd, 8) == 0;
    umask(old);
    if (!ok) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

static void on_signal(int s) { (void)s; D.quit = 1; }

static void usage(void)
{
    printf("termchatd %s - TermChat core in the background (one JSON message per line on a Unix socket).\n\n"
           "Usage: termchatd [options]\n"
           "  --socket <path>      default: $XDG_RUNTIME_DIR/termchat/termchatd.sock\n"
           "  --tor <path>         tor executable (default: found automatically)\n"
           "  --help, --version\n", TC_VERSION);
}

int main(int argc, char **argv)
{
    memset(&D, 0, sizeof D);
    D.listen_fd = -1;
    for (int i = 0; i < MAX_CLIENTS; i++) D.cl[i].fd = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--socket") && i + 1 < argc) tc_strcpy(D.sock_path, argv[++i], sizeof D.sock_path);
        else if (!strcmp(argv[i], "--tor") && i + 1 < argc) tc_strcpy(D.tor_hint, argv[++i], sizeof D.tor_hint);
        else if (!strcmp(argv[i], "--test-direct") || !strcmp(argv[i], "--teste-direto")) { D.test_direct = 1; store_set_fast_kdf(1); }
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "--versao")) { printf("termchatd %s (protocol %d)\n", TC_VERSION, TCD_PROTO); return 0; }
        else { usage(); return (!strcmp(argv[i], "--help") || !strcmp(argv[i], "--ajuda")) ? 0 : 2; }
    }
    if (sodium_init() < 0) { fprintf(stderr, "termchatd: libsodium failed to initialize\n"); return 1; }
    if (!D.sock_path[0] && default_socket(D.sock_path, sizeof D.sock_path) != 0) return 1;
    D.listen_fd = listen_unix(D.sock_path);
    if (D.listen_fd == -2) return 3;
    if (D.listen_fd < 0) { fprintf(stderr, "termchatd: could not open %s: %s\n", D.sock_path, strerror(errno)); return 1; }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    fprintf(stderr, "termchatd %s listening on %s\n", TC_VERSION, D.sock_path);

    while (!D.quit) {
        struct pollfd pf[MAX_CLIENTS + 1];
        int map[MAX_CLIENTS + 1], np = 0;
        pf[np].fd = D.listen_fd; pf[np].events = POLLIN; map[np++] = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (D.cl[i].fd < 0) continue;
            pf[np].fd = D.cl[i].fd;
            pf[np].events = POLLIN | (D.cl[i].out.len ? POLLOUT : 0);
            map[np++] = i;
        }
        /* With a vault open, tc_poll waits on the network; here we only look at the clients. */
        int r = poll(pf, (nfds_t)np, D.ctx ? 0 : 50);
        if (r > 0) {
            for (int j = 0; j < np; j++) {
                if (!pf[j].revents) continue;
                if (map[j] < 0) {
                    int fd = accept(D.listen_fd, NULL, NULL);
                    if (fd < 0) continue;
                    int slot = -1;
                    for (int i = 0; i < MAX_CLIENTS; i++) if (D.cl[i].fd < 0) { slot = i; break; }
                    if (slot < 0) { close(fd); continue; }
                    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
                    D.cl[slot].fd = fd;
                    continue;
                }
                client_t *c = &D.cl[map[j]];
                if (pf[j].revents & (POLLERR | POLLNVAL)) { client_drop(c); continue; }
                if (pf[j].revents & (POLLIN | POLLHUP)) client_read(c);
                if (c->fd >= 0 && (pf[j].revents & POLLOUT)) client_write(c);
            }
        }
        if (D.ctx) tc_poll(D.ctx, 20);
        for (int i = 0; i < MAX_CLIENTS; i++) if (D.cl[i].fd >= 0 && D.cl[i].out.len) client_write(&D.cl[i]);
    }

    fprintf(stderr, "termchatd: encerrando\n");
    if (D.ctx) tc_close(D.ctx);   /* closes connections with BYE and shuts tor down */
    for (int i = 0; i < MAX_CLIENTS; i++) client_drop(&D.cl[i]);
    close(D.listen_fd);
    unlink(D.sock_path);
    return 0;
}
