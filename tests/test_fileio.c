/* test_fileio.c - config file, journal and CSV export (real files) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fileio.h"
#include "test_util.h"

static char g_dir[400];

static void path_in_tmp(char *buf, size_t cap, const char *name)
{
    snprintf(buf, cap, "%s/%s", g_dir, name);
}

static void write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs(content, f); fclose(f); }
}

static void test_config(void)
{
    char path[512];

    path_in_tmp(path, sizeof(path), "sq_test.conf");
    unsetenv("PORT");
    unsetenv("WEB_ROOT");
    unsetenv("SERVICE_ACTIVATION_CODE");
    setenv("DB_PATH", "/from/env.db", 1);            /* must win over the file */
    write_file(path,
        "# SmartQueue configuration\n"
        "\n"
        "PORT = 9090\n"
        "   WEB_ROOT=\"/srv/web\"   \n"
        "SERVICE_ACTIVATION_CODE = 'secret code'\n"
        "DB_PATH = /from/file.db\n"
        "UNKNOWN_KEY = 1\n"
        "this line has no equal sign\n");
    CHECK(config_load(path) == 3);                    /* DB_PATH not applied */
    CHECK(getenv("PORT") && strcmp(getenv("PORT"), "9090") == 0);
    CHECK(getenv("WEB_ROOT") && strcmp(getenv("WEB_ROOT"), "/srv/web") == 0);
    CHECK(getenv("SERVICE_ACTIVATION_CODE") &&
          strcmp(getenv("SERVICE_ACTIVATION_CODE"), "secret code") == 0);
    CHECK(strcmp(getenv("DB_PATH"), "/from/env.db") == 0);
    unlink(path);
    CHECK(config_load(path) == -1);                   /* missing file */
    CHECK(config_load(NULL) == -1 && config_load("") == -1);
    unsetenv("PORT"); unsetenv("WEB_ROOT"); unsetenv("SERVICE_ACTIVATION_CODE");
    unsetenv("DB_PATH");
}

static void test_journal(void)
{
    char path[512];
    char (*lines)[SQ_JOURNAL_LINE] = malloc(5 * sizeof(*lines));
    size_t n;
    int i;

    CHECK(lines != NULL);
    if (lines == NULL) return;
    path_in_tmp(path, sizeof(path), "sq_test.log");
    unlink(path);
    CHECK(journal_open(path) == 0);
    CHECK(journal_path() && strcmp(journal_path(), path) == 0);
    for (i = 1; i <= 8; i++) {
        journal_log(1, "ticket n°%d pris", i);
        journal_log(2, "autre service %d", i);
    }
    journal_log(0, "message global\nsur deux lignes");
    journal_log(12, "service douze");             /* must not match service=1 */
    journal_close();
    CHECK(journal_path() == NULL);
    journal_log(1, "ignored after close");         /* no crash, no write */

    /* ring buffer of 5: the last 5 lines of service 1, oldest first */
    n = journal_read_service(path, 1, lines, 5);
    CHECK(n == 5);
    for (i = 0; i < (int)n; i++) {
        char expected[32];
        snprintf(expected, sizeof(expected), "ticket n°%d pris", i + 4);
        CHECK(strstr(lines[i], expected) != NULL);
        CHECK(strstr(lines[i], "| service=1 |") != NULL);
    }
    n = journal_read_service(path, 12, lines, 5);
    CHECK(n == 1 && strstr(lines[0], "service douze") != NULL);
    n = journal_read_service(path, 3, lines, 5);
    CHECK(n == 0);
    {   /* the multi-line message stayed on one line */
        FILE *f = fopen(path, "r");
        char buf[SQ_JOURNAL_LINE];
        int count = 0, global = 0;
        while (f && fgets(buf, sizeof(buf), f)) {
            count++;
            if (strstr(buf, "message global sur deux lignes")) global = 1;
        }
        if (f) fclose(f);
        CHECK(count == 18 && global);
    }
    unlink(path);
    CHECK(journal_read_service(path, 1, lines, 5) == 0);   /* missing file */
    CHECK(journal_open("/nonexistent-dir/x.log") == -1);
    CHECK(journal_open("") == 0 && journal_path() == NULL); /* disabled */
    free(lines);
}

static void test_csv(void)
{
    Service s;
    Ticket t[3];
    FILE *f = tmpfile();
    char buf[2048];
    size_t len;

    CHECK(f != NULL);
    if (f == NULL) return;
    memset(&s, 0, sizeof(s));
    strcpy(s.name, "Mairie; \"accueil\"");
    memset(t, 0, sizeof(t));
    t[0].number = 1; t[0].status = TS_DONE; t[0].created_at = 1000;
    t[0].started_at = 1060; t[0].ended_at = 1210;               /* 2.5 min */
    t[1].number = 2; t[1].status = TS_CANCELLED; t[1].created_at = 1100; t[1].ended_at = 1150;
    t[2].number = 3; t[2].status = TS_WAITING; t[2].created_at = 1200;
    CHECK(csv_write_tickets(f, &s, t, 3) == 0);
    rewind(f);
    len = fread(buf, 1, sizeof(buf) - 1, f);
    buf[len] = '\0';
    fclose(f);
    CHECK(memcmp(buf, "\xEF\xBB\xBF", 3) == 0);
    CHECK(strstr(buf, "service;numero;statut;libelle;cree_le;debut;fin;duree_min\r\n") != NULL);
    CHECK(strstr(buf, "\"Mairie; \"\"accueil\"\"\";1;done;Terminé;") != NULL);
    CHECK(strstr(buf, ";2.50\r\n") != NULL);
    CHECK(strstr(buf, ";2;cancelled;Annulé;") != NULL);
    CHECK(strstr(buf, ";3;waiting;En attente;") != NULL);
    CHECK(csv_write_tickets(NULL, &s, t, 3) == -1);

    /* formula injection is neutralised */
    f = tmpfile();
    if (f) {
        strcpy(s.name, "=HYPERLINK(\"x\")");
        CHECK(csv_write_tickets(f, &s, t, 1) == 0);
        rewind(f);
        len = fread(buf, 1, sizeof(buf) - 1, f);
        buf[len] = '\0';
        fclose(f);
        CHECK(strstr(buf, "\r\n'\"=HYPERLINK") != NULL || strstr(buf, "\r\n'=HYPERLINK") != NULL);
    }
}

int main(void)
{
    const char *tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof(g_dir), "%s", tmp && tmp[0] ? tmp : "/tmp");
    printf("== test_fileio ==\n");
    RUN(test_config);
    RUN(test_journal);
    RUN(test_csv);
    return REPORT();
}
