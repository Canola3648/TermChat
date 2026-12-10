/* Real test over the Tor network: two instances on this machine, each with its own tor and .onion.
 * Not run by ctest (needs internet and takes a few minutes):  build/tor_smoke.exe */
#include "internal.h"
#include "testutil.h"
#include <time.h>

typedef struct { const char *name; int online, requests, received, delivered, err; } rec;

static int64_t t0;

static void on_ev(const tc_event *ev, void *user)
{
    rec *r = user;
    double t = (double)(tc_now_ms() - t0) / 1000.0;
    switch (ev->type) {
    case TC_EV_STATUS:
        if (ev->state == TC_NET_ONLINE) r->online = 1;
        if (ev->state == TC_NET_ERROR) r->err = 1;
        if (ev->state != TC_NET_BOOTSTRAP || ev->progress % 25 == 0)
            printf("[%6.1fs] %s: network %d %d%% %s\n", t, r->name, ev->state, ev->progress, ev->text ? ev->text : "");
        break;
    case TC_EV_CONTACT_REQUEST: r->requests++; printf("[%6.1fs] %s: contact request\n", t, r->name); break;
    case TC_EV_CONTACT_ONLINE: printf("[%6.1fs] %s: contact online\n", t, r->name); break;
    case TC_EV_CONTACT_OFFLINE: printf("[%6.1fs] %s: contact offline (%s)\n", t, r->name, ev->text ? ev->text : ""); break;
    case TC_EV_MESSAGE: r->received++; printf("[%6.1fs] %s: received \"%s\"\n", t, r->name, ev->text); break;
    case TC_EV_MESSAGE_STATE:
        if (ev->state == TC_MSG_DELIVERED) r->delivered++;
        printf("[%6.1fs] %s: message -> state %d\n", t, r->name, ev->state);
        break;
    default: break;
    }
    fflush(stdout);
}

static tc_ctx *A, *B;
static int pump(int *flag, int want, int secs)
{
    int64_t until = tc_now_ms() + (int64_t)secs * 1000;
    while (tc_now_ms() < until) {
        tc_poll(A, 20);
        tc_poll(B, 20);
        if (*flag >= want) return 1;
    }
    return 0;
}

int main(void)
{
    srand((unsigned)time(NULL));
    store_set_fast_kdf(1);
    t0 = tc_now_ms();
    char da[512], db[512];
    test_dir(da, sizeof da, "torA");
    test_dir(db, sizeof db, "torB");
    rec ra = { "A" }, rb = { "B" };
    CHECK_RC(tc_vault_create(da, "test-password"), TC_OK);
    CHECK_RC(tc_vault_create(db, "test-password"), TC_OK);
    CHECK_RC(tc_open(&A, da, "test-password"), TC_OK);
    CHECK_RC(tc_open(&B, db, "test-password"), TC_OK);
    if (!A || !B) DONE();
    tc_setting_set(A, "apelido", "alice");
    CHECK_RC(tc_start(A, on_ev, &ra), TC_OK);
    CHECK_RC(tc_start(B, on_ev, &rb), TC_OK);
    printf("A: %s\nB: %s\n", tc_my_id(A), tc_my_id(B));
    int both = 0;
    int64_t until = tc_now_ms() + 600000;   /* a fresh tor downloads the whole directory */
    while (tc_now_ms() < until && !(ra.online && rb.online) && !ra.err && !rb.err) { tc_poll(A, 20); tc_poll(B, 20); }
    both = ra.online && rb.online;
    CHECK(both);
    if (!both) { tc_close(A); tc_close(B); DONE(); }

    char b_id[65], a_id[65], mid[TC_MSGID_STRLEN];
    strcpy(b_id, tc_my_contact_id(B));
    strcpy(a_id, tc_my_contact_id(A));
    CHECK_RC(tc_contact_add(A, tc_my_id(B), "bob", "test over Tor"), TC_OK);
    CHECK_RC(tc_send(A, b_id, "first message over Tor", mid), TC_OK);
    CHECK(pump(&rb.requests, 1, 300));
    CHECK_RC(tc_contact_accept(B, a_id), TC_OK);
    CHECK(pump(&ra.delivered, 1, 300));
    CHECK(rb.received == 1);
    CHECK_RC(tc_send(B, a_id, "reply over Tor ✓", mid), TC_OK);
    CHECK(pump(&ra.received, 1, 120));
    CHECK(pump(&rb.delivered, 1, 120));
    printf("[%6.1fs] done\n", (double)(tc_now_ms() - t0) / 1000.0);
    tc_close(A);
    tc_close(B);
    DONE();
}
