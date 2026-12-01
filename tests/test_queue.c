/* test_queue.c - unit tests for the pure queue/ticket logic (no DB, no HTTP) */
#include <math.h>
#include <string.h>

#include "queue.h"
#include "test_util.h"

static void make_queue(Ticket *t, size_t n)
{
    size_t i;
    memset(t, 0, n * sizeof(*t));
    for (i = 0; i < n; i++) {
        t[i].id = (int64_t)(100 + i);
        t[i].service_id = 1;
        t[i].client_id = (int64_t)(1000 + i);
        t[i].number = (int64_t)(i + 1);
        t[i].status = TS_WAITING;
    }
}

static void test_status_names(void)
{
    int i;
    for (i = 0; i < (int)TS_INVALID; i++)
        CHECK(ticket_status_parse(ticket_status_str((ticket_status)i)) == (ticket_status)i);
    CHECK(ticket_status_parse("bogus") == TS_INVALID);
    CHECK(ticket_status_parse(NULL) == TS_INVALID);
    CHECK(strcmp(ticket_status_label(TS_WAITING), "En attente") == 0);
    CHECK(strcmp(ticket_status_label(TS_CALLED), "En cours d'appel") == 0);
    CHECK(strcmp(ticket_status_label(TS_IN_SERVICE), "En cours de traitement") == 0);
    CHECK(strcmp(ticket_status_label(TS_DONE), "Terminé") == 0);
    CHECK(strcmp(ticket_status_label(TS_CANCELLED), "Annulé") == 0);
    CHECK(strcmp(ticket_status_label(TS_ABSENT), "Absent") == 0);
}

static void test_transitions(void)
{
    /* allowed[from][to] */
    static const int allowed[6][6] = {
        /*            W  C  S  D  X  A */
        /* W */     { 0, 1, 0, 0, 1, 0 },
        /* C */     { 0, 0, 1, 0, 0, 1 },
        /* S */     { 0, 0, 0, 1, 0, 0 },
        /* D */     { 0, 0, 0, 0, 0, 0 },
        /* X */     { 0, 0, 0, 0, 0, 0 },
        /* A */     { 0, 0, 0, 0, 0, 0 },
    };
    int f, t;
    for (f = 0; f < 6; f++)
        for (t = 0; t < 6; t++)
            CHECK(ticket_can_transition((ticket_status)f, (ticket_status)t) == allowed[f][t]);
    CHECK(ticket_is_active(TS_WAITING) && ticket_is_active(TS_CALLED) &&
          ticket_is_active(TS_IN_SERVICE));
    CHECK(!ticket_is_active(TS_DONE) && !ticket_is_active(TS_CANCELLED) &&
          !ticket_is_active(TS_ABSENT));
}

static void test_fifo(void)
{
    Ticket q[10];
    int expected[] = { 1, 3, 4, 6, 7, 8, 9, 10 };
    size_t k = 0;
    long idx;

    make_queue(q, 10);
    q[1].status = TS_CANCELLED;   /* number 2 */
    q[4].status = TS_CANCELLED;   /* number 5 */
    /* call everyone in order: strictly increasing, cancelled skipped */
    while ((idx = queue_next_fifo(q, 10)) >= 0) {
        CHECK(k < 8 && q[idx].number == expected[k]);
        CHECK(queue_current(q, 10) == -1);
        q[idx].status = TS_CALLED;
        CHECK(queue_current(q, 10) == idx);
        q[idx].status = TS_DONE;
        k++;
    }
    CHECK(k == 8);
    CHECK(queue_next_fifo(q, 0) == -1);
    CHECK(queue_next_fifo(NULL, 3) == -1);

    /* FIFO is by number even if the array is not sorted */
    make_queue(q, 3);
    q[0].number = 30; q[1].number = 10; q[2].number = 20;
    CHECK(queue_next_fifo(q, 3) == 1);
}

static void test_wait_formula(void)
{
    Ticket q[6];
    TicketView v;

    CHECK(fabs(queue_estimated_wait(0, 5.0)) < 1e-9);
    CHECK(fabs(queue_estimated_wait(3, 5.0) - 15.0) < 1e-9);
    CHECK(fabs(queue_estimated_wait(4, 2.5) - 10.0) < 1e-9);
    CHECK(fabs(queue_estimated_wait(-1, 5.0)) < 1e-9);

    make_queue(q, 6);
    q[0].status = TS_IN_SERVICE;     /* number 1 at the counter */
    q[2].status = TS_CANCELLED;      /* number 3 cancelled */
    /* ticket number 6 (id 105): waiting before it = 2,4,5 -> 3 */
    CHECK(queue_people_ahead(q, 6, 105) == 3);
    CHECK(queue_compute_view(q, 6, 105, 4.0, &v) == 0);
    CHECK(v.ahead == 3 && v.position == 4);
    CHECK(fabs(v.wait_minutes - 12.0) < 1e-9);
    /* number 2 is first */
    CHECK(queue_compute_view(q, 6, 101, 4.0, &v) == 0);
    CHECK(v.ahead == 0 && v.position == 1 && fabs(v.wait_minutes) < 1e-9);
    /* non-waiting tickets have no position */
    CHECK(queue_people_ahead(q, 6, 100) == -1);
    CHECK(queue_compute_view(q, 6, 100, 4.0, &v) == 0 && v.position == 0);
    CHECK(queue_compute_view(q, 6, 999, 4.0, &v) == -1);
}

static void test_alert_thresholds(void)
{
    Ticket q[4];
    TicketView v;
    alert_level seen[8];
    int k = 0, i;
    long idx;

    CHECK(queue_alert_level(TS_WAITING, 5) == ALERT_NONE);
    CHECK(queue_alert_level(TS_WAITING, 3) == ALERT_NONE);
    CHECK(queue_alert_level(TS_WAITING, 2) == ALERT_TWO_AHEAD);
    CHECK(queue_alert_level(TS_WAITING, 1) == ALERT_ONE_AHEAD);
    CHECK(queue_alert_level(TS_WAITING, 0) == ALERT_ONE_AHEAD);
    CHECK(queue_alert_level(TS_CALLED, 0) == ALERT_YOUR_TURN);
    CHECK(queue_alert_level(TS_IN_SERVICE, 0) == ALERT_NONE);
    CHECK(queue_alert_level(TS_CANCELLED, 0) == ALERT_NONE);
    CHECK(strcmp(queue_alert_str(ALERT_TWO_AHEAD), "two_ahead") == 0);

    /* Simulation: the 4th client sees NONE -> TWO -> ONE -> ONE -> TURN */
    make_queue(q, 4);
    for (i = 0; i < 5; i++) {
        CHECK(queue_compute_view(q, 4, 103, 5.0, &v) == 0);
        seen[k++] = v.alert;
        if (v.alert == ALERT_YOUR_TURN) break;
        idx = queue_next_fifo(q, 4);
        q[idx].status = TS_CALLED;           /* call */
        if (q[idx].id != 103) q[idx].status = TS_DONE;
    }
    CHECK(k == 5);
    CHECK(seen[0] == ALERT_NONE);       /* 3 ahead */
    CHECK(seen[1] == ALERT_TWO_AHEAD);  /* 2 ahead */
    CHECK(seen[2] == ALERT_ONE_AHEAD);  /* 1 ahead */
    CHECK(seen[3] == ALERT_ONE_AHEAD);  /* next in line */
    CHECK(seen[4] == ALERT_YOUR_TURN);  /* called */

    /* A cancellation ahead moves the client up immediately (EF-07) */
    make_queue(q, 4);
    CHECK(queue_compute_view(q, 4, 103, 5.0, &v) == 0 && v.alert == ALERT_NONE);
    q[0].status = TS_CANCELLED;
    CHECK(queue_compute_view(q, 4, 103, 5.0, &v) == 0 && v.alert == ALERT_TWO_AHEAD);
    CHECK(v.ahead == 2 && fabs(v.wait_minutes - 10.0) < 1e-9);
}

static void test_average(void)
{
    double avg = SQ_DEFAULT_AVG;
    avg = queue_new_average(avg, 0, 10.0);   /* default replaced */
    CHECK(fabs(avg - 10.0) < 1e-9);
    avg = queue_new_average(avg, 1, 20.0);
    CHECK(fabs(avg - 15.0) < 1e-9);
    avg = queue_new_average(avg, 2, 3.0);
    CHECK(fabs(avg - 11.0) < 1e-9);
    CHECK(fabs(queue_new_average(4.0, 1, -3.0) - 2.0) < 1e-9);
}

int main(void)
{
    printf("== test_queue ==\n");
    RUN(test_status_names);
    RUN(test_transitions);
    RUN(test_fifo);
    RUN(test_wait_formula);
    RUN(test_alert_thresholds);
    RUN(test_average);
    return REPORT();
}
