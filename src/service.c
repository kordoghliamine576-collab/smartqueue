/* service.c - business rules for services and tickets */
#include "service.h"

#include "search.h"

#include <stdlib.h>
#include <string.h>

const char *sq_err_message(sq_err e)
{
    switch (e) {
    case SQ_OK:               return "ok";
    case SQ_ERR_BAD_REQUEST:  return "Requête invalide";
    case SQ_ERR_UNAUTHORIZED: return "Non authentifié";
    case SQ_ERR_FORBIDDEN:    return "Accès refusé";
    case SQ_ERR_NOT_FOUND:    return "Introuvable";
    case SQ_ERR_CONFLICT:     return "Action impossible dans l'état actuel";
    case SQ_ERR_TOO_MANY:     return "Trop de tentatives, réessayez plus tard";
    default:                  return "Erreur interne";
    }
}

static int is_role(const User *u, const char *role)
{
    return u != NULL && strcmp(u->role, role) == 0;
}

int svc_valid_name(const char *name)
{
    size_t len, i;
    int visible = 0;

    if (name == NULL) return 0;
    len = strlen(name);
    if (len == 0 || len > SQ_MAX_NAME) return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f) return 0;   /* no control characters */
        if (c != ' ') visible = 1;
    }
    return visible;
}

/* ------------------------------------------------------------------ */
/* views                                                              */

sq_err svc_build_view(Db *db, const Ticket *t, ClientTicket *out)
{
    Service s;
    Ticket *active = NULL;
    size_t n = 0;
    sq_err r;

    memset(out, 0, sizeof(*out));
    out->ticket = *t;
    r = db_service_get(db, t->service_id, &s);
    if (r != SQ_OK) return r;
    memcpy(out->service_name, s.name, sizeof(out->service_name));
    out->average_duration = s.average_duration;

    r = db_tickets_active(db, t->service_id, &active, &n);
    if (r != SQ_OK) return r;
    if (queue_compute_view(active, n, t->id, s.average_duration, &out->view) != 0) {
        /* finished ticket: not in the active list */
        out->view.position = 0;
        out->view.ahead = 0;
        out->view.wait_minutes = 0.0;
        out->view.alert = ALERT_NONE;
    }
    free(active);
    return SQ_OK;
}

sq_err svc_service_views(Db *db, int64_t service_id, ClientTicket **out, size_t *n)
{
    Service s;
    Ticket *active = NULL;
    size_t cnt = 0, i;
    ClientTicket *views;
    WaitQueue q;
    const WaitNode *node;
    int pos;
    long k;
    sq_err r;

    *out = NULL;
    *n = 0;
    db_lock(db);
    r = db_service_get(db, service_id, &s);
    if (r == SQ_OK) r = db_tickets_active(db, service_id, &active, &cnt);
    db_unlock(db);
    if (r != SQ_OK) return r;
    if (cnt == 0) { free(active); return SQ_OK; }

    views = calloc(cnt, sizeof(*views));
    if (views == NULL || wq_build(&q, active, cnt) != 0) {
        free(views);
        free(active);
        return SQ_ERR_INTERNAL;
    }
    for (i = 0; i < cnt; i++) {
        views[i].ticket = active[i];
        memcpy(views[i].service_name, s.name, sizeof(views[i].service_name));
        views[i].average_duration = s.average_duration;
        views[i].view.alert = queue_alert_level(active[i].status, 0);
    }
    /* One walk of the linked list gives every position; the matching slot
     * of the number-sorted array is found by binary search. */
    for (node = q.head, pos = 1; node != NULL; node = node->next, pos++) {
        k = search_binary_by_number(active, cnt, node->ticket.number);
        if (k < 0) continue;
        views[k].view.position = pos;
        views[k].view.ahead = pos - 1;
        views[k].view.wait_minutes = queue_estimated_wait(pos - 1, s.average_duration);
        views[k].view.alert = queue_alert_level(TS_WAITING, pos - 1);
    }
    wq_free(&q);
    free(active);
    *out = views;
    *n = cnt;
    return SQ_OK;
}

/* ------------------------------------------------------------------ */
/* services                                                           */

sq_err svc_upsert_service(Db *db, const User *u, const char *name, Service *out)
{
    Service s;
    int64_t id = 0;
    sq_err r;

    if (!is_role(u, "service")) return SQ_ERR_FORBIDDEN;
    if (!svc_valid_name(name)) return SQ_ERR_BAD_REQUEST;

    db_lock(db);
    r = db_service_by_owner(db, u->id, &s);
    if (r == SQ_OK) {
        r = db_service_rename(db, s.id, name);
        id = s.id;
    } else if (r == SQ_ERR_NOT_FOUND) {
        r = db_service_create(db, u->id, name, &id);
    }
    if (r == SQ_OK) r = db_service_get(db, id, out);
    db_unlock(db);
    return r;
}

sq_err svc_my_service(Db *db, const User *u, Service *out)
{
    if (!is_role(u, "service")) return SQ_ERR_FORBIDDEN;
    return db_service_by_owner(db, u->id, out);
}

sq_err svc_list_services(Db *db, const User *u, Service **out, size_t *n)
{
    if (u == NULL) return SQ_ERR_UNAUTHORIZED;
    return db_service_list(db, out, n);
}

sq_err svc_search_services(Db *db, const User *u, const char *query,
                           Service **out, size_t *n)
{
    Service *all = NULL, *res;
    size_t cnt = 0, found, i, *idx;
    sq_err r;

    *out = NULL;
    *n = 0;
    r = svc_list_services(db, u, &all, &cnt);
    if (r != SQ_OK) return r;
    if (cnt == 0) { free(all); return SQ_OK; }
    idx = malloc(cnt * sizeof(*idx));
    if (idx == NULL) { free(all); return SQ_ERR_INTERNAL; }
    found = search_services(all, cnt, query, idx);
    res = malloc((found ? found : 1) * sizeof(*res));
    if (res == NULL) { free(idx); free(all); return SQ_ERR_INTERNAL; }
    for (i = 0; i < found; i++) res[i] = all[idx[i]];
    free(idx);
    free(all);
    *out = res;
    *n = found;
    return SQ_OK;
}

/* Loads the service and checks that `u` owns it. */
static sq_err owned_service(Db *db, const User *u, int64_t service_id, Service *s)
{
    sq_err r;
    if (!is_role(u, "service")) return SQ_ERR_FORBIDDEN;
    r = db_service_get(db, service_id, s);
    if (r != SQ_OK) return r;
    return s->owner_id == u->id ? SQ_OK : SQ_ERR_FORBIDDEN;
}

sq_err svc_queue(Db *db, const User *u, int64_t service_id, QueueSnapshot *out)
{
    sq_err r;

    memset(out, 0, sizeof(*out));
    out->current = -1;
    db_lock(db);
    r = owned_service(db, u, service_id, &out->service);
    if (r == SQ_OK) r = db_tickets_active(db, service_id, &out->active, &out->n_active);
    if (r == SQ_OK) r = db_tickets_history(db, service_id, SQ_HISTORY_LIMIT,
                                           &out->history, &out->n_history);
    db_unlock(db);
    if (r != SQ_OK) { svc_queue_free(out); return r; }
    out->current = queue_current(out->active, out->n_active);
    return SQ_OK;
}

void svc_queue_free(QueueSnapshot *q)
{
    if (q == NULL) return;
    free(q->active);
    free(q->history);
    q->active = q->history = NULL;
    q->n_active = q->n_history = 0;
}

sq_err svc_call_next(Db *db, const User *u, int64_t service_id, int64_t now,
                     Ticket *out)
{
    Service s;
    Ticket *active = NULL;
    size_t n = 0;
    WaitQueue q;
    const Ticket *next;
    sq_err r;

    (void)now;
    db_lock(db);
    r = owned_service(db, u, service_id, &s);
    if (r == SQ_OK) r = db_tickets_active(db, service_id, &active, &n);
    if (r == SQ_OK && queue_current(active, n) >= 0) r = SQ_ERR_CONFLICT;  /* counter busy */
    if (r == SQ_OK && wq_build(&q, active, n) != 0) r = SQ_ERR_INTERNAL;
    if (r == SQ_OK) {
        next = wq_front(&q);                     /* EF-02: head of the FIFO */
        if (next == NULL) {
            r = SQ_ERR_NOT_FOUND;                /* nobody waiting */
        } else {
            r = db_ticket_set_status(db, next->id, TS_WAITING, TS_CALLED, 0, 0);
            if (r == SQ_OK) {
                *out = *next;
                out->status = TS_CALLED;
            }
        }
        wq_free(&q);
    }
    db_unlock(db);
    free(active);
    return r;
}

sq_err svc_all_tickets(Db *db, const User *u, int64_t service_id,
                       Service *svc, Ticket **out, size_t *n)
{
    sq_err r;
    *out = NULL;
    *n = 0;
    db_lock(db);
    r = owned_service(db, u, service_id, svc);
    if (r == SQ_OK) r = db_tickets_all(db, service_id, out, n);
    db_unlock(db);
    return r;
}

sq_err svc_find_by_number(Db *db, const User *u, int64_t service_id,
                          int64_t number, ClientTicket *out)
{
    Service s;
    Ticket *all = NULL;
    size_t n = 0;
    long k;
    sq_err r;

    r = svc_all_tickets(db, u, service_id, &s, &all, &n);
    if (r != SQ_OK) return r;
    k = search_binary_by_number(all, n, number);    /* O(log n) */
    if (k < 0) {
        r = SQ_ERR_NOT_FOUND;
    } else {
        memset(out, 0, sizeof(*out));
        out->ticket = all[k];
        memcpy(out->service_name, s.name, sizeof(out->service_name));
        out->average_duration = s.average_duration;
        /* all[] is sorted by number: same counting rule as for clients */
        queue_compute_view(all, n, all[k].id, s.average_duration, &out->view);
    }
    free(all);
    return r;
}

/* Common part of start/done/absent: ownership + state machine. */
static sq_err service_transition(Db *db, const User *u, int64_t ticket_id,
                                 ticket_status to, int64_t now, Ticket *out)
{
    Ticket t;
    Service s;
    long done_count = 0;
    double duration;
    sq_err r;

    db_lock(db);
    r = db_ticket_get(db, ticket_id, &t);
    if (r == SQ_OK) r = owned_service(db, u, t.service_id, &s);
    if (r == SQ_OK && !ticket_can_transition(t.status, to)) r = SQ_ERR_CONFLICT;
    if (r == SQ_OK && to == TS_DONE) r = db_count_done(db, s.id, &done_count);
    if (r == SQ_OK) {
        r = db_ticket_set_status(db, t.id, t.status, to,
                                 to == TS_IN_SERVICE ? now : 0,
                                 to == TS_IN_SERVICE ? 0 : now);
    }
    if (r == SQ_OK) {
        t.status = to;
        if (to == TS_IN_SERVICE) t.started_at = now;
        else t.ended_at = now;
        if (to == TS_DONE) {
            /* EF-12: recompute the average from real durations */
            duration = (double)(t.ended_at - t.started_at) / 60.0;
            r = db_service_set_average(db, s.id,
                    queue_new_average(s.average_duration, done_count, duration));
        }
        *out = t;
    }
    db_unlock(db);
    return r;
}

sq_err svc_start(Db *db, const User *u, int64_t ticket_id, int64_t now, Ticket *out)
{
    return service_transition(db, u, ticket_id, TS_IN_SERVICE, now, out);
}

sq_err svc_done(Db *db, const User *u, int64_t ticket_id, int64_t now, Ticket *out)
{
    return service_transition(db, u, ticket_id, TS_DONE, now, out);
}

sq_err svc_absent(Db *db, const User *u, int64_t ticket_id, int64_t now, Ticket *out)
{
    return service_transition(db, u, ticket_id, TS_ABSENT, now, out);
}

/* ------------------------------------------------------------------ */
/* clients                                                            */

sq_err svc_take_ticket(Db *db, const User *u, int64_t service_id, int64_t now,
                       ClientTicket *out)
{
    Ticket t;
    sq_err r;

    if (!is_role(u, "client")) return SQ_ERR_FORBIDDEN;
    db_lock(db);
    r = db_ticket_create(db, service_id, u->id, now, &t);
    if (r == SQ_OK) r = svc_build_view(db, &t, out);
    db_unlock(db);
    return r;
}

/* Clients only see their own tickets; others are reported as not found. */
static sq_err owned_ticket(Db *db, const User *u, int64_t ticket_id, Ticket *t)
{
    sq_err r;
    if (!is_role(u, "client")) return SQ_ERR_FORBIDDEN;
    r = db_ticket_get(db, ticket_id, t);
    if (r != SQ_OK) return r;
    return t->client_id == u->id ? SQ_OK : SQ_ERR_NOT_FOUND;
}

sq_err svc_ticket_view(Db *db, const User *u, int64_t ticket_id, ClientTicket *out)
{
    Ticket t;
    sq_err r;

    db_lock(db);
    r = owned_ticket(db, u, ticket_id, &t);
    if (r == SQ_OK) r = svc_build_view(db, &t, out);
    db_unlock(db);
    return r;
}

sq_err svc_cancel(Db *db, const User *u, int64_t ticket_id, int64_t now,
                  Ticket *out)
{
    Ticket t;
    sq_err r;

    db_lock(db);
    r = owned_ticket(db, u, ticket_id, &t);
    if (r == SQ_OK && !ticket_can_transition(t.status, TS_CANCELLED))
        r = SQ_ERR_CONFLICT;
    if (r == SQ_OK)
        r = db_ticket_set_status(db, t.id, TS_WAITING, TS_CANCELLED, 0, now);
    if (r == SQ_OK) {
        t.status = TS_CANCELLED;
        t.ended_at = now;
        *out = t;
    }
    db_unlock(db);
    return r;
}

sq_err svc_my_tickets(Db *db, const User *u, ClientTicket **out, size_t *n)
{
    Ticket *list = NULL;
    size_t cnt = 0, i;
    ClientTicket *views;
    sq_err r;

    *out = NULL;
    *n = 0;
    if (!is_role(u, "client")) return SQ_ERR_FORBIDDEN;
    db_lock(db);
    r = db_tickets_of_client(db, u->id, &list, &cnt);
    if (r != SQ_OK || cnt == 0) { db_unlock(db); free(list); return r; }
    views = calloc(cnt, sizeof(*views));
    if (views == NULL) r = SQ_ERR_INTERNAL;
    for (i = 0; r == SQ_OK && i < cnt; i++)
        r = svc_build_view(db, &list[i], &views[i]);
    db_unlock(db);
    free(list);
    if (r != SQ_OK) { free(views); return r; }
    *out = views;
    *n = cnt;
    return SQ_OK;
}
