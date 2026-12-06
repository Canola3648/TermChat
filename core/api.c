/* API pública do núcleo: cofre, contatos, mensagens, fila offline e o laço de eventos. */
#include "internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#  include <dirent.h>
#  include <sys/select.h>
#  include <unistd.h>
#endif

#define BACKOFF_MIN_S      30
#define BACKOFF_MAX_S      (15 * 60)
#define CONNECT_TIMEOUT_MS (150 * 1000)
#define ACCEPT_HS_TIMEOUT_MS (90 * 1000)
#define UNKNOWN_TIMEOUT_MS (30 * 1000)
#define PING_EVERY_MS      (60 * 1000)
#define DEAD_AFTER_MS      (180 * 1000)
#define REQ_PER_HOUR       20
#define MAX_CONNS          128

/* ================================================================ tipos */
struct conn_s;

typedef struct contact_s {
    uint8_t  pk[32];
    char     id[65];
    char     hid[65];
    char     onion[57];
    char     nick[TC_MAX_NICK + 1];
    char     note[256];
    int      state, ephemeral, unread;
    int64_t  created;
    /* em tempo de execução */
    struct conn_s *conn;      /* conexão pronta em uso */
    int64_t  next_try_ms;
    int      backoff_s;
    uint16_t direct_port;     /* só testes */
} contact_t;

enum { CS_CONNECTING, CS_SOCKS_METHOD, CS_SOCKS_CONNECT, CS_HS, CS_READY };

typedef struct conn_s {
    tc_sock    fd;
    int        st, initiator, dead, close_after_flush, unknown_peer, via_socks;
    contact_t *c;
    tc_buf     in, out;
    tc_hs      hs;
    int        hs_step;
    uint8_t    rxkey[32];
    uint8_t    peer_pk[32];
    tc_stream  ss;
    int64_t    created_ms, last_rx_ms, last_ping_ms;
    struct conn_s *next;
} conn_t;

struct tc_ctx {
    tc_store  st;
    char      dir[1024];
    uint8_t   id_pk[32], id_sk[64];
    char      id_hex[65];
    char      onion[57];
    char      onion_key[200];
    char      my_tcid[TC_TCID_STRLEN];
    char      tor_path[1024];
    tc_tor    tor;
    int       started, direct;
    tc_sock   listen_fd;
    uint16_t  listen_port;
    int       net, progress;
    int64_t   next_tor_check;
    tc_event_cb cb;
    void     *user;
    contact_t **contacts;
    int       ncontacts, capcontacts;
    conn_t   *conns;
    int64_t   req_window;
    int       req_count;
};

/* ================================================================ erros */
const char *tc_strerror(int err)
{
    switch (err) {
    case TC_OK: return "ok";
    case TC_ERR_PASSWORD: return "senha incorreta";
    case TC_ERR_NOT_FOUND: return "não encontrado";
    case TC_ERR_EXISTS: return "já existe";
    case TC_ERR_TOR_MISSING: return "tor não encontrado";
    case TC_ERR_TOR: return "falha ao controlar o tor";
    case TC_ERR_INVALID: return "dado inválido";
    case TC_ERR_IO: return "erro de leitura/escrita no disco";
    case TC_ERR_NO_VAULT: return "este perfil ainda não tem cofre";
    case TC_ERR_STATE: return "operação não permitida agora";
    case TC_ERR_WEAK_PASS: return "senha curta demais (mínimo 8 caracteres)";
    default: return "erro";
    }
}

const char *tc_tor_help(void)
{
#ifdef _WIN32
    return "Instale o Tor Expert Bundle (https://www.torproject.org/download/tor/), "
           "descompacte e coloque a pasta do tor.exe no PATH, ou rode com --tor <caminho do tor.exe>.";
#elif defined(__APPLE__)
    return "Instale o tor com 'brew install tor' ou rode com --tor <caminho>.";
#else
    return "Instale o tor pelo gerenciador de pacotes (ex.: 'sudo apt install tor') ou rode com --tor <caminho>.";
#endif
}

/* ================================================================ eventos */
static void emit(tc_ctx *ctx, tc_event_type type, contact_t *c, const char *mid, const char *text,
                 int64_t ts, int state, int progress)
{
    if (!ctx->cb) return;
    tc_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.contact_id = c ? c->id : NULL;
    ev.message_id = mid;
    ev.text = text;
    ev.timestamp = ts ? ts : tc_now();
    ev.state = state;
    ev.progress = progress;
    ctx->cb(&ev, ctx->user);
}

static void set_net(tc_ctx *ctx, int net, int progress, const char *text)
{
    ctx->net = net;
    ctx->progress = progress;
    emit(ctx, TC_EV_STATUS, NULL, NULL, text, 0, net, progress);
}

/* ================================================================ ids */
static int onion_valid(const char *s)
{
    uint8_t raw[35];
    if (!b32_valid(s, 56)) return 0;
    char low[57];
    for (int i = 0; i < 56; i++) low[i] = (char)tolower((unsigned char)s[i]);
    low[56] = 0;
    if (b32_decode(low, raw, 35) != 0) return 0;
    return raw[34] == 3;   /* versão 3 */
}

static void make_tcid(const char *onion, const uint8_t pk[32], char out[TC_TCID_STRLEN])
{
    char b[60];
    b32_encode(pk, 32, b);
    snprintf(out, TC_TCID_STRLEN, "tc1:%s:%s", onion, b);
}

static int parse_tcid(const char *s, char onion[57], uint8_t pk[32])
{
    char tmp[TC_TCID_STRLEN];
    size_t n = strlen(s);
    if (n >= sizeof tmp) return -1;
    for (size_t i = 0; i <= n; i++) tmp[i] = (char)tolower((unsigned char)s[i]);
    while (n && isspace((unsigned char)tmp[n - 1])) tmp[--n] = 0;
    if (strncmp(tmp, "tc1:", 4) != 0) return -1;
    char *a = tmp + 4, *b = strchr(a, ':');
    if (!b) return -1;
    *b++ = 0;
    if (strlen(a) == 62 && strcmp(a + 56, ".onion") == 0) a[56] = 0;
    if (!onion_valid(a) || b32_decode(b, pk, 32) != 0) return -1;
    memcpy(onion, a, 57);
    return 0;
}

/* ================================================================ contatos */
static int contact_save(tc_ctx *ctx, contact_t *c)
{
    tc_buf b = {0};
    buf_u8(&b, 1);
    buf_append(&b, c->pk, 32);
    buf_str8(&b, c->onion);
    buf_str8(&b, c->nick);
    buf_str16(&b, c->note);
    buf_u8(&b, (uint8_t)c->state);
    buf_u8(&b, (uint8_t)c->ephemeral);
    buf_u64(&b, (uint64_t)c->created);
    buf_u16(&b, (uint16_t)(c->unread > 65535 ? 65535 : c->unread));
    int rc = store_contact_put(&ctx->st, c->hid, b.p, b.len);
    buf_free(&b);
    return rc;
}

static contact_t *contact_push(tc_ctx *ctx, const uint8_t pk[32])
{
    if (ctx->ncontacts == ctx->capcontacts) {
        int ncap = ctx->capcontacts ? ctx->capcontacts * 2 : 16;
        contact_t **n = realloc(ctx->contacts, (size_t)ncap * sizeof *n);
        if (!n) return NULL;
        ctx->contacts = n;
        ctx->capcontacts = ncap;
    }
    contact_t *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    memcpy(c->pk, pk, 32);
    hex_encode(pk, 32, c->id);
    store_hid(&ctx->st, "contact", pk, 32, c->hid);
    c->backoff_s = BACKOFF_MIN_S;
    c->created = tc_now();
    ctx->contacts[ctx->ncontacts++] = c;
    return c;
}

static int load_contact_cb(void *user, const uint8_t *data, size_t n)
{
    tc_ctx *ctx = user;
    tc_rd r;
    rd_init(&r, data, n);
    if (rd_u8(&r) != 1) return 0;
    const uint8_t *pk = rd_bytes(&r, 32);
    if (!pk) return 0;
    contact_t tmp;
    memset(&tmp, 0, sizeof tmp);
    rd_str8(&r, tmp.onion, sizeof tmp.onion);
    rd_str8(&r, tmp.nick, sizeof tmp.nick);
    rd_str16(&r, tmp.note, sizeof tmp.note);
    tmp.state = rd_u8(&r);
    tmp.ephemeral = rd_u8(&r);
    tmp.created = (int64_t)rd_u64(&r);
    tmp.unread = rd_u16(&r);
    if (r.err) return 0;
    contact_t *c = contact_push(ctx, pk);
    if (!c) return 0;
    memcpy(c->onion, tmp.onion, sizeof c->onion);
    memcpy(c->nick, tmp.nick, sizeof c->nick);
    memcpy(c->note, tmp.note, sizeof c->note);
    c->state = tmp.state;
    c->ephemeral = tmp.ephemeral;
    c->created = tmp.created;
    c->unread = tmp.unread;
    return 0;
}

static contact_t *contact_by_pk(tc_ctx *ctx, const uint8_t pk[32])
{
    for (int i = 0; i < ctx->ncontacts; i++)
        if (sodium_memcmp(ctx->contacts[i]->pk, pk, 32) == 0) return ctx->contacts[i];
    return NULL;
}

static contact_t *contact_by_id(tc_ctx *ctx, const char *id)
{
    if (!id) return NULL;
    for (int i = 0; i < ctx->ncontacts; i++)
        if (strcmp(ctx->contacts[i]->id, id) == 0) return ctx->contacts[i];
    return NULL;
}

static int nick_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++, b++;
    }
    return *a == *b;
}

static contact_t *contact_by_nick(tc_ctx *ctx, const char *nick, contact_t *except)
{
    for (int i = 0; i < ctx->ncontacts; i++) {
        contact_t *c = ctx->contacts[i];
        if (c != except && c->state != TC_CONTACT_BLOCKED && nick_eq(c->nick, nick)) return c;
    }
    return NULL;
}

static void unique_nick(tc_ctx *ctx, contact_t *self, const char *want, char out[TC_MAX_NICK + 1])
{
    char base[TC_MAX_NICK + 1];
    tc_sanitize_nick(want, base, sizeof base);
    if (!base[0]) tc_strcpy(base, "contato", sizeof base);
    tc_strcpy(out, base, TC_MAX_NICK + 1);
    for (int i = 2; contact_by_nick(ctx, out, self) && i < 1000; i++) {
        base[TC_MAX_NICK - 5] = 0;
        snprintf(out, TC_MAX_NICK + 1, "%.42s-%d", base, i);
    }
}

static void fill_contact(tc_ctx *ctx, contact_t *c, tc_contact *o)
{
    memset(o, 0, sizeof *o);
    tc_strcpy(o->id, c->id, sizeof o->id);
    tc_strcpy(o->nickname, c->nick, sizeof o->nickname);
    if (c->onion[0]) make_tcid(c->onion, c->pk, o->tc_id);
    o->state = c->state;
    o->online = c->conn != NULL;
    o->ephemeral = c->ephemeral;
    o->unread = c->unread;
    o->queued = store_msg_count_outbox(&ctx->st, c->hid);
}

/* ================================================================ conexões */
static conn_t *conn_new(tc_ctx *ctx, tc_sock fd, int initiator, contact_t *c)
{
    int n = 0;
    for (conn_t *k = ctx->conns; k; k = k->next) if (!k->dead) n++;
    if (n >= MAX_CONNS) { sock_close(fd); return NULL; }
    conn_t *k = calloc(1, sizeof *k);
    if (!k) { sock_close(fd); return NULL; }
    k->fd = fd;
    k->initiator = initiator;
    k->c = c;
    k->created_ms = k->last_rx_ms = k->last_ping_ms = tc_now_ms();
    k->next = ctx->conns;
    ctx->conns = k;
    return k;
}

static void conn_close(tc_ctx *ctx, conn_t *k, const char *why)
{
    if (k->dead) return;
    k->dead = 1;
    contact_t *c = k->c;
    if (c && c->conn == k) {
        c->conn = NULL;
        int64_t retry = tc_now_ms() + BACKOFF_MIN_S * 1000;
        if (c->next_try_ms < retry) c->next_try_ms = retry;
        emit(ctx, TC_EV_CONTACT_OFFLINE, c, NULL, why, 0, 0, 0);
    }
}

static void conn_free(conn_t *k)
{
    sock_close(k->fd);
    buf_free(&k->in);
    buf_free(&k->out);
    hs_wipe(&k->hs);
    sodium_memzero(&k->ss, sizeof k->ss);
    sodium_memzero(k->rxkey, sizeof k->rxkey);
    free(k);
}

static void conn_flush(tc_ctx *ctx, conn_t *k)
{
    while (!k->dead && k->out.len > 0 && k->st != CS_CONNECTING) {
        long r = sock_send(k->fd, k->out.p, k->out.len);
        if (r == -1) return;
        if (r < 0) { conn_close(ctx, k, "erro ao enviar"); return; }
        buf_consume(&k->out, (size_t)r);
    }
    if (!k->dead && k->close_after_flush && k->out.len == 0) conn_close(ctx, k, NULL);
}

static int send_body(tc_ctx *ctx, conn_t *k, const tc_buf *body)
{
    if (k->dead || k->st != CS_READY) return -1;
    if (stream_seal(&k->ss, body->p, body->len, &k->out) != 0) { conn_close(ctx, k, "erro de cifra"); return -1; }
    conn_flush(ctx, k);
    return 0;
}

static void send_simple(tc_ctx *ctx, conn_t *k, uint8_t type)
{
    tc_buf b = {0};
    buf_u8(&b, type);
    send_body(ctx, k, &b);
    buf_free(&b);
}

static int start_connect(tc_ctx *ctx, contact_t *c)
{
    tc_sock fd;
    if (ctx->direct) {
        if (!c->direct_port) return -1;
        fd = sock_connect_local(c->direct_port, 1);
    } else {
        fd = sock_connect_local(ctx->tor.socks_port, 1);
    }
    if (fd == TC_BADSOCK) return -1;
    conn_t *k = conn_new(ctx, fd, 1, c);
    if (!k) return -1;
    k->st = CS_CONNECTING;
    k->via_socks = !ctx->direct;
    return 0;
}

static int has_pending_conn(tc_ctx *ctx, contact_t *c)
{
    for (conn_t *k = ctx->conns; k; k = k->next)
        if (!k->dead && k->c == c && k->initiator && k->st != CS_READY) return 1;
    return 0;
}

static void begin_hs_initiator(tc_ctx *ctx, conn_t *k)
{
    uint8_t m1[TC_HS1_LEN];
    k->st = CS_HS;
    k->hs_step = 0;
    hs_init(&k->hs, 1);
    hs_msg1(&k->hs, m1);
    frame_put(&k->out, m1, sizeof m1);
    conn_flush(ctx, k);
}

/* ------------------------------------------------------------ mensagens de saída */
typedef struct { tc_buf list; } outbox_acc;

static int outbox_cb(void *user, int outgoing, int state, const uint8_t *data, size_t n)
{
    outbox_acc *a = user;
    buf_u8(&a->list, (uint8_t)state);
    buf_u16(&a->list, (uint16_t)n);
    buf_append(&a->list, data, n);
    return 0;
}

static void flush_outbox(tc_ctx *ctx, contact_t *c)
{
    conn_t *k = c->conn;
    if (!k || k->st != CS_READY || c->state != TC_CONTACT_ACCEPTED) return;
    outbox_acc a = { {0} };
    store_msg_outbox(&ctx->st, c->hid, outbox_cb, &a);
    tc_rd r;
    rd_init(&r, a.list.p, a.list.len);
    while (!r.err && r.off < r.len) {
        int state = rd_u8(&r);
        uint16_t n = rd_u16(&r);
        const uint8_t *blob = rd_bytes(&r, n);
        if (!blob || n < 16) break;
        tc_buf body = {0};
        buf_u8(&body, TC_M_MSG);
        buf_append(&body, blob, n);          /* id | horário | texto */
        int ok = send_body(ctx, k, &body) == 0;
        buf_free(&body);
        if (!ok) break;
        if (state == TC_MSG_QUEUED) {
            char mid[33];
            hex_encode(blob, 16, mid);
            store_msg_set_state(&ctx->st, c->hid, mid, TC_MSG_SENT);
            emit(ctx, TC_EV_MESSAGE_STATE, c, mid, NULL, 0, TC_MSG_SENT, 0);
        }
    }
    buf_free(&a.list);
}

static void send_contact_req(tc_ctx *ctx, conn_t *k)
{
    char nick[TC_MAX_NICK + 1] = "";
    tc_setting_get(ctx, "apelido", nick, sizeof nick);
    tc_buf b = {0};
    buf_u8(&b, TC_M_CONTACT_REQ);
    buf_str8(&b, ctx->onion);
    buf_str8(&b, nick);
    buf_str16(&b, k->c->note);
    send_body(ctx, k, &b);
    buf_free(&b);
}

static void contact_became_accepted(tc_ctx *ctx, contact_t *c)
{
    c->state = TC_CONTACT_ACCEPTED;
    c->backoff_s = BACKOFF_MIN_S;
    contact_save(ctx, c);
    emit(ctx, TC_EV_CONTACT_UPDATED, c, NULL, "aceito", 0, c->state, 0);
}

/* ------------------------------------------------------------ conexão pronta */
static void on_ready(tc_ctx *ctx, conn_t *k)
{
    k->st = CS_READY;
    k->last_rx_ms = k->last_ping_ms = tc_now_ms();
    memcpy(k->peer_pk, k->hs.peer_id, 32);
    if (!k->initiator) {
        contact_t *c = contact_by_pk(ctx, k->hs.peer_id);
        if (c && c->state == TC_CONTACT_BLOCKED) { conn_close(ctx, k, NULL); return; }
        if (!c) { k->unknown_peer = 1; hs_wipe(&k->hs); return; }
        k->c = c;
    }
    hs_wipe(&k->hs);
    contact_t *c = k->c;
    if (c->conn && c->conn != k && !c->conn->dead) {
        /* Duas conexões com o mesmo contato: fica a iniciada pelo lado de chave menor. */
        int me_smaller = memcmp(ctx->id_pk, c->pk, 32) < 0;
        int keep_new = (k->initiator == me_smaller);
        if (!keep_new) { k->c = NULL; k->close_after_flush = 1; conn_close(ctx, k, NULL); return; }
        conn_t *old = c->conn;
        c->conn = k;          /* troca sem anunciar offline */
        old->c = NULL;
        old->close_after_flush = 1;
        conn_flush(ctx, old);
    }
    int was_online = c->conn != NULL;
    c->conn = k;
    c->next_try_ms = 0;
    if (c->state == TC_CONTACT_ACCEPTED) c->backoff_s = BACKOFF_MIN_S;
    if (!was_online) emit(ctx, TC_EV_CONTACT_ONLINE, c, NULL, NULL, 0, 0, 0);

    if (c->state == TC_CONTACT_PENDING_OUT) {
        send_contact_req(ctx, k);
    } else if (c->state == TC_CONTACT_ACCEPTED) {
        send_simple(ctx, k, TC_M_CONTACT_ACCEPT);
        flush_outbox(ctx, c);
    }
}

/* ------------------------------------------------------------ mensagens de entrada */
static void handle_unknown_req(tc_ctx *ctx, conn_t *k, tc_rd *r)
{
    char onion[64], nick[256], note[256];
    rd_str8(r, onion, sizeof onion);
    rd_str8(r, nick, sizeof nick);
    rd_str16(r, note, sizeof note);
    k->close_after_flush = 1;
    conn_flush(ctx, k);
    if (r->err || !onion_valid(onion) || !tc_utf8_valid(note, strlen(note))) return;
    int64_t now = tc_now();
    if (now - ctx->req_window > 3600) { ctx->req_window = now; ctx->req_count = 0; }
    if (++ctx->req_count > REQ_PER_HOUR) return;
    contact_t *c = contact_push(ctx, k->peer_pk);
    if (!c) return;
    for (int i = 0; i < 56; i++) c->onion[i] = (char)tolower((unsigned char)onion[i]);
    c->onion[56] = 0;
    unique_nick(ctx, c, nick, c->nick);
    tc_strcpy(c->note, note, sizeof c->note);
    c->state = TC_CONTACT_PENDING_IN;
    contact_save(ctx, c);
    emit(ctx, TC_EV_CONTACT_REQUEST, c, NULL, c->note, 0, c->state, 0);
}

static void handle_body(tc_ctx *ctx, conn_t *k, const uint8_t *body, size_t n)
{
    tc_rd r;
    rd_init(&r, body + 1, n - 1);
    uint8_t type = body[0];
    k->last_rx_ms = tc_now_ms();

    if (k->unknown_peer) {
        if (type == TC_M_CONTACT_REQ) handle_unknown_req(ctx, k, &r);
        else conn_close(ctx, k, NULL);
        return;
    }
    contact_t *c = k->c;
    if (!c) return;   /* conexão duplicada sendo encerrada */

    switch (type) {
    case TC_M_CONTACT_REQ: {
        char onion[64];
        rd_str8(&r, onion, sizeof onion);
        if (c->state == TC_CONTACT_PENDING_OUT) {
            /* os dois se adicionaram: vira contato */
            contact_became_accepted(ctx, c);
            send_simple(ctx, k, TC_M_CONTACT_ACCEPT);
            flush_outbox(ctx, c);
        } else if (c->state == TC_CONTACT_ACCEPTED) {
            send_simple(ctx, k, TC_M_CONTACT_ACCEPT);
        }
        break;
    }
    case TC_M_CONTACT_ACCEPT:
        if (c->state == TC_CONTACT_PENDING_OUT) {
            contact_became_accepted(ctx, c);
            flush_outbox(ctx, c);
        }
        break;
    case TC_M_MSG: {
        if (c->state != TC_CONTACT_ACCEPTED) break;
        const uint8_t *id = rd_bytes(&r, 16);
        int64_t ts = (int64_t)rd_u64(&r);
        uint16_t len = rd_u16(&r);
        const uint8_t *txt = rd_bytes(&r, len);
        if (r.err || len == 0 || len > TC_MAX_TEXT || !tc_utf8_valid((const char *)txt, len) ||
            memchr(txt, 0, len)) {
            conn_close(ctx, k, "mensagem malformada");
            return;
        }
        char mid[33];
        hex_encode(id, 16, mid);
        if (!store_msg_exists(&ctx->st, c->hid, mid)) {
            tc_buf blob = {0};
            buf_append(&blob, id, 16);
            buf_u64(&blob, (uint64_t)ts);
            buf_u16(&blob, len);
            buf_append(&blob, txt, len);
            store_msg_add(&ctx->st, c->hid, mid, 0, TC_MSG_RECEIVED, blob.p, blob.len);
            buf_free(&blob);
            c->unread++;
            contact_save(ctx, c);
            char *text = malloc((size_t)len + 1);
            if (text) {
                memcpy(text, txt, len);
                text[len] = 0;
                emit(ctx, TC_EV_MESSAGE, c, mid, text, ts, TC_MSG_RECEIVED, 0);
                sodium_memzero(text, len);
                free(text);
            }
        }
        tc_buf ack = {0};
        buf_u8(&ack, TC_M_ACK);
        buf_append(&ack, id, 16);
        send_body(ctx, k, &ack);
        buf_free(&ack);
        break;
    }
    case TC_M_ACK: {
        const uint8_t *id = rd_bytes(&r, 16);
        if (!id) break;
        char mid[33];
        hex_encode(id, 16, mid);
        int prev = store_msg_set_state(&ctx->st, c->hid, mid, TC_MSG_DELIVERED);
        if (prev >= 0 && prev < TC_MSG_DELIVERED)
            emit(ctx, TC_EV_MESSAGE_STATE, c, mid, NULL, 0, TC_MSG_DELIVERED, 0);
        break;
    }
    case TC_M_PING: send_simple(ctx, k, TC_M_PONG); break;
    case TC_M_PONG: break;
    case TC_M_BYE: conn_close(ctx, k, "o contato saiu"); break;
    default: break;   /* tipos futuros são ignorados */
    }
}

static void handle_frame(tc_ctx *ctx, conn_t *k, const uint8_t *data, size_t n)
{
    if (k->st == CS_READY) {
        uint8_t *body = malloc(TC_FRAME_MAX + 1);
        size_t bl = 0;
        if (!body) { conn_close(ctx, k, NULL); return; }
        if (stream_open(&k->ss, data, n, body, &bl) != 0) {
            conn_close(ctx, k, "quadro inválido (possível adulteração)");
        } else {
            handle_body(ctx, k, body, bl);
        }
        sodium_memzero(body, bl);
        free(body);
        return;
    }
    uint8_t tx[32], header[crypto_secretstream_xchacha20poly1305_HEADERBYTES];
    if (k->initiator) {
        if (k->hs_step == 0) {
            uint8_t m3[TC_HS3_LEN];
            if (hs_read_msg2(&k->hs, data, n) != 0 || sodium_memcmp(k->hs.peer_id, k->c->pk, 32) != 0) {
                conn_close(ctx, k, "identidade do contato não confere");
                return;
            }
            hs_msg3(&k->hs, ctx->id_pk, ctx->id_sk, m3);
            frame_put(&k->out, m3, sizeof m3);
            hs_transport_keys(&k->hs, tx, k->rxkey);
            stream_init_push(&k->ss, tx, header);
            frame_put(&k->out, header, sizeof header);
            sodium_memzero(tx, sizeof tx);
            k->hs_step = 1;
            conn_flush(ctx, k);
        } else {
            if (n != sizeof header || stream_init_pull(&k->ss, k->rxkey, data) != 0) { conn_close(ctx, k, "handshake"); return; }
            sodium_memzero(k->rxkey, sizeof k->rxkey);
            on_ready(ctx, k);
        }
    } else {
        if (k->hs_step == 0) {
            uint8_t m2[TC_HS2_LEN];
            if (hs_read_msg1(&k->hs, data, n) != 0) { conn_close(ctx, k, NULL); return; }
            hs_msg2(&k->hs, ctx->id_pk, ctx->id_sk, m2);
            frame_put(&k->out, m2, sizeof m2);
            k->hs_step = 1;
            conn_flush(ctx, k);
        } else if (k->hs_step == 1) {
            if (hs_read_msg3(&k->hs, data, n) != 0) { conn_close(ctx, k, NULL); return; }
            hs_transport_keys(&k->hs, tx, k->rxkey);
            stream_init_push(&k->ss, tx, header);
            frame_put(&k->out, header, sizeof header);
            sodium_memzero(tx, sizeof tx);
            k->hs_step = 2;
            conn_flush(ctx, k);
        } else {
            if (n != sizeof header || stream_init_pull(&k->ss, k->rxkey, data) != 0) { conn_close(ctx, k, NULL); return; }
            sodium_memzero(k->rxkey, sizeof k->rxkey);
            on_ready(ctx, k);
        }
    }
}

static const char *socks_err(int rep)
{
    switch (rep) {
    case 1: return "falha geral do SOCKS";
    case 4: return "contato inalcançável (offline?)";
    case 5: return "conexão recusada";
    case 6: return "tempo esgotado no Tor";
    default: return "falha ao conectar pelo Tor";
    }
}

static void process_input(tc_ctx *ctx, conn_t *k)
{
    for (;;) {
        if (k->dead) return;
        if (k->st == CS_SOCKS_METHOD) {
            if (k->in.len < 2) return;
            if (k->in.p[0] != 5 || k->in.p[1] != 0) { conn_close(ctx, k, "SOCKS recusou"); return; }
            buf_consume(&k->in, 2);
            uint8_t req[5 + 62 + 2];
            char host[64];
            snprintf(host, sizeof host, "%s.onion", k->c->onion);
            size_t hl = strlen(host);
            req[0] = 5; req[1] = 1; req[2] = 0; req[3] = 3; req[4] = (uint8_t)hl;
            memcpy(req + 5, host, hl);
            req[5 + hl] = (uint8_t)(TC_ONION_PORT >> 8);
            req[6 + hl] = (uint8_t)(TC_ONION_PORT & 0xff);
            buf_append(&k->out, req, 7 + hl);
            k->st = CS_SOCKS_CONNECT;
            conn_flush(ctx, k);
            continue;
        }
        if (k->st == CS_SOCKS_CONNECT) {
            if (k->in.len < 5) return;
            if (k->in.p[0] != 5 || k->in.p[1] != 0) { conn_close(ctx, k, socks_err(k->in.p[1])); return; }
            size_t need = k->in.p[3] == 1 ? 10 : k->in.p[3] == 4 ? 22 : k->in.p[3] == 3 ? (size_t)7 + k->in.p[4] : 0;
            if (!need) { conn_close(ctx, k, "resposta SOCKS inválida"); return; }
            if (k->in.len < need) return;
            buf_consume(&k->in, need);
            begin_hs_initiator(ctx, k);
            continue;
        }
        if (k->st == CS_HS || k->st == CS_READY) {
            const uint8_t *d;
            size_t n;
            int r = frame_peek(&k->in, &d, &n);
            if (r < 0) { conn_close(ctx, k, "quadro inválido"); return; }
            if (r == 0) return;
            uint8_t *copy = malloc(n);
            if (!copy) { conn_close(ctx, k, NULL); return; }
            memcpy(copy, d, n);
            buf_consume(&k->in, 2 + n);
            handle_frame(ctx, k, copy, n);
            free(copy);
            continue;
        }
        return;
    }
}

/* ================================================================ laço */
static void timers(tc_ctx *ctx)
{
    int64_t now = tc_now_ms();

    if (!ctx->direct && ctx->started && ctx->net != TC_NET_ERROR && now >= ctx->next_tor_check) {
        int prog = 0;
        char sum[128];
        if (tor_bootstrap(&ctx->tor, &prog, sum, sizeof sum) != TC_OK) {
            set_net(ctx, TC_NET_ERROR, 0, "o tor parou de responder");
            for (conn_t *k = ctx->conns; k; k = k->next) conn_close(ctx, k, "tor parou");
        } else if (ctx->net != TC_NET_ONLINE) {
            if (prog >= 100) set_net(ctx, TC_NET_ONLINE, 100, "conectado à rede Tor");
            else if (prog != ctx->progress || ctx->net != TC_NET_BOOTSTRAP) set_net(ctx, TC_NET_BOOTSTRAP, prog, sum);
        }
        ctx->next_tor_check = now + (ctx->net == TC_NET_ONLINE ? 10000 : 700);
    }

    if (ctx->net == TC_NET_ONLINE) {
        for (int i = 0; i < ctx->ncontacts; i++) {
            contact_t *c = ctx->contacts[i];
            if (c->state != TC_CONTACT_ACCEPTED && c->state != TC_CONTACT_PENDING_OUT) continue;
            if (c->conn || now < c->next_try_ms || has_pending_conn(ctx, c)) continue;
            if (start_connect(ctx, c) == 0 || ctx->direct) {
                c->next_try_ms = now + (int64_t)c->backoff_s * 1000;
                c->backoff_s = c->backoff_s * 2 > BACKOFF_MAX_S ? BACKOFF_MAX_S : c->backoff_s * 2;
            }
        }
    }

    for (conn_t *k = ctx->conns; k; k = k->next) {
        if (k->dead) continue;
        if (k->st != CS_READY) {
            int64_t lim = k->initiator ? CONNECT_TIMEOUT_MS : ACCEPT_HS_TIMEOUT_MS;
            if (now - k->created_ms > lim) conn_close(ctx, k, "tempo esgotado");
        } else if (k->unknown_peer) {
            if (now - k->created_ms > UNKNOWN_TIMEOUT_MS) conn_close(ctx, k, NULL);
        } else {
            if (now - k->last_rx_ms > DEAD_AFTER_MS) conn_close(ctx, k, "sem resposta");
            else if (now - k->last_ping_ms > PING_EVERY_MS) { k->last_ping_ms = now; send_simple(ctx, k, TC_M_PING); }
        }
    }
}

static void sweep(tc_ctx *ctx)
{
    conn_t **pp = &ctx->conns;
    while (*pp) {
        conn_t *k = *pp;
        if (k->dead) { *pp = k->next; conn_free(k); }
        else pp = &k->next;
    }
}

int tc_poll(tc_ctx *ctx, int timeout_ms)
{
    if (!ctx->started) {
#ifdef _WIN32
        Sleep((DWORD)timeout_ms);
#else
        usleep((useconds_t)timeout_ms * 1000);
#endif
        return TC_OK;
    }
    timers(ctx);

    fd_set rs, ws, es;
    FD_ZERO(&rs); FD_ZERO(&ws); FD_ZERO(&es);
    tc_sock maxfd = 0;
    int nfds = 0;
#define ADDFD(set, s) do { FD_SET((s), (set)); if ((s) > maxfd) maxfd = (s); nfds++; } while (0)
    if (ctx->listen_fd != TC_BADSOCK) ADDFD(&rs, ctx->listen_fd);
    for (conn_t *k = ctx->conns; k; k = k->next) {
        if (k->dead || nfds >= FD_SETSIZE - 2) continue;
        ADDFD(&rs, k->fd);
        if (k->st == CS_CONNECTING || k->out.len) FD_SET(k->fd, &ws);
        if (k->st == CS_CONNECTING) FD_SET(k->fd, &es);
    }
#undef ADDFD
    if (nfds == 0) {
#ifdef _WIN32
        Sleep((DWORD)timeout_ms);
#else
        usleep((useconds_t)timeout_ms * 1000);
#endif
        return TC_OK;
    }
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int r = select((int)maxfd + 1, &rs, &ws, &es, &tv);
    if (r < 0) return TC_OK;

    if (ctx->listen_fd != TC_BADSOCK && FD_ISSET(ctx->listen_fd, &rs)) {
        tc_sock s;
        while ((s = sock_accept(ctx->listen_fd)) != TC_BADSOCK) {
            conn_t *k = conn_new(ctx, s, 0, NULL);
            if (!k) break;
            k->st = CS_HS;
            k->hs_step = 0;
            hs_init(&k->hs, 0);
        }
    }

    for (conn_t *k = ctx->conns; k; k = k->next) {
        if (k->dead) continue;
        if (k->st == CS_CONNECTING) {
            if (FD_ISSET(k->fd, &es)) { conn_close(ctx, k, "não conectou"); continue; }
            if (!FD_ISSET(k->fd, &ws)) continue;
            if (sock_connect_result(k->fd) != 0) { conn_close(ctx, k, "não conectou"); continue; }
            if (k->via_socks) {
                static const uint8_t hello[3] = { 5, 1, 0 };
                k->st = CS_SOCKS_METHOD;
                buf_append(&k->out, hello, 3);
                conn_flush(ctx, k);
            } else {
                begin_hs_initiator(ctx, k);
            }
            continue;
        }
        if (FD_ISSET(k->fd, &rs)) {
            uint8_t tmp[16384];
            for (;;) {
                long n = sock_recv(k->fd, tmp, sizeof tmp);
                if (n > 0) {
                    if (k->in.len + (size_t)n > 4 * (TC_FRAME_MAX + 2)) { conn_close(ctx, k, "excesso de dados"); break; }
                    buf_append(&k->in, tmp, (size_t)n);
                    if ((size_t)n < sizeof tmp) break;
                } else if (n == -1) {
                    break;
                } else {
                    process_input(ctx, k);
                    conn_close(ctx, k, "conexão encerrada");
                    break;
                }
            }
            sodium_memzero(tmp, sizeof tmp);
            process_input(ctx, k);
        }
        if (!k->dead && FD_ISSET(k->fd, &ws)) conn_flush(ctx, k);
    }
    sweep(ctx);
    return TC_OK;
}

/* ================================================================ cofre */
int tc_profile_name_valid(const char *name);

int tc_default_data_dir(const char *profile, char *out, size_t outlen)
{
    char base[1024];
    if (!profile || !*profile) profile = "padrao";
    if (!tc_profile_name_valid(profile)) return TC_ERR_INVALID;
#ifdef _WIN32
    const char *ad = getenv("APPDATA");
    if (!ad) return TC_ERR;
    snprintf(base, sizeof base, "%s\\TermChat", ad);
#else
    const char *home = getenv("HOME");
    if (!home) return TC_ERR;
    snprintf(base, sizeof base, "%s/.termchat", home);
#endif
    return tc_path_join(out, outlen, base, profile) == 0 ? TC_OK : TC_ERR;
}

int tc_vault_exists(const char *data_dir)
{
    char p[1100];
    tc_path_join(p, sizeof p, data_dir, "vault.tcv");
    return tc_file_exists(p);
}

static int lib_init(void)
{
    if (sodium_init() < 0) return TC_ERR;
    if (sock_init() != 0) return TC_ERR;
    return TC_OK;
}

int tc_vault_create(const char *data_dir, const char *password)
{
    if (lib_init()) return TC_ERR;
    uint8_t master[32];
    int rc = store_vault_create(data_dir, password, master);
    sodium_memzero(master, sizeof master);
    if (rc != TC_OK) return rc;
    tc_store st;
    rc = store_open(&st, data_dir, password);
    if (rc != TC_OK) return rc;
    uint8_t id[96];
    crypto_sign_keypair(id, id + 32);
    rc = store_kv_set(&st, "identity", id, sizeof id);
    sodium_memzero(id, sizeof id);
    store_close(&st);
    return rc;
}

int tc_restore(const char *backup_file, const char *data_dir)
{
    if (lib_init()) return TC_ERR;
    return store_restore(backup_file, data_dir);
}

static void ephemeral_cleanup(tc_ctx *ctx)
{
    for (int i = 0; i < ctx->ncontacts; i++)
        if (ctx->contacts[i]->ephemeral) store_msg_clear(&ctx->st, ctx->contacts[i]->hid, 1);
}

int tc_open(tc_ctx **out, const char *data_dir, const char *password)
{
    *out = NULL;
    if (lib_init()) return TC_ERR;
    tc_ctx *ctx = sodium_malloc(sizeof *ctx);
    if (!ctx) return TC_ERR;
    memset(ctx, 0, sizeof *ctx);
    ctx->listen_fd = TC_BADSOCK;
    ctx->tor.ctrl = TC_BADSOCK;
    tc_strcpy(ctx->dir, data_dir, sizeof ctx->dir);
    int rc = store_open(&ctx->st, data_dir, password);
    if (rc != TC_OK) { sodium_free(ctx); return rc; }

    tc_buf b = {0};
    if (store_kv_get(&ctx->st, "identity", &b) != TC_OK || b.len != 96) {
        buf_free(&b);
        store_close(&ctx->st);
        sodium_free(ctx);
        return TC_ERR_IO;
    }
    memcpy(ctx->id_pk, b.p, 32);
    memcpy(ctx->id_sk, b.p + 32, 64);
    buf_free(&b);
    hex_encode(ctx->id_pk, 32, ctx->id_hex);

    if (store_kv_get(&ctx->st, "onion", &b) == TC_OK) {
        tc_rd r;
        rd_init(&r, b.p, b.len);
        rd_str8(&r, ctx->onion, sizeof ctx->onion);
        rd_str16(&r, ctx->onion_key, sizeof ctx->onion_key);
        if (r.err || !onion_valid(ctx->onion)) { ctx->onion[0] = 0; ctx->onion_key[0] = 0; }
        else make_tcid(ctx->onion, ctx->id_pk, ctx->my_tcid);
    }
    buf_free(&b);

    store_contact_each(&ctx->st, load_contact_cb, ctx);
    ephemeral_cleanup(ctx);
    *out = ctx;
    return TC_OK;
}

void tc_close(tc_ctx *ctx)
{
    if (!ctx) return;
    for (conn_t *k = ctx->conns; k; k = k->next) {
        if (!k->dead && k->st == CS_READY && !k->unknown_peer) {
            send_simple(ctx, k, TC_M_BYE);
            conn_flush(ctx, k);
        }
    }
    ctx->cb = NULL;
    for (conn_t *k = ctx->conns; k; k = k->next) conn_close(ctx, k, NULL);
    sweep(ctx);
    if (ctx->listen_fd != TC_BADSOCK) sock_close(ctx->listen_fd);
    if (ctx->started && !ctx->direct) tor_stop(&ctx->tor);
    ephemeral_cleanup(ctx);
    for (int i = 0; i < ctx->ncontacts; i++) { sodium_memzero(ctx->contacts[i], sizeof(contact_t)); free(ctx->contacts[i]); }
    free(ctx->contacts);
    store_close(&ctx->st);
    sodium_memzero(ctx, sizeof *ctx);
    sodium_free(ctx);
}

int tc_change_password(tc_ctx *ctx, const char *old_pw, const char *new_pw)
{
    return store_change_password(&ctx->st, old_pw, new_pw);
}

int tc_backup(tc_ctx *ctx, const char *dest_file) { return store_backup(&ctx->st, dest_file); }

/* ================================================================ rede */
void tc_set_tor_path(tc_ctx *ctx, const char *path) { tc_strcpy(ctx->tor_path, path, sizeof ctx->tor_path); }

int tc_start(tc_ctx *ctx, tc_event_cb cb, void *user)
{
    ctx->cb = cb;
    ctx->user = user;
    if (ctx->started) return TC_OK;

    char exe[1024], saved[1024] = "";
    tc_setting_get(ctx, "tor", saved, sizeof saved);
    if (tor_find(ctx->tor_path[0] ? ctx->tor_path : saved, exe, sizeof exe) != 0) {
        set_net(ctx, TC_NET_ERROR, 0, "tor não encontrado");
        return TC_ERR_TOR_MISSING;
    }
    ctx->listen_port = 0;
    ctx->listen_fd = sock_listen_local(&ctx->listen_port);
    if (ctx->listen_fd == TC_BADSOCK) { set_net(ctx, TC_NET_ERROR, 0, "não consegui abrir porta local"); return TC_ERR; }

    set_net(ctx, TC_NET_STARTING, 0, exe);
    char err[300];
    int rc = tor_launch(&ctx->tor, exe, ctx->dir, err, sizeof err);
    if (rc != TC_OK) {
        sock_close(ctx->listen_fd);
        ctx->listen_fd = TC_BADSOCK;
        set_net(ctx, TC_NET_ERROR, 0, err);
        return rc;
    }

    char sid[64], newkey[200];
    rc = tor_add_onion(&ctx->tor, ctx->onion_key[0] ? ctx->onion_key : NULL, TC_ONION_PORT, ctx->listen_port,
                       sid, sizeof sid, newkey, sizeof newkey);
    if (rc != TC_OK) {
        tor_stop(&ctx->tor);
        sock_close(ctx->listen_fd);
        ctx->listen_fd = TC_BADSOCK;
        set_net(ctx, TC_NET_ERROR, 0, "o tor recusou publicar o serviço onion");
        return rc;
    }
    if (!ctx->onion_key[0]) {
        tc_strcpy(ctx->onion, sid, sizeof ctx->onion);
        tc_strcpy(ctx->onion_key, newkey, sizeof ctx->onion_key);
        tc_buf b = {0};
        buf_str8(&b, ctx->onion);
        buf_str16(&b, ctx->onion_key);
        store_kv_set(&ctx->st, "onion", b.p, b.len);
        buf_free(&b);
    }
    sodium_memzero(newkey, sizeof newkey);
    make_tcid(ctx->onion, ctx->id_pk, ctx->my_tcid);
    ctx->started = 1;
    ctx->next_tor_check = 0;
    set_net(ctx, TC_NET_BOOTSTRAP, 0, "conectando à rede Tor");
    for (int i = 0; i < ctx->ncontacts; i++) ctx->contacts[i]->next_try_ms = 0;
    return TC_OK;
}

int tc__start_direct(tc_ctx *ctx, tc_event_cb cb, void *user, uint16_t *listen_port)
{
    ctx->cb = cb;
    ctx->user = user;
    ctx->listen_fd = sock_listen_local(listen_port);
    if (ctx->listen_fd == TC_BADSOCK) return TC_ERR;
    ctx->listen_port = *listen_port;
    if (!ctx->onion[0]) {
        uint8_t raw[35];
        randombytes_buf(raw, 34);
        raw[34] = 3;
        b32_encode(raw, 35, ctx->onion);
    }
    make_tcid(ctx->onion, ctx->id_pk, ctx->my_tcid);
    ctx->direct = 1;
    ctx->started = 1;
    set_net(ctx, TC_NET_ONLINE, 100, "modo direto (teste)");
    return TC_OK;
}

int tc__contact_set_direct_port(tc_ctx *ctx, const char *contact_id, uint16_t port)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    c->direct_port = port;
    c->next_try_ms = 0;
    return TC_OK;
}

int tc_net_status_get(tc_ctx *ctx, int *progress)
{
    if (progress) *progress = ctx->progress;
    return ctx->net;
}

const char *tc_my_id(tc_ctx *ctx) { return ctx->my_tcid[0] ? ctx->my_tcid : NULL; }
const char *tc_my_contact_id(tc_ctx *ctx) { return ctx->id_hex; }

/* ================================================================ contatos (API) */
int tc_contact_add(tc_ctx *ctx, const char *tc_id, const char *nickname, const char *note)
{
    char onion[57];
    uint8_t pk[32];
    if (!tc_id || parse_tcid(tc_id, onion, pk) != 0) return TC_ERR_INVALID;
    if (sodium_memcmp(pk, ctx->id_pk, 32) == 0) return TC_ERR_INVALID;
    char nick[TC_MAX_NICK + 1];
    tc_sanitize_nick(nickname, nick, sizeof nick);
    if (!nick[0]) return TC_ERR_INVALID;
    if (note && (strlen(note) > 200 || !tc_utf8_valid(note, strlen(note)))) return TC_ERR_INVALID;

    contact_t *c = contact_by_pk(ctx, pk);
    if (contact_by_nick(ctx, nick, c)) return TC_ERR_EXISTS;
    if (c && c->state == TC_CONTACT_ACCEPTED) return TC_ERR_EXISTS;
    if (c && c->state == TC_CONTACT_PENDING_OUT) return TC_ERR_EXISTS;
    if (c && c->state == TC_CONTACT_PENDING_IN) {
        tc_strcpy(c->nick, nick, sizeof c->nick);
        memcpy(c->onion, onion, sizeof c->onion);
        return tc_contact_accept(ctx, c->id);
    }
    if (!c) c = contact_push(ctx, pk);
    if (!c) return TC_ERR;
    memcpy(c->onion, onion, sizeof c->onion);
    tc_strcpy(c->nick, nick, sizeof c->nick);
    tc_strcpy(c->note, note ? note : "", sizeof c->note);
    c->state = TC_CONTACT_PENDING_OUT;
    c->backoff_s = BACKOFF_MIN_S;
    c->next_try_ms = 0;
    contact_save(ctx, c);
    emit(ctx, TC_EV_CONTACT_UPDATED, c, NULL, "adicionado", 0, c->state, 0);
    return TC_OK;
}

int tc_contact_accept(tc_ctx *ctx, const char *contact_id)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    if (c->state != TC_CONTACT_PENDING_IN) return TC_ERR_STATE;
    c->next_try_ms = 0;
    contact_became_accepted(ctx, c);
    if (c->conn) { send_simple(ctx, c->conn, TC_M_CONTACT_ACCEPT); flush_outbox(ctx, c); }
    return TC_OK;
}

int tc_contact_reject(tc_ctx *ctx, const char *contact_id)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    if (c->state != TC_CONTACT_PENDING_IN) return TC_ERR_STATE;
    if (c->conn) conn_close(ctx, c->conn, NULL);
    c->state = TC_CONTACT_BLOCKED;
    c->nick[0] = 0;
    c->note[0] = 0;
    store_msg_clear(&ctx->st, c->hid, 0);
    contact_save(ctx, c);
    emit(ctx, TC_EV_CONTACT_UPDATED, c, NULL, "recusado", 0, c->state, 0);
    return TC_OK;
}

int tc_contact_remove(tc_ctx *ctx, const char *contact_id)
{
    for (int i = 0; i < ctx->ncontacts; i++) {
        contact_t *c = ctx->contacts[i];
        if (strcmp(c->id, contact_id) != 0) continue;
        for (conn_t *k = ctx->conns; k; k = k->next) if (k->c == c) { conn_close(ctx, k, NULL); k->c = NULL; }
        store_msg_clear(&ctx->st, c->hid, 0);
        store_contact_del(&ctx->st, c->hid);
        memmove(ctx->contacts + i, ctx->contacts + i + 1, (size_t)(ctx->ncontacts - i - 1) * sizeof *ctx->contacts);
        ctx->ncontacts--;
        sodium_memzero(c, sizeof *c);
        free(c);
        return TC_OK;
    }
    return TC_ERR_NOT_FOUND;
}

int tc_contact_rename(tc_ctx *ctx, const char *contact_id, const char *nickname)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    char nick[TC_MAX_NICK + 1];
    tc_sanitize_nick(nickname, nick, sizeof nick);
    if (!nick[0]) return TC_ERR_INVALID;
    if (contact_by_nick(ctx, nick, c)) return TC_ERR_EXISTS;
    tc_strcpy(c->nick, nick, sizeof c->nick);
    contact_save(ctx, c);
    emit(ctx, TC_EV_CONTACT_UPDATED, c, NULL, "renomeado", 0, c->state, 0);
    return TC_OK;
}

int tc_contact_set_ephemeral(tc_ctx *ctx, const char *contact_id, int on)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    c->ephemeral = on ? 1 : 0;
    contact_save(ctx, c);
    return TC_OK;
}

int tc_contacts_list(tc_ctx *ctx, tc_contact *out, int max)
{
    int n = 0;
    for (int i = 0; i < ctx->ncontacts && n < max; i++) {
        if (ctx->contacts[i]->state == TC_CONTACT_BLOCKED) continue;
        fill_contact(ctx, ctx->contacts[i], &out[n++]);
    }
    return n;
}

int tc_contact_find(tc_ctx *ctx, const char *q, tc_contact *out)
{
    if (!q || !*q) return TC_ERR_INVALID;
    contact_t *c = contact_by_nick(ctx, q, NULL);
    if (!c && strlen(q) >= 6) {
        contact_t *hit = NULL;
        int hits = 0;
        for (int i = 0; i < ctx->ncontacts; i++) {
            contact_t *x = ctx->contacts[i];
            if (x->state != TC_CONTACT_BLOCKED && strncmp(x->id, q, strlen(q)) == 0) { hit = x; hits++; }
        }
        if (hits == 1) c = hit;
    }
    if (!c) return TC_ERR_NOT_FOUND;
    if (out) fill_contact(ctx, c, out);
    return TC_OK;
}

int tc_safety_code(tc_ctx *ctx, const char *contact_id, char *out, size_t outlen)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    const uint8_t *a = ctx->id_pk, *b = c->pk;
    if (memcmp(a, b, 32) > 0) { const uint8_t *t = a; a = b; b = t; }
    uint8_t h[40];
    crypto_generichash_state g;
    crypto_generichash_init(&g, (const uint8_t *)"TermChat-safety-v1", 18, sizeof h);
    crypto_generichash_update(&g, a, 32);
    crypto_generichash_update(&g, b, 32);
    crypto_generichash_final(&g, h, sizeof h);
    size_t o = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t v = 0;
        for (int j = 0; j < 5; j++) v = (v << 8) | h[i * 5 + j];
        int w = snprintf(out + o, outlen - o, i ? " %05u" : "%05u", (unsigned)(v % 100000));
        if (w < 0 || (size_t)w >= outlen - o) return TC_ERR_INVALID;
        o += (size_t)w;
    }
    return TC_OK;
}

void tc_mark_read(tc_ctx *ctx, const char *contact_id)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (c && c->unread) { c->unread = 0; contact_save(ctx, c); }
}

/* ================================================================ mensagens (API) */
int tc_send(tc_ctx *ctx, const char *contact_id, const char *text, char out_msg_id[TC_MSGID_STRLEN])
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    if (c->state != TC_CONTACT_ACCEPTED && c->state != TC_CONTACT_PENDING_OUT) return TC_ERR_STATE;
    size_t len = text ? strlen(text) : 0;
    if (len == 0 || len > TC_MAX_TEXT || !tc_utf8_valid(text, len)) return TC_ERR_INVALID;
    uint8_t id[16];
    randombytes_buf(id, sizeof id);
    char mid[33];
    hex_encode(id, 16, mid);
    tc_buf blob = {0};
    buf_append(&blob, id, 16);
    buf_u64(&blob, (uint64_t)tc_now());
    buf_u16(&blob, (uint16_t)len);
    buf_append(&blob, text, len);
    int rc = store_msg_add(&ctx->st, c->hid, mid, 1, TC_MSG_QUEUED, blob.p, blob.len);
    buf_free(&blob);
    if (rc != TC_OK) return rc;
    if (out_msg_id) memcpy(out_msg_id, mid, sizeof mid);
    if (c->conn) flush_outbox(ctx, c);
    else if (!has_pending_conn(ctx, c)) c->next_try_ms = 0;   /* tenta já */
    return TC_OK;
}

typedef struct { tc_message *out; int max, n; } hist_acc;

static int hist_cb(void *user, int outgoing, int state, const uint8_t *data, size_t n)
{
    hist_acc *a = user;
    if (a->n >= a->max) return 1;
    tc_rd r;
    rd_init(&r, data, n);
    const uint8_t *id = rd_bytes(&r, 16);
    int64_t ts = (int64_t)rd_u64(&r);
    uint16_t len = rd_u16(&r);
    const uint8_t *txt = rd_bytes(&r, len);
    if (r.err || len > TC_MAX_TEXT) return 0;
    tc_message *m = &a->out[a->n++];
    hex_encode(id, 16, m->id);
    m->outgoing = outgoing;
    m->timestamp = ts;
    m->state = state;
    memcpy(m->text, txt, len);
    m->text[len] = 0;
    return 0;
}

int tc_history(tc_ctx *ctx, const char *contact_id, tc_message *out, int max)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    hist_acc a = { out, max, 0 };
    store_msg_last(&ctx->st, c->hid, max, hist_cb, &a);
    return a.n;
}

int tc_history_clear(tc_ctx *ctx, const char *contact_id)
{
    contact_t *c = contact_by_id(ctx, contact_id);
    if (!c) return TC_ERR_NOT_FOUND;
    return store_msg_clear(&ctx->st, c->hid, 1);
}

/* ================================================================ configurações */
int tc_setting_get(tc_ctx *ctx, const char *key, char *out, size_t outlen)
{
    char name[96];
    snprintf(name, sizeof name, "set:%s", key);
    tc_buf b = {0};
    int rc = store_kv_get(&ctx->st, name, &b);
    if (rc == TC_OK) {
        size_t n = b.len < outlen - 1 ? b.len : outlen - 1;
        memcpy(out, b.p, n);
        out[n] = 0;
    }
    buf_free(&b);
    return rc;
}

int tc_setting_set(tc_ctx *ctx, const char *key, const char *value)
{
    char name[96];
    snprintf(name, sizeof name, "set:%s", key);
    if (!value || !*value) return store_kv_del(&ctx->st, name);
    return store_kv_set(&ctx->st, name, value, strlen(value));
}

/* ================================================================ verificação inicial */
int tc_check_environment(const char *data_dir, const char *tor_hint, tc_env_report *r)
{
    memset(r, 0, sizeof *r);
    if (lib_init()) return TC_ERR;
    r->tor_ok = tor_find(tor_hint, r->tor_path, sizeof r->tor_path) == 0;
    if (tc_mkdirs(data_dir) == 0) {
        char p[1100];
        tc_path_join(p, sizeof p, data_dir, ".teste-escrita");
        r->data_ok = tc_file_write_atomic(p, "ok", 2) == 0;
        remove(p);
    }
    r->vault_exists = tc_vault_exists(data_dir);
    return (r->tor_ok && r->data_ok) ? TC_OK : TC_ERR;
}

/* ================================================================ perfis */
int tc_profile_name_valid(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (n == 0 || n >= TC_PROFILE_MAX) return 0;
    for (const char *p = name; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '_')) return 0;
    return 1;
}

static int name_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void consider_profile(char names[][TC_PROFILE_MAX], int *n, int max, const char *name)
{
    if (*n >= max || !tc_profile_name_valid(name)) return;
    char dir[1100];
    if (tc_default_data_dir(name, dir, sizeof dir) != TC_OK || !tc_vault_exists(dir)) return;
    tc_strcpy(names[(*n)++], name, TC_PROFILE_MAX);
}

int tc_profiles_list(char names[][TC_PROFILE_MAX], int max)
{
    char probe[1100], base[1100];
    if (tc_default_data_dir("x", probe, sizeof probe) != TC_OK) return 0;
    tc_strcpy(base, probe, sizeof base);
    base[strlen(base) - 2] = 0;   /* tira o separador e o "x" */
    int n = 0;
#ifdef _WIN32
    char pat[1200];
    snprintf(pat, sizeof pat, "%s\\*", base);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.')
                consider_profile(names, &n, max, fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(base);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) if (e->d_name[0] != '.') consider_profile(names, &n, max, e->d_name);
        closedir(d);
    }
#endif
    qsort(names, (size_t)n, TC_PROFILE_MAX, name_cmp);
    return n;
}
