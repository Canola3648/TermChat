/* Two (and three) instances on the same machine, linked directly over local TCP (no Tor):
 * contact request, acceptance, queue before acceptance, ACK, offline queue, rejection and a fake identity. */
#include "internal.h"
#include "testutil.h"
#include <time.h>

typedef struct {
    const char *name;
    int requests, accepted, online, offline, received, delivered;
    char last_text[512];
    char last_contact[65];
} rec;

static void on_ev(const tc_event *ev, void *user)
{
    rec *r = user;
    switch (ev->type) {
    case TC_EV_CONTACT_REQUEST: r->requests++; break;
    case TC_EV_CONTACT_UPDATED: if (ev->state == TC_CONTACT_ACCEPTED) r->accepted++; break;
    case TC_EV_CONTACT_ONLINE: r->online++; break;
    case TC_EV_CONTACT_OFFLINE: r->offline++; break;
    case TC_EV_MESSAGE: r->received++; tc_strcpy(r->last_text, ev->text, sizeof r->last_text); break;
    case TC_EV_MESSAGE_STATE: if (ev->state == TC_MSG_DELIVERED) r->delivered++; break;
    default: break;
    }
    if (ev->contact_id) tc_strcpy(r->last_contact, ev->contact_id, sizeof r->last_contact);
}

static tc_ctx *g_all[4];

static int pump_until(int *flag, int want, int ms)
{
    int64_t until = tc_now_ms() + ms;
    while (tc_now_ms() < until) {
        for (int i = 0; i < 4; i++) if (g_all[i]) tc_poll(g_all[i], 5);
        if (flag && *flag >= want) return 1;
    }
    return flag ? *flag >= want : 1;
}

static tc_ctx *mk(const char *name, const char *nick)
{
    char dir[512];
    test_dir(dir, sizeof dir, name);
    tc_ctx *c = NULL;
    if (tc_vault_create(dir, "test-password") != TC_OK) return NULL;
    if (tc_open(&c, dir, "test-password") != TC_OK) return NULL;
    tc_setting_set(c, "apelido", nick);
    return c;
}

static tc_ctx *reopen(tc_ctx *c)
{
    char dir[1024];
    tc_strcpy(dir, ((tc_store *)c)->dir, sizeof dir);   /* tc_store is the context's first field */
    tc_close(c);
    tc_ctx *n = NULL;
    return tc_open(&n, dir, "test-password") == TC_OK ? n : NULL;
}

int main(void)
{
    srand((unsigned)time(NULL));
    store_set_fast_kdf(1);
    rec ra = { "A" }, rb = { "B" }, rc = { "C" };
    tc_ctx *A = mk("A", "alice"), *B = mk("B", "bob"), *C = mk("C", "carol");
    CHECK(A && B && C);
    if (!A || !B || !C) DONE();
    uint16_t pa = 0, pb = 0, pc = 0;
    CHECK_RC(tc__start_direct(A, on_ev, &ra, &pa), TC_OK);
    CHECK_RC(tc__start_direct(B, on_ev, &rb, &pb), TC_OK);
    CHECK_RC(tc__start_direct(C, on_ev, &rc, &pc), TC_OK);
    g_all[0] = A; g_all[1] = B; g_all[2] = C;
    char a_id[65], b_id[65], c_id[65];
    strcpy(a_id, tc_my_contact_id(A));
    strcpy(b_id, tc_my_contact_id(B));
    strcpy(c_id, tc_my_contact_id(C));

    /* 1. A adds B and leaves a message in the queue right away */
    CHECK_RC(tc_contact_add(A, tc_my_id(B), "bob", "hi, it's Alice"), TC_OK);
    CHECK_RC(tc__contact_set_direct_port(A, b_id, pb), TC_OK);
    char mid[TC_MSGID_STRLEN];
    CHECK_RC(tc_send(A, b_id, "queued before acceptance", mid), TC_OK);
    CHECK(pump_until(&rb.requests, 1, 5000));
    tc_contact c;
    if (getenv("TC_DEBUG")) {
        tc_contact L[4];
        int nn = tc_contacts_list(B, L, 4);
        for (int i = 0; i < nn; i++) fprintf(stderr, "[%s] st=%d\n", L[i].nickname, L[i].state);
    }
    CHECK_RC(tc_contact_find(B, "alice", &c), TC_OK);
    CHECK(c.state == TC_CONTACT_PENDING_IN && strcmp(c.id, a_id) == 0);
    CHECK(rb.received == 0);

    /* 2. B accepts: connects back, A becomes a contact and the queue goes out */
    CHECK_RC(tc__contact_set_direct_port(B, a_id, pa), TC_OK);
    CHECK_RC(tc_contact_accept(B, a_id), TC_OK);
    CHECK(pump_until(&ra.delivered, 1, 5000));
    CHECK(ra.accepted == 1);
    CHECK(rb.received == 1 && strcmp(rb.last_text, "queued before acceptance") == 0);

    /* 3. conversation both ways, with accented text */
    CHECK_RC(tc_send(B, a_id, "olá, ação, coração ♥", mid), TC_OK);
    CHECK(pump_until(&ra.received, 1, 3000));
    CHECK(strcmp(ra.last_text, "olá, ação, coração ♥") == 0);
    CHECK(pump_until(&rb.delivered, 1, 3000));

    /* 4. offline queue: B closes, A sends, B comes back */
    B = reopen(B);
    g_all[1] = B;
    CHECK(B != NULL);
    if (!B) DONE();
    CHECK(pump_until(&ra.offline, 1, 3000));
    CHECK_RC(tc_send(A, b_id, "message while you were away", mid), TC_OK);
    pump_until(NULL, 0, 300);
    CHECK_RC(tc_contact_find(A, "bob", &c), TC_OK);
    CHECK(c.queued == 1 && !c.online);
    rb = (rec){ "B2" };
    pb = 0;
    CHECK_RC(tc__start_direct(B, on_ev, &rb, &pb), TC_OK);
    CHECK_RC(tc__contact_set_direct_port(B, a_id, pa), TC_OK);
    CHECK_RC(tc__contact_set_direct_port(A, b_id, pb), TC_OK);
    CHECK(pump_until(&rb.received, 1, 5000));
    CHECK(strcmp(rb.last_text, "message while you were away") == 0);
    CHECK(pump_until(&ra.delivered, 2, 5000));
    pump_until(NULL, 0, 300);
    CHECK_RC(tc_contact_find(A, "bob", &c), TC_OK);
    CHECK(c.queued == 0 && c.online);
    tc_message *hist = calloc(50, sizeof *hist);
    int n = tc_history(B, a_id, hist, 50);
    CHECK(n == 3);   /* no duplicates */
    if (n == 3) CHECK(hist[1].outgoing && strcmp(hist[2].text, "message while you were away") == 0);
    free(hist);

    /* 5. C asks, B rejects; new requests from C are ignored */
    CHECK_RC(tc_contact_add(C, tc_my_id(B), "bob", NULL), TC_OK);
    CHECK_RC(tc__contact_set_direct_port(C, b_id, pb), TC_OK);
    CHECK(pump_until(&rb.requests, 1, 5000));
    CHECK_RC(tc_contact_reject(B, c_id), TC_OK);
    CHECK_RC(tc__contact_set_direct_port(C, b_id, pb), TC_OK);
    pump_until(NULL, 0, 800);
    CHECK(rb.requests == 1);
    CHECK_RC(tc_contact_find(B, c_id, NULL), TC_ERR_NOT_FOUND);
    tc_contact list[8];
    CHECK_RC(tc_contacts_list(B, list, 8), 1);

    /* 6. fake identity: A thinks it talks to "eva", but C is on that port */
    uint8_t raw[35], fpk[32], fsk[64];
    char onion[60], b32[60], fake[200];
    randombytes_buf(raw, 34); raw[34] = 3;
    b32_encode(raw, 35, onion);
    crypto_sign_keypair(fpk, fsk);
    b32_encode(fpk, 32, b32);
    snprintf(fake, sizeof fake, "tc1:%s:%s", onion, b32);
    CHECK_RC(tc_contact_add(A, fake, "eva", NULL), TC_OK);
    char fid[65];
    hex_encode(fpk, 32, fid);
    CHECK_RC(tc__contact_set_direct_port(A, fid, pc), TC_OK);
    int on0 = ra.online;
    pump_until(NULL, 0, 1000);
    CHECK_RC(tc_contact_find(A, "eva", &c), TC_OK);
    CHECK(!c.online && ra.online == on0);
    CHECK(rc.requests == 0);

    /* 7. the safety code matches on both sides */
    char s1[64], s2[64];
    CHECK_RC(tc_safety_code(A, b_id, s1, sizeof s1), TC_OK);
    CHECK_RC(tc_safety_code(B, a_id, s2, sizeof s2), TC_OK);
    CHECK(strcmp(s1, s2) == 0);

    tc_close(A); tc_close(B); tc_close(C);
    DONE();
}
