/* Cofre: criar, abrir, senha errada, trocar senha, backup e restauração, dado ilegível no disco. */
#include "internal.h"
#include "testutil.h"
#include <time.h>

int main(void)
{
    srand((unsigned)time(NULL));
    store_set_fast_kdf(1);
    char dir[512], dir2[512], bk[600];
    test_dir(dir, sizeof dir, "store");
    test_dir(dir2, sizeof dir2, "restore");
    snprintf(bk, sizeof bk, "%s.bak", dir);

    CHECK(!tc_vault_exists(dir));
    CHECK_RC(tc_vault_create(dir, "curta"), TC_ERR_WEAK_PASS);
    CHECK_RC(tc_vault_create(dir, "senha-boa-123"), TC_OK);
    CHECK(tc_vault_exists(dir));
    CHECK_RC(tc_vault_create(dir, "outra-senha-123"), TC_ERR_EXISTS);

    tc_ctx *ctx = NULL;
    CHECK_RC(tc_open(&ctx, dir, "senha-errada"), TC_ERR_PASSWORD);
    CHECK_RC(tc_open(&ctx, dir, "senha-boa-123"), TC_OK);
    if (!ctx) DONE();
    char id1[65];
    strcpy(id1, tc_my_contact_id(ctx));

    CHECK_RC(tc_setting_set(ctx, "apelido", "vini"), TC_OK);
    char v[64] = "";
    CHECK_RC(tc_setting_get(ctx, "apelido", v, sizeof v), TC_OK);
    CHECK(strcmp(v, "vini") == 0);

    /* contato com um id de teste válido */
    uint8_t raw[35], pk[32], sk[64];
    char onion[60], b32[60], tcid[200];
    randombytes_buf(raw, 34); raw[34] = 3;
    b32_encode(raw, 35, onion);
    crypto_sign_keypair(pk, sk);
    b32_encode(pk, 32, b32);
    snprintf(tcid, sizeof tcid, "tc1:%s:%s", onion, b32);
    CHECK_RC(tc_contact_add(ctx, "tc1:lixo:lixo", "x", NULL), TC_ERR_INVALID);
    CHECK_RC(tc_contact_add(ctx, tcid, "Maria Silva", "oi, sou eu"), TC_OK);
    CHECK_RC(tc_contact_add(ctx, tcid, "maria2", NULL), TC_ERR_EXISTS);
    tc_contact c;
    CHECK_RC(tc_contact_find(ctx, "maria_silva", &c), TC_OK);
    CHECK(c.state == TC_CONTACT_PENDING_OUT);
    char mid[TC_MSGID_STRLEN];
    CHECK_RC(tc_send(ctx, c.id, "mensagem na fila", mid), TC_OK);
    char code[64];
    CHECK_RC(tc_safety_code(ctx, c.id, code, sizeof code), TC_OK);
    CHECK(strlen(code) == 47);

    CHECK_RC(tc_change_password(ctx, "errada!!", "nova-senha-456"), TC_ERR_PASSWORD);
    CHECK_RC(tc_change_password(ctx, "senha-boa-123", "nova-senha-456"), TC_OK);
    CHECK_RC(tc_backup(ctx, bk), TC_OK);
    tc_close(ctx);

    CHECK_RC(tc_open(&ctx, dir, "senha-boa-123"), TC_ERR_PASSWORD);
    CHECK_RC(tc_open(&ctx, dir, "nova-senha-456"), TC_OK);
    if (ctx) {
        tc_message *m = calloc(10, sizeof *m);
        CHECK_RC(tc_contact_find(ctx, "Maria_Silva", &c), TC_OK);
        CHECK(c.queued == 1);
        CHECK_RC(tc_history(ctx, c.id, m, 10), 1);
        CHECK(strcmp(m[0].text, "mensagem na fila") == 0 && m[0].state == TC_MSG_QUEUED && m[0].outgoing);
        free(m);
        tc_close(ctx);
    }

    /* restauração do backup em outro perfil */
    CHECK_RC(tc_restore(bk, dir2), TC_OK);
    CHECK_RC(tc_restore(bk, dir2), TC_ERR_EXISTS);
    CHECK_RC(tc_open(&ctx, dir2, "nova-senha-456"), TC_OK);
    if (ctx) {
        CHECK(strcmp(tc_my_contact_id(ctx), id1) == 0);
        CHECK_RC(tc_contact_find(ctx, "maria_silva", NULL), TC_OK);
        tc_close(ctx);
    }

    /* o arquivo do banco não pode conter texto legível */
    char dbp[600];
    snprintf(dbp, sizeof dbp, "%s/termchat.db", dir);
    tc_buf b = {0};
    CHECK(tc_file_read(dbp, &b) == 0);
    int leak = 0;
    const char *needles[] = { "mensagem na fila", "Maria", "vini", "oi, sou eu" };
    for (int i = 0; i < 4; i++) {
        size_t nl = strlen(needles[i]);
        for (size_t j = 0; j + nl <= b.len; j++) if (memcmp(b.p + j, needles[i], nl) == 0) leak = 1;
    }
    CHECK(!leak);
    buf_free(&b);
    DONE();
}
