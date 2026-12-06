/* Handshake e quadros cifrados.
 *
 * Handshake (SIGMA-I com primitivas do libsodium; mesmo formato de troca do Noise XX):
 *   1. I -> R : versão | e_i                                 (33 bytes)
 *   2. R -> I : e_r | AEAD_r2i( id_r | Sig_r("TC1-R" | h | id_r) )
 *   3. I -> R : AEAD_i2r( id_i | Sig_i("TC1-I" | h | id_i) )
 *   h = BLAKE2b("TermChat-hs-v1" | versão | e_i | e_r)
 *   As chaves AEAD do handshake saem do crypto_kx (X25519 + BLAKE2b) entre as efêmeras,
 *   então só quem fez a troca DH consegue produzir/abrir as identidades (isso faz o papel
 *   do MAC do SIGMA e impede troca de identidade no meio). Cada lado assina a transcrição
 *   com sua chave Ed25519 de longo prazo: autenticação mútua.
 *   Chaves de transporte = BLAKE2b(kx, "TC1-transport" | h | id_r | id_i). Efêmeras novas a
 *   cada conexão: sigilo futuro por sessão.
 *
 * Transporte: crypto_secretstream_xchacha20poly1305 (com rekey periódico). Cada quadro no
 * fio é [u16 tamanho][cifrado], e o cifrado sempre ocupa um múltiplo de 1024 bytes.
 */
#include "internal.h"

#include <string.h>

static const char HS_LABEL[] = "TermChat-hs-v1";

void hs_init(tc_hs *hs, int initiator)
{
    memset(hs, 0, sizeof *hs);
    hs->initiator = initiator;
    crypto_kx_keypair(hs->e_pk, hs->e_sk);
}

void hs_wipe(tc_hs *hs) { sodium_memzero(hs, sizeof *hs); }

static void transcript(tc_hs *hs)
{
    const uint8_t *e_i = hs->initiator ? hs->e_pk : hs->re_pk;
    const uint8_t *e_r = hs->initiator ? hs->re_pk : hs->e_pk;
    uint8_t ver = TC_PROTO_VERSION;
    crypto_generichash_state g;
    crypto_generichash_init(&g, NULL, 0, 32);
    crypto_generichash_update(&g, (const uint8_t *)HS_LABEL, sizeof HS_LABEL);
    crypto_generichash_update(&g, &ver, 1);
    crypto_generichash_update(&g, e_i, 32);
    crypto_generichash_update(&g, e_r, 32);
    crypto_generichash_final(&g, hs->h, 32);
}

static void keyed(uint8_t out[32], const uint8_t key[32], const char *label, const uint8_t *a, size_t an,
                  const uint8_t *b, size_t bn, const uint8_t *c, size_t cn)
{
    crypto_generichash_state g;
    crypto_generichash_init(&g, key, 32, 32);
    crypto_generichash_update(&g, (const uint8_t *)label, strlen(label) + 1);
    if (a) crypto_generichash_update(&g, a, an);
    if (b) crypto_generichash_update(&g, b, bn);
    if (c) crypto_generichash_update(&g, c, cn);
    crypto_generichash_final(&g, out, 32);
}

/* Depois de conhecer as duas efêmeras: DH, transcrição e chaves do handshake. */
static int hs_mix(tc_hs *hs)
{
    int r;
    if (hs->initiator) /* cliente: rx = s2c, tx = c2s */
        r = crypto_kx_client_session_keys(hs->s2c, hs->c2s, hs->e_pk, hs->e_sk, hs->re_pk);
    else
        r = crypto_kx_server_session_keys(hs->c2s, hs->s2c, hs->e_pk, hs->e_sk, hs->re_pk);
    if (r != 0) return -1;
    transcript(hs);
    keyed(hs->k_i2r, hs->c2s, "TC1-hs-i2r", hs->h, 32, NULL, 0, NULL, 0);
    keyed(hs->k_r2i, hs->s2c, "TC1-hs-r2i", hs->h, 32, NULL, 0, NULL, 0);
    return 0;
}

static void sig_input(uint8_t out[5 + 32 + 32], const char *role, const uint8_t h[32], const uint8_t id[32])
{
    memcpy(out, role, 5);
    memcpy(out + 5, h, 32);
    memcpy(out + 37, id, 32);
}

static void seal_identity(const tc_hs *hs, const uint8_t key[32], const char *role,
                          const uint8_t id_pk[32], const uint8_t id_sk[64], uint8_t *out)
{
    uint8_t pt[32 + 64], si[69], nonce[24] = {0};
    sig_input(si, role, hs->h, id_pk);
    memcpy(pt, id_pk, 32);
    crypto_sign_detached(pt + 32, NULL, si, sizeof si, id_sk);
    crypto_aead_xchacha20poly1305_ietf_encrypt(out, NULL, pt, sizeof pt, hs->h, 32, NULL, nonce, key);
    sodium_memzero(pt, sizeof pt);
}

static int open_identity(tc_hs *hs, const uint8_t key[32], const char *role, const uint8_t *ct)
{
    uint8_t pt[32 + 64], si[69], nonce[24] = {0};
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(pt, NULL, NULL, ct, sizeof pt + 16, hs->h, 32, nonce, key) != 0)
        return -1;
    sig_input(si, role, hs->h, pt);
    if (crypto_sign_verify_detached(pt + 32, si, sizeof si, pt) != 0) return -1;
    memcpy(hs->peer_id, pt, 32);
    return 0;
}

void hs_msg1(tc_hs *hs, uint8_t out[TC_HS1_LEN])
{
    out[0] = TC_PROTO_VERSION;
    memcpy(out + 1, hs->e_pk, 32);
}

int hs_read_msg1(tc_hs *hs, const uint8_t *in, size_t n)
{
    if (n != TC_HS1_LEN || in[0] != TC_PROTO_VERSION) return -1;
    memcpy(hs->re_pk, in + 1, 32);
    return hs_mix(hs);
}

int hs_msg2(tc_hs *hs, const uint8_t id_pk[32], const uint8_t id_sk[64], uint8_t out[TC_HS2_LEN])
{
    memcpy(hs->my_id, id_pk, 32);
    memcpy(out, hs->e_pk, 32);
    seal_identity(hs, hs->k_r2i, "TC1-R", id_pk, id_sk, out + 32);
    return 0;
}

int hs_read_msg2(tc_hs *hs, const uint8_t *in, size_t n)
{
    if (n != TC_HS2_LEN) return -1;
    memcpy(hs->re_pk, in, 32);
    if (hs_mix(hs) != 0) return -1;
    return open_identity(hs, hs->k_r2i, "TC1-R", in + 32);
}

int hs_msg3(tc_hs *hs, const uint8_t id_pk[32], const uint8_t id_sk[64], uint8_t out[TC_HS3_LEN])
{
    memcpy(hs->my_id, id_pk, 32);
    seal_identity(hs, hs->k_i2r, "TC1-I", id_pk, id_sk, out);
    return 0;
}

int hs_read_msg3(tc_hs *hs, const uint8_t *in, size_t n)
{
    if (n != TC_HS3_LEN) return -1;
    return open_identity(hs, hs->k_i2r, "TC1-I", in);
}

void hs_transport_keys(tc_hs *hs, uint8_t tx[32], uint8_t rx[32])
{
    const uint8_t *id_i = hs->initiator ? hs->my_id : hs->peer_id;
    const uint8_t *id_r = hs->initiator ? hs->peer_id : hs->my_id;
    uint8_t i2r[32], r2i[32];
    keyed(i2r, hs->c2s, "TC1-transport-i2r", hs->h, 32, id_r, 32, id_i, 32);
    keyed(r2i, hs->s2c, "TC1-transport-r2i", hs->h, 32, id_r, 32, id_i, 32);
    memcpy(tx, hs->initiator ? i2r : r2i, 32);
    memcpy(rx, hs->initiator ? r2i : i2r, 32);
    sodium_memzero(i2r, 32);
    sodium_memzero(r2i, 32);
}

/* ------------------------------------------------------------ quadros */
int frame_put(tc_buf *out, const uint8_t *data, size_t n)
{
    if (n > TC_FRAME_MAX) return -1;
    return buf_u16(out, (uint16_t)n) || buf_append(out, data, n);
}

int frame_peek(const tc_buf *in, const uint8_t **data, size_t *n)
{
    if (in->len < 2) return 0;
    size_t len = ((size_t)in->p[0] << 8) | in->p[1];
    if (len == 0) return -1;
    if (in->len < 2 + len) return 0;
    *data = in->p + 2;
    *n = len;
    return 1;
}

int stream_init_push(tc_stream *s, const uint8_t key[32], uint8_t *header)
{
    s->tx_count = 0;
    s->tx_ready = crypto_secretstream_xchacha20poly1305_init_push(&s->tx, header, key) == 0;
    return s->tx_ready ? 0 : -1;
}

int stream_init_pull(tc_stream *s, const uint8_t key[32], const uint8_t *header)
{
    s->rx_ready = crypto_secretstream_xchacha20poly1305_init_pull(&s->rx, header, key) == 0;
    return s->rx_ready ? 0 : -1;
}

#define SS_A crypto_secretstream_xchacha20poly1305_ABYTES
#define REKEY_EVERY 128

int stream_seal(tc_stream *s, const uint8_t *body, size_t n, tc_buf *out)
{
    if (!s->tx_ready) return -1;
    size_t need = 2 + n + SS_A;
    size_t total = (need + TC_PAD_BLOCK - 1) / TC_PAD_BLOCK * TC_PAD_BLOCK;   /* cifrado com preenchimento */
    if (total > TC_FRAME_MAX) return -1;
    size_t ptlen = total - SS_A;
    uint8_t *pt = sodium_malloc(ptlen);
    if (!pt) return -1;
    memset(pt, 0, ptlen);
    pt[0] = (uint8_t)(n >> 8);
    pt[1] = (uint8_t)n;
    memcpy(pt + 2, body, n);
    uint8_t tag = (++s->tx_count % REKEY_EVERY == 0) ? crypto_secretstream_xchacha20poly1305_TAG_REKEY
                                                     : crypto_secretstream_xchacha20poly1305_TAG_MESSAGE;
    int rc = -1;
    if (buf_u16(out, (uint16_t)total) == 0 && buf_reserve(out, total) == 0) {
        crypto_secretstream_xchacha20poly1305_push(&s->tx, out->p + out->len, NULL, pt, ptlen, NULL, 0, tag);
        out->len += total;
        rc = 0;
    }
    sodium_free(pt);
    return rc;
}

int stream_open(tc_stream *s, const uint8_t *ct, size_t n, uint8_t *body, size_t *body_len)
{
    if (!s->rx_ready || n < SS_A + 2 || n % TC_PAD_BLOCK != 0) return -1;
    size_t ptlen = n - SS_A;
    uint8_t *pt = sodium_malloc(ptlen);
    if (!pt) return -1;
    uint8_t tag;
    int rc = -1;
    if (crypto_secretstream_xchacha20poly1305_pull(&s->rx, pt, NULL, &tag, ct, n, NULL, 0) == 0 &&
        tag != crypto_secretstream_xchacha20poly1305_TAG_FINAL) {
        size_t len = ((size_t)pt[0] << 8) | pt[1];
        if (len >= 1 && len + 2 <= ptlen) {
            memcpy(body, pt + 2, len);
            *body_len = len;
            rc = 0;
        }
    }
    sodium_free(pt);
    return rc;
}
