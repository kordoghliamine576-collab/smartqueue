/* common.h - shared limits and error codes for SmartQueue */
#ifndef SQ_COMMON_H
#define SQ_COMMON_H

#include <stddef.h>
#include <stdint.h>

#define SQ_MAX_BODY        8192   /* max HTTP request body (bytes) */
#define SQ_MAX_EMAIL       254
#define SQ_MIN_PASSWORD    8
#define SQ_MAX_PASSWORD    128
#define SQ_MAX_NAME        100    /* service name */
#define SQ_MAX_CODE        128    /* activation code */
#define SQ_ROLE_LEN        16
#define SQ_HASH_LEN        128    /* == crypto_pwhash_STRBYTES */
#define SQ_TOKEN_HEX       64     /* 32 random bytes as hex */
#define SQ_DEFAULT_AVG     5.0    /* minutes, until the first "done" ticket */
#define SQ_HISTORY_LIMIT   50     /* history rows returned to the dashboard */

/* Error codes shared by every module. Mapped to HTTP statuses in routes.c */
typedef enum {
    SQ_OK = 0,
    SQ_ERR_BAD_REQUEST,   /* 400 */
    SQ_ERR_UNAUTHORIZED,  /* 401 */
    SQ_ERR_FORBIDDEN,     /* 403 */
    SQ_ERR_NOT_FOUND,     /* 404 */
    SQ_ERR_CONFLICT,      /* 409 */
    SQ_ERR_TOO_MANY,      /* 429 */
    SQ_ERR_INTERNAL       /* 500 */
} sq_err;

const char *sq_err_message(sq_err e);

#endif
