/* Encrypted local storage.
 *
 * vault.tcv  : "TCV1" | opslimit u64 | memlimit u64 | salt[16] | nonce[24] | enc(master key)[48]
 *              The password goes through Argon2id and the resulting key wraps the master key
 *              (XChaCha20-Poly1305). Changing the password only rewraps it; the data does not change.
 * termchat.db: SQLite. Each record is nonce[24] | XChaCha20-Poly1305(data), with associated
 *              data that binds the record to its table and key. Lookup keys are keyed
 *              BLAKE2b hashes (blind index), so without the password the file reveals
 *              neither contacts nor content.
 */
#include "internal.h"
#include "sqlite3.h"

#include <stdio.h>
#include <string.h>

#define VAULT_FILE "vault.tcv"
#define DB_FILE    "termchat.db"
#define VAULT_LEN  (4 + 8 + 8 + 16 + 24 + 32 + 16)

static int g_fast_kdf = 0;
void store_set_fast_kdf(int on) { g_fast_kdf = on; }

static int kek_derive(uint8_t kek[32], const char *pw, const uint8_t salt[16], uint64_t ops, uint64_t mem)
{
    return crypto_pwhash(kek, 32, pw, strlen(pw), salt, ops, (size_t)mem, crypto_pwhash_ALG_ARGON2ID13);
}

static int vault_write(const char *dir, const char *pw, const uint8_t master[32])
{
    uint8_t v[VAULT_LEN], kek[32];
    uint64_t ops = g_fast_kdf ? crypto_pwhash_OPSLIMIT_MIN : crypto_pwhash_OPSLIMIT_MODERATE;
    uint64_t mem = g_fast_kdf ? crypto_pwhash_MEMLIMIT_MIN : crypto_pwhash_MEMLIMIT_MODERATE;
    uint8_t *p = v;
    memcpy(p, "TCV1", 4); p += 4;
    for (int i = 0; i < 8; i++) *p++ = (uint8_t)(ops >> (56 - 8 * i));
    for (int i = 0; i < 8; i++) *p++ = (uint8_t)(mem >> (56 - 8 * i));
    uint8_t *salt = p; randombytes_buf(salt, 16); p += 16;
    uint8_t *nonce = p; randombytes_buf(nonce, 24); p += 24;
    if (kek_derive(kek, pw, salt, ops, mem) != 0) return TC_ERR;
    crypto_aead_xchacha20poly1305_ietf_encrypt(p, NULL, master, 32, v, 4 + 16, NULL, nonce, kek);
    sodium_memzero(kek, sizeof kek);
    char path[1100];
    tc_path_join(path, sizeof path, dir, VAULT_FILE);
    return tc_file_write_atomic(path, v, sizeof v) == 0 ? TC_OK : TC_ERR_IO;
}

static int vault_unlock(const char *dir, const char *pw, uint8_t master[32])
{
    char path[1100];
    tc_buf b = {0};
    tc_path_join(path, sizeof path, dir, VAULT_FILE);
    if (!tc_file_exists(path)) return TC_ERR_NO_VAULT;
    if (tc_file_read(path, &b) != 0) { buf_free(&b); return TC_ERR_IO; }
    if (b.len != VAULT_LEN || memcmp(b.p, "TCV1", 4) != 0) { buf_free(&b); return TC_ERR_IO; }
    tc_rd r;
    rd_init(&r, b.p + 4, 16);
    uint64_t ops = rd_u64(&r), mem = rd_u64(&r);
    const uint8_t *salt = b.p + 20, *nonce = b.p + 36, *ct = b.p + 60;
    uint8_t kek[32];
    int rc = TC_OK;
    if (ops > 64 || mem > (uint64_t)4 << 30 || kek_derive(kek, pw, salt, ops, mem) != 0) rc = TC_ERR;
    else if (crypto_aead_xchacha20poly1305_ietf_decrypt(master, NULL, NULL, ct, 48, b.p, 4 + 16, nonce, kek) != 0)
        rc = TC_ERR_PASSWORD;
    sodium_memzero(kek, sizeof kek);
    buf_free(&b);
    return rc;
}

/* ------------------------------------------------------------ SQLite */
static const char *SCHEMA =
    "PRAGMA secure_delete=ON;"
    "PRAGMA journal_mode=DELETE;"
    "CREATE TABLE IF NOT EXISTS kv(hid TEXT PRIMARY KEY, blob BLOB NOT NULL);"
    "CREATE TABLE IF NOT EXISTS contacts(hid TEXT PRIMARY KEY, blob BLOB NOT NULL);"
    "CREATE TABLE IF NOT EXISTS messages(id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  chid TEXT NOT NULL, mid TEXT NOT NULL, outgoing INT NOT NULL, state INT NOT NULL, blob BLOB NOT NULL);"
    "CREATE INDEX IF NOT EXISTS msg_chid ON messages(chid, id);"
    "CREATE UNIQUE INDEX IF NOT EXISTS msg_mid ON messages(chid, mid, outgoing);";

static void derive_keys(tc_store *st)
{
    crypto_kdf_derive_from_key(st->k_rec, 32, 1, "tcstore_", st->master);
    crypto_kdf_derive_from_key(st->k_idx, 32, 2, "tcstore_", st->master);
}

static int db_open(tc_store *st)
{
    char path[1100];
    tc_path_join(path, sizeof path, st->dir, DB_FILE);
    if (sqlite3_open_v2(path, &st->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        sqlite3_close(st->db);
        st->db = NULL;
        return TC_ERR_IO;
    }
    if (sqlite3_exec(st->db, SCHEMA, NULL, NULL, NULL) != SQLITE_OK) {
        sqlite3_close(st->db);
        st->db = NULL;
        return TC_ERR_IO;
    }
    return TC_OK;
}

int store_vault_create(const char *dir, const char *password, uint8_t master_out[32])
{
    if (strlen(password) < TC_MIN_PASSWORD) return TC_ERR_WEAK_PASS;
    if (tc_mkdirs(dir) != 0) return TC_ERR_IO;
    char path[1100];
    tc_path_join(path, sizeof path, dir, VAULT_FILE);
    if (tc_file_exists(path)) return TC_ERR_EXISTS;
    tc_path_join(path, sizeof path, dir, DB_FILE);
    remove(path);   /* an old database without a vault is unreadable garbage */
    randombytes_buf(master_out, 32);
    return vault_write(dir, password, master_out);
}

int store_open(tc_store *st, const char *dir, const char *password)
{
    memset(st, 0, sizeof *st);
    sodium_mlock(st->master, sizeof st->master);
    tc_strcpy(st->dir, dir, sizeof st->dir);
    int rc = vault_unlock(dir, password, st->master);
    if (rc != TC_OK) return rc;
    derive_keys(st);
    return db_open(st);
}

void store_close(tc_store *st)
{
    if (st->db) sqlite3_close(st->db);
    st->db = NULL;
    sodium_memzero(st->k_rec, 32);
    sodium_memzero(st->k_idx, 32);
    sodium_munlock(st->master, sizeof st->master);
}

int store_change_password(tc_store *st, const char *old_pw, const char *new_pw)
{
    uint8_t m[32];
    if (strlen(new_pw) < TC_MIN_PASSWORD) return TC_ERR_WEAK_PASS;
    int rc = vault_unlock(st->dir, old_pw, m);
    sodium_memzero(m, sizeof m);
    if (rc != TC_OK) return rc;
    return vault_write(st->dir, new_pw, st->master);
}

/* ------------------------------------------------------------ backup */
#define BK_MAGIC "TCBK0001"

int store_backup(tc_store *st, const char *dest)
{
    char vpath[1100], tmpdb[1100];
    tc_buf vault = {0}, db = {0}, out = {0};
    int rc = TC_ERR_IO;
    tc_path_join(vpath, sizeof vpath, st->dir, VAULT_FILE);
    tc_path_join(tmpdb, sizeof tmpdb, st->dir, "backup.tmp.db");
    remove(tmpdb);
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(st->db, "VACUUM INTO ?1", -1, &s, NULL) != SQLITE_OK) goto out;
    sqlite3_bind_text(s, 1, tmpdb, -1, SQLITE_TRANSIENT);
    int step = sqlite3_step(s);
    sqlite3_finalize(s);
    if (step != SQLITE_DONE) goto out;
    if (tc_file_read(vpath, &vault) || tc_file_read(tmpdb, &db)) goto out;
    if (buf_append(&out, BK_MAGIC, 8) || buf_u16(&out, (uint16_t)vault.len) ||
        buf_append(&out, vault.p, vault.len) || buf_append(&out, db.p, db.len)) goto out;
    if (tc_file_write_atomic(dest, out.p, out.len) == 0) rc = TC_OK;
out:
    remove(tmpdb);
    buf_free(&vault); buf_free(&db); buf_free(&out);
    return rc;
}

int store_restore(const char *src, const char *dir)
{
    tc_buf in = {0};
    char path[1100];
    int rc = TC_ERR_INVALID;
    tc_path_join(path, sizeof path, dir, VAULT_FILE);
    if (tc_file_exists(path)) return TC_ERR_EXISTS;
    if (tc_file_read(src, &in)) { buf_free(&in); return TC_ERR_IO; }
    if (in.len < 10 + VAULT_LEN || memcmp(in.p, BK_MAGIC, 8) != 0) goto out;
    size_t vl = ((size_t)in.p[8] << 8) | in.p[9];
    if (vl != VAULT_LEN || in.len < 10 + vl) goto out;
    rc = TC_ERR_IO;
    if (tc_mkdirs(dir) != 0) goto out;
    char dbp[1100];
    tc_path_join(dbp, sizeof dbp, dir, DB_FILE);
    if (tc_file_write_atomic(dbp, in.p + 10 + vl, in.len - 10 - vl) != 0) goto out;
    if (tc_file_write_atomic(path, in.p + 10, vl) != 0) goto out;
    rc = TC_OK;
out:
    buf_free(&in);
    return rc;
}

/* ------------------------------------------------------------ record encryption */
void store_hid(tc_store *st, const char *domain, const void *data, size_t n, char out[65])
{
    uint8_t h[32];
    crypto_generichash_state g;
    crypto_generichash_init(&g, st->k_idx, 32, 32);
    crypto_generichash_update(&g, (const uint8_t *)domain, strlen(domain) + 1);
    crypto_generichash_update(&g, data, n);
    crypto_generichash_final(&g, h, 32);
    hex_encode(h, 32, out);
}

static int seal(tc_store *st, const char *table, const char *key, const void *pt, size_t n, tc_buf *out)
{
    tc_buf ad = {0};
    buf_str8(&ad, table);
    buf_str8(&ad, key);
    if (buf_reserve(out, 24 + n + 16)) { buf_free(&ad); return -1; }
    uint8_t *nonce = out->p + out->len;
    randombytes_buf(nonce, 24);
    unsigned long long cl = 0;
    crypto_aead_xchacha20poly1305_ietf_encrypt(nonce + 24, &cl, pt, n, ad.p, ad.len, NULL, nonce, st->k_rec);
    out->len += 24 + (size_t)cl;
    buf_free(&ad);
    return 0;
}

static int unseal(tc_store *st, const char *table, const char *key, const uint8_t *ct, size_t n, tc_buf *out)
{
    if (n < 24 + 16) return -1;
    tc_buf ad = {0};
    buf_str8(&ad, table);
    buf_str8(&ad, key);
    if (buf_reserve(out, n)) { buf_free(&ad); return -1; }
    unsigned long long pl = 0;
    int rc = crypto_aead_xchacha20poly1305_ietf_decrypt(out->p + out->len, &pl, NULL, ct + 24, n - 24,
                                                        ad.p, ad.len, ct, st->k_rec);
    buf_free(&ad);
    if (rc != 0) return -1;
    out->len += (size_t)pl;
    return 0;
}

/* ------------------------------------------------------------ kv / contacts */
static int put_row(tc_store *st, const char *table, const char *hid, const void *data, size_t n)
{
    tc_buf ct = {0};
    char sql[128];
    snprintf(sql, sizeof sql, "INSERT OR REPLACE INTO %s(hid, blob) VALUES(?1, ?2)", table);
    if (seal(st, table, hid, data, n, &ct)) return TC_ERR;
    sqlite3_stmt *s = NULL;
    int rc = TC_ERR_IO;
    if (sqlite3_prepare_v2(st->db, sql, -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, hid, -1, SQLITE_STATIC);
        sqlite3_bind_blob(s, 2, ct.p, (int)ct.len, SQLITE_STATIC);
        if (sqlite3_step(s) == SQLITE_DONE) rc = TC_OK;
    }
    sqlite3_finalize(s);
    buf_free(&ct);
    return rc;
}

static int del_row(tc_store *st, const char *table, const char *hid)
{
    char sql[128];
    snprintf(sql, sizeof sql, "DELETE FROM %s WHERE hid=?1", table);
    sqlite3_stmt *s = NULL;
    int rc = TC_ERR_IO;
    if (sqlite3_prepare_v2(st->db, sql, -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, hid, -1, SQLITE_STATIC);
        if (sqlite3_step(s) == SQLITE_DONE) rc = TC_OK;
    }
    sqlite3_finalize(s);
    return rc;
}

int store_kv_get(tc_store *st, const char *name, tc_buf *out)
{
    char hid[65];
    store_hid(st, "kv", name, strlen(name), hid);
    sqlite3_stmt *s = NULL;
    int rc = TC_ERR_NOT_FOUND;
    if (sqlite3_prepare_v2(st->db, "SELECT blob FROM kv WHERE hid=?1", -1, &s, NULL) != SQLITE_OK) return TC_ERR_IO;
    sqlite3_bind_text(s, 1, hid, -1, SQLITE_STATIC);
    if (sqlite3_step(s) == SQLITE_ROW) {
        rc = unseal(st, "kv", hid, sqlite3_column_blob(s, 0), (size_t)sqlite3_column_bytes(s, 0), out) ? TC_ERR : TC_OK;
    }
    sqlite3_finalize(s);
    return rc;
}

int store_kv_set(tc_store *st, const char *name, const void *data, size_t n)
{
    char hid[65];
    store_hid(st, "kv", name, strlen(name), hid);
    return put_row(st, "kv", hid, data, n);
}

int store_kv_del(tc_store *st, const char *name)
{
    char hid[65];
    store_hid(st, "kv", name, strlen(name), hid);
    return del_row(st, "kv", hid);
}

int store_contact_put(tc_store *st, const char *hid, const void *data, size_t n) { return put_row(st, "contacts", hid, data, n); }
int store_contact_del(tc_store *st, const char *hid) { return del_row(st, "contacts", hid); }

int store_contact_each(tc_store *st, store_row_cb cb, void *user)
{
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(st->db, "SELECT hid, blob FROM contacts", -1, &s, NULL) != SQLITE_OK) return TC_ERR_IO;
    int rc = TC_OK;
    while (sqlite3_step(s) == SQLITE_ROW) {
        tc_buf pt = {0};
        const char *hid = (const char *)sqlite3_column_text(s, 0);
        if (unseal(st, "contacts", hid, sqlite3_column_blob(s, 1), (size_t)sqlite3_column_bytes(s, 1), &pt) == 0)
            cb(user, pt.p, pt.len);
        else
            rc = TC_ERR;   /* tampered record: skip it and report */
        buf_free(&pt);
    }
    sqlite3_finalize(s);
    return rc;
}

/* ------------------------------------------------------------ messages */
int store_msg_add(tc_store *st, const char *chid, const char *mid, int outgoing, int state,
                  const void *data, size_t n)
{
    tc_buf ct = {0}, key = {0};
    buf_append(&key, chid, strlen(chid));
    buf_append(&key, mid, strlen(mid) + 1);
    if (seal(st, outgoing ? "msg-out" : "msg-in", (const char *)key.p, data, n, &ct)) { buf_free(&key); return TC_ERR; }
    sqlite3_stmt *s = NULL;
    int rc = TC_ERR_IO;
    if (sqlite3_prepare_v2(st->db, "INSERT OR IGNORE INTO messages(chid, mid, outgoing, state, blob) VALUES(?1,?2,?3,?4,?5)",
                           -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
        sqlite3_bind_text(s, 2, mid, -1, SQLITE_STATIC);
        sqlite3_bind_int(s, 3, outgoing);
        sqlite3_bind_int(s, 4, state);
        sqlite3_bind_blob(s, 5, ct.p, (int)ct.len, SQLITE_STATIC);
        if (sqlite3_step(s) == SQLITE_DONE) rc = TC_OK;
    }
    sqlite3_finalize(s);
    buf_free(&ct);
    buf_free(&key);
    return rc;
}

int store_msg_exists(tc_store *st, const char *chid, const char *mid)
{
    sqlite3_stmt *s = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(st->db, "SELECT 1 FROM messages WHERE chid=?1 AND mid=?2 AND outgoing=0", -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
        sqlite3_bind_text(s, 2, mid, -1, SQLITE_STATIC);
        found = sqlite3_step(s) == SQLITE_ROW;
    }
    sqlite3_finalize(s);
    return found;
}

/* Returns the previous state (>=0) or an error. The state only moves forward. */
int store_msg_set_state(tc_store *st, const char *chid, const char *mid, int state)
{
    sqlite3_stmt *s = NULL;
    int prev = TC_ERR_NOT_FOUND;
    if (sqlite3_prepare_v2(st->db, "SELECT state FROM messages WHERE chid=?1 AND mid=?2 AND outgoing=1", -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
        sqlite3_bind_text(s, 2, mid, -1, SQLITE_STATIC);
        if (sqlite3_step(s) == SQLITE_ROW) prev = sqlite3_column_int(s, 0);
    }
    sqlite3_finalize(s);
    if (prev < 0 || prev >= state) return prev;
    if (sqlite3_prepare_v2(st->db, "UPDATE messages SET state=?3 WHERE chid=?1 AND mid=?2 AND outgoing=1", -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
        sqlite3_bind_text(s, 2, mid, -1, SQLITE_STATIC);
        sqlite3_bind_int(s, 3, state);
        sqlite3_step(s);
    }
    sqlite3_finalize(s);
    return prev;
}

int store_msg_delete(tc_store *st, const char *chid, const char *mid)
{
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(st->db, "DELETE FROM messages WHERE chid=?1 AND mid=?2", -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
        sqlite3_bind_text(s, 2, mid, -1, SQLITE_STATIC);
        sqlite3_step(s);
    }
    sqlite3_finalize(s);
    return TC_OK;
}

static int each_msg(tc_store *st, sqlite3_stmt *s, store_msg_cb cb, void *user)
{
    int n = 0;
    while (sqlite3_step(s) == SQLITE_ROW) {
        const char *chid = (const char *)sqlite3_column_text(s, 0);
        const char *mid = (const char *)sqlite3_column_text(s, 1);
        int outgoing = sqlite3_column_int(s, 2);
        int state = sqlite3_column_int(s, 3);
        tc_buf key = {0}, pt = {0};
        buf_append(&key, chid, strlen(chid));
        buf_append(&key, mid, strlen(mid) + 1);
        if (unseal(st, outgoing ? "msg-out" : "msg-in", (const char *)key.p,
                   sqlite3_column_blob(s, 4), (size_t)sqlite3_column_bytes(s, 4), &pt) == 0) {
            n++;
            if (cb(user, outgoing, state, pt.p, pt.len)) { buf_free(&key); buf_free(&pt); break; }
        }
        buf_free(&key);
        buf_free(&pt);
    }
    return n;
}

int store_msg_last(tc_store *st, const char *chid, int limit, store_msg_cb cb, void *user)
{
    sqlite3_stmt *s = NULL;
    const char *sql =
        "SELECT chid, mid, outgoing, state, blob FROM "
        "(SELECT id, chid, mid, outgoing, state, blob FROM messages WHERE chid=?1 ORDER BY id DESC LIMIT ?2) "
        "ORDER BY id ASC";
    if (sqlite3_prepare_v2(st->db, sql, -1, &s, NULL) != SQLITE_OK) return TC_ERR_IO;
    sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
    sqlite3_bind_int(s, 2, limit);
    int n = each_msg(st, s, cb, user);
    sqlite3_finalize(s);
    return n;
}

int store_msg_outbox(tc_store *st, const char *chid, store_msg_cb cb, void *user)
{
    sqlite3_stmt *s = NULL;
    const char *sql = "SELECT chid, mid, outgoing, state, blob FROM messages "
                      "WHERE chid=?1 AND outgoing=1 AND state<2 ORDER BY id ASC";
    if (sqlite3_prepare_v2(st->db, sql, -1, &s, NULL) != SQLITE_OK) return TC_ERR_IO;
    sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
    int n = each_msg(st, s, cb, user);
    sqlite3_finalize(s);
    return n;
}

int store_msg_count_outbox(tc_store *st, const char *chid)
{
    sqlite3_stmt *s = NULL;
    int n = 0;
    if (sqlite3_prepare_v2(st->db, "SELECT COUNT(*) FROM messages WHERE chid=?1 AND outgoing=1 AND state<2",
                           -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
        if (sqlite3_step(s) == SQLITE_ROW) n = sqlite3_column_int(s, 0);
    }
    sqlite3_finalize(s);
    return n;
}

int store_msg_clear(tc_store *st, const char *chid, int keep_outbox)
{
    sqlite3_stmt *s = NULL;
    const char *sql = keep_outbox ? "DELETE FROM messages WHERE chid=?1 AND NOT (outgoing=1 AND state<2)"
                                  : "DELETE FROM messages WHERE chid=?1";
    int rc = TC_ERR_IO;
    if (sqlite3_prepare_v2(st->db, sql, -1, &s, NULL) == SQLITE_OK) {
        sqlite3_bind_text(s, 1, chid, -1, SQLITE_STATIC);
        if (sqlite3_step(s) == SQLITE_DONE) rc = TC_OK;
    }
    sqlite3_finalize(s);
    return rc;
}
