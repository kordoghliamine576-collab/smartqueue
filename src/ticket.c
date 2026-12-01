/* ticket.c - ticket status names and the state machine */
#include "ticket.h"
#include <string.h>

static const char *const NAMES[] = {
    "waiting", "called", "in_service", "done", "cancelled", "absent"
};
static const char *const LABELS[] = {
    "En attente", "En cours d'appel", "En cours de traitement",
    "Terminé", "Annulé", "Absent"
};

const char *ticket_status_str(ticket_status s)
{
    if ((int)s < 0 || s >= TS_INVALID) return "invalid";
    return NAMES[s];
}

const char *ticket_status_label(ticket_status s)
{
    if ((int)s < 0 || s >= TS_INVALID) return "Invalide";
    return LABELS[s];
}

ticket_status ticket_status_parse(const char *s)
{
    int i;
    if (s == NULL) return TS_INVALID;
    for (i = 0; i < (int)TS_INVALID; i++)
        if (strcmp(s, NAMES[i]) == 0) return (ticket_status)i;
    return TS_INVALID;
}

int ticket_is_active(ticket_status s)
{
    return s == TS_WAITING || s == TS_CALLED || s == TS_IN_SERVICE;
}

/* waiting -> called | cancelled ; called -> in_service | absent ;
 * in_service -> done. Everything else is refused. */
int ticket_can_transition(ticket_status from, ticket_status to)
{
    switch (from) {
    case TS_WAITING:    return to == TS_CALLED || to == TS_CANCELLED;
    case TS_CALLED:     return to == TS_IN_SERVICE || to == TS_ABSENT;
    case TS_IN_SERVICE: return to == TS_DONE;
    default:            return 0;
    }
}
