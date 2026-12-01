/* queue.c - FIFO queue computations */
#include "queue.h"

int queue_people_ahead(const Ticket *t, size_t n, int64_t ticket_id)
{
    size_t i;
    long idx = -1;
    int ahead = 0;

    if (t == NULL) return -1;
    for (i = 0; i < n; i++)
        if (t[i].id == ticket_id) { idx = (long)i; break; }
    if (idx < 0 || t[idx].status != TS_WAITING) return -1;
    for (i = 0; i < n; i++)
        if (t[i].status == TS_WAITING && t[i].number < t[idx].number)
            ahead++;
    return ahead;
}

double queue_estimated_wait(int ahead, double avg_minutes)
{
    if (ahead <= 0 || avg_minutes <= 0.0) return 0.0;
    return (double)ahead * avg_minutes;
}

alert_level queue_alert_level(ticket_status status, int ahead)
{
    if (status == TS_CALLED) return ALERT_YOUR_TURN;
    if (status != TS_WAITING || ahead < 0) return ALERT_NONE;
    if (ahead <= 1) return ALERT_ONE_AHEAD;
    if (ahead == 2) return ALERT_TWO_AHEAD;
    return ALERT_NONE;
}

const char *queue_alert_str(alert_level a)
{
    switch (a) {
    case ALERT_TWO_AHEAD: return "two_ahead";
    case ALERT_ONE_AHEAD: return "one_ahead";
    case ALERT_YOUR_TURN: return "your_turn";
    default:              return "none";
    }
}

int queue_compute_view(const Ticket *t, size_t n, int64_t ticket_id,
                       double avg_minutes, TicketView *out)
{
    size_t i;
    long idx = -1;

    if (t == NULL || out == NULL) return -1;
    for (i = 0; i < n; i++)
        if (t[i].id == ticket_id) { idx = (long)i; break; }
    if (idx < 0) return -1;

    out->ahead = 0;
    out->position = 0;
    out->wait_minutes = 0.0;
    if (t[idx].status == TS_WAITING) {
        out->ahead = queue_people_ahead(t, n, ticket_id);
        out->position = out->ahead + 1;
        out->wait_minutes = queue_estimated_wait(out->ahead, avg_minutes);
    }
    out->alert = queue_alert_level(t[idx].status, out->ahead);
    return 0;
}

long queue_next_fifo(const Ticket *t, size_t n)
{
    size_t i;
    long best = -1;

    if (t == NULL) return -1;
    for (i = 0; i < n; i++) {
        if (t[i].status != TS_WAITING) continue;
        if (best < 0 || t[i].number < t[best].number) best = (long)i;
    }
    return best;
}

long queue_current(const Ticket *t, size_t n)
{
    size_t i;
    if (t == NULL) return -1;
    for (i = 0; i < n; i++)
        if (t[i].status == TS_CALLED || t[i].status == TS_IN_SERVICE)
            return (long)i;
    return -1;
}

double queue_new_average(double old_avg, long prev_count, double duration_min)
{
    if (duration_min < 0.0) duration_min = 0.0;
    if (prev_count <= 0) return duration_min;
    return (old_avg * (double)prev_count + duration_min) / (double)(prev_count + 1);
}
