/* termchatd end to end: two daemon instances in direct mode (local TCP, no Tor),
 * talking over the JSON protocol as the Lobby would. Usage: test_daemon <path to termchatd> */
#include "testutil.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct { int fd; char buf[1 << 16]; size_t len; char line[1 << 16]; } peer;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static pid_t spawn(const char *exe, const char *sock)
{
    pid_t p = fork();
    if (p == 0) {
        execl(exe, exe, "--socket", sock, "--test-direct", (char *)NULL);
        _exit(127);
    }
    return p;
}

static int dial(peer *pe, const char *path)
{
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    for (int i = 0; i < 100; i++) {
        pe->fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (connect(pe->fd, (struct sockaddr *)&a, sizeof a) == 0) { pe->len = 0; return 0; }
        close(pe->fd);
        usleep(50000);
    }
    return -1;
}

static void sendl(peer *pe, const char *s)
{
    size_t n = strlen(s);
    if (write(pe->fd, s, n) != (ssize_t)n || write(pe->fd, "\n", 1) != 1) fprintf(stderr, "write failed\n");
}

/* Waits for a line containing `want` (and `want2`, if given). Leaves the line in pe->line. */
static int expect(peer *pe, const char *want, const char *want2, int ms)
{
    int64_t until = now_ms() + ms;
    for (;;) {
        char *nl;
        while ((nl = memchr(pe->buf, '\n', pe->len))) {
            size_t l = (size_t)(nl - pe->buf);
            memcpy(pe->line, pe->buf, l);
            pe->line[l] = 0;
            memmove(pe->buf, nl + 1, pe->len - l - 1);
            pe->len -= l + 1;
            if (strstr(pe->line, want) && (!want2 || strstr(pe->line, want2))) return 1;
        }
        int left = (int)(until - now_ms());
        if (left <= 0) { fprintf(stderr, "did not arrive: %s %s\n", want, want2 ? want2 : ""); return 0; }
        struct pollfd pf = { pe->fd, POLLIN, 0 };
        if (poll(&pf, 1, left) <= 0) continue;
        ssize_t n = read(pe->fd, pe->buf + pe->len, sizeof pe->buf - pe->len - 1);
        if (n <= 0) { fprintf(stderr, "connection closed\n"); return 0; }
        pe->len += (size_t)n;
    }
}

/* Copies the value of "key":"..." from the last line. */
static int field(peer *pe, const char *key, char *out, size_t n)
{
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    char *p = strstr(pe->line, pat);
    if (!p) return -1;
    p += strlen(pat);
    if (*p == '"') {
        p++;
        size_t i = 0;
        while (*p && *p != '"' && i + 1 < n) out[i++] = *p++;
        out[i] = 0;
    } else {
        size_t i = 0;
        while (*p && *p != ',' && *p != '}' && i + 1 < n) out[i++] = *p++;
        out[i] = 0;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: test_daemon <termchatd>\n"); return 2; }
    srand((unsigned)time(NULL) ^ (unsigned)getpid());
    char home[512], sa[600], sb[600], cmd[700];
    test_dir(home, sizeof home, "daemon");
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", home);
    CHECK(system(cmd) == 0);
    setenv("HOME", home, 1);          /* the vaults go to <home>/.termchat */
    snprintf(sa, sizeof sa, "%s/a.sock", home);
    snprintf(sb, sizeof sb, "%s/b.sock", home);

    pid_t pa = spawn(argv[1], sa), pb = spawn(argv[1], sb);
    static peer A, B;
    CHECK(dial(&A, sa) == 0);
    CHECK(dial(&B, sb) == 0);

    char a_cid[80] = "", b_cid[80] = "", a_tc[200] = "", b_tc[200] = "", a_port[16] = "", b_port[16] = "", t[1200];

    sendl(&A, "{\"id\":1,\"op\":\"hello\"}");
    CHECK(expect(&A, "\"id\":1", "\"proto\":1", 3000));

    /* garbage does not take the daemon down */
    sendl(&A, "this is not json");
    CHECK(expect(&A, "\"ok\":false", "JSON", 3000));
    sendl(&A, "{\"id\":2,\"op\":\"friends\"}");
    CHECK(expect(&A, "\"id\":2", "vault locked", 3000));

    /* create both vaults (create also opens them) */
    sendl(&A, "{\"id\":3,\"op\":\"create\",\"profile\":\"alice\",\"password\":\"test-password\",\"nick\":\"Alice\"}");
    CHECK(expect(&A, "\"id\":3", "\"ok\":true", 10000));
    field(&A, "contact_id", a_cid, sizeof a_cid); field(&A, "my_id", a_tc, sizeof a_tc); field(&A, "direct_port", a_port, sizeof a_port);
    sendl(&B, "{\"id\":3,\"op\":\"create\",\"profile\":\"bruno\",\"password\":\"test-password\",\"nick\":\"Bruno\"}");
    CHECK(expect(&B, "\"id\":3", "\"ok\":true", 10000));
    field(&B, "contact_id", b_cid, sizeof b_cid); field(&B, "my_id", b_tc, sizeof b_tc); field(&B, "direct_port", b_port, sizeof b_port);
    CHECK(strlen(a_cid) == 64 && strlen(b_cid) == 64 && !strncmp(a_tc, "tc1:", 4) && atoi(a_port) > 0);

    sendl(&A, "{\"id\":4,\"op\":\"profiles\"}");
    CHECK(expect(&A, "\"id\":4", "\"bruno\"", 3000));

    /* A asks B; in direct mode each side needs the other's port */
    snprintf(t, sizeof t, "{\"id\":5,\"op\":\"add\",\"tc_id\":\"%s\",\"nick\":\"Bruno\",\"note\":\"hi, it's Alice\"}", b_tc);
    sendl(&A, t);
    CHECK(expect(&A, "\"id\":5", "pending_out", 3000));
    snprintf(t, sizeof t, "{\"id\":6,\"op\":\"_direct_port\",\"contact\":\"%s\",\"port\":%s}", b_cid, b_port);
    sendl(&A, t);
    CHECK(expect(&A, "\"id\":6", "\"ok\":true", 3000));

    CHECK(expect(&B, "friend_request", a_cid, 15000));
    CHECK(strstr(B.line, "hi, it's Alice") != NULL);
    snprintf(t, sizeof t, "{\"id\":7,\"op\":\"_direct_port\",\"contact\":\"%s\",\"port\":%s}", a_cid, a_port);
    sendl(&B, t);
    CHECK(expect(&B, "\"id\":7", "\"ok\":true", 3000));
    snprintf(t, sizeof t, "{\"id\":8,\"op\":\"accept\",\"contact\":\"%s\"}", a_cid);
    sendl(&B, t);
    CHECK(expect(&B, "\"id\":8", "\"ok\":true", 3000));

    CHECK(expect(&A, "friend_updated", "accepted", 15000));
    sendl(&A, "{\"id\":9,\"op\":\"friends\"}");
    CHECK(expect(&A, "\"id\":9", "\"online\":true", 3000));

    /* a message with accents, quotes and a line break round-trips unchanged */
    snprintf(t, sizeof t, "{\"id\":10,\"op\":\"send\",\"contact\":\"%s\",\"text\":\"Olá \\\"Bruno\\\"\\nvamos jogar? \\u2764\"}", b_cid);
    sendl(&A, t);
    CHECK(expect(&A, "\"id\":10", "msg_id", 3000));
    CHECK(expect(&B, "\"ev\":\"message\"", a_cid, 15000));
    CHECK(strstr(B.line, "\"text\":\"Olá \\\"Bruno\\\"\\nvamos jogar? \xe2\x9d\xa4\"") != NULL);
    CHECK(expect(&A, "message_state", "delivered", 15000));
    snprintf(t, sizeof t, "{\"id\":11,\"op\":\"history\",\"contact\":\"%s\"}", a_cid);
    sendl(&B, t);
    CHECK(expect(&B, "\"id\":11", "vamos jogar", 3000));

    /* lock B: A sees the friend leave */
    sendl(&B, "{\"id\":12,\"op\":\"lock\"}");
    CHECK(expect(&B, "\"id\":12", "\"ok\":true", 3000));
    CHECK(expect(&A, "friend_offline", b_cid, 15000));

    /* wrong password, then back */
    sendl(&B, "{\"id\":13,\"op\":\"unlock\",\"profile\":\"bruno\",\"password\":\"errada-errada\"}");
    CHECK(expect(&B, "\"id\":13", "\"error\":\"password\"", 10000));
    sendl(&B, "{\"id\":14,\"op\":\"unlock\",\"profile\":\"bruno\",\"password\":\"test-password\"}");
    CHECK(expect(&B, "\"id\":14", "\"ok\":true", 10000));
    sendl(&B, "{\"id\":15,\"op\":\"get_setting\",\"key\":\"apelido\"}");
    CHECK(expect(&B, "\"id\":15", "\"value\":\"Bruno\"", 3000));

    /* a second daemon on the same socket refuses */
    pid_t dup = spawn(argv[1], sa);
    int st = 0;
    waitpid(dup, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 3);

    kill(pa, SIGTERM); kill(pb, SIGTERM);
    waitpid(pa, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    waitpid(pb, NULL, 0);
    CHECK(access(sa, F_OK) != 0);     /* socket removed on exit */
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", home);
    if (system(cmd) != 0) {}
    DONE();
}
