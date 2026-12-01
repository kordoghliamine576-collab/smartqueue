/* notify.c - WebSocket live updates and alerts */
#include "notify.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "queue.h"
#include "routes.h"
#include "service.h"

typedef struct {
    struct mg_connection *conn;   /* set once the socket is ready */
    User user;
} WsClient;

typedef struct {
    int64_t ticket_id;
    alert_level level;            /* highest level already pushed */
} AlertMark;

static Db *g_db;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static WsClient **g_clients;
static size_t g_nclients, g_capclients;
static AlertMark *g_marks;
static size_t g_nmarks, g_capmarks;

/* ------------------------------------------------------------------ */
/* low-level helpers (g_lock held by the caller)                      */

static void send_text(struct mg_connection *conn, const char *text)
{
    if (conn != NULL && text != NULL)
        (void)mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_TEXT, text, strlen(text));
}

/* Serialises and frees `msg`, sends it to every socket of user_id. */
static void send_to_user(int64_t user_id, cJSON *msg)
{
    char *text;
    size_t i;

    if (msg == NULL) return;
    text = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    if (text == NULL) return;
    for (i = 0; i < g_nclients; i++)
        if (g_clients[i]->conn && g_clients[i]->user.id == user_id)
            send_text(g_clients[i]->conn, text);
    cJSON_free(text);
}

static cJSON *typed(const char *type)
{
    cJSON *m = cJSON_CreateObject();
    if (m && !cJSON_AddStringToObject(m, "type", type)) {
        cJSON_Delete(m);
        return NULL;
    }
    return m;
}

static cJSON *ticket_update_msg(const ClientTicket *ct)
{
    cJSON *m = typed("ticket_update");
    cJSON *t = json_client_ticket(ct);
    if (m == NULL || t == NULL) { cJSON_Delete(m); cJSON_Delete(t); return NULL; }
    cJSON_AddItemToObject(m, "ticket", t);
    return m;
}

static cJSON *alert_msg(const ClientTicket *ct)
{
    char text[256];
    cJSON *m = typed("alert");
    long num = (long)ct->ticket.number;

    if (m == NULL) return NULL;
    switch (ct->view.alert) {
    case ALERT_TWO_AHEAD:
        snprintf(text, sizeof(text), "Plus que 2 personnes devant vous "
                 "(ticket n°%ld, %s).", num, ct->service_name);
        break;
    case ALERT_ONE_AHEAD:
        if (ct->view.ahead == 0)
            snprintf(text, sizeof(text), "Vous êtes le prochain "
                     "(ticket n°%ld, %s).", num, ct->service_name);
        else
            snprintf(text, sizeof(text), "Plus qu'une personne devant vous "
                     "(ticket n°%ld, %s).", num, ct->service_name);
        break;
    case ALERT_YOUR_TURN:
        snprintf(text, sizeof(text), "C'est votre tour ! Présentez-vous au "
                 "guichet (ticket n°%ld, %s).", num, ct->service_name);
        break;
    default:
        cJSON_Delete(m);
        return NULL;
    }
    if (!cJSON_AddStringToObject(m, "level", queue_alert_str(ct->view.alert)) ||
        !cJSON_AddNumberToObject(m, "ticket_id", (double)ct->ticket.id) ||
        !cJSON_AddNumberToObject(m, "service_id", (double)ct->ticket.service_id) ||
        !cJSON_AddNumberToObject(m, "number", (double)ct->ticket.number) ||
        !cJSON_AddStringToObject(m, "message", text)) {
        cJSON_Delete(m);
        return NULL;
    }
    return m;
}

static AlertMark *mark_find(int64_t ticket_id, int create)
{
    size_t i;
    AlertMark *tmp;

    for (i = 0; i < g_nmarks; i++)
        if (g_marks[i].ticket_id == ticket_id) return &g_marks[i];
    if (!create) return NULL;
    if (g_nmarks == g_capmarks) {
        size_t cap = g_capmarks ? g_capmarks * 2 : 64;
        tmp = realloc(g_marks, cap * sizeof(*tmp));
        if (tmp == NULL) return NULL;
        g_marks = tmp;
        g_capmarks = cap;
    }
    g_marks[g_nmarks].ticket_id = ticket_id;
    g_marks[g_nmarks].level = ALERT_NONE;
    return &g_marks[g_nmarks++];
}

static void mark_remove(int64_t ticket_id)
{
    size_t i;
    for (i = 0; i < g_nmarks; i++) {
        if (g_marks[i].ticket_id == ticket_id) {
            g_marks[i] = g_marks[--g_nmarks];
            return;
        }
    }
}

static int user_connected(int64_t user_id)
{
    size_t i;
    for (i = 0; i < g_nclients; i++)
        if (g_clients[i]->conn && g_clients[i]->user.id == user_id) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* public API                                                         */

void notify_service_changed(int64_t service_id, const Ticket *changed)
{
    ClientTicket *views = NULL, final_view;
    size_t n = 0, i;
    Service s;
    User owner;
    QueueSnapshot q;
    cJSON *qmsg = NULL, *qjson;
    int have_final = 0, have_queue = 0;
    AlertMark *mk;

    if (g_db == NULL) return;
    /* gather everything from the database first (DB lock), then send
     * (notify lock): the two locks are never held together. */
    if (svc_service_views(g_db, service_id, &views, &n) != SQ_OK) return;
    if (changed && !ticket_is_active(changed->status) &&
        svc_build_view(g_db, changed, &final_view) == SQ_OK)
        have_final = 1;
    if (db_service_get(g_db, service_id, &s) == SQ_OK &&
        db_user_by_id(g_db, s.owner_id, &owner) == SQ_OK &&
        svc_queue(g_db, &owner, service_id, &q) == SQ_OK) {
        have_queue = 1;
        qmsg = typed("queue_update");
        qjson = json_queue(&q);
        if (qmsg && qjson) cJSON_AddItemToObject(qmsg, "queue", qjson);
        else { cJSON_Delete(qmsg); cJSON_Delete(qjson); qmsg = NULL; }
        svc_queue_free(&q);
    }

    pthread_mutex_lock(&g_lock);
    for (i = 0; i < n; i++) {
        const ClientTicket *ct = &views[i];
        mk = mark_find(ct->ticket.id, 1);
        if (mk && ct->view.alert > mk->level) {
            /* only remember alerts that reached an open page */
            if (user_connected(ct->ticket.client_id)) {
                send_to_user(ct->ticket.client_id, alert_msg(ct));
                mk->level = ct->view.alert;
            }
        }
        send_to_user(ct->ticket.client_id, ticket_update_msg(ct));
    }
    if (have_final) {
        send_to_user(final_view.ticket.client_id, ticket_update_msg(&final_view));
        mark_remove(final_view.ticket.id);
    }
    if (have_queue) send_to_user(s.owner_id, qmsg);
    else cJSON_Delete(qmsg);
    pthread_mutex_unlock(&g_lock);
    free(views);
}

void notify_services_list_changed(void)
{
    size_t i;
    pthread_mutex_lock(&g_lock);
    for (i = 0; i < g_nclients; i++)
        if (g_clients[i]->conn && strcmp(g_clients[i]->user.role, "client") == 0)
            send_text(g_clients[i]->conn, "{\"type\":\"services_changed\"}");
    pthread_mutex_unlock(&g_lock);
}

/* ------------------------------------------------------------------ */
/* CivetWeb WebSocket callbacks                                       */

/* Rejects cross-site sockets: Origin must match Host when present. */
static int origin_ok(const struct mg_connection *conn)
{
    const char *origin = mg_get_header(conn, "Origin");
    const char *host = mg_get_header(conn, "Host");
    const char *p;

    if (origin == NULL) return 1;            /* non-browser client */
    if (host == NULL) return 0;
    p = strstr(origin, "://");
    if (p == NULL) return 0;
    return strcmp(p + 3, host) == 0;
}

static int ws_connect(const struct mg_connection *conn, void *cbdata)
{
    WsClient *c;
    User u;
    (void)cbdata;

    if (!origin_ok(conn)) return 1;
    if (routes_current_user(conn, g_db, &u) != SQ_OK) return 1;  /* reject */
    c = calloc(1, sizeof(*c));
    if (c == NULL) return 1;
    c->user = u;
    mg_set_user_connection_data(conn, c);
    return 0;
}

static void ws_ready(struct mg_connection *conn, void *cbdata)
{
    WsClient *c = mg_get_user_connection_data(conn);
    WsClient **tmp;
    ClientTicket *mine = NULL;
    size_t n = 0, i;
    Service s;
    QueueSnapshot q;
    cJSON *hello, *qmsg = NULL, *qjson;
    int is_client;
    (void)cbdata;

    if (c == NULL) return;
    is_client = strcmp(c->user.role, "client") == 0;
    if (is_client) {
        (void)svc_my_tickets(g_db, &c->user, &mine, &n);
    } else if (svc_my_service(g_db, &c->user, &s) == SQ_OK &&
               svc_queue(g_db, &c->user, s.id, &q) == SQ_OK) {
        qmsg = typed("queue_update");
        qjson = json_queue(&q);
        if (qmsg && qjson) cJSON_AddItemToObject(qmsg, "queue", qjson);
        else { cJSON_Delete(qmsg); cJSON_Delete(qjson); qmsg = NULL; }
        svc_queue_free(&q);
    }

    pthread_mutex_lock(&g_lock);
    if (g_nclients == g_capclients) {
        size_t cap = g_capclients ? g_capclients * 2 : 16;
        tmp = realloc(g_clients, cap * sizeof(*tmp));
        if (tmp == NULL) {
            pthread_mutex_unlock(&g_lock);
            free(mine);
            cJSON_Delete(qmsg);
            return;               /* socket stays open but gets no pushes */
        }
        g_clients = tmp;
        g_capclients = cap;
    }
    c->conn = conn;
    g_clients[g_nclients++] = c;

    hello = typed("hello");
    if (hello) {
        cJSON_AddStringToObject(hello, "role", c->user.role);
        cJSON_AddStringToObject(hello, "email", c->user.email);
    }
    send_to_user(c->user.id, hello);
    for (i = 0; i < n; i++) {
        /* page (re)opened: current state is shown, alerts below the
         * current level are not replayed */
        AlertMark *mk = mark_find(mine[i].ticket.id, 1);
        if (mk && mine[i].view.alert > mk->level) mk->level = mine[i].view.alert;
        send_to_user(c->user.id, ticket_update_msg(&mine[i]));
    }
    if (qmsg) send_to_user(c->user.id, qmsg);
    pthread_mutex_unlock(&g_lock);
    free(mine);
}

static int ws_data(struct mg_connection *conn, int flags, char *data,
                   size_t len, void *cbdata)
{
    int opcode = flags & 0x0f;
    (void)cbdata;

    if (opcode == MG_WEBSOCKET_OPCODE_CONNECTION_CLOSE) return 0;
    /* application-level keep-alive from the page */
    if (opcode == MG_WEBSOCKET_OPCODE_TEXT && len == 4 && memcmp(data, "ping", 4) == 0)
        (void)mg_websocket_write(conn, MG_WEBSOCKET_OPCODE_TEXT, "{\"type\":\"pong\"}", 15);
    return 1;    /* other client messages are ignored */
}

static void ws_close(const struct mg_connection *conn, void *cbdata)
{
    WsClient *c = mg_get_user_connection_data(conn);
    size_t i;
    (void)cbdata;

    if (c == NULL) return;
    pthread_mutex_lock(&g_lock);
    for (i = 0; i < g_nclients; i++) {
        if (g_clients[i] == c) {
            g_clients[i] = g_clients[--g_nclients];
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    mg_set_user_connection_data(conn, NULL);
    free(c);
}

void notify_attach(struct mg_context *ctx, Db *db)
{
    g_db = db;
    mg_set_websocket_handler(ctx, "/ws", ws_connect, ws_ready, ws_data,
                             ws_close, NULL);
}

void notify_shutdown(void)
{
    size_t i;
    pthread_mutex_lock(&g_lock);
    for (i = 0; i < g_nclients; i++) free(g_clients[i]);
    free(g_clients);
    g_clients = NULL;
    g_nclients = g_capclients = 0;
    free(g_marks);
    g_marks = NULL;
    g_nmarks = g_capmarks = 0;
    g_db = NULL;
    pthread_mutex_unlock(&g_lock);
}
