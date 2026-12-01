/* auth.h - accounts, password hashing (Argon2id), sessions, login throttling */
#ifndef SQ_AUTH_H
#define SQ_AUTH_H

#include "common.h"
#include "db.h"

#define SQ_SESSION_TTL   (7 * 24 * 3600)   /* seconds */
#define SQ_MAX_FAILURES  5                 /* per e-mail + IP */
#define SQ_MAX_IP_FAILS  30                /* per IP, all e-mails */
#define SQ_LOCK_SECONDS  (15 * 60)

/* fast != 0 uses the minimal Argon2id cost (tests/valgrind only). */
int  auth_init(int fast);
void auth_shutdown(void);

int auth_valid_email(const char *email);
int auth_valid_password(const char *password);

/* activation_code is required for role "service" and must match
 * expected_code (NULL/empty expected_code => service sign-up disabled). */
sq_err auth_register(Db *db, const char *email, const char *password,
                     const char *role, const char *activation_code,
                     const char *expected_code, User *out);

/* On success writes a 64-hex-char token (+NUL) into token_out. */
sq_err auth_login(Db *db, const char *email, const char *password,
                  const char *ip, int64_t now, char token_out[SQ_TOKEN_HEX + 1],
                  User *out);
sq_err auth_session_user(Db *db, const char *token, int64_t now, User *out);
sq_err auth_logout(Db *db, const char *token);

#endif
