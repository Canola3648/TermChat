/*
 * libtermchat: the TermChat core (1:1 chat, peer to peer over Tor, end-to-end encrypted).
 *
 * The UI never touches the network, Tor or the disk: it calls this API and reacts to
 * events. Everything runs on a single thread, inside tc_poll().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef LIBTERMCHAT_H
#define LIBTERMCHAT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TC_VERSION        "0.1.0"
#define TC_MAX_TEXT       4096   /* UTF-8 bytes per message */
#define TC_MAX_NICK       48
#define TC_ID_STRLEN      65     /* contact id: 64 hex + NUL */
#define TC_MSGID_STRLEN   33     /* message id: 32 hex + NUL */
#define TC_TCID_STRLEN    128    /* "tc1:<onion>:<key>" + NUL */
#define TC_MIN_PASSWORD   8

/* ------------------------------------------------------------ errors */
enum {
    TC_OK             = 0,
    TC_ERR            = -1,  /* generic error */
    TC_ERR_PASSWORD   = -2,  /* wrong password */
    TC_ERR_NOT_FOUND  = -3,
    TC_ERR_EXISTS     = -4,
    TC_ERR_TOR_MISSING= -5,  /* tor executable not found */
    TC_ERR_TOR        = -6,  /* tor failed to start / be controlled */
    TC_ERR_INVALID    = -7,  /* invalid argument */
    TC_ERR_IO         = -8,  /* disk */
    TC_ERR_NO_VAULT   = -9,  /* the profile has no vault yet */
    TC_ERR_STATE      = -10, /* operation not allowed in the current state */
    TC_ERR_WEAK_PASS  = -11  /* password too short */
};
const char *tc_strerror(int err);   /* English text; UIs may translate by code */

/* ------------------------------------------------------------ events */
typedef enum {
    TC_EV_STATUS,           /* state = tc_net_status, progress = 0..100, text = detail */
    TC_EV_CONTACT_ONLINE,
    TC_EV_CONTACT_OFFLINE,
    TC_EV_CONTACT_REQUEST,  /* someone asked to add you; text = their note */
    TC_EV_CONTACT_UPDATED,  /* state/nickname changed (e.g. request accepted) */
    TC_EV_MESSAGE,          /* message received */
    TC_EV_MESSAGE_STATE,    /* queued -> sent -> delivered */
    TC_EV_LOG               /* informational text the UI may show */
} tc_event_type;

typedef enum {
    TC_NET_OFFLINE = 0,
    TC_NET_STARTING,        /* starting tor */
    TC_NET_BOOTSTRAP,       /* connecting to the Tor network (progress) */
    TC_NET_ONLINE,          /* onion published, ready */
    TC_NET_ERROR
} tc_net_status;

typedef enum {
    TC_MSG_QUEUED    = 0,   /* in the local queue */
    TC_MSG_SENT      = 1,   /* sent, waiting for the ACK */
    TC_MSG_DELIVERED = 2,   /* the other side confirmed */
    TC_MSG_RECEIVED  = 3    /* a message I received */
} tc_msg_state;

typedef struct {
    tc_event_type type;
    const char   *contact_id;   /* may be NULL */
    const char   *message_id;   /* may be NULL */
    const char   *text;         /* may be NULL */
    int64_t       timestamp;    /* Unix seconds */
    int           state;        /* tc_net_status or tc_msg_state */
    int           progress;     /* Tor bootstrap, 0..100 */
} tc_event;

typedef void (*tc_event_cb)(const tc_event *ev, void *user);

/* ------------------------------------------------------------ vault and profiles */
typedef struct tc_ctx tc_ctx;

/* Default profile folder: %APPDATA%\TermChat\<profile> or ~/.termchat/<profile>. */
int  tc_default_data_dir(const char *profile, char *out, size_t outlen);
int  tc_vault_exists(const char *data_dir);
/* Profiles (vaults) in this user's default folder, sorted by name. Returns how many. */
#define TC_PROFILE_MAX 33
int  tc_profiles_list(char names[][TC_PROFILE_MAX], int max);
int  tc_profile_name_valid(const char *name);
/* Creates the vault (master key wrapped by the password through Argon2id) and the identity. */
int  tc_vault_create(const char *data_dir, const char *password);
/* Restores a /backup file into an empty profile folder. */
int  tc_restore(const char *backup_file, const char *data_dir);

int  tc_open(tc_ctx **out, const char *data_dir, const char *password);
void tc_close(tc_ctx *ctx);
int  tc_change_password(tc_ctx *ctx, const char *old_pw, const char *new_pw);
/* Copies the whole vault (still encrypted with the current password) to a file. */
int  tc_backup(tc_ctx *ctx, const char *dest_file);

/* ------------------------------------------------------------ network */
/* Path to tor (optional). Without it: settings, $TERMCHAT_TOR, PATH, tools/. */
void tc_set_tor_path(tc_ctx *ctx, const char *path);
int  tc_start(tc_ctx *ctx, tc_event_cb cb, void *user);   /* starts tor and publishes the onion */
int  tc_poll(tc_ctx *ctx, int timeout_ms);                 /* runs the event loop */
int  tc_net_status_get(tc_ctx *ctx, int *progress);
const char *tc_my_id(tc_ctx *ctx);                         /* "tc1:..." or NULL before the onion exists */
const char *tc_my_contact_id(tc_ctx *ctx);                 /* hex of my identity key */
const char *tc_tor_help(void);                             /* how to install tor (English) */

/* Startup check (before opening the vault): finds tor and tests the data folder. */
typedef struct {
    int  tor_ok;            /* found the tor executable */
    char tor_path[1024];
    int  data_ok;           /* can create/write the data folder */
    int  vault_exists;      /* the profile already has a vault */
} tc_env_report;
int  tc_check_environment(const char *data_dir, const char *tor_hint, tc_env_report *out);

/* ------------------------------------------------------------ contacts */
typedef enum {
    TC_CONTACT_PENDING_OUT = 0,  /* I asked; waiting for them to accept */
    TC_CONTACT_PENDING_IN  = 1,  /* they asked; waiting for me to accept */
    TC_CONTACT_ACCEPTED    = 2,
    TC_CONTACT_BLOCKED     = 3   /* rejected; new requests are ignored */
} tc_contact_state;

typedef struct {
    char id[TC_ID_STRLEN];
    char nickname[TC_MAX_NICK + 1];
    char tc_id[TC_TCID_STRLEN];
    int  state;       /* tc_contact_state */
    int  online;
    int  ephemeral;   /* history is not kept */
    int  unread;
    int  queued;      /* messages in the queue */
} tc_contact;

int  tc_contact_add(tc_ctx *ctx, const char *tc_id, const char *nickname, const char *note);
int  tc_contact_accept(tc_ctx *ctx, const char *contact_id);
int  tc_contact_reject(tc_ctx *ctx, const char *contact_id);
int  tc_contact_remove(tc_ctx *ctx, const char *contact_id);
int  tc_contact_rename(tc_ctx *ctx, const char *contact_id, const char *nickname);
int  tc_contact_set_ephemeral(tc_ctx *ctx, const char *contact_id, int on);
/* Fills up to max contacts (blocked ones excluded). Returns how many. */
int  tc_contacts_list(tc_ctx *ctx, tc_contact *out, int max);
/* Finds by nickname (case-insensitive) or by id / id prefix. */
int  tc_contact_find(tc_ctx *ctx, const char *nick_or_id, tc_contact *out);
/* Safety code to compare over another channel (e.g. "48213 09377 ..."). */
int  tc_safety_code(tc_ctx *ctx, const char *contact_id, char *out, size_t outlen);
void tc_mark_read(tc_ctx *ctx, const char *contact_id);

/* ------------------------------------------------------------ messages */
typedef struct {
    char    id[TC_MSGID_STRLEN];
    int     outgoing;
    int64_t timestamp;
    int     state;              /* tc_msg_state */
    char    text[TC_MAX_TEXT + 1];
} tc_message;

int  tc_send(tc_ctx *ctx, const char *contact_id, const char *text, char out_msg_id[TC_MSGID_STRLEN]);
/* The last `max` messages, oldest first. Returns how many. */
int  tc_history(tc_ctx *ctx, const char *contact_id, tc_message *out, int max);
int  tc_history_clear(tc_ctx *ctx, const char *contact_id);

/* Simple key/value settings, stored encrypted in the vault. */
int  tc_setting_get(tc_ctx *ctx, const char *key, char *out, size_t outlen);
int  tc_setting_set(tc_ctx *ctx, const char *key, const char *value);

#ifdef __cplusplus
}
#endif
#endif
