#ifndef TC_TESTUTIL_H
#define TC_TESTUTIL_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail++; } } while (0)
#define CHECK_RC(expr, want) do { int _r = (expr); if (_r != (want)) { fprintf(stderr, "FALHOU %s:%d: %s = %d (esperado %d)\n", __FILE__, __LINE__, #expr, _r, (want)); g_fail++; } } while (0)
#define DONE() do { if (g_fail) { fprintf(stderr, "%d falha(s)\n", g_fail); return 1; } printf("ok\n"); return 0; } while (0)

/* Pasta temporária única para o teste. */
static void test_dir(char *out, size_t n, const char *name)
{
    const char *base = getenv("TEMP");
    if (!base) base = getenv("TMPDIR");
    if (!base) base = "/tmp";
    snprintf(out, n, "%s/termchat-test-%s-%u", base, name, (unsigned)rand() ^ (unsigned)(size_t)out);
}
#endif
