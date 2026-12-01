/* queue.c - FIFO queue computations */
#include "queue.h"

#include <stdlib.h>

#include "search.h"

int queue_people_ahead(const Ticket *t, size_t n, int64_t ticket_id)
{
    size_t i;
    long idx;
    int ahead = 0;

    idx = search_linear_by_id(t, n, ticket_id);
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
    long idx;

    if (t == NULL || out == NULL) return -1;
    idx = search_linear_by_id(t, n, ticket_id);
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

/* ------------------------------------------------------------------ */
/* linked-list FIFO queue                                             */

void wq_init(WaitQueue *q)
{
    q->head = q->tail = NULL;
    q->size = 0;
}

static WaitNode *new_node(const Ticket *t)
{
    WaitNode *node = malloc(sizeof(*node));
    if (node == NULL) return NULL;
    node->ticket = *t;
    node->next = NULL;
    return node;
}

int wq_enqueue(WaitQueue *q, const Ticket *t)
{
    WaitNode *node = new_node(t);
    if (node == NULL) return -1;
    if (q->tail) q->tail->next = node;
    else q->head = node;
    q->tail = node;
    q->size++;
    return 0;
}

int wq_insert_sorted(WaitQueue *q, const Ticket *t)
{
    WaitNode *node, *prev;

    /* fast path: tickets usually arrive in increasing order */
    if (q->tail == NULL || q->tail->ticket.number <= t->number)
        return wq_enqueue(q, t);
    node = new_node(t);
    if (node == NULL) return -1;
    if (t->number < q->head->ticket.number) {          /* new head */
        node->next = q->head;
        q->head = node;
    } else {
        prev = q->head;
        while (prev->next && prev->next->ticket.number <= t->number)
            prev = prev->next;
        node->next = prev->next;
        prev->next = node;
    }
    q->size++;
    return 0;
}

int wq_dequeue(WaitQueue *q, Ticket *out)
{
    WaitNode *node = q->head;
    if (node == NULL) return -1;
    if (out) *out = node->ticket;
    q->head = node->next;
    if (q->head == NULL) q->tail = NULL;
    q->size--;
    free(node);
    return 0;
}

const Ticket *wq_front(const WaitQueue *q)
{
    return q->head ? &q->head->ticket : NULL;
}

int wq_remove(WaitQueue *q, int64_t ticket_id)
{
    WaitNode **link = &q->head;      /* pointer to the pointer to unlink */
    WaitNode *prev = NULL;

    while (*link != NULL) {
        WaitNode *node = *link;
        if (node->ticket.id == ticket_id) {
            *link = node->next;
            if (q->tail == node) q->tail = prev;
            q->size--;
            free(node);
            return 1;
        }
        prev = node;
        link = &node->next;
    }
    return 0;
}

int wq_position(const WaitQueue *q, int64_t ticket_id)
{
    const WaitNode *node;
    int pos = 1;
    for (node = q->head; node != NULL; node = node->next, pos++)
        if (node->ticket.id == ticket_id) return pos;
    return 0;
}

int wq_build(WaitQueue *q, const Ticket *t, size_t n)
{
    size_t i;
    wq_init(q);
    for (i = 0; i < n; i++) {
        if (t[i].status != TS_WAITING) continue;
        if (wq_insert_sorted(q, &t[i]) != 0) { wq_free(q); return -1; }
    }
    return 0;
}

void wq_free(WaitQueue *q)
{
    while (q->head != NULL) {
        WaitNode *next = q->head->next;
        free(q->head);
        q->head = next;
    }
    q->tail = NULL;
    q->size = 0;
}
