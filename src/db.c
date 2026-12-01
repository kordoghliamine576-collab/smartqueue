/* db.c - SQLite persistence layer (prepared statements only) */
#include "db.h"

#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "schema_sql.h"   /* generated from schema.sql by the Makefile */

struct Db {
    sqlite3 *conn;
    pthread_mutex_t lock;
};

/* ------------------------------------------------------------------ */
/* helpers                                                            */

static void copy_text(char *dst, size_t cap, const unsigned char *src)
{
    if (cap == 0) return;
    if (src == NULL) { dst[0] = '\0'; return; }
    strncpy(dst, (const char *)src, cap - 1);
    dst[cap - 1] = '\0';
}

static sq_err prepare(Db *db, const char *sql, sqlite3_stmt **st)
{
    if (sqlite3_prepare_v2(db->conn, sql, -1, st, NULL) != SQLITE_OK) {
        fprintf(stderr, "db: prepare failed: %s\n", sqlite3_errmsg(db->conn));
        *st = NULL;
        return SQ_ERR_INTERNAL;
    }
    return SQ_OK;
}

static sq_err exec_simple(Db *db, const char *sql)
{
    char *err = NULL;
    if (sqlite3_exec(db->conn, sql, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "db: %s: %s\n", sql, err ? err : "?");
        sqlite3_free(err);
        return SQ_ERR_INTERNAL;
    }
    return SQ_OK;
}

static int is_constraint(int rc)
{
    return (rc & 0xff) == SQLITE_CONSTRAINT;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                          */

Db *db_open(const char *path)
{
    Db *db;
    pthread_mutexattr_t attr;
    char *err = NULL;

    if (path == NULL || path[0] == '\0') {
        fprintf(stderr, "db: empty database path\n");
        return NULL;
    }
    db = calloc(1, sizeof(*db));
    if (db == NULL) {
        fprintf(stderr, "db: out of memory\n");
        return NULL;
    }
    if (pthread_mutexattr_init(&attr) != 0) { free(db); return NULL; }
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    if (pthread_mutex_init(&db->lock, &attr) != 0) {
        pthread_mutexattr_destroy(&attr);
        free(db);
        return NULL;
    }
    pthread_mutexattr_destroy(&attr);

    if (sqlite3_open_v2(path, &db->conn,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                        SQLITE_OPEN_FULLMUTEX, NULL) != SQLITE_OK) {
        fprintf(stderr, "db: cannot open '%s': %s\n", path,
                db->conn ? sqlite3_errmsg(db->conn) : "out of memory");
        sqlite3_close(db->conn);
        pthread_mutex_destroy(&db->lock);
        free(db);
        return NULL;
    }
    sqlite3_busy_timeout(db->conn, 5000);
    /* WAL is not available for in-memory databases; ignore its result. */
    sqlite3_exec(db->conn, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
    if (sqlite3_exec(db->conn, SCHEMA_SQL, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "db: schema error: %s\n", err ? err : "?");
        sqlite3_free(err);
        sqlite3_close(db->conn);
        pthread_mutex_destroy(&db->lock);
        free(db);
        return NULL;
    }
    return db;
}

void db_close(Db *db)
{
    if (db == NULL) return;
    sqlite3_close(db->conn);
    pthread_mutex_destroy(&db->lock);
    free(db);
}

void db_lock(Db *db)   { pthread_mutex_lock(&db->lock); }
void db_unlock(Db *db) { pthread_mutex_unlock(&db->lock); }

sq_err db_begin(Db *db)    { return exec_simple(db, "BEGIN IMMEDIATE;"); }
sq_err db_commit(Db *db)   { return exec_simple(db, "COMMIT;"); }
void   db_rollback(Db *db)
{
    if (!sqlite3_get_autocommit(db->conn))
        sqlite3_exec(db->conn, "ROLLBACK;", NULL, NULL, NULL);
}

/* ------------------------------------------------------------------ */
/* users                                                              */

sq_err db_user_create(Db *db, const char *email, const char *hash,
                      const char *role, int64_t *id_out)
{
    sqlite3_stmt *st;
    sq_err r;
    int rc;

    db_lock(db);
    r = prepare(db, "INSERT INTO users (email, password_hash, role) "
                    "VALUES (?, ?, ?);", &st);
    if (r == SQ_OK) {
        sqlite3_bind_text(st, 1, email, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, hash, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, role, -1, SQLITE_TRANSIENT);
        rc = sqlite3_step(st);
        if (rc == SQLITE_DONE) {
            if (id_out) *id_out = sqlite3_last_insert_rowid(db->conn);
        } else if (is_constraint(rc) ||
                   is_constraint(sqlite3_extended_errcode(db->conn))) {
            r = SQ_ERR_CONFLICT;
        } else {
            r = SQ_ERR_INTERNAL;
        }
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

static sq_err user_query(Db *db, const char *sql, const char *email,
                         int64_t id, User *out)
{
    sqlite3_stmt *st;
    sq_err r;
    int rc;

    db_lock(db);
    r = prepare(db, sql, &st);
    if (r == SQ_OK) {
        if (email) sqlite3_bind_text(st, 1, email, -1, SQLITE_TRANSIENT);
        else       sqlite3_bind_int64(st, 1, id);
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            out->id = sqlite3_column_int64(st, 0);
            copy_text(out->email, sizeof(out->email), sqlite3_column_text(st, 1));
            copy_text(out->password_hash, sizeof(out->password_hash),
                      sqlite3_column_text(st, 2));
            copy_text(out->role, sizeof(out->role), sqlite3_column_text(st, 3));
        } else {
            r = rc == SQLITE_DONE ? SQ_ERR_NOT_FOUND : SQ_ERR_INTERNAL;
        }
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

sq_err db_user_by_email(Db *db, const char *email, User *out)
{
    return user_query(db, "SELECT id, email, password_hash, role FROM users "
                          "WHERE email = ?;", email, 0, out);
}

sq_err db_user_by_id(Db *db, int64_t id, User *out)
{
    return user_query(db, "SELECT id, email, password_hash, role FROM users "
                          "WHERE id = ?;", NULL, id, out);
}

/* ------------------------------------------------------------------ */
/* sessions                                                           */

sq_err db_session_create(Db *db, const char *token_hash, int64_t user_id,
                         int64_t expires_at)
{
    sqlite3_stmt *st;
    sq_err r;

    db_lock(db);
    r = prepare(db, "INSERT INTO sessions (token_hash, user_id, expires_at) "
                    "VALUES (?, ?, ?);", &st);
    if (r == SQ_OK) {
        sqlite3_bind_text(st, 1, token_hash, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, user_id);
        sqlite3_bind_int64(st, 3, expires_at);
        if (sqlite3_step(st) != SQLITE_DONE) r = SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

sq_err db_session_user(Db *db, const char *token_hash, int64_t now,
                       int64_t *user_id)
{
    sqlite3_stmt *st;
    sq_err r;
    int rc;

    db_lock(db);
    r = prepare(db, "SELECT user_id FROM sessions "
                    "WHERE token_hash = ? AND expires_at > ?;", &st);
    if (r == SQ_OK) {
        sqlite3_bind_text(st, 1, token_hash, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, now);
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) *user_id = sqlite3_column_int64(st, 0);
        else r = rc == SQLITE_DONE ? SQ_ERR_UNAUTHORIZED : SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

static sq_err exec_bind_text_or_int(Db *db, const char *sql,
                                    const char *text, int64_t val)
{
    sqlite3_stmt *st;
    sq_err r;

    db_lock(db);
    r = prepare(db, sql, &st);
    if (r == SQ_OK) {
        if (text) sqlite3_bind_text(st, 1, text, -1, SQLITE_TRANSIENT);
        else      sqlite3_bind_int64(st, 1, val);
        if (sqlite3_step(st) != SQLITE_DONE) r = SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

sq_err db_session_delete(Db *db, const char *token_hash)
{
    return exec_bind_text_or_int(db, "DELETE FROM sessions WHERE token_hash = ?;",
                                 token_hash, 0);
}

sq_err db_session_purge(Db *db, int64_t now)
{
    return exec_bind_text_or_int(db, "DELETE FROM sessions WHERE expires_at <= ?;",
                                 NULL, now);
}

/* ------------------------------------------------------------------ */
/* services                                                           */

static void read_service(sqlite3_stmt *st, Service *s)
{
    s->id = sqlite3_column_int64(st, 0);
    s->owner_id = sqlite3_column_int64(st, 1);
    copy_text(s->name, sizeof(s->name), sqlite3_column_text(st, 2));
    s->average_duration = sqlite3_column_double(st, 3);
    s->last_number = sqlite3_column_int64(st, 4);
    s->waiting = 0;
}

#define SERVICE_COLS "id, owner_id, name, average_duration, last_number"

sq_err db_service_create(Db *db, int64_t owner_id, const char *name,
                         int64_t *id_out)
{
    sqlite3_stmt *st;
    sq_err r;
    int rc;

    db_lock(db);
    r = prepare(db, "INSERT INTO services (owner_id, name) VALUES (?, ?);", &st);
    if (r == SQ_OK) {
        sqlite3_bind_int64(st, 1, owner_id);
        sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
        rc = sqlite3_step(st);
        if (rc == SQLITE_DONE) {
            if (id_out) *id_out = sqlite3_last_insert_rowid(db->conn);
        } else {
            r = is_constraint(rc) ? SQ_ERR_CONFLICT : SQ_ERR_INTERNAL;
        }
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

sq_err db_service_rename(Db *db, int64_t id, const char *name)
{
    sqlite3_stmt *st;
    sq_err r;

    db_lock(db);
    r = prepare(db, "UPDATE services SET name = ? WHERE id = ?;", &st);
    if (r == SQ_OK) {
        sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, id);
        if (sqlite3_step(st) != SQLITE_DONE) r = SQ_ERR_INTERNAL;
        else if (sqlite3_changes(db->conn) == 0) r = SQ_ERR_NOT_FOUND;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

static sq_err service_one(Db *db, const char *sql, int64_t key, Service *out)
{
    sqlite3_stmt *st;
    sq_err r;
    int rc;

    db_lock(db);
    r = prepare(db, sql, &st);
    if (r == SQ_OK) {
        sqlite3_bind_int64(st, 1, key);
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) read_service(st, out);
        else r = rc == SQLITE_DONE ? SQ_ERR_NOT_FOUND : SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

sq_err db_service_get(Db *db, int64_t id, Service *out)
{
    return service_one(db, "SELECT " SERVICE_COLS " FROM services WHERE id = ?;",
                       id, out);
}

sq_err db_service_by_owner(Db *db, int64_t owner_id, Service *out)
{
    return service_one(db, "SELECT " SERVICE_COLS " FROM services "
                           "WHERE owner_id = ?;", owner_id, out);
}

sq_err db_service_list(Db *db, Service **out, size_t *n)
{
    sqlite3_stmt *st;
    sq_err r;
    Service *arr = NULL, *tmp;
    size_t len = 0, cap = 0;
    int rc;

    *out = NULL;
    *n = 0;
    db_lock(db);
    r = prepare(db, "SELECT s.id, s.owner_id, s.name, s.average_duration, "
                    "s.last_number, (SELECT COUNT(*) FROM tickets t "
                    "WHERE t.service_id = s.id AND t.status = 'waiting') "
                    "FROM services s ORDER BY s.name COLLATE NOCASE, s.id;", &st);
    if (r == SQ_OK) {
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            if (len == cap) {
                cap = cap ? cap * 2 : 8;
                tmp = realloc(arr, cap * sizeof(*arr));
                if (tmp == NULL) { r = SQ_ERR_INTERNAL; break; }
                arr = tmp;
            }
            read_service(st, &arr[len]);
            arr[len].waiting = (long)sqlite3_column_int64(st, 5);
            len++;
        }
        if (r == SQ_OK && rc != SQLITE_DONE) r = SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    if (r != SQ_OK) { free(arr); return r; }
    *out = arr;
    *n = len;
    return SQ_OK;
}

sq_err db_service_set_average(Db *db, int64_t id, double avg)
{
    sqlite3_stmt *st;
    sq_err r;

    db_lock(db);
    r = prepare(db, "UPDATE services SET average_duration = ? WHERE id = ?;", &st);
    if (r == SQ_OK) {
        sqlite3_bind_double(st, 1, avg);
        sqlite3_bind_int64(st, 2, id);
        if (sqlite3_step(st) != SQLITE_DONE) r = SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

/* ------------------------------------------------------------------ */
/* tickets                                                            */

#define TICKET_COLS "id, service_id, client_id, number, status, created_at, " \
                    "COALESCE(started_at, 0), COALESCE(ended_at, 0)"

static void read_ticket(sqlite3_stmt *st, Ticket *t)
{
    t->id = sqlite3_column_int64(st, 0);
    t->service_id = sqlite3_column_int64(st, 1);
    t->client_id = sqlite3_column_int64(st, 2);
    t->number = sqlite3_column_int64(st, 3);
    t->status = ticket_status_parse((const char *)sqlite3_column_text(st, 4));
    t->created_at = sqlite3_column_int64(st, 5);
    t->started_at = sqlite3_column_int64(st, 6);
    t->ended_at = sqlite3_column_int64(st, 7);
}

sq_err db_ticket_create(Db *db, int64_t service_id, int64_t client_id,
                        int64_t now, Ticket *out)
{
    sqlite3_stmt *st = NULL;
    sq_err r;
    int rc;
    int64_t number = 0;

    db_lock(db);
    r = db_begin(db);
    if (r != SQ_OK) { db_unlock(db); return r; }

    /* 1. reserve the next consecutive number for this service */
    r = prepare(db, "UPDATE services SET last_number = last_number + 1 "
                    "WHERE id = ? RETURNING last_number;", &st);
    if (r == SQ_OK) {
        sqlite3_bind_int64(st, 1, service_id);
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) number = sqlite3_column_int64(st, 0);
        else r = rc == SQLITE_DONE ? SQ_ERR_NOT_FOUND : SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }

    /* 2. append the ticket at the end of the queue */
    if (r == SQ_OK) {
        r = prepare(db, "INSERT INTO tickets (service_id, client_id, number, "
                        "status, created_at) VALUES (?, ?, ?, 'waiting', ?);", &st);
        if (r == SQ_OK) {
            sqlite3_bind_int64(st, 1, service_id);
            sqlite3_bind_int64(st, 2, client_id);
            sqlite3_bind_int64(st, 3, number);
            sqlite3_bind_int64(st, 4, now);
            rc = sqlite3_step(st);
            if (rc != SQLITE_DONE)
                r = is_constraint(rc) ? SQ_ERR_CONFLICT : SQ_ERR_INTERNAL;
            else if (out) {
                out->id = sqlite3_last_insert_rowid(db->conn);
                out->service_id = service_id;
                out->client_id = client_id;
                out->number = number;
                out->status = TS_WAITING;
                out->created_at = now;
                out->started_at = 0;
                out->ended_at = 0;
            }
            sqlite3_finalize(st);
        }
    }

    if (r == SQ_OK) r = db_commit(db);
    if (r != SQ_OK) db_rollback(db);
    db_unlock(db);
    return r;
}

sq_err db_ticket_get(Db *db, int64_t id, Ticket *out)
{
    sqlite3_stmt *st;
    sq_err r;
    int rc;

    db_lock(db);
    r = prepare(db, "SELECT " TICKET_COLS " FROM tickets WHERE id = ?;", &st);
    if (r == SQ_OK) {
        sqlite3_bind_int64(st, 1, id);
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) read_ticket(st, out);
        else r = rc == SQLITE_DONE ? SQ_ERR_NOT_FOUND : SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

static sq_err ticket_list(Db *db, const char *sql, int64_t key, int limit,
                          Ticket **out, size_t *n)
{
    sqlite3_stmt *st;
    sq_err r;
    Ticket *arr = NULL, *tmp;
    size_t len = 0, cap = 0;
    int rc;

    *out = NULL;
    *n = 0;
    db_lock(db);
    r = prepare(db, sql, &st);
    if (r == SQ_OK) {
        sqlite3_bind_int64(st, 1, key);
        if (limit > 0) sqlite3_bind_int(st, 2, limit);
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            if (len == cap) {
                cap = cap ? cap * 2 : 16;
                tmp = realloc(arr, cap * sizeof(*arr));
                if (tmp == NULL) { r = SQ_ERR_INTERNAL; break; }
                arr = tmp;
            }
            read_ticket(st, &arr[len++]);
        }
        if (r == SQ_OK && rc != SQLITE_DONE) r = SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    if (r != SQ_OK) { free(arr); return r; }
    *out = arr;
    *n = len;
    return SQ_OK;
}

sq_err db_tickets_active(Db *db, int64_t service_id, Ticket **out, size_t *n)
{
    return ticket_list(db, "SELECT " TICKET_COLS " FROM tickets "
                           "WHERE service_id = ? AND status IN "
                           "('waiting', 'called', 'in_service') ORDER BY number;",
                       service_id, 0, out, n);
}

sq_err db_tickets_history(Db *db, int64_t service_id, int limit,
                          Ticket **out, size_t *n)
{
    return ticket_list(db, "SELECT " TICKET_COLS " FROM tickets "
                           "WHERE service_id = ? AND status IN "
                           "('done', 'cancelled', 'absent') "
                           "ORDER BY COALESCE(ended_at, created_at) DESC, id DESC "
                           "LIMIT ?;",
                       service_id, limit > 0 ? limit : SQ_HISTORY_LIMIT, out, n);
}

sq_err db_tickets_all(Db *db, int64_t service_id, Ticket **out, size_t *n)
{
    return ticket_list(db, "SELECT " TICKET_COLS " FROM tickets "
                           "WHERE service_id = ? ORDER BY number;",
                       service_id, 0, out, n);
}

sq_err db_tickets_of_client(Db *db, int64_t client_id, Ticket **out, size_t *n)
{
    return ticket_list(db, "SELECT " TICKET_COLS " FROM tickets "
                           "WHERE client_id = ? AND status IN "
                           "('waiting', 'called', 'in_service') ORDER BY id;",
                       client_id, 0, out, n);
}

sq_err db_ticket_set_status(Db *db, int64_t id, ticket_status from,
                            ticket_status to, int64_t started_at,
                            int64_t ended_at)
{
    sqlite3_stmt *st;
    sq_err r;

    db_lock(db);
    r = prepare(db, "UPDATE tickets SET status = ?, "
                    "started_at = CASE WHEN ? > 0 THEN ? ELSE started_at END, "
                    "ended_at = CASE WHEN ? > 0 THEN ? ELSE ended_at END "
                    "WHERE id = ? AND status = ?;", &st);
    if (r == SQ_OK) {
        sqlite3_bind_text(st, 1, ticket_status_str(to), -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, started_at);
        sqlite3_bind_int64(st, 3, started_at);
        sqlite3_bind_int64(st, 4, ended_at);
        sqlite3_bind_int64(st, 5, ended_at);
        sqlite3_bind_int64(st, 6, id);
        sqlite3_bind_text(st, 7, ticket_status_str(from), -1, SQLITE_STATIC);
        if (sqlite3_step(st) != SQLITE_DONE) r = SQ_ERR_INTERNAL;
        else if (sqlite3_changes(db->conn) == 0) r = SQ_ERR_CONFLICT;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}

sq_err db_count_done(Db *db, int64_t service_id, long *count)
{
    sqlite3_stmt *st;
    sq_err r;

    db_lock(db);
    r = prepare(db, "SELECT COUNT(*) FROM tickets "
                    "WHERE service_id = ? AND status = 'done';", &st);
    if (r == SQ_OK) {
        sqlite3_bind_int64(st, 1, service_id);
        if (sqlite3_step(st) == SQLITE_ROW)
            *count = (long)sqlite3_column_int64(st, 0);
        else
            r = SQ_ERR_INTERNAL;
        sqlite3_finalize(st);
    }
    db_unlock(db);
    return r;
}
