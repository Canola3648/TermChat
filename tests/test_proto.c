/* Handshake e quadros: caminho feliz, identidade trocada, adulteração e preenchimento. */
#include "internal.h"
#include "testutil.h"

typedef struct { uint8_t pk[32], sk[64]; } ident;

static int run_hs(ident *I, ident *R, ident *R_as_seen, tc_hs *hi, tc_hs *hr, int tamper)
{
    uint8_t m1[TC_HS1_LEN], m2[TC_HS2_LEN], m3[TC_HS3_LEN];
    hs_init(hi, 1);
    hs_init(hr, 0);
    hs_msg1(hi, m1);
    if (hs_read_msg1(hr, m1, sizeof m1)) return -1;
    hs_msg2(hr, R->pk, R->sk, m2);
    if (tamper == 2) m2[40] ^= 1;
    if (hs_read_msg2(hi, m2, sizeof m2)) return -2;
    if (sodium_memcmp(hi->peer_id, R_as_seen->pk, 32) != 0) return -3;
    hs_msg3(hi, I->pk, I->sk, m3);
    if (tamper == 3) m3[0] ^= 1;
    if (hs_read_msg3(hr, m3, sizeof m3)) return -4;
    if (sodium_memcmp(hr->peer_id, I->pk, 32) != 0) return -5;
    return 0;
}

int main(void)
{
    if (sodium_init() < 0) return 1;
    ident I, R, X;
    crypto_sign_keypair(I.pk, I.sk);
    crypto_sign_keypair(R.pk, R.sk);
    crypto_sign_keypair(X.pk, X.sk);
    tc_hs hi, hr;

    CHECK_RC(run_hs(&I, &R, &R, &hi, &hr, 0), 0);
    uint8_t itx[32], irx[32], rtx[32], rrx[32];
    hs_transport_keys(&hi, itx, irx);
    hs_transport_keys(&hr, rtx, rrx);
    CHECK(memcmp(itx, rrx, 32) == 0);
    CHECK(memcmp(irx, rtx, 32) == 0);
    CHECK(memcmp(itx, irx, 32) != 0);

    /* esperava R, mas quem respondeu foi X */
    CHECK_RC(run_hs(&I, &X, &R, &hi, &hr, 0), -3);
    /* adulteração no caminho */
    CHECK_RC(run_hs(&I, &R, &R, &hi, &hr, 2), -2);
    CHECK_RC(run_hs(&I, &R, &R, &hi, &hr, 3), -4);

    /* transporte */
    tc_stream a, b;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    uint8_t ha[24], hb[24];
    stream_init_push(&a, itx, ha);
    stream_init_push(&b, rtx, hb);
    stream_init_pull(&a, irx, hb);
    stream_init_pull(&b, rrx, ha);

    static uint8_t body[70000];
    size_t bl;
    for (int i = 0; i < 300; i++) {   /* passa por vários rekeys */
        tc_buf out = {0};
        char msg[64];
        snprintf(msg, sizeof msg, "mensagem %d", i);
        CHECK(stream_seal(&a, (const uint8_t *)msg, strlen(msg), &out) == 0);
        const uint8_t *d; size_t n;
        CHECK(frame_peek(&out, &d, &n) == 1);
        CHECK(n % TC_PAD_BLOCK == 0);
        CHECK(stream_open(&b, d, n, body, &bl) == 0);
        CHECK(bl == strlen(msg) && memcmp(body, msg, bl) == 0);
        buf_free(&out);
    }
    /* mensagem grande ocupa múltiplos de 1024 */
    uint8_t big[4200];
    memset(big, 'x', sizeof big);
    tc_buf out = {0};
    CHECK(stream_seal(&b, big, sizeof big, &out) == 0);
    const uint8_t *d; size_t n;
    CHECK(frame_peek(&out, &d, &n) == 1);
    CHECK(n == 5 * TC_PAD_BLOCK);
    uint8_t *copy = malloc(n);
    memcpy(copy, d, n);
    copy[100] ^= 1;   /* um bit trocado: tem que falhar */
    CHECK(stream_open(&a, copy, n, body, &bl) != 0);
    free(copy);
    buf_free(&out);
    DONE();
}
