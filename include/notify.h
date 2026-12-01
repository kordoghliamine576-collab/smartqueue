/* notify.h - live updates and alerts over WebSocket (/ws).
 * Each socket is bound to the logged-in user at handshake time; messages
 * are only ever sent to the user they concern. */
#ifndef SQ_NOTIFY_H
#define SQ_NOTIFY_H

#include "civetweb.h"
#include "db.h"
#include "ticket.h"

void notify_attach(struct mg_context *ctx, Db *db);
void notify_shutdown(void);

/* Recompute every active ticket of the service and push the changes
 * (EF-05, EF-07). `changed` (may be NULL) is the ticket that just changed;
 * if it left the queue its owner still gets its final status. */
void notify_service_changed(int64_t service_id, const Ticket *changed);

/* A service was created or renamed: clients refresh their list. */
void notify_services_list_changed(void);

#endif
