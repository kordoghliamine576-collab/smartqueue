/* test_db.c - tests of the SQLite layer and business rules (no HTTP).
 * Uses a temporary database file that is deleted at the end. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "service.h"
#include "test_util.h"

static char g_path[512];

static void remove_db(void)
{
    char p[600];
    unlink(g_path);
    snprintf(p, sizeof(p), "%s-wal", g_path); unlink(p);
    snprintf(p, sizeof(p), "%s-shm", g_path); unlink(p);
}

static Db *fresh_db(void)
{
    remove_db();
    return db_open(g_path);
}

static User make_user(Db *db, const char *email, const char *role)
{
    User u;
    memset(&u, 0, sizeof(u));
    CHECK(db_user_create(db, email, "x-hash", role, &u.id) == SQ_OK);
    CHECK(db_user_by_id(db, u.id, &u) == SQ_OK);
    return u;
}

static Service make_service(Db *db, const User *owner, const char *name)
{
    Service s;
    memset(&s, 0, sizeof(s));
    CHECK(svc_upsert_service(db, owner, name, &s) == SQ_OK);
    return s;
}

/* Reads up to 100 client e-mails from the dataset; generates them if the
 * file is missing (a missing file must never crash the tests). */
static int load_dataset(char emails[100][64])
{
    FILE *f = fopen("tests/data/tickets_100.csv", "r");
    char line[256];
    int n = 0, seq;
    char email[64];

    if (f != NULL) {
        if (fgets(line, sizeof(line), f) == NULL) { fclose(f); f = NULL; }
    }
    if (f != NULL) {
        while (n < 100 && fgets(line, sizeof(line), f) != NULL) {
            if (sscanf(line, "%d,%63[^,]", &seq, email) == 2) {
                memcpy(emails[n], email, sizeof(email));
                n++;
            }
        }
        fclose(f);
    }
    for (; n < 100; n++) snprintf(emails[n], 64, "gen%03d@example.test", n + 1);
    return n;
}

/* EF-01: 100 tickets, consecutive unique numbers. */
static void test_hundred_tickets(void)
{
    Db *db = fresh_db();
    User owner, clients[100];
    Service s;
    ClientTicket ct;
    char emails[100][64];
    int seen[101] = { 0 }, i, dup = 0;

    CHECK(db != NULL);
    if (db == NULL) return;
    load_dataset(emails);
    owner = make_user(db, "clinic@example.test", "service");
    s = make_service(db, &owner, "Clinique Centrale");
    for (i = 0; i < 100; i++) {
        clients[i] = make_user(db, emails[i], "client");
        CHECK(svc_take_ticket(db, &clients[i], s.id, 1000 + i, &ct) == SQ_OK);
        CHECK(ct.ticket.number == i + 1);            /* appended at the end */
        CHECK(ct.view.ahead == i && ct.view.position == i + 1);
        if (ct.ticket.number >= 1 && ct.ticket.number <= 100) {
            if (seen[ct.ticket.number]++) dup++;
        }
    }
    CHECK(dup == 0);
    for (i = 1; i <= 100; i++) CHECK(seen[i] == 1);
    CHECK(db_service_get(db, s.id, &s) == SQ_OK && s.last_number == 100);
    db_close(db);
}

/* EF-01 under concurrency: 4 connections x 25 tickets on the same file. */
struct worker_arg { int base; int ok; };

static void *worker(void *p)
{
    struct worker_arg *a = p;
    Db *db = db_open(g_path);
    int i;
    User u;
    char email[64];
    Ticket t;

    a->ok = 0;
    if (db == NULL) return NULL;
    for (i = 0; i < 25; i++) {
        snprintf(email, sizeof(email), "w%d-%d@example.test", a->base, i);
        if (db_user_create(db, email, "h", "client", &u.id) != SQ_OK) continue;
        if (db_ticket_create(db, 1, u.id, 1, &t) == SQ_OK) a->ok++;
    }
    db_close(db);
    return NULL;
}

static void test_concurrent_numbers(void)
{
    Db *db = fresh_db();
    User owner;
    pthread_t th[4];
    struct worker_arg args[4];
    Ticket *active = NULL;
    size_t n = 0, i;
    int total = 0, k;

    CHECK(db != NULL);
    if (db == NULL) return;
    owner = make_user(db, "svc@example.test", "service");
    make_service(db, &owner, "Banque");
    for (k = 0; k < 4; k++) {
        args[k].base = k;
        pthread_create(&th[k], NULL, worker, &args[k]);
    }
    for (k = 0; k < 4; k++) { pthread_join(th[k], NULL); total += args[k].ok; }
    CHECK(total == 100);
    CHECK(db_tickets_active(db, 1, &active, &n) == SQ_OK);
    CHECK(n == 100);
    for (i = 0; i < n; i++) CHECK(active[i].number == (int64_t)i + 1);
    free(active);
    db_close(db);
}

/* EF-02, EF-06, EF-08, EF-11 */
static void test_fifo_workflow(void)
{
    Db *db = fresh_db();
    User owner, c[5];
    Service s;
    ClientTicket ct[5], v;
    Ticket t;
    char email[64];
    int i;

    CHECK(db != NULL);
    if (db == NULL) return;
    owner = make_user(db, "mairie@example.test", "service");
    s = make_service(db, &owner, "Mairie");
    CHECK(svc_call_next(db, &owner, s.id, 10, &t) == SQ_ERR_NOT_FOUND); /* empty */
    for (i = 0; i < 5; i++) {
        snprintf(email, sizeof(email), "c%d@example.test", i);
        c[i] = make_user(db, email, "client");
        CHECK(svc_take_ticket(db, &c[i], s.id, 100 + i, &ct[i]) == SQ_OK);
    }
    /* one active ticket per client per service */
    CHECK(svc_take_ticket(db, &c[0], s.id, 200, &v) == SQ_ERR_CONFLICT);

    /* client 2 (number 2) cancels -> leaves the queue immediately */
    CHECK(svc_cancel(db, &c[1], ct[1].ticket.id, 300, &t) == SQ_OK);
    CHECK(t.status == TS_CANCELLED);
    CHECK(svc_ticket_view(db, &c[4], ct[4].ticket.id, &v) == SQ_OK);
    CHECK(v.view.ahead == 3 && fabs(v.view.wait_minutes - 15.0) < 1e-9);
    CHECK(svc_cancel(db, &c[1], ct[1].ticket.id, 301, &t) == SQ_ERR_CONFLICT);

    /* call: number 1 */
    CHECK(svc_call_next(db, &owner, s.id, 400, &t) == SQ_OK && t.number == 1);
    CHECK(svc_call_next(db, &owner, s.id, 401, &t) == SQ_ERR_CONFLICT); /* busy */
    CHECK(svc_cancel(db, &c[0], ct[0].ticket.id, 402, &t) == SQ_ERR_CONFLICT);
    CHECK(svc_ticket_view(db, &c[0], ct[0].ticket.id, &v) == SQ_OK);
    CHECK(v.ticket.status == TS_CALLED && v.view.alert == ALERT_YOUR_TURN);
    CHECK(svc_done(db, &owner, ct[0].ticket.id, 403, &t) == SQ_ERR_CONFLICT);
    CHECK(svc_start(db, &owner, ct[0].ticket.id, 1000, &t) == SQ_OK);
    CHECK(t.status == TS_IN_SERVICE && t.started_at == 1000);
    CHECK(svc_call_next(db, &owner, s.id, 1001, &t) == SQ_ERR_CONFLICT);
    CHECK(svc_done(db, &owner, ct[0].ticket.id, 1600, &t) == SQ_OK);  /* 10 min */
    CHECK(db_service_get(db, s.id, &s) == SQ_OK);
    CHECK(fabs(s.average_duration - 10.0) < 1e-9);                 /* EF-12 */

    /* next skips the cancelled number 2 -> number 3, who is absent */
    CHECK(svc_call_next(db, &owner, s.id, 1700, &t) == SQ_OK && t.number == 3);
    CHECK(svc_absent(db, &owner, t.id, 1800, &t) == SQ_OK && t.status == TS_ABSENT);
    /* counter is free again -> number 4 */
    CHECK(svc_call_next(db, &owner, s.id, 1900, &t) == SQ_OK && t.number == 4);
    CHECK(svc_start(db, &owner, t.id, 2000, &t) == SQ_OK);
    CHECK(svc_done(db, &owner, t.id, 3200, &t) == SQ_OK);           /* 20 min */
    CHECK(db_service_get(db, s.id, &s) == SQ_OK);
    CHECK(fabs(s.average_duration - 15.0) < 1e-9);

    /* client 5 is now first: wait = 0, alert one_ahead */
    CHECK(svc_ticket_view(db, &c[4], ct[4].ticket.id, &v) == SQ_OK);
    CHECK(v.view.position == 1 && v.view.ahead == 0);
    CHECK(v.view.alert == ALERT_ONE_AHEAD);

    /* after cancelling, the client may take a new ticket (new number) */
    CHECK(svc_take_ticket(db, &c[1], s.id, 4000, &v) == SQ_OK && v.ticket.number == 6);
    db_close(db);
}

/* Role and ownership checks */
static void test_permissions(void)
{
    Db *db = fresh_db();
    User a, b, c1, c2;
    Service sa, sb;
    ClientTicket ct, v;
    Ticket t;
    QueueSnapshot q;

    CHECK(db != NULL);
    if (db == NULL) return;
    a = make_user(db, "a@example.test", "service");
    b = make_user(db, "b@example.test", "service");
    c1 = make_user(db, "c1@example.test", "client");
    c2 = make_user(db, "c2@example.test", "client");
    sa = make_service(db, &a, "A");
    sb = make_service(db, &b, "B");

    CHECK(svc_upsert_service(db, &c1, "Nope", &sa) == SQ_ERR_FORBIDDEN);
    CHECK(svc_upsert_service(db, &a, "", &sa) == SQ_ERR_BAD_REQUEST);
    CHECK(svc_upsert_service(db, &a, "   ", &sa) == SQ_ERR_BAD_REQUEST);
    CHECK(svc_upsert_service(db, &a, "bad\nname", &sa) == SQ_ERR_BAD_REQUEST);
    CHECK(svc_upsert_service(db, &a, "A renamed", &sa) == SQ_OK);   /* rename */
    CHECK(strcmp(sa.name, "A renamed") == 0);

    CHECK(svc_take_ticket(db, &a, sa.id, 1, &ct) == SQ_ERR_FORBIDDEN);
    CHECK(svc_take_ticket(db, &c1, 9999, 1, &ct) == SQ_ERR_NOT_FOUND);
    CHECK(svc_take_ticket(db, &c1, sa.id, 1, &ct) == SQ_OK);
    CHECK(svc_ticket_view(db, &c2, ct.ticket.id, &v) == SQ_ERR_NOT_FOUND);
    CHECK(svc_ticket_view(db, &a, ct.ticket.id, &v) == SQ_ERR_FORBIDDEN);
    CHECK(svc_cancel(db, &c2, ct.ticket.id, 2, &t) == SQ_ERR_NOT_FOUND);
    CHECK(svc_call_next(db, &c1, sa.id, 2, &t) == SQ_ERR_FORBIDDEN);
    CHECK(svc_call_next(db, &b, sa.id, 2, &t) == SQ_ERR_FORBIDDEN);
    CHECK(svc_queue(db, &b, sa.id, &q) == SQ_ERR_FORBIDDEN);
    CHECK(svc_call_next(db, &a, sa.id, 2, &t) == SQ_OK);
    CHECK(svc_start(db, &b, t.id, 3, &t) == SQ_ERR_FORBIDDEN);
    CHECK(svc_absent(db, &c1, ct.ticket.id, 3, &t) == SQ_ERR_FORBIDDEN);
    CHECK(svc_start(db, &a, 424242, 3, &t) == SQ_ERR_NOT_FOUND);
    (void)sb;
    db_close(db);
}

/* EF-16: independent queues; EF-09 snapshot */
static void test_independent_services(void)
{
    Db *db = fresh_db();
    User a, b, c1, c2;
    Service sa, sb;
    ClientTicket t1, t2, t3, v;
    Ticket t;
    QueueSnapshot q;

    CHECK(db != NULL);
    if (db == NULL) return;
    a = make_user(db, "a@example.test", "service");
    b = make_user(db, "b@example.test", "service");
    c1 = make_user(db, "c1@example.test", "client");
    c2 = make_user(db, "c2@example.test", "client");
    sa = make_service(db, &a, "A");
    sb = make_service(db, &b, "B");
    CHECK(svc_take_ticket(db, &c1, sa.id, 1, &t1) == SQ_OK && t1.ticket.number == 1);
    CHECK(svc_take_ticket(db, &c1, sb.id, 1, &t2) == SQ_OK && t2.ticket.number == 1);
    CHECK(svc_take_ticket(db, &c2, sb.id, 2, &t3) == SQ_OK && t3.ticket.number == 2);

    CHECK(svc_call_next(db, &a, sa.id, 3, &t) == SQ_OK && t.id == t1.ticket.id);
    CHECK(svc_ticket_view(db, &c1, t2.ticket.id, &v) == SQ_OK);
    CHECK(v.ticket.status == TS_WAITING && v.view.position == 1);
    CHECK(svc_queue(db, &b, sb.id, &q) == SQ_OK);
    CHECK(q.n_active == 2 && q.current == -1 && q.n_history == 0);
    svc_queue_free(&q);

    CHECK(svc_absent(db, &a, t1.ticket.id, 4, &t) == SQ_OK);
    CHECK(svc_queue(db, &a, sa.id, &q) == SQ_OK);
    CHECK(q.n_active == 0 && q.n_history == 1 && q.history[0].status == TS_ABSENT);
    svc_queue_free(&q);
    db_close(db);
}

/* EF-10: data survives closing and reopening the database */
static void test_persistence(void)
{
    Db *db = fresh_db();
    User a, c;
    Service s;
    ClientTicket ct;
    Service *list = NULL;
    size_t n = 0;

    CHECK(db != NULL);
    if (db == NULL) return;
    CHECK(db_service_list(db, &list, &n) == SQ_OK && n == 0);   /* empty DB */
    free(list);
    a = make_user(db, "p@example.test", "service");
    c = make_user(db, "pc@example.test", "client");
    s = make_service(db, &a, "Poste");
    CHECK(svc_take_ticket(db, &c, s.id, 5, &ct) == SQ_OK);
    CHECK(db_session_create(db, "abc", c.id, 100) == SQ_OK);
    db_close(db);

    db = db_open(g_path);
    CHECK(db != NULL);
    if (db == NULL) return;
    CHECK(db_user_by_email(db, "P@EXAMPLE.TEST", &a) == SQ_OK);  /* NOCASE */
    CHECK(db_service_list(db, &list, &n) == SQ_OK && n == 1);
    CHECK(n == 1 && strcmp(list[0].name, "Poste") == 0 && list[0].waiting == 1);
    free(list);
    CHECK(svc_ticket_view(db, &c, ct.ticket.id, &ct) == SQ_OK);
    CHECK(ct.ticket.number == 1 && ct.ticket.status == TS_WAITING);
    {
        int64_t uid = 0;
        CHECK(db_session_user(db, "abc", 50, &uid) == SQ_OK && uid == c.id);
        CHECK(db_session_user(db, "abc", 100, &uid) == SQ_ERR_UNAUTHORIZED);
        CHECK(db_session_purge(db, 200) == SQ_OK);
    }
    CHECK(db_user_create(db, "p@example.test", "h", "client", NULL) == SQ_ERR_CONFLICT);
    CHECK(db_user_create(db, "x@example.test", "h", "admin", NULL) != SQ_OK);
    db_close(db);
}

static void test_bad_paths(void)
{
    CHECK(db_open("") == NULL);
    CHECK(db_open(NULL) == NULL);
    CHECK(db_open("/nonexistent-dir/xyz/db.sqlite") == NULL);
}

int main(void)
{
    const char *tmp = getenv("TMPDIR");
    snprintf(g_path, sizeof(g_path), "%s/sq_test_%ld.db",
             tmp && tmp[0] ? tmp : "/tmp", (long)getpid());
    printf("== test_db (%s) ==\n", g_path);
    RUN(test_hundred_tickets);
    RUN(test_concurrent_numbers);
    RUN(test_fifo_workflow);
    RUN(test_permissions);
    RUN(test_independent_services);
    RUN(test_persistence);
    RUN(test_bad_paths);
    remove_db();
    return REPORT();
}
