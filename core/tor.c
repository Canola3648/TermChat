/* Controle do tor instalado no sistema: achar o executável, iniciar com pasta própria,
 * autenticar por cookie na porta de controle e publicar o serviço onion. */
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#  include <fcntl.h>
#  include <signal.h>
#  include <sys/select.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

#ifdef _WIN32
#  define TOR_EXE "tor.exe"
#  define PATH_SEP ';'
#else
#  define TOR_EXE "tor"
#  define PATH_SEP ':'
#endif

static int is_file(const char *p) { return p && *p && tc_file_exists(p); }

static int exe_dir(char *out, size_t n)
{
#ifdef _WIN32
    DWORD l = GetModuleFileNameA(NULL, out, (DWORD)n);
    if (l == 0 || l >= n) return -1;
#else
    ssize_t l = readlink("/proc/self/exe", out, n - 1);
    if (l <= 0) return -1;
    out[l] = 0;
#endif
    char *s1 = strrchr(out, '/'), *s2 = strrchr(out, '\\');
    char *s = s1 > s2 ? s1 : s2;
    if (!s) return -1;
    *s = 0;
    return 0;
}

int tor_find(const char *hint, char *out, size_t outlen)
{
    char cand[1200];
    if (is_file(hint)) { tc_strcpy(out, hint, outlen); return 0; }
    const char *env = getenv("TERMCHAT_TOR");
    if (is_file(env)) { tc_strcpy(out, env, outlen); return 0; }

    const char *path = getenv("PATH");
    if (path) {
        const char *p = path;
        while (*p) {
            const char *e = strchr(p, PATH_SEP);
            size_t n = e ? (size_t)(e - p) : strlen(p);
            if (n > 0 && n < 1000) {
                char dir[1024];
                memcpy(dir, p, n);
                dir[n] = 0;
                if (dir[0] == '"') { memmove(dir, dir + 1, n); char *q = strchr(dir, '"'); if (q) *q = 0; }
                if (tc_path_join(cand, sizeof cand, dir, TOR_EXE) == 0 && is_file(cand)) {
                    tc_strcpy(out, cand, outlen);
                    return 0;
                }
            }
            if (!e) break;
            p = e + 1;
        }
    }
    /* Pasta tools/ ao lado do programa ou do projeto (instalação portátil). */
    char base[1024];
    const char *rel[] = {
#ifdef _WIN32
        "tor\\tor.exe", "tools\\tor\\tor\\tor.exe", "..\\tools\\tor\\tor\\tor.exe", "..\\..\\tools\\tor\\tor\\tor.exe"
#else
        "tor/tor", "tools/tor/tor", "../tools/tor/tor"
#endif
    };
    if (exe_dir(base, sizeof base) == 0) {
        for (size_t i = 0; i < sizeof rel / sizeof rel[0]; i++)
            if (tc_path_join(cand, sizeof cand, base, rel[i]) == 0 && is_file(cand)) {
                tc_strcpy(out, cand, outlen);
                return 0;
            }
    }
#ifndef _WIN32
    /* O Debian instala em /usr/bin/tor; o Ubuntu em /usr/sbin/tor (fora do PATH de usuário comum). */
    const char *fixed[] = { "/usr/bin/tor", "/usr/sbin/tor", "/usr/local/bin/tor", "/opt/homebrew/bin/tor" };
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        if (is_file(fixed[i])) { tc_strcpy(out, fixed[i], outlen); return 0; }
#endif
    return -1;
}

/* ------------------------------------------------------------ processo */
#ifdef _WIN32
static void quote_arg(tc_buf *b, const char *a)
{
    buf_append(b, " \"", 2);
    buf_append(b, a, strlen(a));
    buf_append(b, "\"", 1);
}
#endif

static int spawn(tc_tor *t, const char *exe, const char **args)
{
#ifdef _WIN32
    tc_buf cmd = {0};
    buf_append(&cmd, "\"", 1);
    buf_append(&cmd, exe, strlen(exe));
    buf_append(&cmd, "\"", 1);
    for (int i = 0; args[i]; i++) quote_arg(&cmd, args[i]);
    buf_u8(&cmd, 0);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = si.hStdOutput = si.hStdError = NULL;
    BOOL ok = CreateProcessA(NULL, (char *)cmd.p, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    buf_free(&cmd);
    if (!ok) return -1;
    CloseHandle(pi.hThread);
    t->proc = pi.hProcess;
#else
    int pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        const char *argv[64];
        int n = 0;
        argv[n++] = exe;
        for (int i = 0; args[i] && n < 63; i++) argv[n++] = args[i];
        argv[n] = NULL;
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0); dup2(devnull, 1); dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
        execv(exe, (char *const *)argv);
        _exit(127);
    }
    t->pid = pid;
#endif
    t->running = 1;
    return 0;
}

static int proc_alive(tc_tor *t)
{
#ifdef _WIN32
    return t->proc && WaitForSingleObject(t->proc, 0) == WAIT_TIMEOUT;
#else
    return t->pid > 0 && waitpid(t->pid, NULL, WNOHANG) == 0;
#endif
}

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

/* ------------------------------------------------------------ porta de controle */
static int ctrl_send(tc_tor *t, const char *line)
{
    size_t n = strlen(line), off = 0;
    int64_t until = tc_now_ms() + 5000;
    while (off < n) {
        long r = sock_send(t->ctrl, line + off, n - off);
        if (r == -2) return -1;
        if (r > 0) off += (size_t)r;
        else if (tc_now_ms() > until) return -1;
        else sleep_ms(5);
    }
    return 0;
}

/* Lê uma resposta inteira (até a linha "NNN " final). */
static int ctrl_read(tc_tor *t, char *reply, size_t replylen, int timeout_ms)
{
    int64_t until = tc_now_ms() + timeout_ms;
    for (;;) {
        /* procura a linha final já recebida */
        size_t start = 0;
        for (size_t i = 0; i + 1 < t->in.len; i++) {
            if (t->in.p[i] == '\r' && t->in.p[i + 1] == '\n') {
                size_t ll = i - start;
                if (ll >= 4 && t->in.p[start + 3] == ' ') {
                    size_t total = i + 2;
                    size_t c = total < replylen ? total : replylen - 1;
                    memcpy(reply, t->in.p, c);
                    reply[c] = 0;
                    int code = atoi(reply);
                    buf_consume(&t->in, total);
                    return code;
                }
                start = i + 2;
            }
        }
        if (tc_now_ms() > until) return -1;
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(t->ctrl, &rs);
        struct timeval tv = { 0, 50000 };
        select((int)t->ctrl + 1, &rs, NULL, NULL, &tv);
        char tmp[4096];
        long r = sock_recv(t->ctrl, tmp, sizeof tmp);
        if (r == 0 || r == -2) return -1;
        if (r > 0) buf_append(&t->in, tmp, (size_t)r);
    }
}

int tor_cmd(tc_tor *t, const char *cmd, char *reply, size_t replylen, int timeout_ms)
{
    if (t->ctrl == TC_BADSOCK) return -1;
    char line[2048];
    snprintf(line, sizeof line, "%s\r\n", cmd);
    int rc = ctrl_send(t, line);
    sodium_memzero(line, sizeof line);
    if (rc) return -1;
    return ctrl_read(t, reply, replylen, timeout_ms);
}

static int read_port_file(const char *path, uint16_t *port)
{
    tc_buf b = {0};
    int rc = -1;
    if (tc_file_read(path, &b) == 0 && b.len > 0) {
        buf_u8(&b, 0);
        const char *p = strstr((const char *)b.p, "PORT=");
        const char *c = p ? strrchr(p, ':') : NULL;
        if (c) { int v = atoi(c + 1); if (v > 0 && v < 65536) { *port = (uint16_t)v; rc = 0; } }
    }
    buf_free(&b);
    return rc;
}

int tor_launch(tc_tor *t, const char *tor_exe, const char *data_dir, char *err, size_t errlen)
{
    memset(t, 0, sizeof *t);
    t->ctrl = TC_BADSOCK;
    char dir[1100], torrc[1200], portf[1200], cookie[1200], log[1300], logarg[1400], pid[32];
    tc_path_join(dir, sizeof dir, data_dir, "tor");
    tc_strcpy(t->dir, dir, sizeof t->dir);
    if (tc_mkdirs(dir) != 0) { snprintf(err, errlen, "não consegui criar %s", dir); return TC_ERR_IO; }
    tc_path_join(torrc, sizeof torrc, dir, "torrc");
    tc_path_join(portf, sizeof portf, dir, "control.port");
    tc_path_join(cookie, sizeof cookie, dir, "control_auth_cookie");
    tc_path_join(log, sizeof log, dir, "tor.log");
    snprintf(logarg, sizeof logarg, "notice file %s", log);
    if (!tc_file_exists(torrc)) tc_file_write_atomic(torrc, "# gerenciado pelo TermChat\n", 26);
    remove(portf);
#ifdef _WIN32
    snprintf(pid, sizeof pid, "%lu", (unsigned long)GetCurrentProcessId());
#else
    snprintf(pid, sizeof pid, "%d", (int)getpid());
#endif
    const char *args[] = {
        "-f", torrc, "--ignore-missing-torrc",
        "--DataDirectory", dir,
        "--SocksPort", "auto",
        "--ControlPort", "auto",
        "--ControlPortWriteToFile", portf,
        "--CookieAuthentication", "1",
        "--CookieAuthFile", cookie,
        "--__OwningControllerProcess", pid,
        "--AvoidDiskWrites", "1",
        "--Log", logarg,
        NULL
    };
    if (spawn(t, tor_exe, args) != 0) { snprintf(err, errlen, "não consegui iniciar %s", tor_exe); return TC_ERR_TOR; }

    uint16_t cport = 0;
    int64_t until = tc_now_ms() + 30000;
    while (read_port_file(portf, &cport) != 0) {
        if (!proc_alive(t)) { snprintf(err, errlen, "o tor fechou ao iniciar (veja %s)", log); tor_stop(t); return TC_ERR_TOR; }
        if (tc_now_ms() > until) { snprintf(err, errlen, "o tor não abriu a porta de controle"); tor_stop(t); return TC_ERR_TOR; }
        sleep_ms(100);
    }
    t->ctrl = sock_connect_local(cport, 0);
    if (t->ctrl == TC_BADSOCK) { snprintf(err, errlen, "sem conexão com a porta de controle"); tor_stop(t); return TC_ERR_TOR; }
    sock_set_nonblock(t->ctrl);

    tc_buf ck = {0};
    char cmd[200], reply[2048];
    if (tc_file_read(cookie, &ck) != 0 || ck.len != 32) {
        buf_free(&ck);
        snprintf(err, errlen, "cookie de autenticação do tor inválido");
        tor_stop(t);
        return TC_ERR_TOR;
    }
    memcpy(cmd, "AUTHENTICATE ", 13);
    hex_encode(ck.p, 32, cmd + 13);
    buf_free(&ck);
    int code = tor_cmd(t, cmd, reply, sizeof reply, 10000);
    sodium_memzero(cmd, sizeof cmd);
    if (code != 250) { snprintf(err, errlen, "o tor recusou a autenticação"); tor_stop(t); return TC_ERR_TOR; }
    /* Se o TermChat fechar (ou travar), o tor encerra junto. */
    tor_cmd(t, "TAKEOWNERSHIP", reply, sizeof reply, 5000);
    tor_cmd(t, "RESETCONF __OwningControllerProcess", reply, sizeof reply, 5000);

    if (tor_cmd(t, "GETINFO net/listeners/socks", reply, sizeof reply, 10000) != 250) {
        snprintf(err, errlen, "não consegui achar a porta SOCKS do tor");
        tor_stop(t);
        return TC_ERR_TOR;
    }
    char *q = strstr(reply, "127.0.0.1:");
    if (!q) { snprintf(err, errlen, "porta SOCKS do tor inesperada"); tor_stop(t); return TC_ERR_TOR; }
    t->socks_port = (uint16_t)atoi(q + 10);
    return TC_OK;
}

int tor_add_onion(tc_tor *t, const char *key, uint16_t vport, uint16_t local_port,
                  char *service_id, size_t sidlen, char *new_key, size_t keylen)
{
    char cmd[1024], reply[2048];
    if (key && *key)
        snprintf(cmd, sizeof cmd, "ADD_ONION %s Flags=DiscardPK Port=%u,127.0.0.1:%u", key, vport, local_port);
    else
        snprintf(cmd, sizeof cmd, "ADD_ONION NEW:ED25519-V3 Port=%u,127.0.0.1:%u", vport, local_port);
    int code = tor_cmd(t, cmd, reply, sizeof reply, 30000);
    sodium_memzero(cmd, sizeof cmd);
    if (code != 250) { sodium_memzero(reply, sizeof reply); return TC_ERR_TOR; }
    char *s = strstr(reply, "ServiceID=");
    if (!s) return TC_ERR_TOR;
    s += 10;
    size_t n = strcspn(s, "\r\n");
    if (n != 56 || n >= sidlen) return TC_ERR_TOR;
    memcpy(service_id, s, n);
    service_id[n] = 0;
    if (new_key && keylen) {
        new_key[0] = 0;
        char *k = strstr(reply, "PrivateKey=");
        if (k) {
            k += 11;
            size_t kn = strcspn(k, "\r\n");
            if (kn < keylen) { memcpy(new_key, k, kn); new_key[kn] = 0; }
        }
    }
    sodium_memzero(reply, sizeof reply);
    return TC_OK;
}

int tor_bootstrap(tc_tor *t, int *progress, char *summary, size_t sumlen)
{
    char reply[1024];
    if (!proc_alive(t)) return TC_ERR_TOR;
    if (tor_cmd(t, "GETINFO status/bootstrap-phase", reply, sizeof reply, 5000) != 250) return TC_ERR_TOR;
    char *p = strstr(reply, "PROGRESS=");
    *progress = p ? atoi(p + 9) : 0;
    if (summary && sumlen) {
        summary[0] = 0;
        char *s = strstr(reply, "SUMMARY=\"");
        if (s) {
            s += 9;
            size_t n = strcspn(s, "\"");
            if (n >= sumlen) n = sumlen - 1;
            memcpy(summary, s, n);
            summary[n] = 0;
        }
    }
    return TC_OK;
}

void tor_stop(tc_tor *t)
{
    if (t->ctrl != TC_BADSOCK) {
        char reply[256];
        tor_cmd(t, "SIGNAL SHUTDOWN", reply, sizeof reply, 1000);
        sock_close(t->ctrl);
        t->ctrl = TC_BADSOCK;
    }
#ifdef _WIN32
    if (t->proc) {
        if (WaitForSingleObject(t->proc, 3000) == WAIT_TIMEOUT) TerminateProcess(t->proc, 1);
        CloseHandle(t->proc);
        t->proc = NULL;
    }
#else
    if (t->pid > 0) {
        for (int i = 0; i < 30 && waitpid(t->pid, NULL, WNOHANG) == 0; i++) sleep_ms(100);
        if (waitpid(t->pid, NULL, WNOHANG) == 0) { kill(t->pid, SIGKILL); waitpid(t->pid, NULL, 0); }
        t->pid = 0;
    }
#endif
    t->running = 0;
    buf_free(&t->in);
}
