/* main.c - SmartQueue Online server entry point
 *
 * Environment variables:
 *   PORT                     listening port (default 8080)
 *   DB_PATH                  SQLite database file (default ./smartqueue.db)
 *   WEB_ROOT                 static web files (default ./web)
 *   SERVICE_ACTIVATION_CODE  code required to create a service account
 *                            (service sign-up disabled when unset)
 *   COOKIE_SECURE            1 = session cookie only sent over HTTPS (default 0)
 *   TRUST_PROXY              1 = take the client IP from X-Forwarded-For
 *   LOG_PATH                 activity journal file (default ./smartqueue.log,
 *                            empty = disabled)
 *   CONFIG_PATH              optional config file (default ./smartqueue.conf)
 *                            with the same KEY = value settings; environment
 *                            variables take precedence over the file
 *   PWHASH_FAST              1 = minimal Argon2id cost (tests only!)
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "auth.h"
#include "civetweb.h"
#include "db.h"
#include "fileio.h"
#include "notify.h"
#include "routes.h"

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static const char *env_or(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return (v != NULL && v[0] != '\0') ? v : fallback;
}

static int env_flag(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 ||
                         strcmp(v, "yes") == 0);
}

static int valid_port(const char *p)
{
    long v;
    char *end;
    v = strtol(p, &end, 10);
    return *p != '\0' && *end == '\0' && v > 0 && v < 65536;
}

static int log_message(const struct mg_connection *conn, const char *message)
{
    (void)conn;
    fprintf(stderr, "civetweb: %s\n", message);
    return 1;
}

/* Loads the configuration file before anything reads the environment. */
static void load_config(void)
{
    const char *explicit_path = getenv("CONFIG_PATH");
    const char *path = (explicit_path && explicit_path[0]) ? explicit_path
                                                           : "./smartqueue.conf";
    int n = config_load(path);
    if (n >= 0)
        printf("config: %d setting(s) read from %s\n", n, path);
    else if (explicit_path && explicit_path[0])
        fprintf(stderr, "warning: cannot read CONFIG_PATH '%s'\n", path);
}

int main(void)
{
    const char *port, *db_path, *web_root, *log_path;
    struct stat st;
    struct mg_callbacks callbacks;
    struct mg_context *ctx;
    struct sigaction sa;
    AppConfig cfg;
    Db *db;
    const char *options[] = {
        "listening_ports", NULL,
        "document_root", NULL,
        "index_files", "login.html",
        "enable_directory_listing", "no",
        "num_threads", "32",
        "enable_keep_alive", "yes",
        "request_timeout_ms", "30000",
        "enable_websocket_ping_pong", "yes",
        "websocket_timeout_ms", "30000",
        "access_control_allow_origin", "",
        "access_control_allow_methods", "",
        "access_control_allow_headers", "",
        "static_file_max_age", "60",
        "additional_header",
            "X-Content-Type-Options: nosniff\r\n"
            "X-Frame-Options: DENY\r\n"
            "Referrer-Policy: same-origin\r\n"
            "Content-Security-Policy: default-src 'self'; connect-src 'self'; "
            "img-src 'self' data:; object-src 'none'; base-uri 'none'; "
            "frame-ancestors 'none'",
        NULL
    };

    setvbuf(stdout, NULL, _IOLBF, 0);
    load_config();
    port = env_or("PORT", "8080");
    db_path = env_or("DB_PATH", "./smartqueue.db");
    web_root = env_or("WEB_ROOT", "./web");
    log_path = getenv("LOG_PATH") ? getenv("LOG_PATH") : "./smartqueue.log";
    options[1] = port;
    options[3] = web_root;
    if (!valid_port(port)) {
        fprintf(stderr, "invalid PORT '%s'\n", port);
        return 1;
    }
    if (stat(web_root, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "warning: WEB_ROOT '%s' is not a directory; "
                "only the API will work\n", web_root);
    }
    if (auth_init(env_flag("PWHASH_FAST")) != 0) {
        fprintf(stderr, "libsodium initialisation failed\n");
        return 1;
    }
    db = db_open(db_path);
    if (db == NULL) return 1;
    if (journal_open(log_path) != 0)
        fprintf(stderr, "warning: cannot open journal '%s'; continuing without it\n",
                log_path);

    memset(&cfg, 0, sizeof(cfg));
    cfg.db = db;
    cfg.activation_code = getenv("SERVICE_ACTIVATION_CODE");
    cfg.cookie_secure = env_flag("COOKIE_SECURE");
    cfg.trust_proxy = env_flag("TRUST_PROXY");
    if (cfg.activation_code == NULL || cfg.activation_code[0] == '\0')
        fprintf(stderr, "warning: SERVICE_ACTIVATION_CODE is not set; "
                "service accounts cannot be created\n");

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    mg_init_library(MG_FEATURES_WEBSOCKET);
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.log_message = log_message;
    ctx = mg_start(&callbacks, NULL, options);
    if (ctx == NULL) {
        fprintf(stderr, "cannot start the HTTP server on port %s\n", port);
        mg_exit_library();
        journal_close();
        db_close(db);
        auth_shutdown();
        return 1;
    }
    routes_attach(ctx, &cfg);
    notify_attach(ctx, db);
    printf("SmartQueue listening on http://0.0.0.0:%s (db: %s, web: %s, journal: %s)\n",
           port, db_path, web_root, journal_path() ? journal_path() : "off");
    journal_log(0, "serveur démarré sur le port %s", port);

    while (!g_stop) sleep(1);

    printf("shutting down\n");
    mg_stop(ctx);
    mg_exit_library();
    notify_shutdown();
    journal_log(0, "serveur arrêté");
    journal_close();
    db_close(db);
    auth_shutdown();
    return 0;
}
