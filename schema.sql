-- SmartQueue Online - SQLite schema (idempotent: safe to run at every start)
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS users (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    email         TEXT    NOT NULL UNIQUE COLLATE NOCASE,
    password_hash TEXT    NOT NULL,
    role          TEXT    NOT NULL CHECK (role IN ('client', 'service'))
);

CREATE TABLE IF NOT EXISTS services (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    owner_id         INTEGER NOT NULL UNIQUE REFERENCES users(id),
    name             TEXT    NOT NULL,
    average_duration REAL    NOT NULL DEFAULT 5.0,   -- minutes
    last_number      INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS tickets (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    service_id INTEGER NOT NULL REFERENCES services(id),
    client_id  INTEGER NOT NULL REFERENCES users(id),
    number     INTEGER NOT NULL,
    status     TEXT    NOT NULL DEFAULT 'waiting'
               CHECK (status IN ('waiting', 'called', 'in_service',
                                 'done', 'cancelled', 'absent')),
    created_at INTEGER NOT NULL,              -- unix seconds
    started_at INTEGER,
    ended_at   INTEGER,
    UNIQUE (service_id, number)
);

-- A client may hold only one active ticket per service.
CREATE UNIQUE INDEX IF NOT EXISTS one_active_ticket
    ON tickets (client_id, service_id)
    WHERE status IN ('waiting', 'called', 'in_service');

CREATE INDEX IF NOT EXISTS tickets_by_service_status
    ON tickets (service_id, status, number);

CREATE TABLE IF NOT EXISTS sessions (
    token_hash TEXT    PRIMARY KEY,           -- SHA-256 of the cookie token
    user_id    INTEGER NOT NULL REFERENCES users(id),
    expires_at INTEGER NOT NULL               -- unix seconds
);

CREATE INDEX IF NOT EXISTS sessions_expiry ON sessions (expires_at);
