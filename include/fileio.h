/* fileio.h - file input/output done by SmartQueue itself (besides SQLite):
 *   - config file   (read)          : KEY = value lines
 *   - journal       (write + read)  : append-only activity log
 *   - CSV export    (write)         : ticket history of a service */
#ifndef SQ_FILEIO_H
#define SQ_FILEIO_H

#include <stdio.h>
#include "db.h"
#include "ticket.h"

#define SQ_JOURNAL_LINE 512     /* max bytes kept per journal line */
#define SQ_JOURNAL_RECENT 20    /* lines returned to the dashboard */

/* Reads `path` and sets the known keys (PORT, DB_PATH, ...) as environment
 * variables, without overriding variables that are already set.
 * Returns the number of settings applied, or -1 if the file can't be read. */
int config_load(const char *path);

/* Opens (creates) the journal in append mode. NULL/empty path disables it. */
int  journal_open(const char *path);
void journal_close(void);
const char *journal_path(void);            /* NULL when disabled */
/* Appends "YYYY-MM-DD HH:MM:SS | service=ID | message". service_id 0 = global.
 * Thread-safe; newlines in the message are replaced by spaces. */
void journal_log(int64_t service_id, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Reads the journal file and keeps the last `max` lines of the given
 * service, using a circular buffer (oldest first in `out`).
 * Returns the number of lines written to `out`. */
size_t journal_read_service(const char *path, int64_t service_id,
                            char (*out)[SQ_JOURNAL_LINE], size_t max);

/* Writes a ';'-separated CSV (UTF-8 with BOM, for Excel). 0 or -1. */
int csv_write_tickets(FILE *f, const Service *s, const Ticket *t, size_t n);

#endif
