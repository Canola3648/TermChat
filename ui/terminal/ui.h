/* Terminal UI state (the official example of how to use the libtermchat API). */
#ifndef TC_UI_H
#define TC_UI_H
#include "libtermchat.h"
#include "term.h"
#include "theme.h"

/* i18n.c: English is the source language; _() returns the current language's text. */
enum { LANG_EN = 0, LANG_PT = 1 };
const char *tr(const char *en);
#define _(s) tr(s)
void ui_lang_set(int lang);
int  ui_lang_get(void);
int  ui_lang_parse(const char *s);   /* "en" | "pt" | -1 */
int  ui_lang_detect(void);

#define UI_MAX_CONTACTS 256
#define UI_MAX_HIST     300
#define UI_CONSOLE      200
#define UI_INPUT_HIST   50

enum { LV_INFO, LV_OK, LV_WARN, LV_ERR, LV_DIM };
enum { PR_NONE, PR_OLD_PW, PR_NEW_PW, PR_NEW_PW2, PR_CONFIRM_REMOVE };

typedef struct {
    tc_ctx    *ctx;
    theme_t    th;
    char       profile[64];
    char       data_dir[1024];
    char       themes_dir[1024];

    tc_contact contacts[UI_MAX_CONTACTS];
    int        ncontacts;

    char       cur[TC_ID_STRLEN];   /* conversa aberta ("" = console) */
    tc_message *hist;
    int        nhist;
    int        scroll;              /* lines scrolled up */

    struct { int lv; char text[300]; } console[UI_CONSOLE];
    int        ncon;

    char       input[TC_MAX_TEXT + 1];
    size_t     cursor;
    char       ihist[UI_INPUT_HIST][512];
    int        nihist, ihist_pos;

    char       status[300];
    int        status_lv;

    int        net, progress;
    char       net_text[200];

    int        prompt;              /* PR_* */
    char       prompt_buf[3][256];
    char       pending_id[TC_ID_STRLEN];

    int        running, dirty;

    /* event counters (used by the script mode) */
    int        ev_requests, ev_messages, ev_accepted, ev_delivered;
    char       auto_pw[256];        /* password from the script */
} ui_t;

/* view.c */
void ui_render(ui_t *ui);
void ui_log(ui_t *ui, int lv, const char *fmt, ...);
void ui_status(ui_t *ui, int lv, const char *fmt, ...);

/* commands.c */
void ui_reload_contacts(ui_t *ui);
void ui_reload_history(ui_t *ui);
void ui_open_chat(ui_t *ui, const char *contact_id);
void ui_submit(ui_t *ui, const char *line);
void ui_help(ui_t *ui);
const char *ui_nick(ui_t *ui, const char *contact_id);
#endif
