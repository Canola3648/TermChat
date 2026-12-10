/* Minimal terminal layer: ANSI/VT codes for drawing and raw key reading.
 * Works on Windows 10/11 (console with VT), Linux and macOS, without curses. */
#ifndef TC_TERM_H
#define TC_TERM_H
#include <stddef.h>
#include <stdint.h>

enum {
    K_NONE = 0,
    K_ENTER = 0x110000, K_BACKSPACE, K_DELETE, K_LEFT, K_RIGHT, K_UP, K_DOWN,
    K_HOME, K_END, K_PGUP, K_PGDN, K_TAB, K_SHIFT_TAB, K_ESC, K_F1, K_RESIZE,
    K_CTRL_C, K_CTRL_Q, K_CTRL_N, K_CTRL_P, K_CTRL_L, K_CTRL_U, K_CTRL_W,
    K_PASTE              /* pasted text: get it with term_paste_text() */
};

int  term_init(void);
void term_restore(void);
void term_size(int *w, int *h);
int  term_key(void);                 /* non-blocking; K_NONE when there is no key */
void term_write(const char *s, size_t n);
void term_bell(void);
const char *term_paste_text(void);   /* text of the last K_PASTE (UTF-8) */

/* Utilidades UTF-8 */
size_t   utf8_encode(uint32_t cp, char out[4]);
int      utf8_len(const char *s);                       /* in characters */
size_t   utf8_offset(const char *s, int chars);         /* bytes dos primeiros `chars` caracteres */
size_t   utf8_prev(const char *s, size_t off);          /* start of the previous character */
size_t   utf8_next(const char *s, size_t off);
#endif
