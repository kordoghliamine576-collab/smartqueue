/* SmartQueue front-end (vanilla JS, no build step).
 * Security rule: user-provided text is only ever rendered with textContent. */
'use strict';

/* ---------------------------------------------------------------- */
/* helpers                                                          */

function $(id) { return document.getElementById(id); }

function setText(node, text) { if (node) node.textContent = text == null ? '' : String(text); }

function show(node, visible) { if (node) node.classList.toggle('hidden', !visible); }

async function api(method, path, body) {
  const opts = { method, credentials: 'same-origin', headers: {} };
  if (method !== 'GET') {
    opts.headers['Content-Type'] = 'application/json';
    opts.body = JSON.stringify(body || {});
  }
  let res;
  try {
    res = await fetch(path, opts);
  } catch (e) {
    return { ok: false, status: 0, data: { error: 'Serveur injoignable' } };
  }
  let data = {};
  try { data = await res.json(); } catch (e) { data = {}; }
  if (res.status === 401 && document.body.dataset.page !== 'login') {
    window.location.replace('login.html');
  }
  return { ok: res.ok, status: res.status, data };
}

function formatMinutes(m) {
  const v = Math.max(0, Number(m) || 0);
  if (v < 1) return v === 0 ? '0 min' : '< 1 min';
  if (v < 60) return Math.round(v) + ' min';
  const h = Math.floor(v / 60);
  return h + ' h ' + String(Math.round(v - h * 60)).padStart(2, '0');
}

function formatTime(unix) {
  if (!unix) return '—';
  return new Date(unix * 1000).toLocaleTimeString('fr-FR', { hour: '2-digit', minute: '2-digit' });
}

async function requireRole(role) {
  const r = await api('GET', '/api/me');
  if (!r.ok) { window.location.replace('login.html'); return null; }
  if (r.data.user.role !== role) {
    window.location.replace(r.data.user.role === 'service' ? 'service.html' : 'client.html');
    return null;
  }
  setText($('who'), r.data.user.email);
  $('logout').addEventListener('click', async () => {
    await api('POST', '/api/logout');
    window.location.replace('login.html');
  });
  return r.data;
}

/* WebSocket with automatic reconnection and keep-alive. */
function connectLive(onMessage, onOpen) {
  let delay = 1000;
  let pingTimer = null;
  function open() {
    const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
    const ws = new WebSocket(proto + '//' + window.location.host + '/ws');
    ws.addEventListener('open', () => {
      delay = 1000;
      $('live').classList.remove('off');
      pingTimer = setInterval(() => { if (ws.readyState === 1) ws.send('ping'); }, 25000);
      if (onOpen) onOpen();
    });
    ws.addEventListener('message', (ev) => {
      let msg;
      try { msg = JSON.parse(ev.data); } catch (e) { return; }
      onMessage(msg);
    });
    ws.addEventListener('close', () => {
      $('live').classList.add('off');
      clearInterval(pingTimer);
      setTimeout(open, delay);
      delay = Math.min(delay * 2, 30000);
    });
  }
  open();
}

/* Sound + vibration for alerts (works once the user has interacted). */
let audioCtx = null;
function beep(times) {
  try {
    audioCtx = audioCtx || new (window.AudioContext || window.webkitAudioContext)();
    for (let i = 0; i < times; i++) {
      const o = audioCtx.createOscillator();
      const g = audioCtx.createGain();
      o.frequency.value = 880;
      o.connect(g); g.connect(audioCtx.destination);
      const t = audioCtx.currentTime + i * 0.3;
      g.gain.setValueAtTime(0.2, t);
      g.gain.exponentialRampToValueAtTime(0.001, t + 0.25);
      o.start(t); o.stop(t + 0.25);
    }
  } catch (e) { /* audio not available */ }
  if (times > 0 && navigator.vibrate) navigator.vibrate(times > 1 ? [200, 100, 200, 100, 400] : 200);
}

/* ---------------------------------------------------------------- */
/* login page                                                       */

function initLogin() {
  api('GET', '/api/me').then((r) => {
    if (r.ok) window.location.replace(r.data.user.role === 'service' ? 'service.html' : 'client.html');
  });

  document.querySelectorAll('.tab').forEach((tab) => {
    tab.addEventListener('click', () => {
      document.querySelectorAll('.tab').forEach((t) => t.classList.toggle('active', t === tab));
      show($('login-form'), tab.dataset.tab === 'login');
      show($('register-form'), tab.dataset.tab === 'register');
    });
  });

  const reg = $('register-form');
  reg.querySelectorAll('input[name=role]').forEach((radio) => {
    radio.addEventListener('change', () => {
      show($('code-field'), reg.role.value === 'service');
    });
  });

  function go(user) {
    window.location.replace(user.role === 'service' ? 'service.html' : 'client.html');
  }

  $('login-form').addEventListener('submit', async (ev) => {
    ev.preventDefault();
    const f = ev.target;
    setText($('login-error'), '');
    const r = await api('POST', '/api/login', { email: f.email.value.trim(), password: f.password.value });
    if (r.ok) go(r.data.user); else setText($('login-error'), r.data.error || 'Erreur');
  });

  reg.addEventListener('submit', async (ev) => {
    ev.preventDefault();
    setText($('register-error'), '');
    const body = { email: reg.email.value.trim(), password: reg.password.value, role: reg.role.value };
    if (body.role === 'service') body.activation_code = reg.activation_code.value;
    const r = await api('POST', '/api/register', body);
    if (r.ok) go(r.data.user); else setText($('register-error'), r.data.error || 'Erreur');
  });
}

/* ---------------------------------------------------------------- */
/* client page                                                      */

function initClient() {
  const tickets = new Map();     /* id -> ticket json */
  const cards = new Map();       /* id -> DOM node */
  let refreshTimer = null;

  function showAlert(text, strong) {
    setText($('alert-text'), text);
    $('alert').classList.toggle('turn', !!strong);
    show($('alert'), true);
    beep(strong ? 3 : 1);
  }
  $('alert-close').addEventListener('click', () => show($('alert'), false));

  function render(t) {
    let card = cards.get(t.id);
    if (!card) {
      card = $('ticket-tpl').content.firstElementChild.cloneNode(true);
      card.querySelector('.t-cancel').addEventListener('click', () => cancel(t.id));
      card.querySelector('.t-dismiss').addEventListener('click', () => {
        card.remove(); cards.delete(t.id); tickets.delete(t.id); updateEmpty();
      });
      cards.set(t.id, card);
      $('tickets').prepend(card);
    }
    const waiting = t.status === 'waiting';
    const active = waiting || t.status === 'called' || t.status === 'in_service';
    card.className = 'ticket status-' + t.status;
    setText(card.querySelector('.ticket-service'), t.service_name);
    setText(card.querySelector('.ticket-number'), 'N° ' + t.number);
    setText(card.querySelector('.ticket-status'), t.status_label);
    setText(card.querySelector('.t-position'), waiting ? t.position : '—');
    setText(card.querySelector('.t-ahead'), waiting ? t.ahead : '—');
    setText(card.querySelector('.t-wait'), waiting ? formatMinutes(t.wait_minutes) : '—');
    show(card.querySelector('.ticket-stats'), waiting);
    show(card.querySelector('.t-cancel'), waiting);
    show(card.querySelector('.t-dismiss'), !active);
    if (t.status === 'called') card.querySelector('.ticket-status').textContent = "C'est votre tour !";
    tickets.set(t.id, t);
    updateEmpty();
  }

  function updateEmpty() { show($('no-ticket'), cards.size === 0); }

  async function cancel(id) {
    const t = tickets.get(id);
    if (!t) return;
    if (!window.confirm('Annuler le ticket N° ' + t.number + ' (' + t.service_name + ') ?')) return;
    const r = await api('POST', '/api/tickets/' + id + '/cancel');
    if (r.ok) refreshTicket(id); else window.alert(r.data.error || 'Erreur');
  }

  async function refreshTicket(id) {
    const r = await api('GET', '/api/tickets/' + id);
    if (r.ok) render(r.data.ticket);
  }

  async function loadServices() {
    const r = await api('GET', '/api/services');
    if (!r.ok) return;
    const sel = $('service-select');
    const keep = sel.value;
    sel.replaceChildren();
    if (r.data.services.length === 0) {
      const o = document.createElement('option');
      o.value = ''; o.textContent = 'Aucun service disponible';
      sel.appendChild(o);
    }
    r.data.services.forEach((s) => {
      const o = document.createElement('option');
      o.value = s.id;
      o.textContent = s.name + ' — ' + s.waiting + ' en attente (~' +
        formatMinutes(s.waiting * s.average_duration) + ')';
      sel.appendChild(o);
    });
    if (keep) sel.value = keep;
  }

  async function loadMine() {
    const r = await api('GET', '/api/my/tickets');
    if (r.ok) r.data.tickets.forEach(render);
  }

  $('take-form').addEventListener('submit', async (ev) => {
    ev.preventDefault();
    setText($('take-error'), '');
    const id = $('service-select').value;
    if (!id) return;
    beep(0);   /* unlock audio on a user gesture */
    const r = await api('POST', '/api/services/' + encodeURIComponent(id) + '/tickets');
    if (r.ok) { render(r.data.ticket); loadServices(); }
    else setText($('take-error'), r.data.error || 'Erreur');
  });

  connectLive((msg) => {
    if (msg.type === 'ticket_update') {
      render(msg.ticket);
      clearTimeout(refreshTimer);
      refreshTimer = setTimeout(loadServices, 500);   /* waiting counts changed */
    } else if (msg.type === 'alert') {
      showAlert(msg.message, msg.level === 'your_turn');
    } else if (msg.type === 'services_changed') {
      loadServices();
    }
  }, () => { loadServices(); });

  loadServices();
  loadMine();
  setInterval(loadServices, 30000);
}

/* ---------------------------------------------------------------- */
/* service page                                                     */

function initService(me) {
  let serviceId = me.service ? me.service.id : null;
  let current = null;

  function setupMode(on) {
    show($('setup'), on);
    show($('dashboard'), !on);
  }

  $('name-form').addEventListener('submit', async (ev) => {
    ev.preventDefault();
    setText($('name-error'), '');
    const r = await api('POST', '/api/services', { name: $('service-name').value.trim() });
    if (!r.ok) { setText($('name-error'), r.data.error || 'Erreur'); return; }
    serviceId = r.data.service.id;
    setupMode(false);
    loadQueue();
  });

  $('rename').addEventListener('click', () => {
    $('service-name').value = $('title').textContent;
    setupMode(true);
  });

  function cell(tr, text) {
    const td = document.createElement('td');
    td.textContent = text;
    tr.appendChild(td);
  }

  function renderQueue(q) {
    setText($('title'), q.service.name);
    setText($('stat-waiting'), q.waiting.length);
    const avg = q.service.average_duration;
    setText($('stat-avg'), avg > 0 && avg < 1 ? '< 1' : (Math.round(avg * 10) / 10).toString().replace('.', ','));
    setText($('stat-last'), q.service.last_number);

    current = q.current;
    show($('current'), !!current);
    show($('current-empty'), !current);
    if (current) {
      setText($('current-number'), 'N° ' + current.number);
      setText($('current-status'), current.status_label);
      $('current').className = 'status-' + current.status;
    }
    $('btn-next').disabled = !!current || q.waiting.length === 0;
    $('btn-start').disabled = !current || current.status !== 'called';
    $('btn-absent').disabled = !current || current.status !== 'called';
    $('btn-done').disabled = !current || current.status !== 'in_service';

    const qb = $('queue-body');
    qb.replaceChildren();
    q.waiting.forEach((t) => {
      const tr = document.createElement('tr');
      cell(tr, t.position);
      cell(tr, 'N° ' + t.number);
      cell(tr, formatTime(t.created_at));
      cell(tr, formatMinutes(t.wait_minutes));
      qb.appendChild(tr);
    });
    show($('queue-empty'), q.waiting.length === 0);

    const hb = $('history-body');
    hb.replaceChildren();
    q.history.forEach((t) => {
      const tr = document.createElement('tr');
      tr.className = 'status-' + t.status;
      cell(tr, 'N° ' + t.number);
      cell(tr, t.status_label);
      cell(tr, formatTime(t.ended_at));
      hb.appendChild(tr);
    });
    show($('history-empty'), q.history.length === 0);
  }

  async function loadQueue() {
    if (!serviceId) return;
    const r = await api('GET', '/api/services/' + serviceId + '/queue');
    if (r.ok) renderQueue(r.data.queue);
  }

  async function act(path) {
    setText($('action-error'), '');
    const r = await api('POST', path);
    if (!r.ok) setText($('action-error'), r.data.error || 'Erreur');
    loadQueue();
  }

  $('btn-next').addEventListener('click', () => act('/api/services/' + serviceId + '/next'));
  $('btn-start').addEventListener('click', () => current && act('/api/tickets/' + current.id + '/start'));
  $('btn-done').addEventListener('click', () => current && act('/api/tickets/' + current.id + '/done'));
  $('btn-absent').addEventListener('click', () => {
    if (current && window.confirm('Marquer le N° ' + current.number + ' comme absent ?')) {
      act('/api/tickets/' + current.id + '/absent');
    }
  });

  setupMode(!serviceId);
  loadQueue();
  connectLive((msg) => {
    if (msg.type === 'queue_update' && msg.queue && msg.queue.service.id === serviceId) {
      renderQueue(msg.queue);
    }
  });
}

/* ---------------------------------------------------------------- */

document.addEventListener('DOMContentLoaded', async () => {
  const page = document.body.dataset.page;
  if (page === 'login') {
    initLogin();
  } else if (page === 'client') {
    if (await requireRole('client')) initClient();
  } else if (page === 'service') {
    const me = await requireRole('service');
    if (me) initService(me);
  }
});
