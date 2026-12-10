#ifndef TC_THEME_H
#define TC_THEME_H
#include <stdint.h>

/* Border indexes, in the order of the .ini "borders" key: */
enum { B_TL, B_H, B_TR, B_V, B_BL, B_BR, B_LT, B_RT, B_TT, B_BT, B_COUNT };

typedef struct { uint8_t r, g, b; } rgb;

typedef struct {
    char name[32];
    char desc[96];
    rgb  bg, fg, hi, dim, warn, err, border, sel;
    char box[B_COUNT][5];
    char header[10][160];
    int  nheader;
} theme_t;

void theme_builtin(theme_t *t, const char *name);   /* green-phosphor when the name does not exist */
int  theme_load(theme_t *t, const char *dir, const char *name);   /* 0 ok */
int  theme_list(const char *dir, char names[][32], int max);
#endif
