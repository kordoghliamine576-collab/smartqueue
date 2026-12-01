/* fileio.c - config file, activity journal and CSV export */
#include "fileio.h"

#include <ctype.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* configuration file                                                 */

static const char *const CONFIG_KEYS[] = {
    "PORT", "DB_PATH", "WEB_ROOT", "LOG_PATH", "SERVICE_ACTIVATION_CODE",
    "COOKIE_SECURE", "TRUST_PROXY", NULL
};

static char *trim(char *s)
{
    char *end;
    while (isspace((unsigned char)*s)) s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    return s;
}

int config_load(const char *path)
{
    FILE *f;
    char line[512];
    char *key, *value, *eq;
    int applied = 0, lineno = 0, i, known;
    size_t len;

    if (path == NULL || path[0] == '\0') return -1;
    f = fopen(path, "r");
    if (f == NULL) return -1;
    while (fgets(line, sizeof(line), f) != NULL) {
        lineno++;
        len = strlen(line);
        if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
            int c;                               /* line too long: skip it */
            while ((c = fgetc(f)) != EOF && c != '\n') { }
            fprintf(stderr, "config %s:%d: line too long, ignored\n", path, lineno);
            continue;
        }
        key = trim(line);
        if (*key == '\0' || *key == '#') continue;      /* blank / comment */
        eq = strchr(key, '=');
        if (eq == NULL) {
            fprintf(stderr, "config %s:%d: expected KEY = value\n", path, lineno);
            continue;
        }
        *eq = '\0';
        key = trim(key);
        value = trim(eq + 1);
        len = strlen(value);
        if (len >= 2 && ((value[0] == '"' && value[len - 1] == '"') ||
                         (value[0] == '\'' && value[len - 1] == '\''))) {
            value[len - 1] = '\0';               /* strip optional quotes */
            value++;
        }
        known = 0;
        for (i = 0; CONFIG_KEYS[i] != NULL; i++)
            if (strcmp(key, CONFIG_KEYS[i]) == 0) known = 1;
        if (!known) {
            fprintf(stderr, "config %s:%d: unknown key '%s'\n", path, lineno, key);
            continue;
        }
        if (getenv(key) != NULL) continue;           /* env vars win */
        if (setenv(key, value, 1) == 0) applied++;
    }
    fclose(f);
    return applied;
}

/* ------------------------------------------------------------------ */
/* journal                                                            */

static FILE *g_journal;
static char *g_journal_path;
static pthread_mutex_t g_journal_lock = PTHREAD_MUTEX_INITIALIZER;

int journal_open(const char *path)
{
    FILE *f;
    char *copy;

    journal_close();
    if (path == NULL || path[0] == '\0') return 0;   /* disabled */
    copy = malloc(strlen(path) + 1);
    if (copy == NULL) return -1;
    strcpy(copy, path);
    f = fopen(path, "a");
    if (f == NULL) { free(copy); return -1; }
    pthread_mutex_lock(&g_journal_lock);
    g_journal = f;
    g_journal_path = copy;
    pthread_mutex_unlock(&g_journal_lock);
    return 0;
}

void journal_close(void)
{
    pthread_mutex_lock(&g_journal_lock);
    if (g_journal) fclose(g_journal);
    free(g_journal_path);
    g_journal = NULL;
    g_journal_path = NULL;
    pthread_mutex_unlock(&g_journal_lock);
}

const char *journal_path(void) { return g_journal_path; }

void journal_log(int64_t service_id, const char *fmt, ...)
{
    char msg[SQ_JOURNAL_LINE - 64], stamp[32];
    va_list ap;
    time_t now = time(NULL);
    struct tm tm;
    size_t i;

    if (g_journal == NULL) return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    for (i = 0; msg[i]; i++)                       /* one event = one line */
        if (msg[i] == '\n' || msg[i] == '\r') msg[i] = ' ';
    localtime_r(&now, &tm);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);

    pthread_mutex_lock(&g_journal_lock);
    if (g_journal) {
        if (service_id > 0)
            fprintf(g_journal, "%s | service=%lld | %s\n", stamp, (long long)service_id, msg);
        else
            fprintf(g_journal, "%s | service=- | %s\n", stamp, msg);
        fflush(g_journal);
    }
    pthread_mutex_unlock(&g_journal_lock);
}

size_t journal_read_service(const char *path, int64_t service_id,
                            char (*out)[SQ_JOURNAL_LINE], size_t max)
{
    FILE *f;
    char line[SQ_JOURNAL_LINE], tag[48];
    char (*ring)[SQ_JOURNAL_LINE];
    size_t count = 0, start, i, len;

    if (path == NULL || out == NULL || max == 0) return 0;
    f = fopen(path, "r");
    if (f == NULL) return 0;
    ring = malloc(max * sizeof(*ring));
    if (ring == NULL) { fclose(f); return 0; }
    snprintf(tag, sizeof(tag), "| service=%lld |", (long long)service_id);

    while (fgets(line, sizeof(line), f) != NULL) {
        len = strlen(line);
        if (len > 0 && line[len - 1] == '\n') line[--len] = '\0';
        else {                                     /* truncated: drop the rest */
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') { }
        }
        if (strstr(line, tag) == NULL) continue;
        /* circular buffer: slot count % max overwrites the oldest line */
        memcpy(ring[count % max], line, len + 1);
        count++;
    }
    fclose(f);

    start = count > max ? count % max : 0;          /* oldest kept line */
    if (count > max) count = max;
    for (i = 0; i < count; i++)
        memcpy(out[i], ring[(start + i) % max], SQ_JOURNAL_LINE);
    free(ring);
    return count;
}

/* ------------------------------------------------------------------ */
/* CSV export                                                         */

static int csv_field(FILE *f, const char *v, int last)
{
    int quote = strpbrk(v, ";\"\r\n") != NULL;
    int r = 0;
    /* neutralise spreadsheet formulas in user text (CSV injection) */
    if (v[0] == '=' || v[0] == '+' || v[0] == '-' || v[0] == '@') {
        r |= fputc('\'', f) == EOF;
    }
    if (quote) r |= fputc('"', f) == EOF;
    for (; *v; v++) {
        if (*v == '"') r |= fputc('"', f) == EOF;   /* "" escapes a quote */
        r |= fputc(*v, f) == EOF;
    }
    if (quote) r |= fputc('"', f) == EOF;
    r |= fputs(last ? "\r\n" : ";", f) == EOF;
    return r ? -1 : 0;
}

static void fmt_time(char *buf, size_t cap, int64_t unix_s)
{
    time_t t = (time_t)unix_s;
    struct tm tm;
    if (unix_s <= 0) { buf[0] = '\0'; return; }
    localtime_r(&t, &tm);
    strftime(buf, cap, "%Y-%m-%d %H:%M:%S", &tm);
}

int csv_write_tickets(FILE *f, const Service *s, const Ticket *t, size_t n)
{
    size_t i;
    char num[32], created[32], started[32], ended[32], dur[32];
    int r = 0;

    if (f == NULL || s == NULL || (t == NULL && n > 0)) return -1;
    r |= fputs("\xEF\xBB\xBF", f) == EOF;           /* UTF-8 BOM */
    r |= fputs("service;numero;statut;libelle;cree_le;debut;fin;duree_min\r\n", f) == EOF;
    for (i = 0; i < n && r == 0; i++) {
        snprintf(num, sizeof(num), "%lld", (long long)t[i].number);
        fmt_time(created, sizeof(created), t[i].created_at);
        fmt_time(started, sizeof(started), t[i].started_at);
        fmt_time(ended, sizeof(ended), t[i].ended_at);
        if (t[i].status == TS_DONE && t[i].started_at > 0)
            snprintf(dur, sizeof(dur), "%.2f",
                     (double)(t[i].ended_at - t[i].started_at) / 60.0);
        else
            dur[0] = '\0';
        r |= csv_field(f, s->name, 0);
        r |= csv_field(f, num, 0);
        r |= csv_field(f, ticket_status_str(t[i].status), 0);
        r |= csv_field(f, ticket_status_label(t[i].status), 0);
        r |= csv_field(f, created, 0);
        r |= csv_field(f, started, 0);
        r |= csv_field(f, ended, 0);
        r |= csv_field(f, dur, 1);
    }
    if (fflush(f) != 0) r = -1;
    return r ? -1 : 0;
}
