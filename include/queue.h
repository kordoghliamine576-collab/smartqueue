/* queue.h - FIFO queue computations (pure logic, no HTTP, no database).
 * All functions work on an unordered array of tickets of ONE service. */
#ifndef SQ_QUEUE_H
#define SQ_QUEUE_H

#include <stddef.h>
#include "common.h"
#include "ticket.h"

typedef enum {
    ALERT_NONE = 0,
    ALERT_TWO_AHEAD = 1,   /* exactly 2 people ahead */
    ALERT_ONE_AHEAD = 2,   /* 1 (or 0) people ahead, still waiting */
    ALERT_YOUR_TURN = 3    /* ticket has been called */
} alert_level;

typedef struct {
    int position;          /* 1-based position among waiting tickets, 0 if not waiting */
    int ahead;             /* waiting tickets before this one */
    double wait_minutes;   /* ahead x average duration */
    alert_level alert;
} TicketView;

/* Number of WAITING tickets with a smaller number; -1 if the ticket is
 * not in the array or is not waiting. */
int queue_people_ahead(const Ticket *t, size_t n, int64_t ticket_id);

/* EF-04: N_ahead x D_average (never negative). */
double queue_estimated_wait(int ahead, double avg_minutes);

/* EF-05 thresholds. */
alert_level queue_alert_level(ticket_status status, int ahead);
const char *queue_alert_str(alert_level a);

/* Fill a view for one ticket. Returns 0, or -1 if the ticket is unknown. */
int queue_compute_view(const Ticket *t, size_t n, int64_t ticket_id,
                       double avg_minutes, TicketView *out);

/* EF-02: index of the next ticket to call (lowest number still waiting),
 * or -1 when nobody is waiting. Cancelled tickets are never selected. */
long queue_next_fifo(const Ticket *t, size_t n);

/* One counter per service: busy while a ticket is called or in service.
 * Returns the index of that ticket or -1. */
long queue_current(const Ticket *t, size_t n);

/* ------------------------------------------------------------------ */
/* Linked-list FIFO queue of waiting tickets                          */
/*                                                                    */
/*   head -> [N°3] -> [N°4] -> [N°7] -> NULL                          */
/*                              ^ tail                                */
/* Each node owns a copy of the ticket. enqueue at the tail and       */
/* dequeue at the head are O(1); removing a cancelled ticket unlinks  */
/* one node without shifting anything.                                */

typedef struct WaitNode {
    Ticket ticket;
    struct WaitNode *next;
} WaitNode;

typedef struct {
    WaitNode *head;      /* next ticket to call */
    WaitNode *tail;      /* last arrived */
    size_t size;
} WaitQueue;

void wq_init(WaitQueue *q);
int  wq_enqueue(WaitQueue *q, const Ticket *t);       /* 0, -1 if out of memory */
int  wq_insert_sorted(WaitQueue *q, const Ticket *t); /* keeps number order */
int  wq_dequeue(WaitQueue *q, Ticket *out);           /* 0, -1 if empty */
const Ticket *wq_front(const WaitQueue *q);           /* NULL if empty */
int  wq_remove(WaitQueue *q, int64_t ticket_id);      /* 1 removed, 0 absent */
int  wq_position(const WaitQueue *q, int64_t ticket_id); /* 1-based, 0 absent */
/* Builds the queue from the WAITING tickets of an array (any order). */
int  wq_build(WaitQueue *q, const Ticket *t, size_t n);
void wq_free(WaitQueue *q);                           /* frees every node */

/* EF-12: mean of all real durations. prev_count = number of completed
 * tickets already included in old_avg (0 => old_avg is the default). */
double queue_new_average(double old_avg, long prev_count, double duration_min);

#endif
