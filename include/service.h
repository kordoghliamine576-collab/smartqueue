/* service.h - business operations: services and the ticket workflow.
 * Every function receives the acting user and checks role + ownership.
 * Independent of HTTP; uses db.c for storage and queue.c for computing. */
#ifndef SQ_SERVICE_H
#define SQ_SERVICE_H

#include "common.h"
#include "db.h"
#include "queue.h"

typedef struct {
    Service service;
    Ticket *active;        /* waiting/called/in service, by number */
    size_t n_active;
    Ticket *history;       /* done/cancelled/absent, most recent first */
    size_t n_history;
    long current;          /* index in active of the called/served ticket, -1 */
} QueueSnapshot;

/* A ticket as seen by its client. */
typedef struct {
    Ticket ticket;
    TicketView view;
    char service_name[SQ_MAX_NAME + 1];
    double average_duration;
} ClientTicket;

int svc_valid_name(const char *name);

/* Service accounts */
sq_err svc_upsert_service(Db *db, const User *u, const char *name, Service *out);
sq_err svc_my_service(Db *db, const User *u, Service *out);
sq_err svc_list_services(Db *db, const User *u, Service **out, size_t *n);
/* Services whose name contains `query` (case-insensitive). free() */
sq_err svc_search_services(Db *db, const User *u, const char *query,
                           Service **out, size_t *n);
sq_err svc_queue(Db *db, const User *u, int64_t service_id, QueueSnapshot *out);
void   svc_queue_free(QueueSnapshot *q);
sq_err svc_call_next(Db *db, const User *u, int64_t service_id, int64_t now,
                     Ticket *out);
sq_err svc_start(Db *db, const User *u, int64_t ticket_id, int64_t now, Ticket *out);
sq_err svc_done(Db *db, const User *u, int64_t ticket_id, int64_t now, Ticket *out);
sq_err svc_absent(Db *db, const User *u, int64_t ticket_id, int64_t now, Ticket *out);

/* Binary search of a ticket by its number (service owner only). */
sq_err svc_find_by_number(Db *db, const User *u, int64_t service_id,
                          int64_t number, ClientTicket *out);
/* Every ticket of the service, sorted by number (for the CSV export). */
sq_err svc_all_tickets(Db *db, const User *u, int64_t service_id,
                       Service *svc, Ticket **out, size_t *n);

/* Clients */
sq_err svc_take_ticket(Db *db, const User *u, int64_t service_id, int64_t now,
                       ClientTicket *out);
sq_err svc_ticket_view(Db *db, const User *u, int64_t ticket_id, ClientTicket *out);
sq_err svc_cancel(Db *db, const User *u, int64_t ticket_id, int64_t now,
                  Ticket *out);
sq_err svc_my_tickets(Db *db, const User *u, ClientTicket **out, size_t *n);

/* For live notifications: views of every active ticket of a service. */
sq_err svc_service_views(Db *db, int64_t service_id, ClientTicket **out, size_t *n);
/* View of any ticket (no permission check, used internally). */
sq_err svc_build_view(Db *db, const Ticket *t, ClientTicket *out);

#endif
