/*
 * libtermchat: núcleo do TermChat (chat 1:1, P2P sobre Tor, ponta a ponta).
 *
 * A UI nunca fala com rede, Tor ou disco: ela chama esta API e reage a
 * eventos. Tudo roda numa única thread, dentro de tc_poll().
 */
#ifndef LIBTERMCHAT_H
#define LIBTERMCHAT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TC_VERSION        "0.1.0"
#define TC_MAX_TEXT       4096   /* bytes UTF-8 por mensagem */
#define TC_MAX_NICK       48
#define TC_ID_STRLEN      65     /* id de contato: 64 hex + NUL */
#define TC_MSGID_STRLEN   33     /* id de mensagem: 32 hex + NUL */
#define TC_TCID_STRLEN    128    /* "tc1:<onion>:<chave>" + NUL */
#define TC_MIN_PASSWORD   8

/* ------------------------------------------------------------ erros */
enum {
    TC_OK             = 0,
    TC_ERR            = -1,  /* erro genérico */
    TC_ERR_PASSWORD   = -2,  /* senha errada */
    TC_ERR_NOT_FOUND  = -3,
    TC_ERR_EXISTS     = -4,
    TC_ERR_TOR_MISSING= -5,  /* executável do tor não encontrado */
    TC_ERR_TOR        = -6,  /* tor falhou ao iniciar/controlar */
    TC_ERR_INVALID    = -7,  /* argumento inválido */
    TC_ERR_IO         = -8,  /* disco */
    TC_ERR_NO_VAULT   = -9,  /* perfil ainda não tem cofre */
    TC_ERR_STATE      = -10, /* operação não permitida no estado atual */
    TC_ERR_WEAK_PASS  = -11  /* senha curta demais */
};
const char *tc_strerror(int err);

/* ------------------------------------------------------------ eventos */
typedef enum {
    TC_EV_STATUS,           /* state = tc_net_status, progress = 0..100, text = detalhe */
    TC_EV_CONTACT_ONLINE,
    TC_EV_CONTACT_OFFLINE,
    TC_EV_CONTACT_REQUEST,  /* alguém pediu para adicionar; text = recado */
    TC_EV_CONTACT_UPDATED,  /* estado/apelido mudou (ex.: pedido aceito) */
    TC_EV_MESSAGE,          /* mensagem recebida */
    TC_EV_MESSAGE_STATE,    /* fila -> enviado -> entregue */
    TC_EV_LOG               /* texto informativo para a UI mostrar se quiser */
} tc_event_type;

typedef enum {
    TC_NET_OFFLINE = 0,
    TC_NET_STARTING,        /* iniciando o tor */
    TC_NET_BOOTSTRAP,       /* conectando à rede Tor (progress) */
    TC_NET_ONLINE,          /* onion publicado, pronto */
    TC_NET_ERROR
} tc_net_status;

typedef enum {
    TC_MSG_QUEUED    = 0,   /* na fila local */
    TC_MSG_SENT      = 1,   /* enviado, aguardando ACK */
    TC_MSG_DELIVERED = 2,   /* o outro lado confirmou */
    TC_MSG_RECEIVED  = 3    /* mensagem que eu recebi */
} tc_msg_state;

typedef struct {
    tc_event_type type;
    const char   *contact_id;   /* pode ser NULL */
    const char   *message_id;   /* pode ser NULL */
    const char   *text;         /* pode ser NULL */
    int64_t       timestamp;    /* segundos Unix */
    int           state;        /* tc_net_status ou tc_msg_state */
    int           progress;     /* bootstrap do Tor, 0..100 */
} tc_event;

typedef void (*tc_event_cb)(const tc_event *ev, void *user);

/* ------------------------------------------------------------ cofre e perfis */
typedef struct tc_ctx tc_ctx;

/* Pasta padrão do perfil: %APPDATA%\TermChat\<perfil> ou ~/.termchat/<perfil>. */
int  tc_default_data_dir(const char *profile, char *out, size_t outlen);
int  tc_vault_exists(const char *data_dir);
/* Perfis (cofres) que existem na pasta padrão deste usuário, em ordem alfabética. Retorna quantos. */
#define TC_PROFILE_MAX 33
int  tc_profiles_list(char names[][TC_PROFILE_MAX], int max);
int  tc_profile_name_valid(const char *name);
/* Cria o cofre (chave mestra embrulhada pela senha via Argon2id) e a identidade. */
int  tc_vault_create(const char *data_dir, const char *password);
/* Restaura um arquivo de /backup numa pasta de perfil vazia. */
int  tc_restore(const char *backup_file, const char *data_dir);

int  tc_open(tc_ctx **out, const char *data_dir, const char *password);
void tc_close(tc_ctx *ctx);
int  tc_change_password(tc_ctx *ctx, const char *old_pw, const char *new_pw);
/* Copia o cofre inteiro (ainda cifrado pela senha atual) para um arquivo. */
int  tc_backup(tc_ctx *ctx, const char *dest_file);

/* ------------------------------------------------------------ rede */
/* Caminho do tor (opcional). Sem isto: settings, $TERMCHAT_TOR, PATH, tools/. */
void tc_set_tor_path(tc_ctx *ctx, const char *path);
int  tc_start(tc_ctx *ctx, tc_event_cb cb, void *user);   /* sobe o tor e publica o onion */
int  tc_poll(tc_ctx *ctx, int timeout_ms);                 /* roda o laço de eventos */
int  tc_net_status_get(tc_ctx *ctx, int *progress);
const char *tc_my_id(tc_ctx *ctx);                         /* "tc1:..." ou NULL antes do onion existir */
const char *tc_my_contact_id(tc_ctx *ctx);                 /* hex da minha chave de identidade */
const char *tc_tor_help(void);                             /* como instalar o tor */

/* Verificação inicial (antes de abrir o cofre): acha o tor e testa a pasta de dados. */
typedef struct {
    int  tor_ok;            /* achou o executável do tor */
    char tor_path[1024];
    int  data_ok;           /* consegue criar/escrever na pasta de dados */
    int  vault_exists;      /* o perfil já tem cofre */
} tc_env_report;
int  tc_check_environment(const char *data_dir, const char *tor_hint, tc_env_report *out);

/* ------------------------------------------------------------ contatos */
typedef enum {
    TC_CONTACT_PENDING_OUT = 0,  /* eu pedi; aguardando o outro aceitar */
    TC_CONTACT_PENDING_IN  = 1,  /* o outro pediu; aguardando eu aceitar */
    TC_CONTACT_ACCEPTED    = 2,
    TC_CONTACT_BLOCKED     = 3   /* recusado; pedidos novos são ignorados */
} tc_contact_state;

typedef struct {
    char id[TC_ID_STRLEN];
    char nickname[TC_MAX_NICK + 1];
    char tc_id[TC_TCID_STRLEN];
    int  state;       /* tc_contact_state */
    int  online;
    int  ephemeral;   /* histórico não é salvo */
    int  unread;
    int  queued;      /* mensagens na fila */
} tc_contact;

int  tc_contact_add(tc_ctx *ctx, const char *tc_id, const char *nickname, const char *note);
int  tc_contact_accept(tc_ctx *ctx, const char *contact_id);
int  tc_contact_reject(tc_ctx *ctx, const char *contact_id);
int  tc_contact_remove(tc_ctx *ctx, const char *contact_id);
int  tc_contact_rename(tc_ctx *ctx, const char *contact_id, const char *nickname);
int  tc_contact_set_ephemeral(tc_ctx *ctx, const char *contact_id, int on);
/* Preenche até max contatos (sem os bloqueados). Retorna quantos. */
int  tc_contacts_list(tc_ctx *ctx, tc_contact *out, int max);
/* Procura por apelido (sem diferenciar maiúsculas) ou id/prefixo de id. */
int  tc_contact_find(tc_ctx *ctx, const char *nick_or_id, tc_contact *out);
/* Código de segurança para conferir por outro canal (ex.: "4821 0937 ..."). */
int  tc_safety_code(tc_ctx *ctx, const char *contact_id, char *out, size_t outlen);
void tc_mark_read(tc_ctx *ctx, const char *contact_id);

/* ------------------------------------------------------------ mensagens */
typedef struct {
    char    id[TC_MSGID_STRLEN];
    int     outgoing;
    int64_t timestamp;
    int     state;              /* tc_msg_state */
    char    text[TC_MAX_TEXT + 1];
} tc_message;

int  tc_send(tc_ctx *ctx, const char *contact_id, const char *text, char out_msg_id[TC_MSGID_STRLEN]);
/* As últimas `max` mensagens, da mais antiga para a mais nova. Retorna quantas. */
int  tc_history(tc_ctx *ctx, const char *contact_id, tc_message *out, int max);
int  tc_history_clear(tc_ctx *ctx, const char *contact_id);

/* Configurações simples (chave/valor) guardadas cifradas no cofre. */
int  tc_setting_get(tc_ctx *ctx, const char *key, char *out, size_t outlen);
int  tc_setting_set(tc_ctx *ctx, const char *key, const char *value);

#ifdef __cplusplus
}
#endif
#endif
