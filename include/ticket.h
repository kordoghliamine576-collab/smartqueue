/* ticket.h - ticket statuses and allowed transitions (pure logic, no I/O) */
#ifndef SQ_TICKET_H
#define SQ_TICKET_H

#include <stdint.h>

typedef enum {
    TS_WAITING = 0,   /* En attente */
    TS_CALLED,        /* En cours d'appel */
    TS_IN_SERVICE,    /* En cours de traitement */
    TS_DONE,          /* Terminé */
    TS_CANCELLED,     /* Annulé */
    TS_ABSENT,        /* Absent */
    TS_INVALID
} ticket_status;

typedef struct {
    int64_t id;
    int64_t service_id;
    int64_t client_id;
    int64_t number;
    ticket_status status;
    int64_t created_at;   /* unix seconds */
    int64_t started_at;   /* 0 when unset */
    int64_t ended_at;     /* 0 when unset */
} Ticket;

const char *ticket_status_str(ticket_status s);    /* DB/API identifier */
const char *ticket_status_label(ticket_status s);  /* French label */
ticket_status ticket_status_parse(const char *s);  /* TS_INVALID on error */
int ticket_is_active(ticket_status s);             /* waiting/called/in service */
int ticket_can_transition(ticket_status from, ticket_status to);

#endif
