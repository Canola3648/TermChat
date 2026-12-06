/* Partes internas do núcleo. Não faz parte da API pública. */
#ifndef TC_INTERNAL_H
#define TC_INTERNAL_H

#ifdef _WIN32
#  ifndef FD_SETSIZE
#    define FD_SETSIZE 256
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#endif

#include <stddef.h>
#include <stdint.h>
#include <sodium.h>
#include "libtermchat.h"

/* ================================================================ util.c */
typedef struct { uint8_t *p; size_t len, cap; } tc_buf;
int   buf_reserve(tc_buf *b, size_t extra);
int   buf_append(tc_buf *b, const void *data, size_t n);
void  buf_consume(tc_buf *b, size_t n);
void  buf_free(tc_buf *b);       /* zera a memória antes de liberar */
int   buf_u8(tc_buf *b, uint8_t v);
int   buf_u16(tc_buf *b, uint16_t v);
int   buf_u64(tc_buf *b, uint64_t v);
int   buf_str8(tc_buf *b, const char *s);   /* tamanho u8 + bytes */
int   buf_str16(tc_buf *b, const char *s);  /* tamanho u16 + bytes */

typedef struct { const uint8_t *p; size_t len, off; int err; } tc_rd;
void  rd_init(tc_rd *r, const void *p, size_t len);
uint8_t  rd_u8(tc_rd *r);
uint16_t rd_u16(tc_rd *r);
uint64_t rd_u64(tc_rd *r);
const uint8_t *rd_bytes(tc_rd *r, size_t n);
int   rd_str8(tc_rd *r, char *out, size_t outlen);
int   rd_str16(tc_rd *r, char *out, size_t outlen);

void  hex_encode(const uint8_t *in, size_t n, char *out);          /* out: 2n+1 */
int   hex_decode(const char *in, uint8_t *out, size_t n);
void  b32_encode(const uint8_t *in, size_t n, char *out);          /* minúsculo, sem '=' */
int   b32_decode(const char *in, uint8_t *out, size_t n);          /* exige tamanho exato */
int   b32_valid(const char *s, size_t n);

int64_t tc_now(void);       /* segundos Unix */
int64_t tc_now_ms(void);    /* monotônico */
void  tc_strcpy(char *dst, const char *src, size_t dstlen);
int   tc_path_join(char *out, size_t n, const char *a, const char *b);
int   tc_mkdirs(const char *path);
int   tc_file_exists(const char *path);
int   tc_file_read(const char *path, tc_buf *out);
int   tc_file_write_atomic(const char *path, const void *data, size_t n);
int   tc_utf8_valid(const char *s, size_t n);
void  tc_sanitize_nick(const char *in, char *out, size_t outlen);

/* ================================================================ sock.c */
#ifdef _WIN32
typedef SOCKET tc_sock;
#  define TC_BADSOCK INVALID_SOCKET
#else
typedef int tc_sock;
#  define TC_BADSOCK (-1)
#endif
int     sock_init(void);
tc_sock sock_listen_local(uint16_t *port);           /* 127.0.0.1; *port=0 escolhe */
tc_sock sock_accept(tc_sock l);
tc_sock sock_connect_local(uint16_t port, int nonblock);
int     sock_connect_result(tc_sock s);              /* 0 ok, <0 falhou */
long    sock_send(tc_sock s, const void *p, size_t n);   /* >=0, -1 bloquearia, -2 erro */
long    sock_recv(tc_sock s, void *p, size_t n);         /* >0, 0 fechado, -1 bloquearia, -2 erro */
void    sock_close(tc_sock s);
int     sock_set_nonblock(tc_sock s);

/* ================================================================ store.c */
typedef struct sqlite3 sqlite3;
typedef struct {
    sqlite3 *db;
    uint8_t  master[32];   /* chave mestra (em memória travada) */
    uint8_t  k_rec[32];    /* cifra os registros */
    uint8_t  k_idx[32];    /* índices cegos (hash com chave) */
    char     dir[1024];
} tc_store;

void store_set_fast_kdf(int on);   /* só para testes */
int  store_vault_create(const char *dir, const char *password, uint8_t master_out[32]);
int  store_open(tc_store *st, const char *dir, const char *password);
void store_close(tc_store *st);
int  store_change_password(tc_store *st, const char *old_pw, const char *new_pw);
int  store_backup(tc_store *st, const char *dest);
int  store_restore(const char *src, const char *dir);

void store_hid(tc_store *st, const char *domain, const void *data, size_t n, char out[65]);
int  store_kv_get(tc_store *st, const char *name, tc_buf *out);
int  store_kv_set(tc_store *st, const char *name, const void *data, size_t n);
int  store_kv_del(tc_store *st, const char *name);

typedef int (*store_row_cb)(void *user, const uint8_t *data, size_t n);
int  store_contact_put(tc_store *st, const char *hid, const void *data, size_t n);
int  store_contact_del(tc_store *st, const char *hid);
int  store_contact_each(tc_store *st, store_row_cb cb, void *user);

typedef int (*store_msg_cb)(void *user, int outgoing, int state, const uint8_t *data, size_t n);
int  store_msg_add(tc_store *st, const char *chid, const char *mid, int outgoing, int state,
                   const void *data, size_t n);
int  store_msg_exists(tc_store *st, const char *chid, const char *mid);
int  store_msg_set_state(tc_store *st, const char *chid, const char *mid, int state);
int  store_msg_delete(tc_store *st, const char *chid, const char *mid);
int  store_msg_last(tc_store *st, const char *chid, int limit, store_msg_cb cb, void *user);
int  store_msg_outbox(tc_store *st, const char *chid, store_msg_cb cb, void *user);
int  store_msg_count_outbox(tc_store *st, const char *chid);
int  store_msg_clear(tc_store *st, const char *chid, int keep_outbox);

/* ================================================================ proto.c */
#define TC_PROTO_VERSION 1
#define TC_HS1_LEN  33
#define TC_HS2_LEN  (32 + 32 + 64 + 16)
#define TC_HS3_LEN  (32 + 64 + 16)
#define TC_PAD_BLOCK 1024
#define TC_FRAME_MAX 65535

typedef struct {
    int     initiator;
    uint8_t e_pk[32], e_sk[32], re_pk[32];
    uint8_t h[32];
    uint8_t k_i2r[32], k_r2i[32];   /* chaves do próprio handshake */
    uint8_t c2s[32], s2c[32];       /* saída do crypto_kx */
    uint8_t my_id[32], peer_id[32];
} tc_hs;

void hs_init(tc_hs *hs, int initiator);
void hs_wipe(tc_hs *hs);
void hs_msg1(tc_hs *hs, uint8_t out[TC_HS1_LEN]);
int  hs_read_msg1(tc_hs *hs, const uint8_t *in, size_t n);
int  hs_msg2(tc_hs *hs, const uint8_t id_pk[32], const uint8_t id_sk[64], uint8_t out[TC_HS2_LEN]);
int  hs_read_msg2(tc_hs *hs, const uint8_t *in, size_t n);
int  hs_msg3(tc_hs *hs, const uint8_t id_pk[32], const uint8_t id_sk[64], uint8_t out[TC_HS3_LEN]);
int  hs_read_msg3(tc_hs *hs, const uint8_t *in, size_t n);
void hs_transport_keys(tc_hs *hs, uint8_t tx[32], uint8_t rx[32]);

typedef struct {
    crypto_secretstream_xchacha20poly1305_state tx, rx;
    int      tx_ready, rx_ready;
    uint32_t tx_count;
} tc_stream;
int  stream_init_push(tc_stream *s, const uint8_t key[32],
                      uint8_t *header);
int  stream_init_pull(tc_stream *s, const uint8_t key[32], const uint8_t *header);
int  stream_seal(tc_stream *s, const uint8_t *body, size_t n, tc_buf *out);   /* anexa quadro */
int  stream_open(tc_stream *s, const uint8_t *ct, size_t n, uint8_t *body, size_t *body_len);
int  frame_put(tc_buf *out, const uint8_t *data, size_t n);
/* 1 = quadro completo em data e n (consumir 2+n), 0 = incompleto, <0 erro */
int  frame_peek(const tc_buf *in, const uint8_t **data, size_t *n);

enum {
    TC_M_CONTACT_REQ = 1, TC_M_CONTACT_ACCEPT = 2, TC_M_CONTACT_REJECT = 3,
    TC_M_MSG = 4, TC_M_ACK = 5, TC_M_PING = 6, TC_M_PONG = 7, TC_M_BYE = 8
};

/* ================================================================ tor.c */
typedef struct {
#ifdef _WIN32
    HANDLE   proc;
#else
    int      pid;
#endif
    int      running;
    tc_sock  ctrl;
    uint16_t socks_port;
    char     dir[1024];
    tc_buf   in;
} tc_tor;

int  tor_find(const char *hint, char *out, size_t outlen);
int  tor_launch(tc_tor *t, const char *tor_exe, const char *data_dir, char *err, size_t errlen);
int  tor_cmd(tc_tor *t, const char *cmd, char *reply, size_t replylen, int timeout_ms);
int  tor_add_onion(tc_tor *t, const char *key, uint16_t vport, uint16_t local_port,
                   char *service_id, size_t sidlen, char *new_key, size_t keylen);
int  tor_bootstrap(tc_tor *t, int *progress, char *summary, size_t sumlen);
void tor_stop(tc_tor *t);

/* ================================================================ api.c (testes) */
int  tc__start_direct(tc_ctx *ctx, tc_event_cb cb, void *user, uint16_t *listen_port);
int  tc__contact_set_direct_port(tc_ctx *ctx, const char *contact_id, uint16_t port);

#define TC_ONION_PORT 7777

#endif
