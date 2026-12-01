# SmartQueue Online — Test report

Date: 2026-12-01 · Environment: Ubuntu 24.04, gcc 13.3.0, Valgrind 3.22.0,
SQLite 3.45.1, libsodium 1.0.18, Python 3.13, Docker 29.9.

All results below come from a clean checkout (`make clean`) and were
reproduced with the commands shown.

## Summary

| Check | Command | Result |
|---|---|---|
| Build, zero warnings (`-Wall -Wextra -Werror -pedantic`) | `make` | **PASS** – 0 warnings |
| Queue/ticket logic, linked list, AVL, search | `make unit` (`build/test_queue`) | **PASS** – 9 tests, 175 checks, 0 failures |
| Database + business rules tests | `make unit` (`build/test_db`) | **PASS** – 7 tests, 837 checks, 0 failures |
| File I/O (config, journal, CSV) | `make unit` (`build/test_fileio`) | **PASS** – 3 tests, 40 checks, 0 failures |
| End-to-end API + WebSocket scenario | `make e2e` | **PASS** – 16 sections, 126 assertions, 0 failures |
| Valgrind (unit tests + live server) | `make valgrind` | **PASS** – 0 errors, 0 bytes in use at exit (server included) |
| AddressSanitizer + UBSan (unit + e2e) | `make asan` | **PASS** – 0 sanitizer reports, LeakSanitizer clean |
| Browser demo (Playwright, Chromium) | scripted demo (see below) | **PASS** – full flow, no JavaScript errors |
| Docker image | `docker build -t smartqueue .` + run | **PASS** – runs as non-root, data persists across container restart |

## Test dataset

`tests/data/tickets_100.csv` contains 100 client accounts
(`client001@example.test` … `client100@example.test`) for the service
*Clinique Centrale*. `test_db` reads it (and regenerates the list in memory if
the file is missing, so a missing file never crashes the test).

## Unit tests (terminal, no HTTP)

```
== test_queue ==
test_status_names                                PASS
test_transitions                                 PASS
test_fifo                                        PASS
test_wait_formula                                PASS
test_alert_thresholds                            PASS
test_average                                     PASS
test_wait_queue                                  PASS
test_avl                                         PASS
test_search                                      PASS
175 checks, 0 failures
== test_db ==
test_hundred_tickets                             PASS
test_concurrent_numbers                          PASS
test_fifo_workflow                               PASS
test_permissions                                 PASS
test_independent_services                        PASS
test_persistence                                 PASS
test_bad_paths                                   PASS
837 checks, 0 failures
== test_fileio ==
test_config                                      PASS
test_journal                                     PASS
test_csv                                         PASS
40 checks, 0 failures
```

(`test_bad_paths` intentionally opens invalid database paths; the three
`db: ...` lines it prints on stderr are the expected error messages.)

| Test | What is verified |
|---|---|
| `test_status_names` | the 6 statuses round-trip between enum, API name and French label |
| `test_transitions` | full 6×6 transition table: only waiting→called/cancelled, called→in service/absent, in service→done are allowed |
| `test_fifo` | **FIFO test**: 10 tickets with #2 and #5 cancelled are called in the order 1,3,4,6,7,8,9,10; order follows the number even if the array is unsorted; counter busy detection |
| `test_wait_formula` | **wait formula**: N_ahead × D_average (0×5=0, 3×5=15, 4×2.5=10); only *waiting* tickets before the ticket are counted (served and cancelled ones are not) |
| `test_alert_thresholds` | **alert thresholds**: 3 ahead → none, 2 → *two_ahead*, 1 → *one_ahead*, 0 → *one_ahead* (next), called → *your_turn*; a cancellation ahead immediately raises the level |
| `test_average` | running mean of real durations replaces the 5 min default after the first completed ticket |
| `test_wait_queue` | **linked-list FIFO**: empty queue, enqueue, remove at head / middle / tail, FIFO dequeue order, reuse after emptying, sorted insertion, build from an unsorted array skipping non-waiting tickets, `wq_free` |
| `test_avl` | **AVL tree**: 1 000 increasing keys → height ≤ 15 (a plain BST would be 1 000), BST order + balance + stored height checked on every node, replace, remove 500 keys (leaf / 1 child / 2 children), pseudo-random insertion order |
| `test_search` | **search algorithms**: linear search (first, last, absent, NULL), binary search on every present and every absent value, size 1 and 0, case-insensitive substring and service search |
| `test_config` | **config file read**: comments, blank lines, spaces, quotes, unknown key, line without `=`, environment variable wins over the file, missing file → -1 |
| `test_journal` | **journal write + read**: 18 lines appended, read back filtered by service with a circular buffer of 5 (keeps the last 5, oldest first), `service=1` does not match `service=12`, multi-line message kept on one line, missing file, disabled journal |
| `test_csv` | **CSV write**: UTF-8 BOM, header, `;` and `"` quoting, duration column, formula-injection neutralised |
| `test_hundred_tickets` | **100-ticket uniqueness test**: 100 clients from the dataset each take a ticket: numbers are exactly 1..100, no duplicates, each appended at the end (position = number) |
| `test_concurrent_numbers` | 4 threads × 25 tickets, each thread with **its own SQLite connection** on the same file: 100 tickets, numbers 1..100 without gaps or duplicates (transaction `BEGIN IMMEDIATE`) |
| `test_fifo_workflow` | one active ticket per client/service, cancel recomputes positions/waits, call next, counter busy (409), done before start refused, average = 10 min then 15 min from real durations, cancelled #2 skipped, absent frees the counter |
| `test_permissions` | role and ownership checks for every operation (client vs service, service A vs service B, client vs other client) |
| `test_independent_services` | calling in service A changes nothing in service B; queue snapshot (current, active, history) |
| `test_persistence` | close and reopen the database: users, services, tickets and sessions are still there; empty database handled |
| `test_bad_paths` | empty / NULL / unreachable DB path → clean error, no crash |

## End-to-end test (`tests/e2e.py`)

Starts the real `smartqueue` binary on a free port with a temporary database,
then talks to it exactly like the web pages (HTTP + a minimal RFC 6455
WebSocket client written with the Python standard library). The server is
stopped with SIGINT, restarted on the same database, and its exit code must
be 0 (under Valgrind any error makes it 99).

```
== e2e summary ==
static files                                     PASS
EF-13 accounts / input validation                PASS
EF-14 login / logout / roles                     PASS
EF-15 services                                   PASS
EF-01/03/04 tickets, positions, waits            PASS
security: ownership                              PASS
EF-06/07 cancel + recompute + EF-05 alerts       PASS
EF-02/08/11 service workflow                     PASS
EF-16 independent services                       PASS
search algorithms: services and ticket numbers   PASS
file I/O: CSV export and journal                 PASS
EF-01 100 concurrent tickets over HTTP           PASS
clean shutdown                                   PASS
EF-10 persistence after restart                  PASS
file I/O: settings read from a config file       PASS
clean shutdown after restart                     PASS
16 sections, 0 failures, 6.2s
```

Highlights of what the scenario checks:

* static pages served with a Content-Security-Policy; `../` traversal refused;
* service sign-up refused without / with a wrong activation code; duplicate
  e-mail (case-insensitive) → 409; invalid e-mail, short password, unknown
  role, invalid JSON, JSON array, 20 KB body (413), wrong content type (415);
* wrong password → 401; logout invalidates the token server-side; forged
  token → 401; 6th failed login attempt → 429;
* cookie flags `HttpOnly` and `SameSite=Strict` (and `Secure` in the Docker
  image, verified separately);
* 4 clients take tickets 1..4, positions 1..4; client 4 has 3 ahead and
  15 min wait; after client 2 cancels: 2 ahead, 10 min, **alert "2 ahead"
  pushed over WebSocket**, service dashboard pushed;
* ownership: other client's ticket → 404, client calling next → 403, service
  B acting on service A → 403, WebSocket without session or from a foreign
  `Origin` refused;
* workflow: next → #1 called, **alert "1 ahead"**; next while busy → 409;
  done before start → 409; client cannot cancel once called; start, absent
  while in service → 409, done; next skips cancelled #2 → #3; absent frees
  the counter; next → #4, **alert "your turn"**; the client received exactly
  `two_ahead, one_ahead, your_turn` (no duplicates); dashboard shows current
  ticket, history `done/cancelled/absent`; average recomputed from the real
  duration; final status pushed to the client; next on empty queue → 404;
* service B numbering starts at 1 and its average/history are untouched;
* **100 clients register and take a ticket concurrently (8 threads) over
  HTTP**: numbers 2..101 are unique and consecutive, positions 1..101;
* `GET /api/services?q=clin` / `?q=BANQUE` / `?q=zzz` return the right
  services; ticket search by number finds an absent and a waiting ticket,
  404 for an unknown number, 400 for a bad one, 403 for a client or another
  service;
* the CSV export downloads with a `text/csv` type, the expected header and
  one row per ticket; other services and clients get 403;
* the journal endpoint returns the service's lines newest first, the
  journal file exists on disk, failed logins are journaled, no password
  appears in it;
* after a restart: login works, ticket history, waiting queue, average and
  the one-active-ticket rule are all still there;
* that second start has **no activation code in the environment**: it is
  read from a configuration file (`CONFIG_PATH`), the old code is refused and
  the one from the file is accepted.

## Memory checking

### Valgrind (`make valgrind`)

`valgrind --leak-check=full --errors-for-leak-kinds=definite,indirect
--error-exitcode=99` on `test_queue`, `test_db`, `test_fileio` and on the server during the
whole e2e scenario (two server runs). Full heap summaries:

```
test_db:   in use at exit: 0 bytes in 0 blocks
           total heap usage: 17,892 allocs, 17,892 frees
           All heap blocks were freed -- no leaks are possible
test_queue: in use at exit: 0 bytes in 0 blocks
           ERROR SUMMARY: 0 errors from 0 contexts
(list nodes, AVL nodes, journal path, temporary CSV files: all released)
server (run 1): in use at exit: 0 bytes in 0 blocks
           All heap blocks were freed -- no leaks are possible
           ERROR SUMMARY: 0 errors from 0 contexts
server (run 2): in use at exit: 0 bytes in 0 blocks
           All heap blocks were freed -- no leaks are possible
           ERROR SUMMARY: 0 errors from 0 contexts
```

### AddressSanitizer (`make asan`)

Everything is rebuilt in `build-asan/` with
`-fsanitize=address,undefined -fno-omit-frame-pointer` (the vendored
libraries too) and the unit tests and the full e2e scenario are run:
175 + 837 + 40 checks and 16 sections pass, no AddressSanitizer, LeakSanitizer or
UBSan report, server exit code 0.

## Browser demo

A Playwright script drove Chromium through the Definition-of-done demo:
service sign-up with activation code → name the service → 4 client accounts
in separate browser contexts each take a ticket → service calls #1 → client 4
sees *"Plus que 2 personnes devant vous"* → client 2 cancels (confirmation
dialog) → client 4 sees *"Plus qu'une personne devant vous"* and 1 ahead →
start / done / next / absent / next → client 4 sees *"C'est votre tour !
Présentez-vous au guichet"* → dashboard shows the current ticket and the
history (Terminé, Annulé, Absent). No JavaScript error was raised (the only
console messages were the expected 401 of the login page probing
`/api/me` before login).

## Docker

`docker build -t smartqueue .` (multi-stage, final image ≈ 124 MB). Run with
a named volume: registration returns a `Secure; HttpOnly; SameSite=Strict`
cookie, the service created before `docker restart` is still listed after it,
`sqlite3 .backup` inside the container produces a valid copy, and the process
runs as `uid=10001(smartqueue)`. SIGTERM (`docker stop`) shuts it down
cleanly.
