/* SmartQueue front-end (vanilla JS, no build step).
 * Security rule: user-provided text is only ever rendered with textContent. */
'use strict';

/* ---------------------------------------------------------------- */
/* helpers                                                          */

function $(id) { return document.getElementById(id); }

function setText(node, text) { if (node) node.textContent = text == null ? '' : String(text); }

function show(node, visible) { if (node) node.classList.toggle('hidden', !visible); }

/* Sets the text and plays a small "bump" animation when the value changed. */
function setAnimated(node, text) {
  if (!node) return;
  const value = text == null ? '' : String(text);
  if (node.textContent === value) return;
  const first = node.textContent === '';
  node.textContent = value;
  if (!first) {
    node.classList.remove('bump');
    void node.offsetWidth;            /* restart the animation */
    node.classList.add('bump');
  }
}

function store(key, value) {
  try {
    if (value === undefined) return sessionStorage.getItem(key);
    sessionStorage.setItem(key, value);
  } catch (e) { /* storage unavailable: page still works */ }
  return null;
}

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

function plural(n, one, many) { return n + ' ' + (n === 1 ? one : many); }

/* Inline icon from the page's SVG sprite. */
function icon(name) {
  const ns = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('class', 'icon');
  const use = document.createElementNS(ns, 'use');
  use.setAttribute('href', '#i-' + name);
  svg.appendChild(use);
  return svg;
}

function statusChip(node, status, label) {
  node.className = node.className.replace(/\bs-\S+/g, '').trim();
  node.classList.add('chip', 's-' + status);
  setText(node, label);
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
  const live = $('live');
  function setLive(on) {
    live.classList.toggle('off', !on);
    setText(live.querySelector('.live-label'), on ? 'En direct' : 'Hors ligne');
  }
  function open() {
    const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
    const ws = new WebSocket(proto + '//' + window.location.host + '/ws');
    ws.addEventListener('open', () => {
      delay = 1000;
      setLive(true);
      pingTimer = setInterval(() => { if (ws.readyState === 1) ws.send('ping'); }, 25000);
      if (onOpen) onOpen();
    });
    ws.addEventListener('message', (ev) => {
      let msg;
      try { msg = JSON.parse(ev.data); } catch (e) { return; }
      onMessage(msg);
    });
    ws.addEventListener('close', () => {
      setLive(false);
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
      o.frequency.value = i % 2 ? 660 : 880;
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

  const segmented = document.querySelector('.segmented');
  function selectTab(name) {
    document.querySelectorAll('.seg').forEach((t) => t.classList.toggle('active', t.dataset.tab === name));
    segmented.classList.toggle('right', name === 'register');
    show($('login-form'), name === 'login');
    show($('register-form'), name === 'register');
  }
  document.querySelectorAll('.seg').forEach((tab) => {
    tab.addEventListener('click', () => selectTab(tab.dataset.tab));
  });

  /* show / hide password */
  document.querySelectorAll('.pw-toggle').forEach((btn) => {
    btn.addEventListener('click', () => {
      const input = btn.parentElement.querySelector('input');
      const visible = input.type === 'password';
      input.type = visible ? 'text' : 'password';
      btn.classList.toggle('on', visible);
      btn.setAttribute('aria-label', visible ? 'Masquer le mot de passe' : 'Afficher le mot de passe');
    });
  });

  const reg = $('register-form');

  /* password strength meter */
  const meter = reg.querySelector('.pw-meter span');
  reg.password.addEventListener('input', () => {
    const v = reg.password.value;
    let score = 0;
    if (v.length >= 8) score++;
    if (v.length >= 12) score++;
    if (/[A-Z]/.test(v) && /[a-z]/.test(v)) score++;
    if (/\d/.test(v)) score++;
    if (/[^A-Za-z0-9]/.test(v)) score++;
    meter.style.width = (v ? Math.max(10, score * 20) : 0) + '%';
    meter.style.background = score <= 1 ? 'var(--danger)' : score <= 3 ? 'var(--warn)' : 'var(--ok)';
  });

  reg.querySelectorAll('input[name=role]').forEach((radio) => {
    radio.addEventListener('change', () => {
      $('code-field').classList.toggle('open', reg.role.value === 'service');
    });
  });

  function go(user) {
    window.location.replace(user.role === 'service' ? 'service.html' : 'client.html');
  }

  async function submit(form, errorId, path, body) {
    const btn = form.querySelector('button[type=submit]');
    setText($(errorId), '');
    btn.disabled = true;
    const r = await api('POST', path, body);
    btn.disabled = false;
    if (r.ok) go(r.data.user); else setText($(errorId), r.data.error || 'Erreur');
  }

  $('login-form').addEventListener('submit', (ev) => {
    ev.preventDefault();
    const f = ev.target;
    submit(f, 'login-error', '/api/login', { email: f.email.value.trim(), password: f.password.value });
  });

  reg.addEventListener('submit', (ev) => {
    ev.preventDefault();
    const body = { email: reg.email.value.trim(), password: reg.password.value, role: reg.role.value };
    if (body.role === 'service') body.activation_code = reg.activation_code.value;
    submit(reg, 'register-error', '/api/register', body);
  });
}

/* ---------------------------------------------------------------- */
/* client page                                                      */

function initClient() {
  const tickets = new Map();     /* id -> ticket json */
  const cards = new Map();       /* id -> DOM node */
  let services = [];
  let refreshTimer = null;
  let toastTimer = null;

  function showToast(text, strong) {
    const toast = $('toast');
    setText($('toast-text'), text);
    toast.classList.toggle('turn', !!strong);
    show(toast, false);
    void toast.offsetWidth;          /* replay the slide-in animation */
    show(toast, true);
    beep(strong ? 3 : 1);
    clearTimeout(toastTimer);
    if (!strong) toastTimer = setTimeout(() => show(toast, false), 9000);
  }
  $('toast-close').addEventListener('click', () => show($('toast'), false));

  /* Progress = how much of the queue is behind us since the ticket was taken. */
  function progressOf(t) {
    if (t.status !== 'waiting') return 100;
    const key = 'sq_max_ahead_' + t.id;
    let max = Number(store(key)) || 0;
    if (t.ahead > max) { max = t.ahead; store(key, String(max)); }
    if (max === 0) return 92;
    return Math.round(8 + (1 - t.ahead / max) * 84);
  }

  function progressText(t) {
    switch (t.status) {
      case 'waiting':
        if (t.ahead === 0) return 'Vous êtes le prochain !';
        return plural(t.ahead, 'personne', 'personnes') + ' avant vous';
      case 'called': return 'Rendez-vous au guichet';
      case 'in_service': return 'Vous êtes pris en charge';
      case 'done': return 'Merci de votre visite';
      case 'cancelled': return 'Ticket annulé';
      default: return 'Vous n\'étiez pas présent à l\'appel';
    }
  }

  function render(t) {
    let card = cards.get(t.id);
    if (!card) {
      card = $('ticket-tpl').content.firstElementChild.cloneNode(true);
      card.querySelector('.t-cancel').addEventListener('click', () => cancel(t.id));
      card.querySelector('.t-dismiss').addEventListener('click', () => {
        card.style.opacity = '0';
        card.style.transform = 'scale(0.95)';
        setTimeout(() => { card.remove(); cards.delete(t.id); tickets.delete(t.id); updateEmpty(); renderServices(); }, 250);
      });
      cards.set(t.id, card);
      $('tickets').prepend(card);
    }
    const waiting = t.status === 'waiting';
    const active = waiting || t.status === 'called' || t.status === 'in_service';
    card.className = 'ticket status-' + t.status + (active ? '' : ' finished');
    setText(card.querySelector('.ticket-service'), t.service_name);
    setAnimated(card.querySelector('.ticket-number'), 'N° ' + t.number);
    statusChip(card.querySelector('.ticket-status'), t.status, t.status_label);
    setAnimated(card.querySelector('.t-position'), waiting ? t.position : '—');
    setAnimated(card.querySelector('.t-ahead'), waiting ? t.ahead : '—');
    setAnimated(card.querySelector('.t-wait'), waiting ? formatMinutes(t.wait_minutes) : '—');
    show(card.querySelector('.ticket-stats'), waiting);
    show(card.querySelector('.progress-block'), active || t.status === 'done');
    card.querySelector('.progress-bar').style.width = progressOf(t) + '%';
    setText(card.querySelector('.progress-label'), progressText(t));
    show(card.querySelector('.t-cancel'), waiting);
    show(card.querySelector('.t-dismiss'), !active);
    tickets.set(t.id, t);
    updateEmpty();
  }

  function updateEmpty() { show($('no-ticket'), cards.size === 0); }

  async function cancel(id) {
    const t = tickets.get(id);
    if (!t) return;
    if (!window.confirm('Annuler le ticket N° ' + t.number + ' (' + t.service_name + ') ?')) return;
    const r = await api('POST', '/api/tickets/' + id + '/cancel');
    if (r.ok) { refreshTicket(id); loadServices(); } else showToast(r.data.error || 'Erreur', false);
  }

  async function refreshTicket(id) {
    const r = await api('GET', '/api/tickets/' + id);
    if (r.ok) render(r.data.ticket);
  }

  function activeTicketFor(serviceId) {
    for (const t of tickets.values()) {
      if (t.service_id === serviceId && ['waiting', 'called', 'in_service'].includes(t.status)) return t;
    }
    return null;
  }

  function renderServices() {
    const grid = $('services');
    const query = $('service-search').value.trim();
    const list = services;          /* already filtered by the server (?q=) */
    grid.replaceChildren();
    list.forEach((s, i) => {
      const card = $('service-tpl').content.firstElementChild.cloneNode(true);
      card.style.animationDelay = (i * 40) + 'ms';
      setText(card.querySelector('.svc-name'), s.name);
      setText(card.querySelector('.svc-waiting'), plural(s.waiting, 'personne en attente', 'personnes en attente'));
      setText(card.querySelector('.svc-wait'), '≈ ' + formatMinutes(s.waiting * s.average_duration));
      const btn = card.querySelector('.svc-take');
      const mine = activeTicketFor(s.id);
      if (mine) {
        card.classList.add('has-ticket');
        btn.disabled = true;
        btn.replaceChildren(icon('check'), document.createTextNode('Ticket N° ' + mine.number + ' en cours'));
      } else {
        btn.addEventListener('click', () => take(s.id, btn));
      }
      grid.appendChild(card);
    });
    show($('no-service'), query !== '' && list.length === 0);
    if (query === '' && services.length === 0) {
      const p = document.createElement('p');
      p.className = 'muted';
      p.textContent = 'Aucun service disponible pour le moment.';
      grid.appendChild(p);
    }
  }
  let searchTimer = null;
  $('service-search').addEventListener('input', () => {
    clearTimeout(searchTimer);
    searchTimer = setTimeout(loadServices, 250);   /* debounce typing */
  });

  async function loadServices() {
    const q = $('service-search').value.trim();
    const r = await api('GET', '/api/services' + (q ? '?q=' + encodeURIComponent(q) : ''));
    if (!r.ok) return;
    services = r.data.services;
    renderServices();
  }

  async function loadMine() {
    const r = await api('GET', '/api/my/tickets');
    if (r.ok) r.data.tickets.forEach(render);
    renderServices();
  }

  async function take(serviceId, btn) {
    setText($('take-error'), '');
    btn.disabled = true;
    beep(0);   /* unlock audio on a user gesture */
    const r = await api('POST', '/api/services/' + encodeURIComponent(serviceId) + '/tickets');
    if (r.ok) {
      render(r.data.ticket);
      loadServices();
      window.scrollTo({ top: 0, behavior: 'smooth' });
    } else {
      btn.disabled = false;
      setText($('take-error'), r.data.error || 'Erreur');
    }
  }

  connectLive((msg) => {
    if (msg.type === 'ticket_update') {
      render(msg.ticket);
      clearTimeout(refreshTimer);
      refreshTimer = setTimeout(loadServices, 500);   /* waiting counts changed */
    } else if (msg.type === 'alert') {
      showToast(msg.message, msg.level === 'your_turn');
    } else if (msg.type === 'services_changed') {
      loadServices();
    }
  }, () => { loadServices(); });

  loadMine();
  loadServices();
  setInterval(loadServices, 30000);
}

/* ---------------------------------------------------------------- */
/* service page                                                     */

function initService(me) {
  let serviceId = me.service ? me.service.id : null;
  let current = null;
  let lastQueue = null;
  let historyFilter = 'all';

  function setupMode(on) {
    show($('setup'), on);
    show($('dashboard'), !on);
    show($('rename'), !on && !!serviceId);
    show($('cancel-rename'), on && !!serviceId);
    if (on) $('service-name').focus();
  }

  $('name-form').addEventListener('submit', async (ev) => {
    ev.preventDefault();
    setText($('name-error'), '');
    const r = await api('POST', '/api/services', { name: $('service-name').value.trim() });
    if (!r.ok) { setText($('name-error'), r.data.error || 'Erreur'); return; }
    serviceId = r.data.service.id;
    setText($('title'), r.data.service.name);
    setupMode(false);
    loadQueue();
  });

  $('rename').addEventListener('click', () => {
    $('service-name').value = $('title').textContent;
    setupMode(true);
  });
  $('cancel-rename').addEventListener('click', () => setupMode(false));

  document.querySelectorAll('.filter').forEach((btn) => {
    btn.addEventListener('click', () => {
      historyFilter = btn.dataset.filter;
      document.querySelectorAll('.filter').forEach((b) => b.classList.toggle('active', b === btn));
      if (lastQueue) renderHistory(lastQueue.history);
    });
  });

  function cell(tr, content) {
    const td = document.createElement('td');
    if (content instanceof Node) td.appendChild(content); else td.textContent = content;
    tr.appendChild(td);
    return td;
  }

  function renderSteps(status) {
    const order = ['called', 'in_service', 'done'];
    const idx = current ? order.indexOf(status) : -1;
    document.querySelectorAll('.steps li').forEach((li, i) => {
      li.classList.toggle('reached', i <= idx);
      li.classList.toggle('current', i === idx);
    });
  }

  function renderHistory(history) {
    const hb = $('history-body');
    hb.replaceChildren();
    const rows = history.filter((t) => historyFilter === 'all' || t.status === historyFilter);
    rows.forEach((t) => {
      const tr = document.createElement('tr');
      cell(tr, 'N° ' + t.number);
      const chip = document.createElement('span');
      statusChip(chip, t.status, t.status_label);
      cell(tr, chip);
      cell(tr, formatTime(t.ended_at));
      hb.appendChild(tr);
    });
    setText($('history-empty').lastChild, history.length === 0 ? 'Aucun ticket traité.' : 'Aucun ticket dans ce filtre.');
    show($('history-empty'), rows.length === 0);
  }

  function renderQueue(q) {
    lastQueue = q;
    setText($('title'), q.service.name);
    show($('rename'), true);
    setAnimated($('stat-waiting'), q.waiting.length);
    const avg = q.service.average_duration;
    setAnimated($('stat-avg'), avg > 0 && avg < 1 ? '< 1' : (Math.round(avg * 10) / 10).toString().replace('.', ','));
    setAnimated($('stat-last'), q.service.last_number);
    setText($('queue-count'), q.waiting.length);

    current = q.current;
    show($('current'), !!current);
    show($('current-empty'), !current);
    if (current) {
      setAnimated($('current-number'), 'N° ' + current.number);
      statusChip($('current-status'), current.status, current.status_label);
    }
    renderSteps(current ? current.status : null);
    $('btn-next').disabled = !!current || q.waiting.length === 0;
    $('btn-start').disabled = !current || current.status !== 'called';
    $('btn-absent').disabled = !current || current.status !== 'called';
    $('btn-done').disabled = !current || current.status !== 'in_service';

    const qb = $('queue-body');
    qb.replaceChildren();
    q.waiting.forEach((t, i) => {
      const tr = document.createElement('tr');
      if (i === 0) tr.className = 'next-up';
      tr.style.animationDelay = Math.min(i, 10) * 30 + 'ms';
      const badge = document.createElement('span');
      badge.className = 'pos-badge';
      badge.textContent = t.position;
      cell(tr, badge);
      cell(tr, 'N° ' + t.number);
      cell(tr, formatTime(t.created_at));
      cell(tr, formatMinutes(t.wait_minutes));
      qb.appendChild(tr);
    });
    show($('queue-empty'), q.waiting.length === 0);
    renderHistory(q.history);
  }

  async function loadQueue() {
    if (!serviceId) return;
    $('export-link').href = '/api/services/' + serviceId + '/export.csv';
    const r = await api('GET', '/api/services/' + serviceId + '/queue');
    if (r.ok) renderQueue(r.data.queue);
    loadJournal();
  }

  /* "Activité récente": lines read from the server's journal file */
  let journalTimer = null;
  function loadJournal() {
    clearTimeout(journalTimer);
    journalTimer = setTimeout(async () => {
      if (!serviceId) return;
      const r = await api('GET', '/api/services/' + serviceId + '/journal');
      if (!r.ok) return;
      const list = $('journal');
      list.replaceChildren();
      r.data.entries.forEach((line) => {
        /* "YYYY-MM-DD HH:MM:SS | service=N | message" */
        const parts = line.split(' | ');
        const li = document.createElement('li');
        const time = document.createElement('time');
        time.textContent = (parts[0] || '').slice(11, 19);
        li.appendChild(time);
        li.appendChild(document.createTextNode(parts.slice(2).join(' | ')));
        list.appendChild(li);
      });
      show($('journal-empty'), r.data.entries.length === 0);
    }, 300);
  }

  /* number search (binary search on the server) */
  $('find-form').addEventListener('submit', async (ev) => {
    ev.preventDefault();
    setText($('find-error'), '');
    show($('find-result'), false);
    const num = $('find-number').value.trim();
    if (!/^[0-9]+$/.test(num)) { setText($('find-error'), 'Entrez un numéro de ticket.'); return; }
    const r = await api('GET', '/api/services/' + serviceId + '/search?number=' + num);
    if (!r.ok) { setText($('find-error'), r.data.error || 'Erreur'); return; }
    const t = r.data.ticket;
    setText($('find-num'), 'N° ' + t.number);
    statusChip($('find-status'), t.status, t.status_label);
    let detail = 'Pris à ' + formatTime(t.created_at);
    if (t.status === 'waiting') detail += ' · position ' + t.position + ' · attente ≈ ' + formatMinutes(t.wait_minutes);
    else if (t.ended_at) detail += ' · clôturé à ' + formatTime(t.ended_at);
    setText($('find-detail'), detail);
    show($('find-result'), true);
  });

  async function act(path, btn) {
    setText($('action-error'), '');
    if (btn) btn.disabled = true;
    const r = await api('POST', path);
    if (!r.ok) setText($('action-error'), r.data.error || 'Erreur');
    loadQueue();
  }

  $('btn-next').addEventListener('click', (e) => act('/api/services/' + serviceId + '/next', e.currentTarget));
  $('btn-start').addEventListener('click', (e) => current && act('/api/tickets/' + current.id + '/start', e.currentTarget));
  $('btn-done').addEventListener('click', (e) => current && act('/api/tickets/' + current.id + '/done', e.currentTarget));
  $('btn-absent').addEventListener('click', (e) => {
    if (current && window.confirm('Marquer le N° ' + current.number + ' comme absent ?')) {
      act('/api/tickets/' + current.id + '/absent', e.currentTarget);
    }
  });

  if (me.service) setText($('title'), me.service.name);
  setupMode(!serviceId);
  loadQueue();
  connectLive((msg) => {
    if (msg.type === 'queue_update' && msg.queue && msg.queue.service.id === serviceId) {
      renderQueue(msg.queue);
      loadJournal();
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
