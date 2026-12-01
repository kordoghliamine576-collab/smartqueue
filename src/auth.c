/* auth.c - accounts, Argon2id hashing, sessions and login throttling */
#include "auth.h"

#include <ctype.h>
#include <pthread.h>
#include <sodium.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* password hashing                                                   */

static unsigned long long g_ops;
static size_t g_mem;
static char g_dummy_hash[crypto_pwhash_STRBYTES];

typedef char hash_size_check[(SQ_HASH_LEN == crypto_pwhash_STRBYTES) ? 1 : -1];

/* ------------------------------------------------------------------ */
/* throttling: small fixed table, oldest entry recycled               */

#define THROTTLE_SLOTS 512
#define THROTTLE_KEY   (SQ_MAX_EMAIL + 64)

typedef struct {
    char key[THROTTLE_KEY];
    int failures;
    int64_t first_failure;
    int64_t locked_until;
} ThrottleEntry;

static ThrottleEntry g_throttle[THROTTLE_SLOTS];
static pthread_mutex_t g_throttle_lock = PTHREAD_MUTEX_INITIALIZER;

static ThrottleEntry *throttle_find(const char *key, int create, int64_t now)
{
    int i, oldest = 0;
    for (i = 0; i < THROTTLE_SLOTS; i++) {
        if (g_throttle[i].key[0] && strcmp(g_throttle[i].key, key) == 0)
            return &g_throttle[i];
    }
    if (!create) return NULL;
    for (i = 0; i < THROTTLE_SLOTS; i++) {
        ThrottleEntry *e = &g_throttle[i];
        if (e->key[0] == '\0' ||
            (e->locked_until <= now && now - e->first_failure > SQ_LOCK_SECONDS)) {
            oldest = i;
            break;
        }
        if (e->first_failure < g_throttle[oldest].first_failure) oldest = i;
    }
    memset(&g_throttle[oldest], 0, sizeof(ThrottleEntry));
    snprintf(g_throttle[oldest].key, THROTTLE_KEY, "%s", key);
    g_throttle[oldest].first_failure = now;
    return &g_throttle[oldest];
}

static int throttle_locked(const char *key, int64_t now)
{
    ThrottleEntry *e;
    int locked = 0;
    pthread_mutex_lock(&g_throttle_lock);
    e = throttle_find(key, 0, now);
    if (e && e->locked_until > now) locked = 1;
    pthread_mutex_unlock(&g_throttle_lock);
    return locked;
}

static void throttle_fail(const char *key, int limit, int64_t now)
{
    ThrottleEntry *e;
    pthread_mutex_lock(&g_throttle_lock);
    e = throttle_find(key, 1, now);
    if (now - e->first_failure > SQ_LOCK_SECONDS) {   /* window expired */
        e->failures = 0;
        e->first_failure = now;
    }
    if (++e->failures >= limit) {
        e->locked_until = now + SQ_LOCK_SECONDS;
        e->failures = 0;
        e->first_failure = now;
    }
    pthread_mutex_unlock(&g_throttle_lock);
}

static void throttle_clear(const char *key)
{
    ThrottleEntry *e;
    pthread_mutex_lock(&g_throttle_lock);
    e = throttle_find(key, 0, 0);
    if (e) memset(e, 0, sizeof(*e));
    pthread_mutex_unlock(&g_throttle_lock);
}

/* ------------------------------------------------------------------ */

int auth_init(int fast)
{
    if (sodium_init() < 0) return -1;
    g_ops = fast ? crypto_pwhash_OPSLIMIT_MIN : crypto_pwhash_OPSLIMIT_INTERACTIVE;
    g_mem = fast ? crypto_pwhash_MEMLIMIT_MIN : crypto_pwhash_MEMLIMIT_INTERACTIVE;
    /* used to spend the same time when the e-mail does not exist */
    if (crypto_pwhash_str_alg(g_dummy_hash, "dummy-password", 14, g_ops, g_mem,
                              crypto_pwhash_ALG_ARGON2ID13) != 0)
        return -1;
    memset(g_throttle, 0, sizeof(g_throttle));
    return 0;
}

void auth_shutdown(void)
{
    sodium_memzero(g_throttle, sizeof(g_throttle));
}

int auth_valid_email(const char *email)
{
    size_t len, i;
    const char *at, *dot;

    if (email == NULL) return 0;
    len = strlen(email);
    if (len < 3 || len > SQ_MAX_EMAIL) return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)email[i];
        if (c <= 0x20 || c >= 0x7f || c == '"' || c == '<' || c == '>' ||
            c == '(' || c == ')' || c == ',' || c == ';' || c == '\\')
            return 0;
    }
    at = strchr(email, '@');
    if (at == NULL || at == email || strchr(at + 1, '@') != NULL) return 0;
    dot = strrchr(at, '.');
    return dot != NULL && dot > at + 1 && dot[1] != '\0';
}

int auth_valid_password(const char *password)
{
    size_t len;
    if (password == NULL) return 0;
    len = strlen(password);
    return len >= SQ_MIN_PASSWORD && len <= SQ_MAX_PASSWORD;
}

static void lower_copy(char *dst, size_t cap, const char *src)
{
    size_t i;
    for (i = 0; i + 1 < cap && src[i]; i++)
        dst[i] = (char)tolower((unsigned char)src[i]);
    dst[i] = '\0';
}

sq_err auth_register(Db *db, const char *email, const char *password,
                     const char *role, const char *activation_code,
                     const char *expected_code, User *out)
{
    char hash[crypto_pwhash_STRBYTES];
    char norm[SQ_MAX_EMAIL + 1];
    sq_err r;
    size_t elen, clen;

    if (!auth_valid_email(email) || !auth_valid_password(password) || role == NULL)
        return SQ_ERR_BAD_REQUEST;
    if (strcmp(role, "client") != 0 && strcmp(role, "service") != 0)
        return SQ_ERR_BAD_REQUEST;
    if (strcmp(role, "service") == 0) {
        if (expected_code == NULL || expected_code[0] == '\0' ||
            activation_code == NULL)
            return SQ_ERR_FORBIDDEN;
        elen = strlen(expected_code);
        clen = strlen(activation_code);
        if (elen != clen ||
            sodium_memcmp(expected_code, activation_code, elen) != 0)
            return SQ_ERR_FORBIDDEN;
    }
    lower_copy(norm, sizeof(norm), email);
    if (crypto_pwhash_str_alg(hash, password, strlen(password), g_ops, g_mem,
                              crypto_pwhash_ALG_ARGON2ID13) != 0)
        return SQ_ERR_INTERNAL;               /* out of memory */
    r = db_user_create(db, norm, hash, role, NULL);
    if (r != SQ_OK) return r;
    return db_user_by_email(db, norm, out);
}

static void token_hash_hex(const char *token, char out[SQ_TOKEN_HEX + 1])
{
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(digest, (const unsigned char *)token, strlen(token));
    sodium_bin2hex(out, SQ_TOKEN_HEX + 1, digest, sizeof(digest));
}

sq_err auth_login(Db *db, const char *email, const char *password,
                  const char *ip, int64_t now, char token_out[SQ_TOKEN_HEX + 1],
                  User *out)
{
    char norm[SQ_MAX_EMAIL + 1];
    char key[THROTTLE_KEY], ipkey[THROTTLE_KEY];
    char thash[SQ_TOKEN_HEX + 1];
    unsigned char raw[32];
    User u;
    sq_err r;
    int ok;

    if (email == NULL || password == NULL || strlen(email) > SQ_MAX_EMAIL ||
        strlen(password) > SQ_MAX_PASSWORD)
        return SQ_ERR_BAD_REQUEST;
    if (ip == NULL) ip = "?";
    lower_copy(norm, sizeof(norm), email);
    snprintf(key, sizeof(key), "%s|%.60s", norm, ip);
    snprintf(ipkey, sizeof(ipkey), "|ip|%.60s", ip);
    if (throttle_locked(key, now) || throttle_locked(ipkey, now))
        return SQ_ERR_TOO_MANY;

    r = db_user_by_email(db, norm, &u);
    if (r == SQ_OK) {
        ok = crypto_pwhash_str_verify(u.password_hash, password, strlen(password)) == 0;
    } else if (r == SQ_ERR_NOT_FOUND) {
        /* same cost as a real check; result deliberately ignored */
        ok = crypto_pwhash_str_verify(g_dummy_hash, password, strlen(password)) == 0;
        ok = 0;
    } else {
        return r;
    }
    if (!ok) {
        throttle_fail(key, SQ_MAX_FAILURES, now);
        throttle_fail(ipkey, SQ_MAX_IP_FAILS, now);
        return SQ_ERR_UNAUTHORIZED;
    }
    throttle_clear(key);

    randombytes_buf(raw, sizeof(raw));
    sodium_bin2hex(token_out, SQ_TOKEN_HEX + 1, raw, sizeof(raw));
    sodium_memzero(raw, sizeof(raw));
    token_hash_hex(token_out, thash);
    (void)db_session_purge(db, now);
    r = db_session_create(db, thash, u.id, now + SQ_SESSION_TTL);
    if (r != SQ_OK) return r;
    *out = u;
    return SQ_OK;
}

static int valid_token(const char *token)
{
    size_t i;
    if (token == NULL || strlen(token) != SQ_TOKEN_HEX) return 0;
    for (i = 0; i < SQ_TOKEN_HEX; i++)
        if (!isxdigit((unsigned char)token[i])) return 0;
    return 1;
}

sq_err auth_session_user(Db *db, const char *token, int64_t now, User *out)
{
    char thash[SQ_TOKEN_HEX + 1];
    int64_t uid;
    sq_err r;

    if (!valid_token(token)) return SQ_ERR_UNAUTHORIZED;
    token_hash_hex(token, thash);
    r = db_session_user(db, thash, now, &uid);
    if (r != SQ_OK) return r;
    r = db_user_by_id(db, uid, out);
    return r == SQ_ERR_NOT_FOUND ? SQ_ERR_UNAUTHORIZED : r;
}

sq_err auth_logout(Db *db, const char *token)
{
    char thash[SQ_TOKEN_HEX + 1];
    if (!valid_token(token)) return SQ_OK;
    token_hash_hex(token, thash);
    return db_session_delete(db, thash);
}
