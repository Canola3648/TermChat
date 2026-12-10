#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <poll.h>
#  include <signal.h>
#  include <sys/ioctl.h>
#  include <termios.h>
#  include <unistd.h>
#endif

static const char ENTER_SEQ[] = "\x1b[?1049h\x1b[H\x1b[2J\x1b[?25l";
static const char LEAVE_SEQ[] = "\x1b[0m\x1b[?25h\x1b[2J\x1b[H\x1b[?1049l";

#ifdef _WIN32
static HANDLE hin, hout;
static DWORD old_in, old_out;
static UINT old_cp, old_icp;
static int last_w, last_h;

int term_init(void)
{
    hin = GetStdHandle(STD_INPUT_HANDLE);
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!GetConsoleMode(hin, &old_in) || !GetConsoleMode(hout, &old_out)) return -1;
    old_cp = GetConsoleOutputCP();
    old_icp = GetConsoleCP();
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    if (!SetConsoleMode(hout, old_out | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN) &&
        !SetConsoleMode(hout, old_out | ENABLE_VIRTUAL_TERMINAL_PROCESSING))
        return -2;   /* old console without VT */
    /* QuickEdit on: selecting with the mouse copies and right-click pastes. */
    SetConsoleMode(hin, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS | ENABLE_QUICK_EDIT_MODE);
    term_size(&last_w, &last_h);
    term_write(ENTER_SEQ, sizeof ENTER_SEQ - 1);
    return 0;
}

void term_restore(void)
{
    term_write(LEAVE_SEQ, sizeof LEAVE_SEQ - 1);
    SetConsoleMode(hin, old_in);
    SetConsoleMode(hout, old_out);
    SetConsoleOutputCP(old_cp);
    SetConsoleCP(old_icp);
}

void term_size(int *w, int *h)
{
    CONSOLE_SCREEN_BUFFER_INFO i;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &i)) {
        *w = i.srWindow.Right - i.srWindow.Left + 1;
        *h = i.srWindow.Bottom - i.srWindow.Top + 1;
    } else {
        *w = 80; *h = 25;
    }
}

void term_write(const char *s, size_t n)
{
    DWORD wr;
    while (n > 0) {
        DWORD chunk = n > 65536 ? 65536 : (DWORD)n;
        if (!WriteFile(hout, s, chunk, &wr, NULL) || wr == 0) return;
        s += wr;
        n -= wr;
    }
}

static WCHAR hi_surrogate = 0;
static char *paste_buf = NULL;

const char *term_paste_text(void) { return paste_buf ? paste_buf : ""; }

/* Reads the clipboard (a Ctrl+V the console did not handle by itself). */
static int read_clipboard(void)
{
    int ok = 0;
    if (!OpenClipboard(NULL)) return 0;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const WCHAR *w = h ? (const WCHAR *)GlobalLock(h) : NULL;
    if (w) {
        int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
        char *b = n > 0 ? malloc((size_t)n) : NULL;
        if (b) {
            WideCharToMultiByte(CP_UTF8, 0, w, -1, b, n, NULL, NULL);
            free(paste_buf);
            paste_buf = b;
            ok = 1;
        }
        GlobalUnlock(h);
    }
    CloseClipboard();
    return ok;
}

int term_key(void)
{
    for (;;) {
        DWORD n = 0;
        if (!GetNumberOfConsoleInputEvents(hin, &n) || n == 0) {
            int w, h;
            term_size(&w, &h);
            if (w != last_w || h != last_h) { last_w = w; last_h = h; return K_RESIZE; }
            return K_NONE;
        }
        INPUT_RECORD r;
        DWORD got = 0;
        if (!ReadConsoleInputW(hin, &r, 1, &got) || got == 0) return K_NONE;
        if (r.EventType == WINDOW_BUFFER_SIZE_EVENT) { term_size(&last_w, &last_h); return K_RESIZE; }
        if (r.EventType != KEY_EVENT || !r.Event.KeyEvent.bKeyDown) continue;
        KEY_EVENT_RECORD *k = &r.Event.KeyEvent;
        int ctrl = (k->dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
        int alt = (k->dwControlKeyState & (LEFT_ALT_PRESSED)) != 0;
        int shift = (k->dwControlKeyState & SHIFT_PRESSED) != 0;
        WCHAR wc = k->uChar.UnicodeChar;
        /* Printable character first. When pasting, some terminals send a virtual key code
         * equal to the character itself: 'p' (0x70) arrived as VK_F1 and vanished from pasted text. */
        if (wc >= 0x20 && wc != 0x7F && !(ctrl && !alt)) {
            if (wc >= 0xD800 && wc <= 0xDBFF) { hi_surrogate = wc; continue; }
            if (wc >= 0xDC00 && wc <= 0xDFFF) {
                if (!hi_surrogate) continue;
                uint32_t cp = 0x10000 + (((uint32_t)hi_surrogate - 0xD800) << 10) + (wc - 0xDC00);
                hi_surrogate = 0;
                return (int)cp;
            }
            return (int)wc;
        }
        switch (k->wVirtualKeyCode) {
        case VK_RETURN: return K_ENTER;
        case VK_BACK: return ctrl ? K_CTRL_W : K_BACKSPACE;
        case VK_DELETE: return K_DELETE;
        case VK_LEFT: return K_LEFT;
        case VK_RIGHT: return K_RIGHT;
        case VK_UP: return K_UP;
        case VK_DOWN: return K_DOWN;
        case VK_HOME: return K_HOME;
        case VK_END: return K_END;
        case VK_PRIOR: return K_PGUP;
        case VK_NEXT: return K_PGDN;
        case VK_TAB: return shift ? K_SHIFT_TAB : K_TAB;
        case VK_ESCAPE: return K_ESC;
        case VK_F1: return K_F1;
        default: break;
        }
        if (shift && k->wVirtualKeyCode == VK_INSERT) { if (read_clipboard()) return K_PASTE; continue; }
        if (ctrl && !alt) {
            switch (k->wVirtualKeyCode) {
            case 'V': if (read_clipboard()) return K_PASTE; continue;
            case 'C': return K_CTRL_C;
            case 'Q': return K_CTRL_Q;
            case 'N': return K_CTRL_N;
            case 'P': return K_CTRL_P;
            case 'L': return K_CTRL_L;
            case 'U': return K_CTRL_U;
            case 'W': return K_CTRL_W;
            default: break;
            }
        }
        continue;
    }
}

void term_bell(void) { term_write("\a", 1); }

#else /* ------------------------------------------------------------ POSIX */
static struct termios old_tio;
static volatile sig_atomic_t resized = 0;
static void on_winch(int s) { (void)s; resized = 1; }

int term_init(void)
{
    if (!isatty(0) || tcgetattr(0, &old_tio) != 0) return -1;
    struct termios t = old_tio;
    t.c_iflag &= ~(unsigned)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    t.c_oflag &= ~(unsigned)(OPOST);
    t.c_cflag |= CS8;
    t.c_lflag &= ~(unsigned)(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSAFLUSH, &t);
    signal(SIGWINCH, on_winch);
    term_write(ENTER_SEQ, sizeof ENTER_SEQ - 1);
    return 0;
}

void term_restore(void)
{
    term_write(LEAVE_SEQ, sizeof LEAVE_SEQ - 1);
    tcsetattr(0, TCSAFLUSH, &old_tio);
}

void term_size(int *w, int *h)
{
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) { *w = ws.ws_col; *h = ws.ws_row; }
    else { *w = 80; *h = 24; }
}

void term_write(const char *s, size_t n)
{
    while (n > 0) {
        ssize_t r = write(1, s, n);
        if (r <= 0) return;
        s += r;
        n -= (size_t)r;
    }
}

static int rd_byte(int wait_ms)
{
    struct pollfd p = { 0, POLLIN, 0 };
    if (poll(&p, 1, wait_ms) <= 0) return -1;
    unsigned char c;
    return read(0, &c, 1) == 1 ? c : -1;
}

int term_key(void)
{
    if (resized) { resized = 0; return K_RESIZE; }
    int c = rd_byte(0);
    if (c < 0) return K_NONE;
    if (c == 27) {
        int c1 = rd_byte(15);
        if (c1 < 0) return K_ESC;
        if (c1 == '[' || c1 == 'O') {
            int c2 = rd_byte(15);
            switch (c2) {
            case 'A': return K_UP;
            case 'B': return K_DOWN;
            case 'C': return K_RIGHT;
            case 'D': return K_LEFT;
            case 'H': return K_HOME;
            case 'F': return K_END;
            case 'Z': return K_SHIFT_TAB;
            case 'P': return K_F1;
            default: break;
            }
            if (c2 >= '0' && c2 <= '9') {
                int num = c2 - '0', c3;
                while ((c3 = rd_byte(15)) >= '0' && c3 <= '9') num = num * 10 + (c3 - '0');
                if (c3 == '~') {
                    switch (num) {
                    case 1: case 7: return K_HOME;
                    case 4: case 8: return K_END;
                    case 3: return K_DELETE;
                    case 5: return K_PGUP;
                    case 6: return K_PGDN;
                    case 11: return K_F1;
                    default: break;
                    }
                }
            }
            return K_NONE;
        }
        return K_ESC;
    }
    switch (c) {
    case 13: case 10: return K_ENTER;
    case 127: case 8: return K_BACKSPACE;
    case 9: return K_TAB;
    case 3: return K_CTRL_C;
    case 17: return K_CTRL_Q;
    case 14: return K_CTRL_N;
    case 16: return K_CTRL_P;
    case 12: return K_CTRL_L;
    case 21: return K_CTRL_U;
    case 23: return K_CTRL_W;
    default: break;
    }
    if (c < 0x20) return K_NONE;
    if (c < 0x80) return c;
    int extra = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
    if (extra < 0) return K_NONE;
    uint32_t cp = (uint32_t)c & (0x3F >> extra);
    for (int i = 0; i < extra; i++) {
        int b = rd_byte(15);
        if (b < 0 || (b & 0xC0) != 0x80) return K_NONE;
        cp = (cp << 6) | (uint32_t)(b & 0x3F);
    }
    return (int)cp;
}

void term_bell(void) { term_write("\a", 1); }
const char *term_paste_text(void) { return ""; }   /* on Linux/macOS the terminal pastes as ordinary keys */
#endif

/* ------------------------------------------------------------ UTF-8 */
size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F)); return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int utf8_len(const char *s)
{
    int n = 0;
    for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

size_t utf8_offset(const char *s, int chars)
{
    size_t i = 0;
    while (s[i] && chars > 0) { i = utf8_next(s, i); chars--; }
    return i;
}

size_t utf8_prev(const char *s, size_t off)
{
    if (off == 0) return 0;
    off--;
    while (off > 0 && ((unsigned char)s[off] & 0xC0) == 0x80) off--;
    return off;
}

size_t utf8_next(const char *s, size_t off)
{
    if (!s[off]) return off;
    off++;
    while (s[off] && ((unsigned char)s[off] & 0xC0) == 0x80) off++;
    return off;
}
