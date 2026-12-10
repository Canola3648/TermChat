/* TermChat: UI de terminal retrô.
 *
 *   termchat [--perfil nome] [--dados pasta] [--tema nome] [--tor caminho] [--restaurar arquivo]
 */
#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <time.h>
#  include <unistd.h>
#endif

static ui_t *G;

static void usage(void)
{
    printf("TermChat %s - chat 1:1 cifrado de ponta a ponta, via Tor, sem servidor.\n\n"
           "Uso: termchat [opções]\n"
           "  --perfil <nome>       usa outro perfil (outra identidade e outro cofre). Padrão: padrao\n"
           "  --dados <pasta>       pasta de dados explícita (ignora --perfil)\n"
           "  --tema <nome>         fosforo-verde, ambar, dos-azul ou um themes/<nome>.ini seu\n"
           "  --tor <caminho>       caminho do executável do tor\n"
           "  --restaurar <arquivo> restaura um /backup num perfil vazio\n"
           "  --ajuda, --versao\n", TC_VERSION);
}

static void exe_dir(char *out, size_t n)
{
#ifdef _WIN32
    DWORD l = GetModuleFileNameA(NULL, out, (DWORD)n);
    if (l == 0 || l >= n) { snprintf(out, n, "."); return; }
#else
    ssize_t l = readlink("/proc/self/exe", out, n - 1);
    if (l <= 0) { snprintf(out, n, "."); return; }
    out[l] = 0;
#endif
    char *a = strrchr(out, '/'), *b = strrchr(out, '\\');
    char *s = a > b ? a : b;
    if (s) *s = 0;
}

/* ------------------------------------------------------------ tela de entrada */
static int header_width(const theme_t *T)
{
    int w = 0;
    for (int i = 0; i < T->nheader; i++) if (utf8_len(T->header[i]) > w) w = utf8_len(T->header[i]);
    return w;
}

static void login_draw(ui_t *ui, const char **msg, int nmsg, const char *label, const char *input, int masked,
                       const char *err)
{
    theme_t *T = &ui->th;
    int W, H;
    term_size(&W, &H);
    char buf[8192];
    size_t o = 0;
#define P(...) do { int _n = snprintf(buf + o, sizeof buf - o, __VA_ARGS__); if (_n > 0) o += (size_t)_n; if (o >= sizeof buf) o = sizeof buf - 1; } while (0)
    P("\x1b[?25l\x1b[48;2;%u;%u;%um\x1b[2J", T->bg.r, T->bg.g, T->bg.b);
    int top = H / 2 - (T->nheader + nmsg + 6) / 2;
    if (top < 0) top = 0;
    int row = top;
    P("\x1b[38;2;%u;%u;%um", T->hi.r, T->hi.g, T->hi.b);
    for (int i = 0; i < T->nheader; i++) {
        int col = (W - header_width(T)) / 2;
        if (col < 0) col = 0;
        P("\x1b[%d;%dH%s", ++row, col + 1, T->header[i]);
    }
    row++;
    P("\x1b[38;2;%u;%u;%um", T->fg.r, T->fg.g, T->fg.b);
    for (int i = 0; i < nmsg; i++) {
        int col = (W - utf8_len(msg[i])) / 2;
        P("\x1b[%d;%dH%s", ++row, (col < 0 ? 0 : col) + 1, msg[i]);
    }
    row += 2;
    int col = (W - 44) / 2;
    if (col < 0) col = 0;
    P("\x1b[%d;%dH\x1b[38;2;%u;%u;%um%s", row, col + 1, T->hi.r, T->hi.g, T->hi.b, label);
    P("\x1b[38;2;%u;%u;%um", T->fg.r, T->fg.g, T->fg.b);
    int n = utf8_len(input);
    if (masked) for (int i = 0; i < n && i < 40; i++) P("*");
    else P("%s", input);
    if (err && *err) {
        int ec = (W - utf8_len(err)) / 2;
        P("\x1b[%d;%dH\x1b[38;2;%u;%u;%um%s", row + 2, (ec < 0 ? 0 : ec) + 1, T->err.r, T->err.g, T->err.b, err);
    }
    P("\x1b[%d;%dH", row, col + 1 + utf8_len(label) + (n < 40 ? n : 40));
    P("\x1b[?25h");
    term_write(buf, o);
#undef P
}

/* Lê uma linha com a tela de entrada. Retorna 0 ok, -1 cancelado. */
static int login_read(ui_t *ui, const char **msg, int nmsg, const char *label, char *out, size_t outlen,
                      int masked, const char *err)
{
    size_t len = 0;
    out[0] = 0;
    login_draw(ui, msg, nmsg, label, out, masked, err);
    for (;;) {
        int k = term_key();
        if (k == K_NONE) {
#ifdef _WIN32
            Sleep(20);
#else
            usleep(20000);
#endif
            continue;
        }
        if (k == K_ENTER) return 0;
        if (k == K_ESC) return -1;
        if (k == K_CTRL_C || k == K_CTRL_Q) return -2;
        if (k == K_BACKSPACE && len) { len = utf8_prev(out, len); out[len] = 0; }
        else if (k == K_CTRL_U) { len = 0; out[0] = 0; }
        else if (k == K_PASTE) {
            const char *p = term_paste_text();
            for (; *p && *p != 13 && *p != 10 && len + 1 < outlen; p++) out[len++] = *p;
            out[len] = 0;
        }
        else if (k >= 0x20 && k < 0x110000) {
            char e[4];
            size_t n = utf8_encode((uint32_t)k, e);
            if (len + n < outlen) { memcpy(out + len, e, n); len += n; out[len] = 0; }
        }
        login_draw(ui, msg, nmsg, label, out, masked, err);
    }
}

static void wipe(char *s, size_t n) { volatile char *v = s; while (n--) *v++ = 0; }

/* Abre (ou cria) o cofre de ui->data_dir. 0 = aberto, 1 = voltar para a lista, -1 = sair. */
static int do_login(ui_t *ui)
{
    char pw[256], pw2[256];
    const char *err = "";
    int r;
    if (!tc_vault_exists(ui->data_dir)) {
        char title[160];
        snprintf(title, sizeof title, "Novo cofre: %s", ui->profile);
        const char *msg[] = {
            title,
            "A senha protege a sua identidade, os contatos e as conversas neste PC.",
            "Não existe recuperação: se esquecer a senha, os dados ficam ilegíveis.",
            "Use /backup depois para guardar uma cópia (que continua cifrada).",
            "(Esc volta)",
        };
        if (ui->auto_pw[0]) { snprintf(pw, sizeof pw, "%s", ui->auto_pw); snprintf(pw2, sizeof pw2, "%s", ui->auto_pw); }
        else
        for (;;) {
            if ((r = login_read(ui, msg, 5, "crie uma senha: ", pw, sizeof pw, 1, err))) return r == -1 ? 1 : -1;
            if (strlen(pw) < TC_MIN_PASSWORD) { err = "Mínimo de 8 caracteres. Uma frase longa é melhor ainda."; continue; }
            if ((r = login_read(ui, msg, 5, "repita a senha:  ", pw2, sizeof pw2, 1, ""))) { wipe(pw, sizeof pw); return r == -1 ? 1 : -1; }
            if (strcmp(pw, pw2) != 0) { err = "As duas senhas não batem. Tente de novo."; continue; }
            break;
        }
        const char *wait[] = { "Criando o cofre e a sua identidade..." };
        login_draw(ui, wait, 1, "", "", 0, "");
        int rc = tc_vault_create(ui->data_dir, pw);
        if (rc != TC_OK) {
            wipe(pw, sizeof pw); wipe(pw2, sizeof pw2);
            term_restore();
            fprintf(stderr, "Não consegui criar o cofre em %s: %s\n", ui->data_dir, tc_strerror(rc));
            exit(1);
        }
        int orc = tc_open(&ui->ctx, ui->data_dir, pw);
        wipe(pw, sizeof pw); wipe(pw2, sizeof pw2);
        return orc == TC_OK ? 0 : -1;
    }
    char who[200];
    snprintf(who, sizeof who, "Cofre: %s", ui->profile);
    const char *msg[] = { who, "(Esc volta)" };
    for (int tries = 0; tries < 5; tries++) {
        if (ui->auto_pw[0] && tries == 0) snprintf(pw, sizeof pw, "%s", ui->auto_pw);
        else
        if ((r = login_read(ui, msg, 2, "senha: ", pw, sizeof pw, 1, err))) return r == -1 ? 1 : -1;
        const char *wait[] = { "Abrindo o cofre..." };
        login_draw(ui, wait, 1, "", "", 0, "");
        int rc = tc_open(&ui->ctx, ui->data_dir, pw);
        wipe(pw, sizeof pw);
        if (rc == TC_OK) return 0;
        err = rc == TC_ERR_PASSWORD ? "Senha incorreta." : tc_strerror(rc);
    }
    return -1;
}

static void set_profile(ui_t *ui, const char *name)
{
    snprintf(ui->profile, sizeof ui->profile, "%s", name);
    tc_default_data_dir(name, ui->data_dir, sizeof ui->data_dir);
}

/* ------------------------------------------------------------ escolha do cofre */
static void pick_draw(ui_t *ui, char names[][TC_PROFILE_MAX], int n, int sel, const char *typed, const char *err)
{
    theme_t *T = &ui->th;
    int W, H;
    term_size(&W, &H);
    char buf[16384];
    size_t o = 0;
#define P(...) do { int _n = snprintf(buf + o, sizeof buf - o, __VA_ARGS__); if (_n > 0) o += (size_t)_n; if (o >= sizeof buf) o = sizeof buf - 1; } while (0)
#define C(c) P("\x1b[38;2;%u;%u;%um", (c).r, (c).g, (c).b)
#define BG(c) P("\x1b[48;2;%u;%u;%um", (c).r, (c).g, (c).b)
    P("\x1b[?25l");
    BG(T->bg);
    P("\x1b[2J");
    int items = n + 1;
    int top = H / 2 - (T->nheader + items + 8) / 2;
    if (top < 0) top = 0;
    int row = top;
    C(T->hi);
    for (int i = 0; i < T->nheader; i++) {
        int col = (W - header_width(T)) / 2;
        P("\x1b[%d;%dH%s", ++row, (col < 0 ? 0 : col) + 1, T->header[i]);
    }
    row += 2;
    int col = (W - 40) / 2;
    if (col < 1) col = 1;
    C(T->fg);
    P("\x1b[%d;%dHEscolha o cofre:", row++, col);
    row++;
    int maxshow = H - row - 6;
    if (maxshow < 3) maxshow = 3;
    int first = sel >= maxshow ? sel - maxshow + 1 : 0;
    for (int i = first; i < items && i < first + maxshow; i++) {
        P("\x1b[%d;%dH", row++, col);
        if (i == sel) { BG(T->sel); C(T->hi); P(" > "); }
        else { C(T->fg); P("   "); }
        if (i < n) P("%-34s", names[i]);
        else { if (i != sel) C(T->dim); P("%-34s", "+ criar novo cofre"); }
        BG(T->bg);
    }
    row++;
    C(T->dim);
    P("\x1b[%d;%dH↑/↓ escolhe, Enter abre, ou digite o nome. Esc sai.", row++, col);
    if (err && *err) { C(T->err); P("\x1b[%d;%dH%s", row, col, err); }
    row++;
    C(T->hi);
    P("\x1b[%d;%dHnome: ", row, col);
    C(T->fg);
    P("%s\x1b[?25h", typed);
    term_write(buf, o);
#undef P
#undef C
#undef BG
}

/* 0 = escolheu (ui->profile/data_dir prontos), -1 = sair. */
static int pick_profile(ui_t *ui)
{
    char names[64][TC_PROFILE_MAX];
    int n = tc_profiles_list(names, 64);
    int sel = 0;
    char typed[TC_PROFILE_MAX] = "";
    const char *err = "";
    int creating = (n == 0);
    for (;;) {
        if (creating) {
            char nm[64];
            const char *msg[] = {
                n == 0 ? "Nenhum cofre neste PC ainda. Vamos criar o primeiro." : "Criar um cofre novo.",
                "Dê um nome a ele (letras, números, - e _). Ex.: pessoal, trabalho.",
                n == 0 ? "" : "(Esc volta para a lista)",
            };
            int r = login_read(ui, msg, 3, "nome do cofre: ", nm, sizeof nm, 0, err);
            if (r == -2 || (r == -1 && n == 0)) return -1;
            if (r == -1) { creating = 0; err = ""; continue; }
            if (!tc_profile_name_valid(nm)) { err = "Nome inválido: use só letras, números, - e _ (até 32)."; continue; }
            char dir[1024];
            tc_default_data_dir(nm, dir, sizeof dir);
            if (tc_vault_exists(dir)) { err = "Já existe um cofre com esse nome."; continue; }
            set_profile(ui, nm);
            return 0;
        }
        pick_draw(ui, names, n, sel, typed, err);
        int k;
        while ((k = term_key()) == K_NONE) {
#ifdef _WIN32
            Sleep(20);
#else
            usleep(20000);
#endif
        }
        err = "";
        if (k == K_UP) { sel = (sel + n) % (n + 1); typed[0] = 0; }
        else if (k == K_DOWN || k == K_TAB) { sel = (sel + 1) % (n + 1); typed[0] = 0; }
        else if (k == K_ESC) { if (typed[0]) typed[0] = 0; else return -1; }
        else if (k == K_CTRL_C || k == K_CTRL_Q) return -1;
        else if (k == K_BACKSPACE) { size_t l = strlen(typed); if (l) typed[l - 1] = 0; }
        else if (k == K_ENTER) {
            if (typed[0]) {
                int hit = -1;
                for (int i = 0; i < n; i++) if (!strcmp(names[i], typed)) hit = i;
                if (hit < 0) { err = "Nenhum cofre com esse nome. Para criar, escolha \"+ criar novo cofre\"."; continue; }
                sel = hit;
            }
            if (sel == n) { creating = 1; err = ""; continue; }
            set_profile(ui, names[sel]);
            return 0;
        } else if (k > 0x20 && k < 0x80 && strlen(typed) + 1 < sizeof typed) {
            size_t l = strlen(typed);
            typed[l] = (char)k;
            typed[l + 1] = 0;
            /* pula a seleção para o primeiro nome que começa com o que foi digitado */
            for (int i = 0; i < n; i++) if (!strncmp(names[i], typed, l + 1)) { sel = i; break; }
        }
    }
}

/* ------------------------------------------------------------ verificação inicial */
typedef struct { int lv; char text[1200]; } chk_item;
enum { CHK_OK, CHK_INFO, CHK_WARN, CHK_FAIL };

static int file_ok(const char *dir, const char *name)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}

/* Retorna o pior nível encontrado. */
static int basecheck(ui_t *ui, const char *tor_hint, chk_item *it, int *n)
{
    tc_env_report r;
    int worst = CHK_OK;
    *n = 0;
#define ADD(lv_, ...) do { it[*n].lv = (lv_); snprintf(it[*n].text, sizeof it[0].text, __VA_ARGS__); \
                           if ((lv_) > worst) { worst = (lv_); } (*n)++; } while (0)
    tc_check_environment(ui->data_dir, tor_hint, &r);
    if (r.tor_ok) ADD(CHK_OK, "Tor encontrado: %s", r.tor_path);
    else {
        ADD(CHK_WARN, "Tor NÃO encontrado. Sem ele o TermChat não conecta (só abre o histórico e a fila).");
        ADD(CHK_INFO, "%s", tc_tor_help());
#ifdef _WIN32
        ADD(CHK_INFO, "Na pasta do TermChat ele fica em tools\\tor\\tor\\tor.exe.");
#endif
    }
    int themes = file_ok(ui->themes_dir, "fosforo-verde.ini") + file_ok(ui->themes_dir, "ambar.ini") +
                 file_ok(ui->themes_dir, "dos-azul.ini");
    if (themes == 3) ADD(CHK_OK, "Temas encontrados em %s", ui->themes_dir);
    else ADD(CHK_WARN, "Pasta de temas incompleta (%s). Usando os temas embutidos.", ui->themes_dir);
    if (r.data_ok) ADD(CHK_OK, "Pasta de dados ok: %s", ui->data_dir);
    else ADD(CHK_FAIL, "Não consigo gravar em %s. Verifique permissões ou use --dados <pasta>.", ui->data_dir);
    if (!ui->profile[0]) {
        char nm[64][TC_PROFILE_MAX];
        int np = tc_profiles_list(nm, 64);
        if (np) ADD(CHK_INFO, "%d cofre(s) neste PC: escolha na próxima tela.", np);
        else ADD(CHK_INFO, "Nenhum cofre neste PC ainda: crie um na próxima tela.");
    } else {
        ADD(CHK_INFO, r.vault_exists ? "Cofre '%s' encontrado." : "Cofre '%s' novo: será criado agora.", ui->profile);
    }
#undef ADD
    return worst;
}

static void check_draw(ui_t *ui, chk_item *it, int n, int worst)
{
    theme_t *T = &ui->th;
    int W, H;
    term_size(&W, &H);
    char buf[16384];
    size_t o = 0;
#define P(...) do { int _n = snprintf(buf + o, sizeof buf - o, __VA_ARGS__); if (_n > 0) o += (size_t)_n; if (o >= sizeof buf) o = sizeof buf - 1; } while (0)
#define C(c) P("\x1b[38;2;%u;%u;%um", (c).r, (c).g, (c).b)
    P("\x1b[?25l\x1b[48;2;%u;%u;%um\x1b[2J", T->bg.r, T->bg.g, T->bg.b);
    int row = 2, col = 3;
    C(T->hi);
    P("\x1b[%d;%dHVERIFICAÇÃO INICIAL DO TERMCHAT %s", row, col, TC_VERSION);
    row += 2;
    for (int i = 0; i < n && row < H - 3; i++) {
        const char *mark = it[i].lv == CHK_OK ? "[ OK ]" : it[i].lv == CHK_WARN ? "[AVISO]" : it[i].lv == CHK_FAIL ? "[FALHA]" : "       ";
        rgb c = it[i].lv == CHK_OK ? T->hi : it[i].lv == CHK_WARN ? T->warn : it[i].lv == CHK_FAIL ? T->err : T->dim;
        C(c);
        P("\x1b[%d;%dH%-7s ", row, col, mark);
        C(it[i].lv == CHK_INFO ? T->dim : T->fg);
        /* quebra simples na largura da tela */
        const char *s = it[i].text;
        int width = W - col - 10;
        if (width < 20) width = 20;
        int first = 1;
        while (*s && row < H - 3) {
            size_t take = utf8_offset(s, width);
            if (s[take]) { size_t sp = take; while (sp > 0 && s[sp] != ' ') sp--; if (sp > 0) take = sp; }
            if (!first) P("\x1b[%d;%dH", row, col + 8);
            P("%.*s", (int)take, s);
            s += take;
            while (*s == ' ') s++;
            row++;
            first = 0;
        }
    }
    row++;
    C(worst == CHK_FAIL ? T->err : T->warn);
    if (worst == CHK_FAIL) P("\x1b[%d;%dHNão dá para continuar. Tecle qualquer tecla para sair.", row, col);
    else P("\x1b[%d;%dHEnter continua mesmo assim, Esc sai.", row, col);
    P("\x1b[?25h");
    term_write(buf, o);
#undef C
#undef P
}

/* 0 = seguir, -1 = sair */
static int basecheck_screen(ui_t *ui, const char *tor_hint)
{
    chk_item it[12];
    int n;
    int worst = basecheck(ui, tor_hint, it, &n);
    if (worst <= CHK_INFO) return 0;
    check_draw(ui, it, n, worst);
    for (;;) {
        int k = term_key();
        if (k == K_NONE) {
#ifdef _WIN32
            Sleep(30);
#else
            usleep(30000);
#endif
            continue;
        }
        if (k == K_RESIZE) { check_draw(ui, it, n, worst); continue; }
        if (worst == CHK_FAIL) return -1;
        if (k == K_ENTER) return 0;
        if (k == K_ESC || k == K_CTRL_C || k == K_CTRL_Q) return -1;
    }
}

static int basecheck_print(ui_t *ui, const char *tor_hint)
{
    chk_item it[12];
    int n;
    int worst = basecheck(ui, tor_hint, it, &n);
    printf("Verificação inicial do TermChat %s\n\n", TC_VERSION);
    for (int i = 0; i < n; i++) {
        const char *mark = it[i].lv == CHK_OK ? "[ OK ] " : it[i].lv == CHK_WARN ? "[AVISO]" : it[i].lv == CHK_FAIL ? "[FALHA]" : "       ";
        printf("%s %s\n", mark, it[i].text);
    }
    printf("\n%s\n", worst <= CHK_INFO ? "Tudo certo." : worst == CHK_WARN ? "Funciona com limitações (veja os avisos)." : "Falta algo essencial.");
    return worst >= CHK_WARN ? 1 : 0;
}

/* ------------------------------------------------------------ eventos do núcleo */
static void on_event(const tc_event *ev, void *user)
{
    ui_t *ui = user;
    const char *nick = ev->contact_id ? ui_nick(ui, ev->contact_id) : "";
    switch (ev->type) {
    case TC_EV_STATUS:
        ui->net = ev->state;
        ui->progress = ev->progress;
        snprintf(ui->net_text, sizeof ui->net_text, "%s", ev->text ? ev->text : "");
        if (ev->state == TC_NET_ONLINE) {
            ui_log(ui, LV_OK, "Online pela rede Tor. Seu endereço está publicado; use /id para ver o seu ID.");
            ui_status(ui, LV_OK, "Online.");
        } else if (ev->state == TC_NET_ERROR) {
            ui_log(ui, LV_ERR, "Tor: %s", ev->text ? ev->text : "erro");
            ui_status(ui, LV_ERR, "Sem rede: %s", ev->text ? ev->text : "erro");
        } else if (ev->state == TC_NET_STARTING) {
            ui_log(ui, LV_DIM, "Iniciando o tor: %s", ev->text ? ev->text : "");
        } else if (ev->state == TC_NET_BOOTSTRAP) {
            ui_status(ui, LV_DIM, "Conectando à rede Tor... %d%% %s", ev->progress, ev->text ? ev->text : "");
        }
        break;
    case TC_EV_CONTACT_ONLINE:
        ui_reload_contacts(ui);
        ui_status(ui, LV_OK, "%s está online.", ui_nick(ui, ev->contact_id));
        break;
    case TC_EV_CONTACT_OFFLINE:
        ui_reload_contacts(ui);
        ui_status(ui, LV_DIM, "%s saiu.", nick);
        break;
    case TC_EV_CONTACT_REQUEST:
        ui->ev_requests++;
        ui_reload_contacts(ui);
        nick = ui_nick(ui, ev->contact_id);
        ui_log(ui, LV_WARN, "Pedido de contato de '%s'%s%s%s", nick, ev->text && *ev->text ? ": \"" : ".",
               ev->text && *ev->text ? ev->text : "", ev->text && *ev->text ? "\"" : "");
        ui_log(ui, LV_WARN, "  /aceitar %s  ou  /recusar %s", nick, nick);
        ui_status(ui, LV_WARN, "Pedido de contato de '%s'. /aceitar %s ou /recusar %s", nick, nick, nick);
        term_bell();
        break;
    case TC_EV_CONTACT_UPDATED:
        if (ev->state == TC_CONTACT_ACCEPTED) ui->ev_accepted++;
        ui_reload_contacts(ui);
        if (ev->state == TC_CONTACT_ACCEPTED && ev->text && !strcmp(ev->text, "aceito"))
            ui_status(ui, LV_OK, "'%s' agora é seu contato.", ui_nick(ui, ev->contact_id));
        break;
    case TC_EV_MESSAGE:
        ui->ev_messages++;
        if (!strcmp(ui->cur, ev->contact_id)) {
            tc_mark_read(ui->ctx, ev->contact_id);
            ui_reload_history(ui);
        } else {
            ui_status(ui, LV_WARN, "Nova mensagem de %s (Tab ou /chat %s).", nick, nick);
            term_bell();
        }
        ui_reload_contacts(ui);
        break;
    case TC_EV_MESSAGE_STATE:
        if (ev->state == TC_MSG_DELIVERED) ui->ev_delivered++;
        if (!strcmp(ui->cur, ev->contact_id)) ui_reload_history(ui);
        ui_reload_contacts(ui);
        break;
    case TC_EV_LOG:
        ui_log(ui, LV_DIM, "%s", ev->text ? ev->text : "");
        break;
    }
}

/* ------------------------------------------------------------ teclado */
static void cycle_chat(ui_t *ui, int dir)
{
    if (!ui->ncontacts) return;
    int idx = -1;
    for (int i = 0; i < ui->ncontacts; i++) if (!strcmp(ui->contacts[i].id, ui->cur)) idx = i;
    idx = idx < 0 ? (dir > 0 ? 0 : ui->ncontacts - 1) : (idx + dir + ui->ncontacts) % ui->ncontacts;
    ui_open_chat(ui, ui->contacts[idx].id);
    ui_status(ui, LV_INFO, "");
}

static void on_key(ui_t *ui, int k)
{
    int W, H;
    term_size(&W, &H);
    size_t len = strlen(ui->input);
    ui->dirty = 1;
    switch (k) {
    case K_ENTER: {
        char line[TC_MAX_TEXT + 1];
        memcpy(line, ui->input, len + 1);
        ui->input[0] = 0;
        ui->cursor = 0;
        ui_submit(ui, line);
        wipe(line, sizeof line);
        break;
    }
    case K_BACKSPACE:
        if (ui->cursor) {
            size_t p = utf8_prev(ui->input, ui->cursor);
            memmove(ui->input + p, ui->input + ui->cursor, len - ui->cursor + 1);
            ui->cursor = p;
        }
        break;
    case K_DELETE:
        if (ui->cursor < len) {
            size_t nx = utf8_next(ui->input, ui->cursor);
            memmove(ui->input + ui->cursor, ui->input + nx, len - nx + 1);
        }
        break;
    case K_LEFT: ui->cursor = utf8_prev(ui->input, ui->cursor); break;
    case K_RIGHT: ui->cursor = utf8_next(ui->input, ui->cursor); break;
    case K_HOME: ui->cursor = 0; break;
    case K_END: ui->cursor = len; break;
    case K_CTRL_U: ui->input[0] = 0; ui->cursor = 0; break;
    case K_CTRL_W: {
        size_t p = ui->cursor;
        while (p && ui->input[p - 1] == ' ') p--;
        while (p && ui->input[p - 1] != ' ') p--;
        memmove(ui->input + p, ui->input + ui->cursor, len - ui->cursor + 1);
        ui->cursor = p;
        break;
    }
    case K_UP:
    case K_DOWN:
        if (ui->prompt || !ui->nihist) break;
        ui->ihist_pos += k == K_UP ? -1 : 1;
        if (ui->ihist_pos < 0) ui->ihist_pos = 0;
        if (ui->ihist_pos >= ui->nihist) { ui->ihist_pos = ui->nihist; ui->input[0] = 0; }
        else snprintf(ui->input, sizeof ui->input, "%s", ui->ihist[ui->ihist_pos]);
        ui->cursor = strlen(ui->input);
        break;
    case K_PGUP: ui->scroll += H - 8; break;
    case K_PGDN: ui->scroll -= H - 8; if (ui->scroll < 0) ui->scroll = 0; break;
    case K_TAB: case K_CTRL_N: if (!ui->prompt) cycle_chat(ui, 1); break;
    case K_SHIFT_TAB: case K_CTRL_P: if (!ui->prompt) cycle_chat(ui, -1); break;
    case K_ESC:
        if (ui->prompt) {
            ui->prompt = PR_NONE;
            for (int i = 0; i < 3; i++) wipe(ui->prompt_buf[i], sizeof ui->prompt_buf[i]);
            ui->input[0] = 0; ui->cursor = 0;
            ui_status(ui, LV_INFO, "Cancelado.");
        } else {
            ui_open_chat(ui, NULL);
        }
        break;
    case K_F1: ui_open_chat(ui, NULL); ui_help(ui); break;
    case K_CTRL_C: case K_CTRL_Q: ui->running = 0; break;
    case K_CTRL_L: case K_RESIZE: term_write("\x1b[2J", 4); break;
    case K_PASTE: {
        /* cola na posição do cursor; quebras de linha e tabs viram espaço */
        const char *p = term_paste_text();
        size_t pl = strlen(p);
        while (pl && (p[pl - 1] == '\n' || p[pl - 1] == '\r' || p[pl - 1] == ' ')) pl--;
        if (len + pl > TC_MAX_TEXT) { ui_status(ui, LV_WARN, "Texto colado grande demais (limite de %d bytes).", TC_MAX_TEXT); break; }
        memmove(ui->input + ui->cursor + pl, ui->input + ui->cursor, len - ui->cursor + 1);
        for (size_t i = 0; i < pl; i++) {
            unsigned char c = (unsigned char)p[i];
            ui->input[ui->cursor + i] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
        }
        ui->cursor += pl;
        break;
    }
    default:
        if (k >= 0x20 && k < 0x110000) {
            char e[4];
            size_t n = utf8_encode((uint32_t)k, e);
            if (len + n <= TC_MAX_TEXT) {
                memmove(ui->input + ui->cursor + n, ui->input + ui->cursor, len - ui->cursor + 1);
                memcpy(ui->input + ui->cursor, e, n);
                ui->cursor += n;
            } else {
                ui_status(ui, LV_WARN, "Limite de %d bytes por mensagem.", TC_MAX_TEXT);
            }
        }
        break;
    }
}

/* ------------------------------------------------------------ modo roteiro (demonstração) */
/* --roteiro <arquivo>: o app "digita sozinho" cada linha do arquivo, na tela, como se fosse
 * o usuário. Linhas especiais:
 *   #senha <senha>            senha do cofre (cria se o perfil for novo)
 *   #pausa <segundos>
 *   #aguarde online           até o Tor ficar online
 *   #aguarde pedidos|aceitos|mensagens|entregues <n>   até o contador chegar a n
 *   #aguarde arquivo <caminho>   até o arquivo existir
 *   #salvar-id <caminho>      grava o meu ID do TermChat no arquivo
 * Num texto, "@<caminho>" é trocado pelo conteúdo do arquivo (ex.: o ID do outro). */
static struct {
    char  **lines;
    int     n, i;
    char    typing[TC_MAX_TEXT + 1];
    size_t  tpos;
    int     active, typing_on;
    int64_t next_ms;
    char    wait_kind[32], wait_arg[1024];
    int     wait_n;
} R;

static int64_t now_ms(void)
{
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static int roteiro_load(ui_t *ui, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char line[TC_MAX_TEXT + 64];
    while (fgets(line, sizeof line, f)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) {
            memmove(line, line + 3, l - 2);   /* tira o BOM do UTF-8 */
            l -= 3;
        }
        if (!strncmp(line, "#senha ", 7)) { snprintf(ui->auto_pw, sizeof ui->auto_pw, "%s", line + 7); continue; }
        if (!l || !strncmp(line, "##", 2)) continue;   /* vazio ou comentário */
        char **nl = realloc(R.lines, (size_t)(R.n + 1) * sizeof *nl);
        if (!nl) break;
        R.lines = nl;
        R.lines[R.n++] = strdup(line);
    }
    fclose(f);
    R.active = 1;
    return 0;
}

static void read_file_trim(const char *path, char *out, size_t n)
{
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t got = fread(out, 1, n - 1, f);
    fclose(f);
    out[got] = 0;
    while (got && (out[got - 1] == '\n' || out[got - 1] == '\r' || out[got - 1] == ' ')) out[--got] = 0;
}

/* Troca "@caminho" pelo conteúdo do arquivo. */
static void expand(const char *in, char *out, size_t n)
{
    size_t o = 0;
    while (*in && o + 1 < n) {
        if (*in == '@' && (in[1] == '/' || in[1] == '\\' || (in[1] && in[2] == ':'))) {
            char path[1024];
            size_t k = 0;
            in++;
            while (*in && *in != ' ' && k + 1 < sizeof path) path[k++] = *in++;
            path[k] = 0;
            char val[512];
            read_file_trim(path, val, sizeof val);
            for (const char *v = val; *v && o + 1 < n; v++) out[o++] = *v;
            continue;
        }
        out[o++] = *in++;
    }
    out[o] = 0;
}

static int wait_done(ui_t *ui)
{
    const char *k = R.wait_kind;
    if (!strcmp(k, "online")) return ui->net == TC_NET_ONLINE;
    if (!strcmp(k, "pedidos")) return ui->ev_requests >= R.wait_n;
    if (!strcmp(k, "aceitos")) return ui->ev_accepted >= R.wait_n;
    if (!strcmp(k, "mensagens")) return ui->ev_messages >= R.wait_n;
    if (!strcmp(k, "entregues")) return ui->ev_delivered >= R.wait_n;
    if (!strcmp(k, "arquivo")) { FILE *f = fopen(R.wait_arg, "rb"); if (f) fclose(f); return f != NULL; }
    return 1;
}

static void on_key(ui_t *ui, int k);

static void roteiro_step(ui_t *ui)
{
    if (!R.active) return;
    int64_t t = now_ms();
    if (t < R.next_ms) return;
    if (R.typing_on) {
        if (!R.typing[R.tpos]) {
            on_key(ui, K_ENTER);
            R.typing_on = 0;
            R.next_ms = t + 900;
            return;
        }
        const unsigned char *p = (const unsigned char *)R.typing + R.tpos;
        int len = *p < 0x80 ? 1 : *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : 2;
        uint32_t cp = len == 1 ? *p : (uint32_t)(*p & (0x3F >> (len - 1)));
        for (int i = 1; i < len; i++) cp = (cp << 6) | (p[i] & 0x3F);
        on_key(ui, (int)cp);
        R.tpos += (size_t)len;
        R.next_ms = t + (R.tpos < 12 ? 45 : 18);   /* digita depressa, mas dá para ver */
        return;
    }
    if (R.wait_kind[0]) {
        if (!wait_done(ui)) { R.next_ms = t + 200; return; }
        R.wait_kind[0] = 0;
        R.next_ms = t + 600;
        return;
    }
    if (R.i >= R.n) {
        R.active = 0;
        ui_status(ui, LV_OK, "Roteiro de demonstração concluído. Pode usar o app normalmente.");
        return;
    }
    const char *line = R.lines[R.i++];
    if (!strncmp(line, "#pausa ", 7)) { R.next_ms = t + (int64_t)(atof(line + 7) * 1000); return; }
    if (!strncmp(line, "#aguarde ", 9)) {
        char kind[32] = "", arg[1024] = "";
        sscanf(line + 9, "%31s %1023[^\n]", kind, arg);
        snprintf(R.wait_kind, sizeof R.wait_kind, "%s", kind);
        snprintf(R.wait_arg, sizeof R.wait_arg, "%s", arg);
        R.wait_n = atoi(arg);
        ui_status(ui, LV_DIM, "[roteiro] aguardando: %s %s", kind, arg);
        return;
    }
    if (!strncmp(line, "#salvar-id ", 11)) {
        const char *id = tc_my_id(ui->ctx);
        FILE *f = id ? fopen(line + 11, "wb") : NULL;
        if (f) { fputs(id, f); fclose(f); }
        else { R.i--; R.next_ms = t + 500; }   /* ainda sem ID: tenta de novo */
        return;
    }
    if (line[0] == '#') return;
    expand(line, R.typing, sizeof R.typing);
    R.tpos = 0;
    R.typing_on = 1;
}

/* ------------------------------------------------------------ main */
int main(int argc, char **argv)
{
    static ui_t ui_s;
    ui_t *ui = &ui_s;
    G = ui;
    const char *profile = NULL, *data = NULL, *theme = NULL, *tor = NULL, *restore = NULL, *roteiro = NULL;
    int check_only = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--ajuda") || !strcmp(a, "--help") || !strcmp(a, "-h")) { usage(); return 0; }
        if (!strcmp(a, "--versao") || !strcmp(a, "--version")) { printf("TermChat %s\n", TC_VERSION); return 0; }
        if (!strcmp(a, "--verificar") || !strcmp(a, "--check")) { check_only = 1; continue; }
        if (!v) { fprintf(stderr, "Falta o valor de %s (veja --ajuda)\n", a); return 2; }
        if (!strcmp(a, "--perfil") || !strcmp(a, "--profile")) profile = v;
        else if (!strcmp(a, "--dados") || !strcmp(a, "--data")) data = v;
        else if (!strcmp(a, "--tema") || !strcmp(a, "--theme")) theme = v;
        else if (!strcmp(a, "--tor")) tor = v;
        else if (!strcmp(a, "--restaurar") || !strcmp(a, "--restore")) restore = v;
        else if (!strcmp(a, "--roteiro")) roteiro = v;
        else { fprintf(stderr, "Opção desconhecida: %s (veja --ajuda)\n", a); return 2; }
        i++;
    }
    int choose = !profile && !data && !restore;   /* sem perfil na linha de comando: mostra a lista */
    if (restore && !profile && !data) profile = "padrao";
    snprintf(ui->profile, sizeof ui->profile, "%s", data ? "(pasta)" : choose ? "" : profile);
    if (data) snprintf(ui->data_dir, sizeof ui->data_dir, "%s", data);
    else if (choose) {
        tc_default_data_dir("x", ui->data_dir, sizeof ui->data_dir);
        ui->data_dir[strlen(ui->data_dir) - 2] = 0;   /* pasta-base dos cofres */
    } else if (tc_default_data_dir(profile, ui->data_dir, sizeof ui->data_dir) != TC_OK) {
        fprintf(stderr, "Nome de perfil inválido: use letras, números, - e _.\n");
        return 2;
    }
    if (restore) {
        int rc = tc_restore(restore, ui->data_dir);
        if (rc != TC_OK) {
            fprintf(stderr, "Não restaurei: %s%s\n", tc_strerror(rc),
                    rc == TC_ERR_EXISTS ? " (o perfil já tem cofre; use --perfil com um nome novo)" : "");
            return 1;
        }
        printf("Backup restaurado em %s. Abra com a senha que valia quando o backup foi feito.\n", ui->data_dir);
    }
    char ed[1024];
    exe_dir(ed, sizeof ed);
#ifdef _WIN32
    snprintf(ui->themes_dir, sizeof ui->themes_dir, "%.1000s\\themes", ed);
#else
    snprintf(ui->themes_dir, sizeof ui->themes_dir, "%.1000s/themes", ed);
    {
        /* Instalado (make install / pacote): bin/termchat e share/termchat/themes. */
        char probe[1200];
        snprintf(probe, sizeof probe, "%s/fosforo-verde.ini", ui->themes_dir);
        if (access(probe, R_OK) != 0) {
            snprintf(probe, sizeof probe, "%.1000s/../share/termchat/themes/fosforo-verde.ini", ed);
            if (access(probe, R_OK) == 0)
                snprintf(ui->themes_dir, sizeof ui->themes_dir, "%.1000s/../share/termchat/themes", ed);
        }
    }
#endif
    theme_load(&ui->th, ui->themes_dir, theme ? theme : "fosforo-verde");
    if (check_only) return basecheck_print(ui, tor);
    if (roteiro && roteiro_load(ui, roteiro) != 0) { fprintf(stderr, "Não consegui ler o roteiro %s\n", roteiro); return 2; }

#ifdef _WIN32
    SetConsoleTitleA("TermChat");
#endif
    if (term_init() != 0) {
        fprintf(stderr, "Este terminal não suporta o modo necessário (Windows 10 ou mais novo, ou um terminal VT).\n");
        return 1;
    }
    if (basecheck_screen(ui, tor) != 0) { term_restore(); return 1; }
    for (;;) {
        if (choose && pick_profile(ui) != 0) { term_restore(); return 1; }
        int lr = do_login(ui);
        if (lr == 0 && ui->ctx) break;
        if (lr == 1 && choose) continue;   /* Esc na senha: volta para a lista */
        term_restore();
        return 1;
    }

    char saved[64];
    if (!theme && tc_setting_get(ui->ctx, "tema", saved, sizeof saved) == TC_OK)
        theme_load(&ui->th, ui->themes_dir, saved);

    ui->hist = calloc(UI_MAX_HIST, sizeof *ui->hist);
    if (!ui->hist) { term_restore(); return 1; }
    ui->running = 1;
    ui_reload_contacts(ui);
    ui_log(ui, LV_INFO, "Cofre aberto. Tecle F1 ou /ajuda para ver os comandos.");
    if (!ui->ncontacts) ui_log(ui, LV_DIM, "Sem contatos ainda: passe o seu /id para alguém, ou use /add com o ID da pessoa.");
    term_write("\x1b[2J", 4);
    ui_render(ui);

    if (tor) tc_set_tor_path(ui->ctx, tor);
    int rc = tc_start(ui->ctx, on_event, ui);
    if (rc == TC_ERR_TOR_MISSING) {
        ui_log(ui, LV_ERR, "O tor não foi encontrado. O TermChat precisa dele para falar com a rede.");
        ui_log(ui, LV_WARN, "%s", tc_tor_help());
        ui_log(ui, LV_DIM, "Você ainda pode ler o histórico e escrever: as mensagens ficam na fila.");
    }
    ui->dirty = 1;

    while (ui->running) {
        tc_poll(ui->ctx, 30);
        int k;
        while (ui->running && (k = term_key()) != K_NONE) on_key(ui, k);
        roteiro_step(ui);
        if (ui->dirty) { ui->dirty = 0; ui_render(ui); }
    }
    term_restore();
    printf("Encerrando...\n");
    tc_close(ui->ctx);
    for (int i = 0; i < UI_MAX_HIST; i++) wipe(ui->hist[i].text, sizeof ui->hist[i].text);
    free(ui->hist);
    wipe(ui->input, sizeof ui->input);
    printf("TermChat fechado. Até mais.\n");
    return 0;
}
