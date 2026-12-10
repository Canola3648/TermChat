#include "internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#ifdef _WIN32
#  include <direct.h>
#  include <io.h>
#else
#  include <unistd.h>
#endif

/* ------------------------------------------------------------ buffers */
int buf_reserve(tc_buf *b, size_t extra)
{
    if (b->len + extra <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < b->len + extra) ncap *= 2;
    uint8_t *np = malloc(ncap);
    if (!np) return -1;
    if (b->p) {
        memcpy(np, b->p, b->len);
        sodium_memzero(b->p, b->cap);
        free(b->p);
    }
    b->p = np;
    b->cap = ncap;
    return 0;
}

int buf_append(tc_buf *b, const void *data, size_t n)
{
    if (n == 0) return 0;
    if (buf_reserve(b, n)) return -1;
    memcpy(b->p + b->len, data, n);
    b->len += n;
    return 0;
}

void buf_consume(tc_buf *b, size_t n)
{
    if (n >= b->len) { if (b->p) sodium_memzero(b->p, b->len); b->len = 0; return; }
    memmove(b->p, b->p + n, b->len - n);
    sodium_memzero(b->p + b->len - n, n);
    b->len -= n;
}

void buf_free(tc_buf *b)
{
    if (b->p) { sodium_memzero(b->p, b->cap); free(b->p); }
    b->p = NULL; b->len = b->cap = 0;
}

int buf_u8(tc_buf *b, uint8_t v) { return buf_append(b, &v, 1); }
int buf_u16(tc_buf *b, uint16_t v)
{
    uint8_t x[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    return buf_append(b, x, 2);
}
int buf_u64(tc_buf *b, uint64_t v)
{
    uint8_t x[8];
    for (int i = 0; i < 8; i++) x[i] = (uint8_t)(v >> (56 - 8 * i));
    return buf_append(b, x, 8);
}
int buf_str8(tc_buf *b, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > 255) n = 255;
    return buf_u8(b, (uint8_t)n) || buf_append(b, s, n);
}
int buf_str16(tc_buf *b, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > 65535) n = 65535;
    return buf_u16(b, (uint16_t)n) || buf_append(b, s, n);
}

/* ------------------------------------------------------------ reader */
void rd_init(tc_rd *r, const void *p, size_t len) { r->p = p; r->len = len; r->off = 0; r->err = 0; }

const uint8_t *rd_bytes(tc_rd *r, size_t n)
{
    if (r->err || r->len - r->off < n) { r->err = 1; return NULL; }
    const uint8_t *p = r->p + r->off;
    r->off += n;
    return p;
}
uint8_t rd_u8(tc_rd *r) { const uint8_t *p = rd_bytes(r, 1); return p ? p[0] : 0; }
uint16_t rd_u16(tc_rd *r) { const uint8_t *p = rd_bytes(r, 2); return p ? (uint16_t)((p[0] << 8) | p[1]) : 0; }
uint64_t rd_u64(tc_rd *r)
{
    const uint8_t *p = rd_bytes(r, 8);
    uint64_t v = 0;
    if (p) for (int i = 0; i < 8; i++) v = (v << 8) | p[i];
    return v;
}
static int rd_strn(tc_rd *r, size_t n, char *out, size_t outlen)
{
    const uint8_t *p = rd_bytes(r, n);
    if (!p || n + 1 > outlen) { r->err = 1; if (outlen) out[0] = 0; return -1; }
    memcpy(out, p, n);
    out[n] = 0;
    if (memchr(out, 0, n)) { r->err = 1; out[0] = 0; return -1; }
    return 0;
}
int rd_str8(tc_rd *r, char *out, size_t outlen) { return rd_strn(r, rd_u8(r), out, outlen); }
int rd_str16(tc_rd *r, char *out, size_t outlen) { return rd_strn(r, rd_u16(r), out, outlen); }

/* ------------------------------------------------------------ hex / base32 */
void hex_encode(const uint8_t *in, size_t n, char *out) { sodium_bin2hex(out, 2 * n + 1, in, n); }

int hex_decode(const char *in, uint8_t *out, size_t n)
{
    size_t got = 0;
    if (strlen(in) != 2 * n) return -1;
    if (sodium_hex2bin(out, n, in, 2 * n, NULL, &got, NULL) != 0 || got != n) return -1;
    return 0;
}

static const char B32[] = "abcdefghijklmnopqrstuvwxyz234567";

void b32_encode(const uint8_t *in, size_t n, char *out)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        acc = (acc << 8) | in[i];
        bits += 8;
        while (bits >= 5) { out[o++] = B32[(acc >> (bits - 5)) & 31]; bits -= 5; }
    }
    if (bits > 0) out[o++] = B32[(acc << (5 - bits)) & 31];
    out[o] = 0;
}

static int b32_val(char c)
{
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= '2' && c <= '7') return c - '2' + 26;
    return -1;
}

int b32_valid(const char *s, size_t n)
{
    if (strlen(s) != n) return 0;
    for (size_t i = 0; i < n; i++) if (b32_val(s[i]) < 0) return 0;
    return 1;
}

int b32_decode(const char *in, uint8_t *out, size_t n)
{
    size_t need = (n * 8 + 4) / 5;
    if (!b32_valid(in, need)) return -1;
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < need; i++) {
        acc = (acc << 5) | (uint32_t)b32_val(in[i]);
        bits += 5;
        if (bits >= 8) {
            if (o < n) out[o++] = (uint8_t)(acc >> (bits - 8));
            bits -= 8;
        }
    }
    if (bits > 0 && (acc & ((1u << bits) - 1))) return -1;  /* leftover bits must be zero */
    return o == n ? 0 : -1;
}

/* ------------------------------------------------------------ time */
int64_t tc_now(void) { return (int64_t)time(NULL); }

int64_t tc_now_ms(void)
{
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

/* ------------------------------------------------------------ strings / files */
void tc_strcpy(char *dst, const char *src, size_t dstlen)
{
    if (!dstlen) return;
    size_t n = src ? strlen(src) : 0;
    if (n >= dstlen) n = dstlen - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

int tc_path_join(char *out, size_t n, const char *a, const char *b)
{
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    size_t la = strlen(a);
    int r = (la && (a[la - 1] == '/' || a[la - 1] == '\\'))
              ? snprintf(out, n, "%s%s", a, b)
              : snprintf(out, n, "%s%c%s", a, sep, b);
    return (r < 0 || (size_t)r >= n) ? -1 : 0;
}

static int mkdir_one(const char *p)
{
#ifdef _WIN32
    if (_mkdir(p) == 0 || errno == EEXIST) return 0;
#else
    if (mkdir(p, 0700) == 0 || errno == EEXIST) return 0;
#endif
    return -1;
}

int tc_mkdirs(const char *path)
{
    char tmp[1024];
    tc_strcpy(tmp, path, sizeof tmp);
    size_t n = strlen(tmp);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            if (i == 2 && tmp[1] == ':') continue;   /* "C:\" */
            char c = tmp[i];
            tmp[i] = 0;
            mkdir_one(tmp);
            tmp[i] = c;
        }
    }
    return mkdir_one(tmp);
}

int tc_file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

int tc_file_read(const char *path, tc_buf *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t tmp[8192];
    size_t n;
    int rc = 0;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0)
        if (buf_append(out, tmp, n)) { rc = -1; break; }
    if (ferror(f)) rc = -1;
    fclose(f);
    sodium_memzero(tmp, sizeof tmp);
    return rc;
}

int tc_file_write_atomic(const char *path, const void *data, size_t n)
{
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int ok = fwrite(data, 1, n, f) == n;
    ok = (fflush(f) == 0) && ok;
#ifdef _WIN32
    ok = ok && _commit(_fileno(f)) == 0;
#else
    ok = ok && fsync(fileno(f)) == 0;
#endif
    fclose(f);
    if (!ok) { remove(tmp); return -1; }
#ifdef _WIN32
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { remove(tmp); return -1; }
#else
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
#endif
    return 0;
}

int tc_utf8_valid(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    while (i < n) {
        unsigned c = p[i];
        int extra;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0 && c >= 0xC2) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0 && c <= 0xF4) extra = 3;
        else return 0;
        if (i + (size_t)extra >= n) return 0;
        for (int k = 1; k <= extra; k++) if ((p[i + k] & 0xC0) != 0x80) return 0;
        i += (size_t)extra + 1;
    }
    return 1;
}

/* Nickname: no spaces or control characters, up to TC_MAX_NICK bytes, whole UTF-8 characters. */
void tc_sanitize_nick(const char *in, char *out, size_t outlen)
{
    size_t o = 0;
    size_t lim = outlen - 1 < TC_MAX_NICK ? outlen - 1 : TC_MAX_NICK;
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    while (*p && o < lim) {
        unsigned c = *p;
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!len || !tc_utf8_valid((const char *)p, strnlen((const char *)p, len)) || strnlen((const char *)p, len) < len) break;
        if (o + len > lim) break;
        if (len == 1) {
            if (c < 0x20 || c == 0x7F) { p++; continue; }
            out[o++] = (c == ' ' || c == '/' || c == '\\' || c == ':') ? '_' : (char)c;
        } else {
            memcpy(out + o, p, len);
            o += len;
        }
        p += len;
    }
    out[o] = 0;
}
