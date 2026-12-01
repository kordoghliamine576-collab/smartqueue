/* routes.h - HTTP JSON API (CivetWeb request handler on /api/) */
#ifndef SQ_ROUTES_H
#define SQ_ROUTES_H

#include "cJSON.h"
#include "civetweb.h"
#include "db.h"
#include "service.h"

typedef struct {
    Db *db;
    const char *activation_code;   /* SERVICE_ACTIVATION_CODE */
    int cookie_secure;             /* add "Secure" to the session cookie */
    int trust_proxy;               /* use X-Forwarded-For for the client IP */
} AppConfig;

void routes_attach(struct mg_context *ctx, const AppConfig *cfg);

/* Reads the session cookie of a request and resolves the user. */
sq_err routes_current_user(const struct mg_connection *conn, Db *db, User *out);

/* JSON builders shared with notify.c (NULL on allocation failure). */
cJSON *json_ticket(const Ticket *t);
cJSON *json_client_ticket(const ClientTicket *ct);
cJSON *json_service(const Service *s);
cJSON *json_queue(const QueueSnapshot *q);

#endif
