/* Themes in .ini files (themes/ folder). If the folder is missing, the three stock themes
 * are still available, built into the program.
 * Keys are in English; the Portuguese keys of older theme files still work. */
#include "theme.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <dirent.h>
#endif

static const char *LOGO[] = {
    " _____                    ____ _           _   ",
    "|_   _|__ _ __ _ __ ___  / ___| |__   __ _| |_ ",
    "  | |/ _ \\ '__| '_ ` _ \\| |   | '_ \\ / _` | __|",
    "  | |  __/ |  | | | | | | |___| | | | (_| | |_ ",
    "  |_|\\___|_|  |_| |_| |_|\\____|_| |_|\\__,_|\\__|",
};

/* Old Portuguese theme names keep working. */
static const char *canonical(const char *name)
{
    if (!strcmp(name, "fosforo-verde")) return "green-phosphor";
    if (!strcmp(name, "ambar")) return "amber";
    if (!strcmp(name, "dos-azul")) return "dos-blue";
    return name;
}

static void set_box(theme_t *t, const char *spec)
{
    const unsigned char *p = (const unsigned char *)spec;
    for (int i = 0; i < B_COUNT; i++) {
        size_t n = 1;
        if (*p == 0) { strcpy(t->box[i], "+"); continue; }
        if (*p >= 0xF0) n = 4; else if (*p >= 0xE0) n = 3; else if (*p >= 0xC0) n = 2;
        memcpy(t->box[i], p, n);
        t->box[i][n] = 0;
        p += n;
    }
}

static rgb hexrgb(const char *s)
{
    rgb c = { 200, 200, 200 };
    if (*s == '#') s++;
    if (strlen(s) < 6) return c;
    unsigned v = (unsigned)strtoul(s, NULL, 16);
    c.r = (uint8_t)(v >> 16); c.g = (uint8_t)(v >> 8); c.b = (uint8_t)v;
    return c;
}

void theme_builtin(theme_t *t, const char *name)
{
    memset(t, 0, sizeof *t);
    for (int i = 0; i < 5; i++) snprintf(t->header[i], sizeof t->header[i], "%s", LOGO[i]);
    t->nheader = 5;
    if (name && strcmp(canonical(name), "amber") == 0) {
        strcpy(t->name, "amber");
        strcpy(t->desc, "1980s amber monitor");
        t->bg = hexrgb("#140c00"); t->fg = hexrgb("#ffb000"); t->hi = hexrgb("#ffd780");
        t->dim = hexrgb("#9a6a00"); t->warn = hexrgb("#fff0b0"); t->err = hexrgb("#ff6040");
        t->border = hexrgb("#cc8800"); t->sel = hexrgb("#3a2600");
        set_box(t, "╔═╗║╚╝╟╢╤╧");
    } else if (name && strcmp(canonical(name), "dos-blue") == 0) {
        strcpy(t->name, "dos-blue");
        strcpy(t->desc, "Blue DOS editor screen");
        t->bg = hexrgb("#0000a8"); t->fg = hexrgb("#c0c0c0"); t->hi = hexrgb("#ffffff");
        t->dim = hexrgb("#7f9fff"); t->warn = hexrgb("#ffff55"); t->err = hexrgb("#ff5555");
        t->border = hexrgb("#55ffff"); t->sel = hexrgb("#00a8a8");
        set_box(t, "╔═╗║╚╝╠╣╦╩");
    } else {
        strcpy(t->name, "green-phosphor");
        strcpy(t->desc, "Old terminal green phosphor");
        t->bg = hexrgb("#020f04"); t->fg = hexrgb("#33ff66"); t->hi = hexrgb("#b8ffca");
        t->dim = hexrgb("#1a8a3a"); t->warn = hexrgb("#e8ff70"); t->err = hexrgb("#ff6060");
        t->border = hexrgb("#22bb4a"); t->sel = hexrgb("#0b3d18");
        set_box(t, "┌─┐│└┘├┤┬┴");
    }
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

int theme_load(theme_t *t, const char *dir, const char *name)
{
    for (const char *p = name; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '-' || *p == '_')) return -1;
    name = canonical(name);
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.ini", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (!strcmp(name, "green-phosphor") || !strcmp(name, "amber") || !strcmp(name, "dos-blue")) {
            theme_builtin(t, name);
            return 0;
        }
        return -1;
    }
    theme_builtin(t, NULL);
    snprintf(t->name, sizeof t->name, "%s", name);
    t->desc[0] = 0;
    int nheader = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s += 3;
        size_t l = strlen(s);
        while (l && (s[l - 1] == '\n' || s[l - 1] == '\r')) s[--l] = 0;
        char *ts = trim(s);
        if (!*ts || *ts == ';' || *ts == '#' || *ts == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = trim(s);
        char *v = eq + 1;
        if (*v == ' ') v++;   /* keep the header's spaces after the first one */
        int is_header = !strcmp(k, "header") || !strcmp(k, "cabecalho");
        if (!is_header) v = trim(v);
#define KEY(en, pt) (!strcmp(k, en) || !strcmp(k, pt))
        if (KEY("description", "descricao")) snprintf(t->desc, sizeof t->desc, "%s", v);
        else if (KEY("background", "fundo")) t->bg = hexrgb(v);
        else if (KEY("text", "texto")) t->fg = hexrgb(v);
        else if (KEY("highlight", "destaque")) t->hi = hexrgb(v);
        else if (KEY("dim", "fraco")) t->dim = hexrgb(v);
        else if (KEY("warning", "alerta")) t->warn = hexrgb(v);
        else if (KEY("error", "erro")) t->err = hexrgb(v);
        else if (KEY("border", "borda")) t->border = hexrgb(v);
        else if (KEY("selection", "selecao")) t->sel = hexrgb(v);
        else if (KEY("borders", "bordas")) set_box(t, v);
#undef KEY
        else if (is_header && nheader < 10) {
            snprintf(t->header[nheader++], sizeof t->header[0], "%s", v);
        }
    }
    fclose(f);
    if (nheader) t->nheader = nheader;
    return 0;
}

static int add_name(char names[][32], int n, int max, const char *nm)
{
    for (int i = 0; i < n; i++) if (!strcmp(names[i], nm)) return n;
    if (n < max) snprintf(names[n++], 32, "%s", nm);
    return n;
}

int theme_list(const char *dir, char names[][32], int max)
{
    int n = 0;
    n = add_name(names, n, max, "green-phosphor");
    n = add_name(names, n, max, "amber");
    n = add_name(names, n, max, "dos-blue");
#ifdef _WIN32
    char pat[1200];
    snprintf(pat, sizeof pat, "%s\\*.ini", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char nm[64];
            snprintf(nm, sizeof nm, "%.60s", fd.cFileName);
            char *dot = strrchr(nm, '.');
            if (dot && strlen(nm) < 32) { *dot = 0; n = add_name(names, n, max, nm); }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (l > 4 && l < 36 && !strcmp(e->d_name + l - 4, ".ini")) {
                char nm[64];
                snprintf(nm, sizeof nm, "%.*s", (int)(l - 4), e->d_name);
                n = add_name(names, n, max, nm);
            }
        }
        closedir(d);
    }
#endif
    return n;
}
