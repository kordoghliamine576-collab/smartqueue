#!/usr/bin/env python3
"""End-to-end test of SmartQueue: starts the real server on a temporary
database and drives the HTTP API and the WebSocket like the web pages do.

Usage: python3 tests/e2e.py --server ./smartqueue [--wrapper "valgrind ..."]
Only the Python standard library is used.
"""
import argparse
import base64
import http.client
import json
import os
import shlex
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor

CODE = "test-activation-code"
RESULTS = []          # (name, ok)
CURRENT = ["setup"]
FAILS = []


def section(name):
    CURRENT[0] = name
    RESULTS.append([name, True])
    print(f"-- {name}", flush=True)


def check(cond, what):
    if not cond:
        RESULTS[-1][1] = False
        FAILS.append(f"[{CURRENT[0]}] {what}")
        print(f"   FAIL: {what}", flush=True)
    return cond


# --------------------------------------------------------------------------
# HTTP client with a single-cookie jar

class Client:
    def __init__(self, port):
        self.port = port
        self.token = None

    def request(self, method, path, body=None, content_type="application/json",
                raw=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=120)
        headers = {}
        data = None
        if method == "POST":
            if content_type:
                headers["Content-Type"] = content_type
            data = raw if raw is not None else json.dumps(body or {}).encode()
        if self.token:
            headers["Cookie"] = "sq_session=" + self.token
        conn.request(method, path, body=data, headers=headers)
        res = conn.getresponse()
        payload = res.read()
        self.last_raw = payload
        self.last_headers = {k.lower(): v for k, v in res.getheaders()}
        for k, v in res.getheaders():
            if k.lower() == "set-cookie" and v.startswith("sq_session="):
                self.last_cookie = v
                tok = v.split(";", 1)[0].split("=", 1)[1]
                self.token = tok or None
        conn.close()
        try:
            js = json.loads(payload) if payload else {}
        except ValueError:
            js = {"_raw": payload[:200]}
        return res.status, js

    def get(self, path):
        return self.request("GET", path)

    def post(self, path, body=None):
        return self.request("POST", path, body)


# --------------------------------------------------------------------------
# Minimal WebSocket client (RFC 6455) with a reader thread

class WS:
    def __init__(self, port, token, origin=None):
        self.msgs = []
        self.lock = threading.Lock()
        self.closed = False
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=120)
        key = base64.b64encode(os.urandom(16)).decode()
        lines = [
            "GET /ws HTTP/1.1",
            f"Host: 127.0.0.1:{port}",
            "Upgrade: websocket",
            "Connection: Upgrade",
            f"Sec-WebSocket-Key: {key}",
            "Sec-WebSocket-Version: 13",
        ]
        if token:
            lines.append(f"Cookie: sq_session={token}")
        lines.append(f"Origin: {origin or f'http://127.0.0.1:{port}'}")
        self.sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                break
            buf += chunk
        head, _, rest = buf.partition(b"\r\n\r\n")
        self.status = int(head.split(b" ")[1]) if head else 0
        self.buf = rest
        if self.status == 101:
            self.thread = threading.Thread(target=self._reader, daemon=True)
            self.thread.start()
        else:
            self.sock.close()
            self.closed = True

    def _recv_exact(self, n):
        while len(self.buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("closed")
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def _send(self, opcode, payload=b""):
        mask = os.urandom(4)
        n = len(payload)
        if n < 126:
            hdr = struct.pack("!BB", 0x80 | opcode, 0x80 | n)
        else:
            hdr = struct.pack("!BBH", 0x80 | opcode, 0x80 | 126, n)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        try:
            self.sock.sendall(hdr + mask + masked)
        except OSError:
            pass

    def _reader(self):
        try:
            while True:
                b1, b2 = self._recv_exact(2)
                opcode = b1 & 0x0F
                n = b2 & 0x7F
                if n == 126:
                    n = struct.unpack("!H", self._recv_exact(2))[0]
                elif n == 127:
                    n = struct.unpack("!Q", self._recv_exact(8))[0]
                payload = self._recv_exact(n)
                if opcode == 0x9:            # ping -> pong
                    self._send(0xA, payload)
                elif opcode == 0x8:          # close
                    break
                elif opcode == 0x1:
                    with self.lock:
                        self.msgs.append(json.loads(payload.decode()))
        except (OSError, ConnectionError, ValueError):
            pass
        self.closed = True

    def wait_for(self, pred, timeout=20):
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                for m in self.msgs:
                    if pred(m):
                        return m
            time.sleep(0.05)
        return None

    def of_type(self, t):
        with self.lock:
            return [m for m in self.msgs if m.get("type") == t]

    def close(self):
        if not self.closed:
            self._send(0x8, struct.pack("!H", 1000))
            time.sleep(0.2)
        try:
            self.sock.close()
        except OSError:
            pass


# --------------------------------------------------------------------------
# server management

def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Server:
    def __init__(self, binary, wrapper, db_path, port, log_path, journal_path):
        self.cmd = (shlex.split(wrapper) if wrapper else []) + [binary]
        self.env = dict(os.environ, PORT=str(port), DB_PATH=db_path,
                        WEB_ROOT=os.path.join(os.path.dirname(os.path.abspath(
                            __file__)), "..", "web"),
                        SERVICE_ACTIVATION_CODE=CODE, PWHASH_FAST="1",
                        COOKIE_SECURE="0", LOG_PATH=journal_path,
                        CONFIG_PATH="")
        self.journal_path = journal_path
        self.port = port
        self.log_path = log_path
        self.proc = None

    def start(self, timeout=90):
        self.log = open(self.log_path, "ab")
        self.proc = subprocess.Popen(self.cmd, env=self.env, stdout=self.log,
                                     stderr=subprocess.STDOUT)
        end = time.time() + timeout
        while time.time() < end:
            if self.proc.poll() is not None:
                raise RuntimeError("server exited early")
            try:
                c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
                c.request("GET", "/api/me")
                c.getresponse().read()
                c.close()
                return
            except OSError:
                time.sleep(0.3)
        raise RuntimeError("server did not start")

    def stop(self):
        self.proc.send_signal(signal.SIGINT)
        try:
            code = self.proc.wait(timeout=120)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            code = -9
        self.log.close()
        return code


# --------------------------------------------------------------------------
# scenario

def register(port, email, role="client", code=None, password="password123"):
    c = Client(port)
    body = {"email": email, "password": password, "role": role}
    if code is not None:
        body["activation_code"] = code
    st, js = c.post("/api/register", body)
    return c, st, js


def scenario(srv, port, db_path):
    section("static files")
    c = Client(port)
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=60)
    conn.request("GET", "/")
    r = conn.getresponse()
    body = r.read()
    check(r.status == 200 and b"SmartQueue" in body, "GET / serves login.html")
    csp = r.getheader("Content-Security-Policy") or ""
    check("default-src 'self'" in csp, "CSP header present")
    conn.close()
    for path in ("/app.js", "/style.css", "/client.html", "/service.html"):
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=60)
        conn.request("GET", path)
        r = conn.getresponse()
        r.read()
        check(r.status == 200, f"GET {path}")
        conn.close()
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=60)
    conn.request("GET", "/../schema.sql")
    r = conn.getresponse()
    r.read()
    check(r.status != 200, "path traversal refused")
    conn.close()

    section("EF-13 accounts / input validation")
    _, st, _ = register(port, "svc-a@example.test", "service", "wrong-code")
    check(st == 403, f"service sign-up with bad code -> 403 (got {st})")
    _, st, _ = register(port, "svc-a@example.test", "service")
    check(st == 403, f"service sign-up without code -> 403 (got {st})")
    svc_a, st, js = register(port, "svc-a@example.test", "service", CODE)
    check(st == 200 and js["user"]["role"] == "service", "service A created")
    check("HttpOnly" in svc_a.last_cookie and "SameSite=Strict" in svc_a.last_cookie,
          "cookie is HttpOnly + SameSite=Strict")
    svc_b, st, _ = register(port, "svc-b@example.test", "service", CODE)
    check(st == 200, "service B created")
    _, st, _ = register(port, "SVC-A@example.test", "client")
    check(st == 409, f"duplicate e-mail (case-insensitive) -> 409 (got {st})")
    _, st, _ = register(port, "not-an-email", "client")
    check(st == 400, "invalid e-mail -> 400")
    _, st, _ = register(port, "short@example.test", "client", password="1234567")
    check(st == 400, "short password -> 400")
    _, st, _ = register(port, "admin@example.test", "admin")
    check(st == 400, "unknown role -> 400")
    st, _ = c.request("POST", "/api/register", raw=b"{not json")
    check(st == 400, "invalid JSON -> 400")
    st, _ = c.request("POST", "/api/register", raw=b"[1,2]")
    check(st == 400, "JSON array -> 400")
    st, _ = c.request("POST", "/api/register", raw=b"x" * 20000)
    check(st == 413, f"oversized body -> 413 (got {st})")
    st, _ = c.request("POST", "/api/login", {"email": "a", "password": "b"},
                      content_type="text/plain")
    check(st == 415, "non-JSON content type -> 415")
    st, _ = c.request("POST", "/api/register",
                      {"email": "e" * 300 + "@x.io", "password": "password123",
                       "role": "client"})
    check(st == 400, "e-mail too long -> 400")

    clients = []
    for i in range(1, 5):
        cl, st, _ = register(port, f"client{i}@example.test")
        check(st == 200, f"client{i} created")
        clients.append(cl)
    c1, c2, c3, c4 = clients

    section("EF-14 login / logout / roles")
    anon = Client(port)
    st, _ = anon.get("/api/services")
    check(st == 401, "unauthenticated -> 401")
    st, _ = anon.post("/api/login", {"email": "client1@example.test", "password": "badpassword"})
    check(st == 401, "wrong password -> 401")
    st, js = anon.post("/api/login", {"email": "Client1@Example.test", "password": "password123"})
    check(st == 200 and js["user"]["role"] == "client", "login ok (case-insensitive e-mail)")
    st, js = anon.get("/api/me")
    check(st == 200 and js["user"]["email"] == "client1@example.test", "/api/me")
    st, _ = anon.post("/api/logout")
    check(st == 200 and anon.token is None, "logout clears cookie")
    anon.token = clients[0].token  # other sessions are not affected
    st, _ = anon.get("/api/me")
    check(st == 200, "other session still valid")
    old = Client(port)
    old.post("/api/login", {"email": "client2@example.test", "password": "password123"})
    tok = old.token
    old.post("/api/logout")
    old.token = tok
    st, _ = old.get("/api/me")
    check(st == 401, "logged-out token rejected")
    bad = Client(port)
    bad.token = "z" * 64
    check(bad.get("/api/me")[0] == 401, "forged token rejected")
    # brute-force protection
    _, st, _ = register(port, "victim@example.test")
    att = Client(port)
    for _ in range(5):
        att.post("/api/login", {"email": "victim@example.test", "password": "guess-guess"})
    st, _ = att.post("/api/login", {"email": "victim@example.test", "password": "password123"})
    check(st == 429, f"6th attempt locked out -> 429 (got {st})")

    section("EF-15 services")
    st, _ = c1.post("/api/services", {"name": "Hack"})
    check(st == 403, "client cannot create a service")
    st, _ = svc_a.post("/api/services", {"name": ""})
    check(st == 400, "empty service name -> 400")
    st, _ = svc_a.post("/api/services", {"name": "x" * 101})
    check(st == 400, "service name too long -> 400")
    st, js = svc_a.post("/api/services", {"name": "<b>Clinique</b> A"})
    check(st == 200, "service A named")
    sid_a = js["service"]["id"]
    st, js = svc_a.post("/api/services", {"name": "Clinique A"})
    check(st == 200 and js["service"]["id"] == sid_a, "rename keeps the same service")
    st, js = svc_b.post("/api/services", {"name": "Banque B"})
    sid_b = js["service"]["id"]
    st, js = c1.get("/api/services")
    names = [s["name"] for s in js.get("services", [])]
    check(st == 200 and names == ["Banque B", "Clinique A"], f"list services {names}")
    st, _ = c1.post("/api/services/999/tickets")
    check(st == 404, "ticket for unknown service -> 404")
    st, _ = c1.post("/api/services/abc/tickets")
    check(st == 404, "non-numeric id -> 404")

    section("EF-01/03/04 tickets, positions, waits")
    ws4 = WS(port, c4.token)
    check(ws4.status == 101, "client 4 WebSocket open")
    ws_a = WS(port, svc_a.token)
    check(ws_a.status == 101, "service A WebSocket open")
    check(ws4.wait_for(lambda m: m.get("type") == "hello") is not None, "hello received")
    tickets = []
    for i, cl in enumerate(clients):
        st, js = cl.post(f"/api/services/{sid_a}/tickets")
        check(st == 200 and js["ticket"]["number"] == i + 1,
              f"client{i + 1} gets number {i + 1}")
        check(js["ticket"]["position"] == i + 1 and js["ticket"]["ahead"] == i,
              f"client{i + 1} position {i + 1}")
        tickets.append(js["ticket"]["id"])
    t1, t2, t3, t4 = tickets
    st, _ = c1.post(f"/api/services/{sid_a}/tickets")
    check(st == 409, "second active ticket in same service -> 409")
    st, js = c4.get(f"/api/tickets/{t4}")
    check(st == 200 and js["ticket"]["ahead"] == 3 and js["ticket"]["wait_minutes"] == 15,
          "client4: 3 ahead, 15 min (3 x 5)")
    check(ws4.wait_for(lambda m: m.get("type") == "ticket_update"
                       and m["ticket"]["id"] == t4) is not None, "ticket_update pushed")
    st, js = c1.get("/api/my/tickets")
    check(st == 200 and len(js["tickets"]) == 1, "/api/my/tickets")

    section("security: ownership")
    st, _ = c2.get(f"/api/tickets/{t4}")
    check(st == 404, "client cannot read another client's ticket")
    st, _ = c2.post(f"/api/tickets/{t4}/cancel")
    check(st == 404, "client cannot cancel another client's ticket")
    st, _ = c1.post(f"/api/services/{sid_a}/next")
    check(st == 403, "client cannot call next")
    st, _ = svc_b.post(f"/api/services/{sid_a}/next")
    check(st == 403, "service B cannot call in service A")
    st, _ = svc_b.get(f"/api/services/{sid_a}/queue")
    check(st == 403, "service B cannot read queue A")
    st, _ = svc_a.get(f"/api/tickets/{t1}")
    check(st == 403, "service cannot use client ticket view")
    ws_bad = WS(port, "f" * 64)
    check(ws_bad.status != 101, "WebSocket without valid session refused")
    ws_x = WS(port, c1.token, origin="http://evil.example")
    check(ws_x.status != 101, "cross-origin WebSocket refused")

    section("EF-06/07 cancel + recompute + EF-05 alerts")
    st, js = c2.post(f"/api/tickets/{t2}/cancel")
    check(st == 200 and js["ticket"]["status"] == "cancelled", "client2 cancels")
    st, _ = c2.post(f"/api/tickets/{t2}/cancel")
    check(st == 409, "cancel twice -> 409")
    a = ws4.wait_for(lambda m: m.get("type") == "alert")
    check(a is not None and a["level"] == "two_ahead", "alert: 2 people ahead")
    st, js = c4.get(f"/api/tickets/{t4}")
    check(js["ticket"]["ahead"] == 2 and js["ticket"]["wait_minutes"] == 10,
          "client4 now 2 ahead, 10 min")
    check(ws_a.wait_for(lambda m: m.get("type") == "queue_update"
                        and len(m["queue"]["waiting"]) == 3) is not None,
          "service dashboard pushed after cancel")

    section("EF-02/08/11 service workflow")
    st, js = svc_a.post(f"/api/services/{sid_a}/next")
    check(st == 200 and js["ticket"]["number"] == 1 and js["ticket"]["status"] == "called",
          "next -> number 1 called")
    check(ws4.wait_for(lambda m: m.get("type") == "alert" and m["level"] == "one_ahead")
          is not None, "alert: 1 person ahead")
    st, _ = svc_a.post(f"/api/services/{sid_a}/next")
    check(st == 409, "counter busy -> 409")
    st, _ = svc_a.post(f"/api/tickets/{t1}/done")
    check(st == 409, "done before start -> 409")
    st, _ = c1.post(f"/api/tickets/{t1}/cancel")
    check(st == 409, "client cannot cancel once called")
    st, js = svc_a.post(f"/api/tickets/{t1}/start")
    check(st == 200 and js["ticket"]["status"] == "in_service", "start")
    st, _ = svc_a.post(f"/api/tickets/{t1}/absent")
    check(st == 409, "absent while in service -> 409")
    time.sleep(1.1)
    st, js = svc_a.post(f"/api/tickets/{t1}/done")
    check(st == 200 and js["ticket"]["status"] == "done", "done")
    st, js = c1.get(f"/api/tickets/{t1}")
    check(js["ticket"]["status_label"] == "Terminé", "client sees Terminé")
    st, js = svc_a.post(f"/api/services/{sid_a}/next")
    check(st == 200 and js["ticket"]["number"] == 3, "next skips cancelled #2 -> #3")
    st, js = svc_a.post(f"/api/tickets/{t3}/absent")
    check(st == 200 and js["ticket"]["status"] == "absent", "client3 absent frees the counter")
    st, js = svc_a.post(f"/api/services/{sid_a}/next")
    check(st == 200 and js["ticket"]["number"] == 4, "next -> #4")
    check(ws4.wait_for(lambda m: m.get("type") == "alert" and m["level"] == "your_turn")
          is not None, "alert: your turn")
    levels = [m["level"] for m in ws4.of_type("alert")]
    check(levels == ["two_ahead", "one_ahead", "your_turn"],
          f"alert sequence, no duplicates: {levels}")
    st, _ = svc_a.post(f"/api/services/{sid_a}/next")
    check(st == 409, "busy again")
    st, js = svc_a.get(f"/api/services/{sid_a}/queue")
    q = js["queue"]
    check(q["current"] and q["current"]["number"] == 4, "EF-09 current ticket shown")
    hist = sorted((t["number"], t["status"]) for t in q["history"])
    check(hist == [(1, "done"), (2, "cancelled"), (3, "absent")], f"EF-09 history {hist}")
    check(q["waiting"] == [], "EF-09 queue empty")
    avg = q["service"]["average_duration"]
    check(0 < avg < 1, f"EF-12 average recomputed from real duration ({avg:.4f} min)")
    svc_a.post(f"/api/tickets/{t4}/start")
    st, js = svc_a.post(f"/api/tickets/{t4}/done")
    check(st == 200, "client4 done")
    st, js = svc_a.get(f"/api/services/{sid_a}/queue")
    avg = js["queue"]["service"]["average_duration"]
    st, _ = svc_a.post(f"/api/services/{sid_a}/next")
    check(st == 404, "next on empty queue -> 404")
    check(ws4.wait_for(lambda m: m.get("type") == "ticket_update"
                       and m["ticket"]["id"] == t4 and m["ticket"]["status"] == "done")
          is not None, "client4 receives final status")

    section("EF-16 independent services")
    st, js = c1.post(f"/api/services/{sid_b}/tickets")
    check(st == 200 and js["ticket"]["number"] == 1, "service B numbering starts at 1")
    st, js = svc_b.get(f"/api/services/{sid_b}/queue")
    check(js["queue"]["service"]["average_duration"] == 5, "service B average untouched")
    check(len(js["queue"]["history"]) == 0, "service B history untouched")
    st, js = c1.post(f"/api/services/{sid_a}/tickets")
    check(st == 200 and js["ticket"]["number"] == 5, "service A continues at 5")

    section("search algorithms: services and ticket numbers")
    st, js = c1.get("/api/services?q=clin")
    check(st == 200 and [x["name"] for x in js["services"]] == ["Clinique A"],
          "?q=clin -> Clinique A (substring, case-insensitive)")
    st, js = c1.get("/api/services?q=BANQUE")
    check([x["name"] for x in js["services"]] == ["Banque B"], "?q=BANQUE -> Banque B")
    st, js = c1.get("/api/services?q=zzz")
    check(st == 200 and js["services"] == [], "?q=zzz -> empty list")
    st, js = c1.get("/api/services?q=")
    check(len(js["services"]) == 2, "empty query -> every service")
    st, js = svc_a.get(f"/api/services/{sid_a}/search?number=3")
    check(st == 200 and js["ticket"]["status"] == "absent", "number 3 found: absent")
    st, js = svc_a.get(f"/api/services/{sid_a}/search?number=5")
    check(st == 200 and js["ticket"]["status"] == "waiting" and js["ticket"]["position"] == 1,
          "number 5 found: waiting, position 1")
    st, _ = svc_a.get(f"/api/services/{sid_a}/search?number=99")
    check(st == 404, "unknown number -> 404")
    st, _ = svc_a.get(f"/api/services/{sid_a}/search?number=abc")
    check(st == 400, "non-numeric number -> 400")
    st, _ = svc_a.get(f"/api/services/{sid_a}/search")
    check(st == 400, "missing number -> 400")
    st, _ = c1.get(f"/api/services/{sid_a}/search?number=1")
    check(st == 403, "client cannot search a service's tickets")
    st, _ = svc_b.get(f"/api/services/{sid_a}/search?number=1")
    check(st == 403, "service B cannot search service A")

    section("file I/O: CSV export and journal")
    st, _ = svc_a.get(f"/api/services/{sid_a}/export.csv")
    check(st == 200, "export.csv -> 200")
    check(svc_a.last_headers.get("content-type", "").startswith("text/csv"), "CSV content type")
    check("attachment" in svc_a.last_headers.get("content-disposition", ""), "CSV is a download")
    csv_lines = svc_a.last_raw.decode("utf-8-sig").strip().split("\r\n")
    check(csv_lines[0] == "service;numero;statut;libelle;cree_le;debut;fin;duree_min",
          "CSV header")
    check(len(csv_lines) == 6, f"CSV has 5 tickets ({len(csv_lines) - 1})")
    check(csv_lines[1].startswith("Clinique A;1;done;Terminé;"), "CSV row 1")
    check(csv_lines[2].startswith("Clinique A;2;cancelled;"), "CSV row 2")
    st, _ = svc_b.get(f"/api/services/{sid_a}/export.csv")
    check(st == 403, "service B cannot export service A")
    st, _ = c1.get(f"/api/services/{sid_a}/export.csv")
    check(st == 403, "client cannot export")
    st, js = svc_a.get(f"/api/services/{sid_a}/journal")
    entries = js.get("entries", [])
    check(st == 200 and len(entries) > 5, f"journal entries read back ({len(entries)})")
    check(entries and "export CSV" in entries[0], "newest entry first (the export)")
    check(any("appelé au guichet" in e for e in entries), "journal has the calls")
    check(all(f"| service={sid_a} |" in e for e in entries), "journal filtered to service A")
    st, _ = svc_b.get(f"/api/services/{sid_a}/journal")
    check(st == 403, "service B cannot read journal A")
    with open(srv.journal_path, encoding="utf-8") as f:
        log = f.read().splitlines()
    check(any("serveur démarré" in line for line in log), "journal file written on disk")
    check(any("échec de connexion" in line for line in log), "failed logins journaled")
    check(not any("password" in line.lower() for line in log), "no password in the journal")

    section("EF-01 100 concurrent tickets over HTTP")

    def one(i):
        cl, st1, _ = register(port, f"bulk{i:03d}@example.test")
        st2, js2 = cl.post(f"/api/services/{sid_b}/tickets")
        return st1, st2, js2.get("ticket", {}).get("number")

    with ThreadPoolExecutor(max_workers=8) as ex:
        res = list(ex.map(one, range(100)))
    numbers = sorted(n for _, _, n in res if n)
    check(all(a == 200 and b == 200 for a, b, _ in res), "100 tickets created")
    check(numbers == list(range(2, 102)), "numbers 2..101 unique and consecutive")
    st, js = svc_b.get(f"/api/services/{sid_b}/queue")
    check(len(js["queue"]["waiting"]) == 101, "101 waiting in service B")
    positions = [t["position"] for t in js["queue"]["waiting"]]
    check(positions == list(range(1, 102)), "positions 1..101")

    ws4.close()
    ws_a.close()
    return {"sid_a": sid_a, "sid_b": sid_b, "t4": t4, "avg": avg}


def persistence(srv, port, state):
    section("EF-10 persistence after restart")
    c4 = Client(port)
    st, _ = c4.post("/api/login", {"email": "client4@example.test", "password": "password123"})
    check(st == 200, "login after restart")
    st, js = c4.get(f"/api/tickets/{state['t4']}")
    check(st == 200 and js["ticket"]["status"] == "done", "ticket history persisted")
    st, js = c4.get("/api/services")
    by = {s["id"]: s for s in js["services"]}
    check(by[state["sid_b"]]["waiting"] == 101, "waiting queue persisted")
    check(abs(by[state["sid_a"]]["average_duration"] - state["avg"]) < 1e-9,
          "average persisted")
    c1 = Client(port)
    c1.post("/api/login", {"email": "client1@example.test", "password": "password123"})
    st, js = c1.post(f"/api/services/{state['sid_a']}/tickets")
    check(st == 409, "active ticket persisted (still blocks a duplicate)")

    section("file I/O: settings read from a config file")
    _, st, _ = register(port, "svc-c@example.test", "service", CODE)
    check(st == 403, "old code from the environment no longer accepted")
    _, st, _ = register(port, "svc-c@example.test", "service", "code-from-config-file")
    check(st == 200, "service sign-up with the code read from the config file")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", default="./smartqueue")
    ap.add_argument("--wrapper", default="")
    args = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="sq_e2e_")
    db_path = os.path.join(tmp, "e2e.db")
    log_path = os.path.join(tmp, "server.log")
    journal_path = os.path.join(tmp, "journal.log")
    port = free_port()
    srv = Server(args.server, args.wrapper, db_path, port, log_path, journal_path)
    codes = []
    t0 = time.time()
    try:
        srv.start()
        state = scenario(srv, port, db_path)
        codes.append(srv.stop())
        section("clean shutdown")
        check(codes[-1] == 0, f"server exit code {codes[-1]} (Valgrind errors => 99)")
        # restart without the code in the environment: it comes from a file
        conf = os.path.join(tmp, "smartqueue.conf")
        with open(conf, "w", encoding="utf-8") as f:
            f.write("# test configuration\nSERVICE_ACTIVATION_CODE = code-from-config-file\n")
        srv.env.pop("SERVICE_ACTIVATION_CODE", None)
        srv.env["CONFIG_PATH"] = conf
        srv.start()
        persistence(srv, port, state)
        codes.append(srv.stop())
        section("clean shutdown after restart")
        check(codes[-1] == 0, f"server exit code {codes[-1]}")
    except Exception as e:  # noqa: BLE001 - report any crash as a failure
        RESULTS.append(["exception", False])
        FAILS.append(f"exception: {e!r}")
        if srv.proc and srv.proc.poll() is None:
            srv.stop()
    print("\n== e2e summary ==")
    for name, ok in RESULTS:
        print(f"{name:<48} {'PASS' if ok else 'FAIL'}")
    print(f"{len(RESULTS)} sections, {len(FAILS)} failures, {time.time() - t0:.1f}s")
    if FAILS:
        print("\nserver log:", log_path)
        with open(log_path, "rb") as f:
            sys.stdout.write(f.read().decode(errors="replace")[-6000:])
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
