/* routes.c - JSON API over HTTP (CivetWeb request handler for /api/) */
#include "routes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "auth.h"
#include "fileio.h"
#include "notify.h"

#define COOKIE_NAME "sq_session"
#define MAX_SEGMENTS 4

static const AppConfig *g_cfg;

static int64_t now_s(void) { return (int64_t)time(NULL); }

/* ------------------------------------------------------------------ */
/* JSON builders                                                      */

static int add_num(cJSON *o, const char *k, double v)
{
    return cJSON_AddNumberToObject(o, k, v) != NULL;
}

static int add_str(cJSON *o, const char *k, const char *v)
{
    return cJSON_AddStringToObject(o, k, v) != NULL;
}

static int fill_ticket(cJSON *o, const Ticket *t)
{
    return add_num(o, "id", (double)t->id) &&
           add_num(o, "service_id", (double)t->service_id) &&
           add_num(o, "number", (double)t->number) &&
           add_str(o, "status", ticket_status_str(t->status)) &&
           add_str(o, "status_label", ticket_status_label(t->status)) &&
           add_num(o, "created_at", (double)t->created_at) &&
           add_num(o, "started_at", (double)t->started_at) &&
           add_num(o, "ended_at", (double)t->ended_at);
}

cJSON *json_ticket(const Ticket *t)
{
    cJSON *o = cJSON_CreateObject();
    if (o && !fill_ticket(o, t)) { cJSON_Delete(o); return NULL; }
    return o;
}

cJSON *json_client_ticket(const ClientTicket *ct)
{
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) return NULL;
    if (!fill_ticket(o, &ct->ticket) ||
        !add_str(o, "service_name", ct->service_name) ||
        !add_num(o, "position", ct->view.position) ||
        !add_num(o, "ahead", ct->view.ahead) ||
        !add_num(o, "wait_minutes", ct->view.wait_minutes) ||
        !add_num(o, "average_duration", ct->average_duration) ||
        !add_str(o, "alert", queue_alert_str(ct->view.alert))) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

cJSON *json_service(const Service *s)
{
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) return NULL;
    if (!add_num(o, "id", (double)s->id) ||
        !add_str(o, "name", s->name) ||
        !add_num(o, "average_duration", s->average_duration) ||
        !add_num(o, "last_number", (double)s->last_number) ||
        !add_num(o, "waiting", (double)s->waiting)) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

cJSON *json_queue(const QueueSnapshot *q)
{
    cJSON *o = cJSON_CreateObject(), *svc, *active, *hist, *item;
    TicketView v;
    size_t i;
    long waiting = 0;

    if (o == NULL) return NULL;
    for (i = 0; i < q->n_active; i++)
        if (q->active[i].status == TS_WAITING) waiting++;
    svc = json_service(&q->service);
    active = cJSON_AddArrayToObject(o, "waiting");
    hist = cJSON_AddArrayToObject(o, "history");
    if (svc == NULL || active == NULL || hist == NULL) goto fail;
    cJSON_ReplaceItemInObject(svc, "waiting", cJSON_CreateNumber((double)waiting));
    cJSON_AddItemToObject(o, "service", svc);
    svc = NULL;

    for (i = 0; i < q->n_active; i++) {
        if (q->active[i].status != TS_WAITING) continue;
        item = json_ticket(&q->active[i]);
        if (item == NULL) goto fail;
        if (queue_compute_view(q->active, q->n_active, q->active[i].id,
                               q->service.average_duration, &v) == 0) {
            add_num(item, "position", v.position);
            add_num(item, "wait_minutes", v.wait_minutes);
        }
        cJSON_AddItemToArray(active, item);
    }
    if (q->current >= 0) {
        item = json_ticket(&q->active[q->current]);
        if (item == NULL) goto fail;
        cJSON_AddItemToObject(o, "current", item);
    } else if (cJSON_AddNullToObject(o, "current") == NULL) {
        goto fail;
    }
    for (i = 0; i < q->n_history; i++) {
        item = json_ticket(&q->history[i]);
        if (item == NULL) goto fail;
        cJSON_AddItemToArray(hist, item);
    }
    return o;
fail:
    cJSON_Delete(svc);
    cJSON_Delete(o);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* HTTP helpers                                                       */

static int http_status(sq_err e)
{
    switch (e) {
    case SQ_OK:               return 200;
    case SQ_ERR_BAD_REQUEST:  return 400;
    case SQ_ERR_UNAUTHORIZED: return 401;
    case SQ_ERR_FORBIDDEN:    return 403;
    case SQ_ERR_NOT_FOUND:    return 404;
    case SQ_ERR_CONFLICT:     return 409;
    case SQ_ERR_TOO_MANY:     return 429;
    default:                  return 500;
    }
}

/* Sends `body` (consumed) as JSON. extra_cookie: Set-Cookie value or NULL. */
static int send_json(struct mg_connection *conn, int status, cJSON *body,
                     const char *set_cookie)
{
    char *text = NULL;
    char len[32];
    size_t n;

    if (body != NULL) {
        text = cJSON_PrintUnformatted(body);
        cJSON_Delete(body);
    }
    if (text == NULL) {
        status = 500;
        text = NULL;
    }
    n = text ? strlen(text) : strlen("{\"error\":\"Erreur interne\"}");
    snprintf(len, sizeof(len), "%zu", n);
    mg_response_header_start(conn, status);
    mg_response_header_add(conn, "Content-Type", "application/json; charset=utf-8", -1);
    mg_response_header_add(conn, "Content-Length", len, -1);
    mg_response_header_add(conn, "Cache-Control", "no-store", -1);
    mg_response_header_add(conn, "X-Content-Type-Options", "nosniff", -1);
    if (set_cookie) mg_response_header_add(conn, "Set-Cookie", set_cookie, -1);
    mg_response_header_send(conn);
    if (text) {
        mg_write(conn, text, n);
        cJSON_free(text);
    } else {
        mg_write(conn, "{\"error\":\"Erreur interne\"}", n);
    }
    return status;
}

static int send_error_msg(struct mg_connection *conn, int status, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    if (o) cJSON_AddStringToObject(o, "error", msg);
    return send_json(conn, status, o, NULL);
}

static int send_error(struct mg_connection *conn, sq_err e)
{
    return send_error_msg(conn, http_status(e), sq_err_message(e));
}

/* Wraps a single object as {key: obj}. */
static int send_wrapped(struct mg_connection *conn, const char *key, cJSON *item)
{
    cJSON *o;
    if (item == NULL) return send_error(conn, SQ_ERR_INTERNAL);
    o = cJSON_CreateObject();
    if (o == NULL) { cJSON_Delete(item); return send_error(conn, SQ_ERR_INTERNAL); }
    cJSON_AddItemToObject(o, key, item);
    return send_json(conn, 200, o, NULL);
}

/* Reads and parses a JSON object body. Returns NULL after sending an error. */
static cJSON *read_json(struct mg_connection *conn)
{
    const struct mg_request_info *ri = mg_get_request_info(conn);
    char *buf;
    size_t len = 0;
    int r;
    cJSON *json;

    if (ri->content_length > SQ_MAX_BODY) {
        send_error_msg(conn, 413, "Requête trop volumineuse");
        return NULL;
    }
    buf = malloc(SQ_MAX_BODY + 1);
    if (buf == NULL) { send_error(conn, SQ_ERR_INTERNAL); return NULL; }
    while (len <= SQ_MAX_BODY &&
           (r = mg_read(conn, buf + len, SQ_MAX_BODY + 1 - len)) > 0)
        len += (size_t)r;
    if (len > SQ_MAX_BODY) {
        free(buf);
        send_error_msg(conn, 413, "Requête trop volumineuse");
        return NULL;
    }
    buf[len] = '\0';
    json = len ? cJSON_ParseWithLength(buf, len) : cJSON_CreateObject();
    free(buf);
    if (json == NULL || !cJSON_IsObject(json)) {
        cJSON_Delete(json);
        send_error_msg(conn, 400, "JSON invalide");
        return NULL;
    }
    return json;
}

/* String field or NULL if missing / not a string / longer than max. */
static const char *json_str(const cJSON *o, const char *key, size_t max)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!cJSON_IsString(v) || v->valuestring == NULL) return NULL;
    if (strlen(v->valuestring) > max) return NULL;
    return v->valuestring;
}

static int get_token(const struct mg_connection *conn, char *buf, size_t cap)
{
    const char *cookie = mg_get_header(conn, "Cookie");
    if (cookie == NULL) return 0;
    return mg_get_cookie(cookie, COOKIE_NAME, buf, cap) == SQ_TOKEN_HEX;
}

sq_err routes_current_user(const struct mg_connection *conn, Db *db, User *out)
{
    char token[SQ_TOKEN_HEX + 2];
    if (!get_token(conn, token, sizeof(token))) return SQ_ERR_UNAUTHORIZED;
    return auth_session_user(db, token, now_s(), out);
}

/* Behind a reverse proxy (TRUST_PROXY=1) the client IP is the LAST entry of
 * X-Forwarded-For: it is the one written by our own proxy, while earlier
 * entries can be forged by the client. */
static void client_ip(const struct mg_connection *conn, char *buf, size_t cap)
{
    const char *xff, *p;
    size_t i;

    if (g_cfg->trust_proxy && (xff = mg_get_header(conn, "X-Forwarded-For")) != NULL) {
        p = strrchr(xff, ',');
        p = p ? p + 1 : xff;
        while (*p == ' ') p++;
        for (i = 0; i + 1 < cap && p[i] && p[i] != ' '; i++)
            buf[i] = p[i];
        buf[i] = '\0';
        if (i > 0) return;
    }
    snprintf(buf, cap, "%s", mg_get_request_info(conn)->remote_addr);
}

static void session_cookie(char *buf, size_t cap, const char *token, int max_age)
{
    snprintf(buf, cap, COOKIE_NAME "=%s; Path=/; HttpOnly; SameSite=Strict; "
             "Max-Age=%d%s", token, max_age, g_cfg->cookie_secure ? "; Secure" : "");
}

/* Strict positive decimal id. */
static int parse_id(const char *s, int64_t *out)
{
    int64_t v = 0;
    size_t i;
    if (s == NULL || s[0] == '\0' || strlen(s) > 15) return 0;
    for (i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (s[i] - '0');
    }
    if (v <= 0) return 0;
    *out = v;
    return 1;
}

/* ------------------------------------------------------------------ */
/* endpoint implementations                                           */

static int send_user(struct mg_connection *conn, const User *u, const char *cookie)
{
    cJSON *o = cJSON_CreateObject(), *uj;
    Service s;

    if (o == NULL) return send_error(conn, SQ_ERR_INTERNAL);
    uj = cJSON_AddObjectToObject(o, "user");
    if (uj == NULL || !add_num(uj, "id", (double)u->id) ||
        !add_str(uj, "email", u->email) || !add_str(uj, "role", u->role)) {
        cJSON_Delete(o);
        return send_error(conn, SQ_ERR_INTERNAL);
    }
    if (strcmp(u->role, "service") == 0 &&
        db_service_by_owner(g_cfg->db, u->id, &s) == SQ_OK)
        cJSON_AddItemToObject(o, "service", json_service(&s));
    else
        cJSON_AddNullToObject(o, "service");
    return send_json(conn, 200, o, cookie);
}

static int do_login(struct mg_connection *conn, const char *email,
                    const char *password)
{
    char ip[64], token[SQ_TOKEN_HEX + 1], cookie[256];
    User u;
    sq_err r;

    client_ip(conn, ip, sizeof(ip));
    r = auth_login(g_cfg->db, email, password, ip, now_s(), token, &u);
    if (r == SQ_ERR_UNAUTHORIZED) {
        journal_log(0, "échec de connexion depuis %s", ip);
        return send_error_msg(conn, 401, "E-mail ou mot de passe incorrect");
    }
    if (r != SQ_OK) return send_error(conn, r);
    session_cookie(cookie, sizeof(cookie), token, SQ_SESSION_TTL);
    return send_user(conn, &u, cookie);
}

static int api_register(struct mg_connection *conn)
{
    cJSON *body = read_json(conn);
    const char *email, *password, *role, *code;
    User u;
    sq_err r;
    int status;

    if (body == NULL) return 400;
    email = json_str(body, "email", SQ_MAX_EMAIL);
    password = json_str(body, "password", SQ_MAX_PASSWORD);
    role = json_str(body, "role", SQ_ROLE_LEN);
    code = json_str(body, "activation_code", SQ_MAX_CODE);
    if (!auth_valid_email(email)) {
        cJSON_Delete(body);
        return send_error_msg(conn, 400, "Adresse e-mail invalide");
    }
    if (!auth_valid_password(password)) {
        cJSON_Delete(body);
        return send_error_msg(conn, 400, "Le mot de passe doit contenir "
                              "entre 8 et 128 caractères");
    }
    r = auth_register(g_cfg->db, email, password, role, code,
                      g_cfg->activation_code, &u);
    if (r == SQ_OK) {
        journal_log(0, "compte %s créé (utilisateur %lld)", u.role, (long long)u.id);
        status = do_login(conn, email, password);
    }
    else if (r == SQ_ERR_CONFLICT)
        status = send_error_msg(conn, 409, "Cet e-mail est déjà utilisé");
    else if (r == SQ_ERR_FORBIDDEN)
        status = send_error_msg(conn, 403, "Code d'activation invalide");
    else if (r == SQ_ERR_BAD_REQUEST)
        status = send_error_msg(conn, 400, "Rôle invalide");
    else
        status = send_error(conn, r);
    cJSON_Delete(body);
    return status;
}

static int api_login(struct mg_connection *conn)
{
    cJSON *body = read_json(conn);
    const char *email, *password;
    int status;

    if (body == NULL) return 400;
    email = json_str(body, "email", SQ_MAX_EMAIL);
    password = json_str(body, "password", SQ_MAX_PASSWORD);
    if (email == NULL || password == NULL)
        status = send_error_msg(conn, 400, "E-mail et mot de passe requis");
    else
        status = do_login(conn, email, password);
    cJSON_Delete(body);
    return status;
}

static int api_logout(struct mg_connection *conn)
{
    char token[SQ_TOKEN_HEX + 2], cookie[256];
    cJSON *o;

    if (get_token(conn, token, sizeof(token)))
        (void)auth_logout(g_cfg->db, token);
    session_cookie(cookie, sizeof(cookie), "", 0);
    o = cJSON_CreateObject();
    if (o) cJSON_AddBoolToObject(o, "ok", 1);
    return send_json(conn, 200, o, cookie);
}

/* Reads a query-string variable; 1 if present (and fits in buf). */
static int query_var(const struct mg_connection *conn, const char *name,
                     char *buf, size_t cap)
{
    const char *qs = mg_get_request_info(conn)->query_string;
    if (qs == NULL) return 0;
    return mg_get_var(qs, strlen(qs), name, buf, cap) >= 0;
}

static int api_services_list(struct mg_connection *conn, const User *u)
{
    Service *list = NULL;
    size_t n = 0, i;
    cJSON *o, *arr, *item;
    char q[SQ_MAX_NAME + 1];
    sq_err r;

    /* GET /api/services?q=text -> substring search on the names */
    if (query_var(conn, "q", q, sizeof(q)) && q[0] != '\0')
        r = svc_search_services(g_cfg->db, u, q, &list, &n);
    else
        r = svc_list_services(g_cfg->db, u, &list, &n);

    if (r != SQ_OK) return send_error(conn, r);
    o = cJSON_CreateObject();
    arr = o ? cJSON_AddArrayToObject(o, "services") : NULL;
    for (i = 0; arr && i < n; i++) {
        item = json_service(&list[i]);
        if (item == NULL) { cJSON_Delete(o); o = NULL; break; }
        cJSON_AddItemToArray(arr, item);
    }
    free(list);
    if (o == NULL || arr == NULL) { cJSON_Delete(o); return send_error(conn, SQ_ERR_INTERNAL); }
    return send_json(conn, 200, o, NULL);
}

static int api_services_upsert(struct mg_connection *conn, const User *u)
{
    cJSON *body = read_json(conn);
    const char *name;
    Service s;
    sq_err r;

    if (body == NULL) return 400;
    name = json_str(body, "name", SQ_MAX_NAME);
    if (strcmp(u->role, "service") != 0) r = SQ_ERR_FORBIDDEN;
    else if (!svc_valid_name(name)) {
        cJSON_Delete(body);
        return send_error_msg(conn, 400, "Nom de service invalide (1 à 100 caractères)");
    } else r = svc_upsert_service(g_cfg->db, u, name, &s);
    cJSON_Delete(body);
    if (r != SQ_OK) return send_error(conn, r);
    journal_log(s.id, "service nommé « %s »", s.name);
    notify_services_list_changed();
    notify_service_changed(s.id, NULL);
    return send_wrapped(conn, "service", json_service(&s));
}

static int api_take_ticket(struct mg_connection *conn, const User *u, int64_t sid)
{
    ClientTicket ct;
    sq_err r = svc_take_ticket(g_cfg->db, u, sid, now_s(), &ct);

    if (r == SQ_ERR_CONFLICT)
        return send_error_msg(conn, 409, "Vous avez déjà un ticket actif pour ce service");
    if (r == SQ_ERR_NOT_FOUND) return send_error_msg(conn, 404, "Service introuvable");
    if (r != SQ_OK) return send_error(conn, r);
    journal_log(sid, "ticket n°%lld pris (position %d)",
                (long long)ct.ticket.number, ct.view.position);
    notify_service_changed(sid, &ct.ticket);
    return send_wrapped(conn, "ticket", json_client_ticket(&ct));
}

static int api_ticket_get(struct mg_connection *conn, const User *u, int64_t tid)
{
    ClientTicket ct;
    sq_err r = svc_ticket_view(g_cfg->db, u, tid, &ct);
    if (r != SQ_OK) return send_error(conn, r);
    return send_wrapped(conn, "ticket", json_client_ticket(&ct));
}

static int api_my_tickets(struct mg_connection *conn, const User *u)
{
    ClientTicket *list = NULL;
    size_t n = 0, i;
    cJSON *o, *arr, *item;
    sq_err r = svc_my_tickets(g_cfg->db, u, &list, &n);

    if (r != SQ_OK) return send_error(conn, r);
    o = cJSON_CreateObject();
    arr = o ? cJSON_AddArrayToObject(o, "tickets") : NULL;
    for (i = 0; arr && i < n; i++) {
        item = json_client_ticket(&list[i]);
        if (item == NULL) { cJSON_Delete(o); o = NULL; break; }
        cJSON_AddItemToArray(arr, item);
    }
    free(list);
    if (o == NULL || arr == NULL) { cJSON_Delete(o); return send_error(conn, SQ_ERR_INTERNAL); }
    return send_json(conn, 200, o, NULL);
}

static int api_queue(struct mg_connection *conn, const User *u, int64_t sid)
{
    QueueSnapshot q;
    cJSON *j;
    sq_err r = svc_queue(g_cfg->db, u, sid, &q);
    if (r != SQ_OK) return send_error(conn, r);
    j = json_queue(&q);
    svc_queue_free(&q);
    return send_wrapped(conn, "queue", j);
}

static int api_call_next(struct mg_connection *conn, const User *u, int64_t sid)
{
    Ticket t;
    sq_err r = svc_call_next(g_cfg->db, u, sid, now_s(), &t);
    if (r == SQ_ERR_CONFLICT)
        return send_error_msg(conn, 409, "Le guichet est occupé : terminez le "
                              "ticket en cours ou marquez-le absent");
    if (r == SQ_ERR_NOT_FOUND) {
        Service s;
        if (db_service_get(g_cfg->db, sid, &s) != SQ_OK)
            return send_error_msg(conn, 404, "Service introuvable");
        return send_error_msg(conn, 404, "Aucun client en attente");
    }
    if (r != SQ_OK) return send_error(conn, r);
    journal_log(sid, "ticket n°%lld appelé au guichet", (long long)t.number);
    notify_service_changed(sid, &t);
    return send_wrapped(conn, "ticket", json_ticket(&t));
}

typedef sq_err (*ticket_op)(Db *, const User *, int64_t, int64_t, Ticket *);

static int api_ticket_op(struct mg_connection *conn, const User *u, int64_t tid,
                         ticket_op op)
{
    Ticket t;
    sq_err r = op(g_cfg->db, u, tid, now_s(), &t);
    if (r == SQ_ERR_CONFLICT)
        return send_error_msg(conn, 409, "Transition de statut non autorisée");
    if (r != SQ_OK) return send_error(conn, r);
    if (t.status == TS_DONE)
        journal_log(t.service_id, "ticket n°%lld terminé (%.1f min)", (long long)t.number,
                    (double)(t.ended_at - t.started_at) / 60.0);
    else
        journal_log(t.service_id, "ticket n°%lld : %s", (long long)t.number,
                    ticket_status_label(t.status));
    notify_service_changed(t.service_id, &t);
    return send_wrapped(conn, "ticket", json_ticket(&t));
}

/* GET /api/services/{id}/search?number=N  (binary search) */
static int api_find_number(struct mg_connection *conn, const User *u, int64_t sid)
{
    char buf[24];
    int64_t number = 0;
    ClientTicket ct;
    sq_err r;

    if (!query_var(conn, "number", buf, sizeof(buf)) || !parse_id(buf, &number))
        return send_error_msg(conn, 400, "Numéro de ticket invalide");
    r = svc_find_by_number(g_cfg->db, u, sid, number, &ct);
    if (r == SQ_ERR_NOT_FOUND)
        return send_error_msg(conn, 404, "Aucun ticket avec ce numéro");
    if (r != SQ_OK) return send_error(conn, r);
    return send_wrapped(conn, "ticket", json_client_ticket(&ct));
}

/* GET /api/services/{id}/export.csv : the CSV is written to a temporary
 * file, then read back and streamed to the browser. */
static int api_export(struct mg_connection *conn, const User *u, int64_t sid)
{
    Service s;
    Ticket *all = NULL;
    size_t n = 0, got;
    FILE *f;
    long size;
    char len[32], disp[96], chunk[4096];
    sq_err r = svc_all_tickets(g_cfg->db, u, sid, &s, &all, &n);

    if (r != SQ_OK) return send_error(conn, r);
    f = tmpfile();
    if (f == NULL) { free(all); return send_error(conn, SQ_ERR_INTERNAL); }
    if (csv_write_tickets(f, &s, all, n) != 0 || fseek(f, 0, SEEK_END) != 0 ||
        (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        free(all);
        return send_error(conn, SQ_ERR_INTERNAL);
    }
    free(all);
    snprintf(len, sizeof(len), "%ld", size);
    snprintf(disp, sizeof(disp), "attachment; filename=\"smartqueue-service-%lld.csv\"",
             (long long)sid);
    mg_response_header_start(conn, 200);
    mg_response_header_add(conn, "Content-Type", "text/csv; charset=utf-8", -1);
    mg_response_header_add(conn, "Content-Length", len, -1);
    mg_response_header_add(conn, "Content-Disposition", disp, -1);
    mg_response_header_add(conn, "Cache-Control", "no-store", -1);
    mg_response_header_add(conn, "X-Content-Type-Options", "nosniff", -1);
    mg_response_header_send(conn);
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0)
        if (mg_write(conn, chunk, got) <= 0) break;
    fclose(f);
    journal_log(sid, "export CSV (%zu tickets)", n);
    return 200;
}

/* GET /api/services/{id}/journal : last lines of the activity journal */
static int api_journal(struct mg_connection *conn, const User *u, int64_t sid)
{
    Service s;
    char (*lines)[SQ_JOURNAL_LINE];
    size_t n, i;
    cJSON *o, *arr;
    sq_err r = svc_my_service(g_cfg->db, u, &s);

    if (r == SQ_ERR_NOT_FOUND || (r == SQ_OK && s.id != sid)) r = SQ_ERR_FORBIDDEN;
    if (r != SQ_OK) return send_error(conn, r);
    lines = malloc(SQ_JOURNAL_RECENT * sizeof(*lines));
    if (lines == NULL) return send_error(conn, SQ_ERR_INTERNAL);
    n = journal_read_service(journal_path(), sid, lines, SQ_JOURNAL_RECENT);
    o = cJSON_CreateObject();
    arr = o ? cJSON_AddArrayToObject(o, "entries") : NULL;
    for (i = n; arr && i > 0; i--)                  /* newest first */
        cJSON_AddItemToArray(arr, cJSON_CreateString(lines[i - 1]));
    free(lines);
    if (arr == NULL) { cJSON_Delete(o); return send_error(conn, SQ_ERR_INTERNAL); }
    return send_json(conn, 200, o, NULL);
}

/* ------------------------------------------------------------------ */
/* router                                                             */

static int split_path(const char *path, char seg[MAX_SEGMENTS][64])
{
    int n = 0;
    size_t len;
    const char *p = path, *slash;

    while (*p) {
        if (n == MAX_SEGMENTS) return -1;
        slash = strchr(p, '/');
        len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0 || len >= 64) return -1;
        memcpy(seg[n], p, len);
        seg[n][len] = '\0';
        n++;
        if (!slash) break;
        p = slash + 1;
        if (*p == '\0') return -1;   /* trailing slash */
    }
    return n;
}

static int is_json_request(const struct mg_connection *conn)
{
    const char *ct = mg_get_header(conn, "Content-Type");
    return ct != NULL && strncasecmp(ct, "application/json", 16) == 0;
}

static int api_handler(struct mg_connection *conn, void *cbdata)
{
    const struct mg_request_info *ri = mg_get_request_info(conn);
    char seg[MAX_SEGMENTS][64];
    int n, get, post;
    int64_t id = 0;
    User u;
    sq_err r;
    (void)cbdata;

    if (strncmp(ri->local_uri, "/api/", 5) != 0) return send_error(conn, SQ_ERR_NOT_FOUND);
    n = split_path(ri->local_uri + 5, seg);
    if (n <= 0) return send_error_msg(conn, 404, "Route inconnue");
    get = strcmp(ri->request_method, "GET") == 0;
    post = strcmp(ri->request_method, "POST") == 0;
    if (!get && !post) return send_error_msg(conn, 405, "Méthode non autorisée");
    /* CSRF defence (with SameSite=Strict): browsers cannot send a
     * cross-site JSON POST without a CORS preflight, which we never grant. */
    if (post && !is_json_request(conn))
        return send_error_msg(conn, 415, "Content-Type application/json requis");

    /* public routes */
    if (n == 1 && post && strcmp(seg[0], "register") == 0) return api_register(conn);
    if (n == 1 && post && strcmp(seg[0], "login") == 0) return api_login(conn);
    if (n == 1 && post && strcmp(seg[0], "logout") == 0) return api_logout(conn);

    r = routes_current_user(conn, g_cfg->db, &u);
    if (r != SQ_OK) return send_error(conn, r == SQ_ERR_INTERNAL ? r : SQ_ERR_UNAUTHORIZED);

    if (n == 1 && strcmp(seg[0], "me") == 0 && get) return send_user(conn, &u, NULL);
    if (n == 2 && strcmp(seg[0], "my") == 0 && strcmp(seg[1], "tickets") == 0 && get)
        return api_my_tickets(conn, &u);

    if (strcmp(seg[0], "services") == 0) {
        if (n == 1 && get) return api_services_list(conn, &u);
        if (n == 1 && post) return api_services_upsert(conn, &u);
        if (n == 3 && parse_id(seg[1], &id)) {
            if (post && strcmp(seg[2], "tickets") == 0) return api_take_ticket(conn, &u, id);
            if (get && strcmp(seg[2], "queue") == 0) return api_queue(conn, &u, id);
            if (post && strcmp(seg[2], "next") == 0) return api_call_next(conn, &u, id);
            if (get && strcmp(seg[2], "search") == 0) return api_find_number(conn, &u, id);
            if (get && strcmp(seg[2], "export.csv") == 0) return api_export(conn, &u, id);
            if (get && strcmp(seg[2], "journal") == 0) return api_journal(conn, &u, id);
        }
    } else if (strcmp(seg[0], "tickets") == 0 && n >= 2 && parse_id(seg[1], &id)) {
        if (n == 2 && get) return api_ticket_get(conn, &u, id);
        if (n == 3 && post) {
            if (strcmp(seg[2], "cancel") == 0) {
                Ticket t;
                r = svc_cancel(g_cfg->db, &u, id, now_s(), &t);
                if (r == SQ_ERR_CONFLICT)
                    return send_error_msg(conn, 409, "Seul un ticket en attente "
                                          "peut être annulé");
                if (r != SQ_OK) return send_error(conn, r);
                journal_log(t.service_id, "ticket n°%lld annulé par le client",
                            (long long)t.number);
                notify_service_changed(t.service_id, &t);
                return send_wrapped(conn, "ticket", json_ticket(&t));
            }
            if (strcmp(seg[2], "start") == 0) return api_ticket_op(conn, &u, id, svc_start);
            if (strcmp(seg[2], "done") == 0) return api_ticket_op(conn, &u, id, svc_done);
            if (strcmp(seg[2], "absent") == 0) return api_ticket_op(conn, &u, id, svc_absent);
        }
    }
    return send_error_msg(conn, 404, "Route inconnue");
}

void routes_attach(struct mg_context *ctx, const AppConfig *cfg)
{
    g_cfg = cfg;
    mg_set_request_handler(ctx, "/api", api_handler, NULL);
}
