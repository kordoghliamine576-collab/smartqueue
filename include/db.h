/* db.h - SQLite persistence. Every query uses prepared statements.
 * A Db handle owns one connection and a recursive mutex, so it may be
 * shared between threads; db_lock()/db_unlock() let callers group several
 * calls into one critical section. */
#ifndef SQ_DB_H
#define SQ_DB_H

#include <stddef.h>
#include <stdint.h>
#include "common.h"
#include "ticket.h"

typedef struct Db Db;

typedef struct {
    int64_t id;
    char email[SQ_MAX_EMAIL + 1];
    char password_hash[SQ_HASH_LEN + 1];
    char role[SQ_ROLE_LEN];
} User;

typedef struct {
    int64_t id;
    int64_t owner_id;
    char name[SQ_MAX_NAME + 1];
    double average_duration;
    int64_t last_number;
    long waiting;          /* filled by db_service_list only */
} Service;

Db  *db_open(const char *path);   /* NULL on failure (message on stderr) */
void db_close(Db *db);
void db_lock(Db *db);
void db_unlock(Db *db);
sq_err db_begin(Db *db);          /* BEGIN IMMEDIATE */
sq_err db_commit(Db *db);
void   db_rollback(Db *db);

/* users */
sq_err db_user_create(Db *db, const char *email, const char *hash,
                      const char *role, int64_t *id_out);
sq_err db_user_by_email(Db *db, const char *email, User *out);
sq_err db_user_by_id(Db *db, int64_t id, User *out);

/* sessions */
sq_err db_session_create(Db *db, const char *token_hash, int64_t user_id,
                         int64_t expires_at);
sq_err db_session_user(Db *db, const char *token_hash, int64_t now,
                       int64_t *user_id);
sq_err db_session_delete(Db *db, const char *token_hash);
sq_err db_session_purge(Db *db, int64_t now);

/* services */
sq_err db_service_create(Db *db, int64_t owner_id, const char *name,
                         int64_t *id_out);
sq_err db_service_rename(Db *db, int64_t id, const char *name);
sq_err db_service_get(Db *db, int64_t id, Service *out);
sq_err db_service_by_owner(Db *db, int64_t owner_id, Service *out);
sq_err db_service_list(Db *db, Service **out, size_t *n);   /* free() */
sq_err db_service_set_average(Db *db, int64_t id, double avg);

/* tickets */
/* Atomically allocates the next consecutive number (own transaction).
 * SQ_ERR_CONFLICT if the client already has an active ticket there. */
sq_err db_ticket_create(Db *db, int64_t service_id, int64_t client_id,
                        int64_t now, Ticket *out);
sq_err db_ticket_get(Db *db, int64_t id, Ticket *out);
/* Active tickets (waiting, called, in service) of a service. free() */
sq_err db_tickets_active(Db *db, int64_t service_id, Ticket **out, size_t *n);
/* Finished tickets (done, cancelled, absent), most recent first. free() */
sq_err db_tickets_history(Db *db, int64_t service_id, int limit,
                          Ticket **out, size_t *n);
/* Every ticket of a service sorted by number (for binary search). free() */
sq_err db_tickets_all(Db *db, int64_t service_id, Ticket **out, size_t *n);
/* Active tickets of a client, all services. free() */
sq_err db_tickets_of_client(Db *db, int64_t client_id, Ticket **out, size_t *n);
/* Conditional update: only applies if the current status is `from`
 * (SQ_ERR_CONFLICT otherwise). started/ended: 0 = leave unchanged. */
sq_err db_ticket_set_status(Db *db, int64_t id, ticket_status from,
                            ticket_status to, int64_t started_at,
                            int64_t ended_at);
sq_err db_count_done(Db *db, int64_t service_id, long *count);

#endif
