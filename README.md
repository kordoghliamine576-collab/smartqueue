# SmartQueue Online (Version 2)

SmartQueue is a web-based queue management system. Clients take a numbered
ticket for a service (clinic, bank, town hall, ...), follow their position and
estimated wait live, and get alerts when their turn is near. Each service runs
its own queue and calls tickets strictly in FIFO order.

Version 2 replaces the single-PC Raylib application and its text file with a
web server written in C (CivetWeb), web pages (HTML/CSS/vanilla JS), live
updates over WebSocket and a SQLite database.

```
browser (login / client / service pages)
   │  HTTPS (Caddy or the host)       │  WSS /ws (live updates, alerts)
   ▼                                  ▼
CivetWeb ── routes.c (JSON API) ── auth.c (accounts, sessions)
                │                     notify.c (WebSocket push)
                ▼
          service.c (business rules: roles, ownership, workflow)
           │                      │
     queue.c + ticket.c        db.c ── SQLite (schema.sql)
   (pure logic, unit-tested)
```

## Prerequisites

* Linux (or WSL / macOS with the same packages), `gcc` (C99), `make`
* `libsqlite3-dev` and `libsodium-dev` (Debian/Ubuntu:
  `sudo apt-get install build-essential libsqlite3-dev libsodium-dev`)
* For the tests: `python3` (standard library only), `valgrind`
* For deployment: Docker (and Docker Compose on a VPS)

CivetWeb 1.16 and cJSON 1.7.18 are vendored in `third_party/` (with their
licences); nothing else needs to be downloaded.

## Build and run

```bash
make
```

```bash
SERVICE_ACTIVATION_CODE=change-me ./smartqueue
```

Then open <http://localhost:8080>. The server is stopped with Ctrl-C
(clean shutdown).

| Command | What it does |
|---|---|
| `make` | builds `./smartqueue` (`-Wall -Wextra -Werror -pedantic`, zero warnings) |
| `make unit` | terminal tests of the queue/ticket logic, data structures, search algorithms, file I/O and the database layer |
| `make e2e` | starts the real server on a temporary DB and runs the full API + WebSocket scenario |
| `make test` | `unit` + `e2e` |
| `make valgrind` | unit tests **and the live server** under Valgrind (fails on any error or leak) |
| `make asan` | the same tests built with AddressSanitizer + UndefinedBehaviorSanitizer |
| `make docker` | builds the Docker image |

### Environment variables

| Variable | Default | Meaning |
|---|---|---|
| `PORT` | `8080` | listening port |
| `DB_PATH` | `./smartqueue.db` | SQLite database file (created if missing). Point it to a persistent disk in production. |
| `WEB_ROOT` | `./web` | directory of the web pages |
| `SERVICE_ACTIVATION_CODE` | *(unset)* | code required to create a **service** account. When unset, service sign-up is disabled. |
| `COOKIE_SECURE` | `0` (`1` in the Docker image) | add `Secure` to the session cookie (only sent over HTTPS). Keep `1` in production. |
| `TRUST_PROXY` | `0` (`1` in the Docker image) | behind a reverse proxy: take the client IP (for login throttling) from the last `X-Forwarded-For` entry |
| `LOG_PATH` | `./smartqueue.log` (`/data/smartqueue.log` in Docker) | activity journal (one line per action); empty = disabled |
| `CONFIG_PATH` | `./smartqueue.conf` | optional configuration file, see below |
| `PWHASH_FAST` | `0` | **tests only**: minimal Argon2id cost so Valgrind runs stay fast |

### Configuration file

Instead of environment variables you can put the same settings in a file
(`KEY = value`, one per line, `#` for comments). Copy the example:

```bash
cp smartqueue.conf.example smartqueue.conf
```

The server reads `./smartqueue.conf` at start-up (or the file named by
`CONFIG_PATH`) and prints how many settings it loaded. A variable that is
already set in the environment always wins over the file. If the file does
not exist, the defaults are used.

## Usage guide (demo)

1. **Service account** – on the home page choose *Créer un compte*, type an
   e-mail and a password (8+ characters), select *Service (guichet)* and enter
   the activation code. Then give your service a name (e.g. *Clinique —
   Consultations*). You can rename it later.
2. **Client account** – in another browser (or a private window), create a
   *Client* account.
3. **Take a ticket** – pick the service in the list and press *Prendre un
   ticket*. The card shows the number, position, people ahead and the
   estimated wait (people ahead × average duration). Keep the page open.
4. **Service dashboard** – shows the active queue, the ticket at the counter
   and the history (done, cancelled, absent). Buttons are enabled according to
   the current state:
   *Appeler le suivant* → *Commencer* → *Terminer*, or *Absent* if nobody
   shows up after being called.
   The dashboard can also **find a ticket by number**, **export** the whole
   history as a CSV file, and shows the **recent activity** read from the
   journal file.
5. **Alerts** – the client page shows a banner (with a sound/vibration when
   the browser allows it) when 2 people are ahead, then 1 (or "you are next"),
   then when it is their turn. Every call or cancellation updates all the
   affected pages instantly.
6. **Cancel** – a client can cancel a ticket while it is waiting (after a
   confirmation); it leaves the queue immediately.

The green dot in the top bar means the live connection is up; it reconnects
automatically.

## API

All bodies are JSON; every `POST` must send `Content-Type: application/json`.
The session is an `HttpOnly; SameSite=Strict` cookie (`Secure` in production).

| Method & path | Role | Description |
|---|---|---|
| `POST /api/register` | all | `{email, password, role: "client"\|"service", activation_code?}` – creates the account and logs in |
| `POST /api/login` / `POST /api/logout` | all | session cookie |
| `GET /api/me` | logged in | current user (+ own service for a service account) *(extra)* |
| `GET /api/services` | logged in | list of services with waiting count and average duration |
| `POST /api/services` | service | `{name}` – creates or renames the account's service |
| `POST /api/services/{id}/tickets` | client | take a ticket |
| `GET /api/my/tickets` | client | the client's active tickets, so the page survives a reload *(extra)* |
| `GET /api/tickets/{id}` | client (owner) | number, status, position, people ahead, wait |
| `POST /api/tickets/{id}/cancel` | client (owner) | cancel a waiting ticket |
| `GET /api/services/{id}/queue` | service (owner) | queue, current ticket, history |
| `POST /api/services/{id}/next` | service (owner) | call the next waiting ticket (FIFO) |
| `GET /api/services?q=text` | logged in | services whose name contains `text` (case-insensitive) |
| `GET /api/services/{id}/search?number=N` | service (owner) | find a ticket by its number (binary search) |
| `GET /api/services/{id}/export.csv` | service (owner) | download every ticket of the service as CSV |
| `GET /api/services/{id}/journal` | service (owner) | the 20 latest journal lines of the service |
| `POST /api/tickets/{id}/start` · `/done` · `/absent` | service (owner) | counter workflow |
| `WS /ws` | logged in | live updates: `ticket_update`, `alert`, `queue_update`, `services_changed` |

Errors are `{"error": "..."}` with 400, 401, 403, 404, 409 (illegal state
transition / counter busy / duplicate), 413, 415 or 429 (too many login
attempts).

Ticket statuses in the API: `waiting` (En attente), `called` (En cours
d'appel), `in_service` (En cours de traitement), `done` (Terminé), `cancelled`
(Annulé), `absent` (Absent). Each ticket also carries its French
`status_label`.

## Deployment

### Docker (any host)

```bash
docker build -t smartqueue .
```

```bash
docker run -d -p 8080:8080 -e SERVICE_ACTIVATION_CODE=change-me -v sqdata:/data smartqueue
```

The image runs as a non-root user, stores the database in the `/data` volume
and expects HTTPS in front of it (`COOKIE_SECURE=1`). To try the image over
plain `http://` on another machine than `localhost`, add `-e COOKIE_SECURE=0`
(browsers refuse `Secure` cookies over HTTP).

### Real use: small VPS + Docker + Caddy + domain

1. Point a domain (e.g. `queue.example.com`) to the VPS.
2. Copy the project to `/opt/smartqueue` and create `/opt/smartqueue/.env`:
   ```
   DOMAIN=queue.example.com
   SERVICE_ACTIVATION_CODE=a-long-random-secret
   ```
3. Start it (Caddy gets a Let's Encrypt certificate automatically and
   proxies the WebSocket):
   ```bash
   docker compose up -d --build
   ```
4. Daily backup at 03:17 with SQLite's online backup (safe while running),
   14 days kept in `./backups`:
   ```bash
   crontab -e
   ```
   and add the line
   `17 3 * * * cd /opt/smartqueue && ./scripts/backup.sh >> backups/backup.log 2>&1`.
   Copy the `backups/` folder off the server regularly. To restore, stop the
   app, copy a backup over `/data/smartqueue.db` in the `sqdata` volume and
   start it again.

### Free demo: Render

Create a *Web Service* from the repository with the **Docker** runtime and set
`SERVICE_ACTIVATION_CODE` in the environment. Render provides HTTPS and sets
`PORT` itself; the image already uses `COOKIE_SECURE=1` and `TRUST_PROXY=1`.

Limitations of the free tier:

* **The local disk is ephemeral**: the SQLite file (all accounts and tickets)
  is lost on every redeploy or restart.
* The instance **sleeps after about 15 minutes without traffic**; the next
  request takes a while to wake it up, and open pages lose their live
  connection until it reconnects.

For data that must survive, attach a persistent disk (paid plan) mounted at
`/data` — `DB_PATH` already points to `/data/smartqueue.db`, or set `DB_PATH`
to wherever the disk is mounted. Using an external database server instead of
SQLite would require replacing `src/db.c` (the rest of the code only talks to
`db.h`). Do not put the SQLite file on a network file system.

## Module requirements (programming course)

| Requirement | Where |
|---|---|
| At least 2 data structures | linked-list FIFO queue `WaitQueue` (`src/queue.c`), AVL tree (`src/avl.c`), dynamic arrays (`src/db.c`, `src/notify.c`), circular buffer (`src/fileio.c`) |
| Pointers and memory management | `malloc`/`realloc`/`free` with checked results, linked nodes, tree nodes, pointer-to-pointer unlinking, function pointers; Valgrind/ASan clean |
| File input/output | config file (read), activity journal (append + read back), CSV export (write + read) in `src/fileio.c`; test dataset CSV (read) |
| Search algorithms | linear, binary (dichotomic) and case-insensitive substring search in `src/search.c`; AVL tree search |

Details, code excerpts and complexities: `docs/rapport.md`, section 5.

## Limitations

* Alerts only reach a client **while the client page is open** (WebSocket).
  There are no SMS, e-mails or mobile push notifications. If the page is
  opened later, it shows the current state (e.g. "C'est votre tour") but past
  alerts are not replayed.
* Sound and vibration depend on the browser (sound needs a prior click on the
  page; vibration only exists on some mobile browsers).
* One counter per service and one service per service account.
* The estimated wait is the specified formula N_ahead × D_average; it does
  not include the remaining time of the client currently at the counter.
* Login throttling is kept in memory (reset when the server restarts).
* The dashboard history shows the 50 most recent finished tickets.
* SQLite and a single server process: fine for a site with a few services,
  not designed for horizontal scaling.

## Choices and assumptions

Where the specification was open, the simplest option was chosen:

* **Ownership errors**: a client asking for another client's ticket gets
  `404` (the ticket's existence is not revealed); a user with the wrong role,
  or a service acting on another service, gets `403`.
* **Service creation**: one service per service account; `POST /api/services`
  creates it the first time and renames it afterwards.
* **Registration logs the user in** directly. E-mails are case-insensitive.
* **Alert levels**: *2 ahead* → *1 ahead* (also used when nobody is ahead but
  the counter is still busy: "Vous êtes le prochain") → *your turn* (ticket
  called). Each level is pushed once per ticket; a cancellation ahead can make
  a client skip a level.
* **Average duration (EF-12)**: mean of the real durations
  (`ended_at - started_at`) of all *done* tickets of the service, in minutes
  (fractions kept); absent/cancelled tickets do not count. 5 minutes until the
  first completed ticket. During a quick demo the average can be well under a
  minute; the dashboard then shows "< 1".
* **Calling with an empty queue** returns `404 "Aucun client en attente"`; with
  a busy counter `409`.
* **A client may hold tickets in several services at once**, but only one
  active ticket per service (enforced by a partial unique index).
* **CSRF**: `SameSite=Strict` cookie + mandatory `application/json` content
  type on POST + WebSocket `Origin` check; CORS is disabled.
* **Sessions** last 7 days; only the SHA-256 of the random 256-bit token is
  stored. Passwords use Argon2id (libsodium "interactive" cost).
* **Login throttling**: 5 failures for an e-mail from one IP, or 30 failures
  from one IP, lock logins for 15 minutes (`429`).
* **Third-party code** (CivetWeb, cJSON) is compiled with its own flags and
  without `-Werror`; all SmartQueue code builds with
  `-Wall -Wextra -Werror -pedantic`.
* Times are stored as Unix timestamps (seconds).

## Project layout

```
Makefile  Dockerfile  docker-compose.yml  Caddyfile  schema.sql
src/        main.c routes.c auth.c service.c ticket.c queue.c notify.c db.c
            avl.c (AVL tree) search.c (search algorithms) fileio.c (files)
include/    one header per module + common.h
web/        login.html client.html service.html app.js style.css
tests/      test_queue.c test_db.c test_fileio.c e2e.py data/tickets_100.csv
smartqueue.conf.example
scripts/    backup.sh
docs/       rapport.md (architecture & assessment) test_report.md
third_party/civetweb  third_party/cjson
```
