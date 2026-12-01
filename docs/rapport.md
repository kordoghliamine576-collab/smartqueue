# SmartQueue Online (Version 2) — Rapport technique

## 1. Objectif

La version 1 était une application Raylib mono-poste qui enregistrait la file
dans un fichier texte. La version 2 conserve toute la logique en C mais la
rend accessible par le web : chaque client suit son ticket depuis son
téléphone, chaque service gère sa propre file depuis un navigateur, et les
données sont stockées dans SQLite.

## 2. Architecture

```
 Navigateur (login.html / client.html / service.html + app.js)
        │ HTTPS (Caddy ou hébergeur)      │ WSS /ws
        ▼                                 ▼
 ┌──────────────────────── smartqueue (C99) ────────────────────────┐
 │ main.c     configuration (variables d'environnement), démarrage   │
 │            CivetWeb, arrêt propre sur SIGINT/SIGTERM              │
 │ routes.c   API JSON /api/... : lecture bornée du corps, cJSON,    │
 │            codes HTTP, cookie de session                          │
 │ auth.c     comptes, Argon2id, sessions, limitation des tentatives │
 │ notify.c   WebSocket : connexions par utilisateur, envoi des      │
 │            mises à jour et des alertes                            │
 │ service.c  règles métier : rôles, propriété, workflow du guichet  │
 │ queue.c    calculs de file (FIFO, position, attente, alertes)  ┐  │
 │ ticket.c   statuts et machine à états                          ┘ purs
 │ db.c       SQLite, requêtes préparées, transactions               │
 └───────────────────────────────────────────────────────────────────┘
```

### Choix principaux

| Choix | Raison |
|---|---|
| **CivetWeb** (vendu dans `third_party/`) | serveur HTTP + WebSocket en un seul fichier C, multithread, sans dépendance externe |
| **cJSON** | parseur JSON C minimal et éprouvé, entrée bornée (`cJSON_ParseWithLength`) |
| **SQLite** | un seul fichier, transactions ACID, suffisant pour quelques services ; chemin configurable par `DB_PATH` |
| **libsodium** | Argon2id (`crypto_pwhash_str`), aléa cryptographique pour les jetons, comparaison en temps constant |
| **Logique pure séparée** | `queue.c` et `ticket.c` n'utilisent ni HTTP ni SQLite : ils sont testés au terminal (`test_queue`) |
| **Schéma intégré au binaire** | le Makefile transforme `schema.sql` en chaîne C ; le serveur ne dépend d'aucun fichier pour créer la base |
| **Une connexion SQLite + mutex récursif** | CivetWeb traite les requêtes dans plusieurs threads ; un verrou par `Db` sérialise les opérations et permet de regrouper plusieurs appels dans une même section critique (ex. « appeler le suivant ») |
| **Transaction `BEGIN IMMEDIATE`** pour créer un ticket | le numéro suivant (`last_number + 1`) et l'insertion sont atomiques, même entre processus ; `UNIQUE(service_id, number)` garantit en plus l'absence de doublon |
| **Mises à jour conditionnelles** `UPDATE … WHERE status = ?` | une transition n'est appliquée que si le statut n'a pas changé entre-temps (sinon 409) |
| **Pages statiques + JS sans framework** | pas d'étape de build ; tout texte utilisateur est affiché avec `textContent` ; CSP `default-src 'self'` |

## 3. Structures de données

### Base SQLite (`schema.sql`)

* `users(id, email UNIQUE COLLATE NOCASE, password_hash, role CHECK IN ('client','service'))`
* `services(id, owner_id UNIQUE → users, name, average_duration REAL DEFAULT 5.0, last_number)`
* `tickets(id, service_id, client_id, number, status CHECK(...), created_at, started_at, ended_at, UNIQUE(service_id, number))`
  * index unique partiel `one_active_ticket(client_id, service_id) WHERE status IN ('waiting','called','in_service')` : un seul ticket actif par client et par service ;
  * index `(service_id, status, number)` pour lire la file active.
* `sessions(token_hash PRIMARY KEY, user_id, expires_at)` : seul le SHA-256 du jeton est stocké.

La position et l'attente ne sont **jamais stockées** : elles sont recalculées à
chaque lecture à partir des tickets actifs, ce qui les garde toujours exactes.

### En mémoire (C)

```c
typedef enum { TS_WAITING, TS_CALLED, TS_IN_SERVICE,
               TS_DONE, TS_CANCELLED, TS_ABSENT, TS_INVALID } ticket_status;

typedef struct { int64_t id, service_id, client_id, number;
                 ticket_status status;
                 int64_t created_at, started_at, ended_at; } Ticket;

typedef struct { int position, ahead; double wait_minutes;
                 alert_level alert; } TicketView;
```

* La file d'un service est un **tableau dynamique de `Ticket`** chargé depuis
  SQLite (tickets actifs triés par numéro). Les fonctions de `queue.c`
  travaillent sur ce tableau sans supposer qu'il est trié :
  * `queue_people_ahead` : nombre de tickets *En attente* de numéro inférieur ;
  * `queue_next_fifo` : ticket *En attente* de plus petit numéro (les annulés
    sont exclus par construction) ;
  * `queue_current` : ticket *En cours d'appel* ou *En cours de traitement*
    (un seul guichet) ;
  * `queue_estimated_wait` : `N_devant × D_moyenne` ;
  * `queue_alert_level` : niveau d'alerte ;
  * `queue_new_average` : moyenne cumulée des durées réelles.
* `notify.c` garde la **liste des connexions WebSocket** (pointeurs vers
  `{connexion, utilisateur}`) et une **table « dernière alerte envoyée » par
  ticket**, pour n'envoyer chaque alerte qu'une fois.
* `auth.c` garde une **table fixe de 512 entrées** pour la limitation des
  tentatives de connexion (clé e-mail+IP et clé IP).

### Machine à états (`ticket.c`)

```
En attente ──appel──► En cours d'appel ──début──► En cours de traitement ──fin──► Terminé
    │                        │
    └─annulation─► Annulé    └─absence─► Absent
```

Toute autre transition est refusée côté serveur (`ticket_can_transition`,
puis `UPDATE … WHERE status = <ancien>`), avec le code HTTP 409.

### Flux d'une mise à jour en direct

1. Une requête modifie la file (prise, annulation, appel, début, fin, absence).
2. `notify_service_changed(service)` relit les tickets actifs de **ce seul
   service** et recalcule position, attente et niveau d'alerte de chacun.
3. Chaque client concerné reçoit `ticket_update` sur ses propres WebSockets ;
   si son niveau d'alerte a augmenté, il reçoit aussi `alert`.
4. Le propriétaire du service reçoit `queue_update` (file, guichet,
   historique).

Les données sont lues avec le verrou de la base, puis envoyées avec le verrou
des connexions : les deux verrous ne sont jamais pris ensemble.

## 4. Sécurité et fiabilité

* Mots de passe : Argon2id (coût « interactive » de libsodium), comparaison du
  code d'activation en temps constant, vérification factice quand l'e-mail
  n'existe pas (même temps de réponse).
* Sessions : jeton aléatoire de 256 bits dans un cookie `HttpOnly;
  SameSite=Strict` (+ `Secure` en production), durée 7 jours, déconnexion
  côté serveur.
* À chaque requête : vérification du **rôle** et de la **propriété** du
  ticket ou du service (`service.c`).
* CSRF : cookie `SameSite=Strict`, `Content-Type: application/json`
  obligatoire pour les POST, CORS désactivé, contrôle de l'en-tête `Origin`
  pour le WebSocket.
* Entrées bornées : corps ≤ 8 Kio (413), e-mail ≤ 254, mot de passe 8–128,
  nom de service 1–100 sans caractère de contrôle, identifiants numériques
  stricts.
* Limitation : 5 échecs par e-mail+IP ou 30 par IP → blocage 15 min (429).
* SQL : uniquement des requêtes préparées.
* Robustesse : chaque `malloc`/`realloc` et chaque code de retour SQLite est
  vérifié ; base vide, chemin invalide, répertoire web absent ou JSON invalide
  ne provoquent pas de plantage. Valgrind et ASan sont propres, y compris sur
  le serveur réel (0 octet alloué à la sortie).
* Production : HTTPS par Caddy (certificat automatique) ou par l'hébergeur,
  conteneur non-root, sauvegarde quotidienne de la base.

## 5. Bilan fonctionnel (exigence par exigence)

Légende : ✅ validé par un test automatique.

| EF | Priorité | Exigence | Mise en œuvre | Validation | État |
|---|---|---|---|---|---|
| EF-01 | Obligatoire | Numéro unique et consécutif par service, ajout en fin de file | `db_ticket_create` : transaction `BEGIN IMMEDIATE`, `last_number+1 RETURNING`, `UNIQUE(service_id, number)` | `test_hundred_tickets` (jeu de 100 tickets → 1..100), `test_concurrent_numbers` (4 connexions × 25), e2e : 100 tickets simultanés en HTTP (8 threads) → 2..101 sans doublon | ✅ |
| EF-02 | Obligatoire | Appel strictement FIFO, annulés exclus | `queue_next_fifo` (plus petit numéro *En attente*) | `test_fifo` (2 et 5 annulés → 1,3,4,6…), e2e : le n°2 annulé est sauté | ✅ |
| EF-03 | Obligatoire | Numéro, position, personnes devant, toujours exacts | recalcul à chaque lecture (`queue_compute_view`), rien n'est stocké | `test_wait_formula`, `test_fifo_workflow`, e2e (positions 1..4 puis après annulation, positions 1..101) | ✅ |
| EF-04 | Obligatoire | Attente = N_devant × D_moyenne | `queue_estimated_wait` | `test_wait_formula` (0, 15, 10 min), e2e : 3×5 = 15 puis 2×5 = 10 | ✅ |
| EF-05 | Obligatoire | Alerte à 2 devant, 1 devant, puis « c'est votre tour », poussée en WebSocket | `queue_alert_level` + `notify.c` (une fois par niveau) ; bandeau + son/vibration dans `client.html` | `test_alert_thresholds`, e2e : séquence reçue exactement `two_ahead, one_ahead, your_turn`, démo navigateur | ✅ |
| EF-06 | Obligatoire | Annulation d'un ticket en attente après confirmation ; statut Annulé, sortie immédiate de la file | `svc_cancel` (seulement depuis *En attente*), `confirm()` côté page | `test_fifo_workflow`, e2e (annulation, double annulation 409, annulation après appel 409), démo navigateur | ✅ |
| EF-07 | Obligatoire | Après chaque appel / annulation, tout est recalculé et poussé | `notify_service_changed` après chaque mutation | e2e : alerte et `queue_update` reçus après l'annulation et après chaque appel | ✅ |
| EF-08 | Obligatoire | Appel → début → fin, transitions contrôlées côté serveur | `ticket_can_transition` + `UPDATE … WHERE status = ?` | `test_transitions` (table 6×6), `test_fifo_workflow`, e2e (fin avant début 409, absent pendant traitement 409, guichet occupé 409) | ✅ |
| EF-09 | Important | Tableau de bord : file active, ticket au guichet, historique | `GET /api/services/{id}/queue`, `service.html` | `test_independent_services`, e2e (current n°4, historique terminé/annulé/absent), capture d'écran | ✅ |
| EF-10 | Obligatoire | Persistance SQLite après redémarrage | `db.c`, WAL, `DB_PATH`, volume Docker `/data` | `test_persistence`, e2e : redémarrage du serveur puis vérifications, Docker : `docker restart` | ✅ |
| EF-11 | Important | Marquer absent un client appelé, libérer le guichet | `svc_absent` (seulement depuis *En cours d'appel*) | `test_fifo_workflow`, e2e : absent puis appel suivant accepté | ✅ |
| EF-12 | Souhaitable | D_moyenne recalculée après chaque « Terminé » à partir des durées réelles ; 5 min par défaut | `queue_new_average` = moyenne de toutes les durées `ended_at − started_at` | `test_average`, `test_fifo_workflow` (10 puis 15 min), e2e (moyenne réelle < 1 min, service B reste à 5) | ✅ |
| EF-13 | Obligatoire | Comptes Client / Service, e-mail unique, persistants | `auth_register`, `UNIQUE COLLATE NOCASE`, code d'activation pour les services | e2e (doublon 409 insensible à la casse, code absent/faux 403), `test_persistence` | ✅ |
| EF-14 | Obligatoire | Connexion / déconnexion, mauvais mot de passe refusé, interface par rôle | `auth_login`, sessions, redirection selon le rôle (`app.js`) | e2e (401, déconnexion côté serveur, jeton forgé, 429), démo navigateur | ✅ |
| EF-15 | Obligatoire | Le client choisit un service avant de prendre un ticket | liste `GET /api/services`, `POST /api/services/{id}/tickets` | e2e (service inconnu 404), démo navigateur | ✅ |
| EF-16 | Obligatoire | Files indépendantes par service | numérotation, moyenne et notifications limitées au service concerné | `test_independent_services`, e2e (service B commence à 1, moyenne et historique inchangés) | ✅ |

**Toutes les exigences obligatoires, importantes et souhaitables sont
satisfaites.** Le détail des résultats figure dans
[`test_report.md`](test_report.md).

## 6. Limites et pistes d'évolution

* Les alertes n'arrivent que si la page client est ouverte (pas de SMS,
  e-mail ni notification push). Évolution possible : Web Push (service
  worker) ou SMS via un prestataire.
* Un seul guichet par service et un seul service par compte service.
  Évolution : table `counters` et appel par guichet.
* L'estimation n'inclut pas le temps restant du client au guichet (formule
  imposée par le cahier des charges).
* SQLite et un seul processus : adapté à un petit déploiement. Pour monter
  en charge, remplacer `db.c` par un module PostgreSQL (le reste du code ne
  dépend que de `db.h`).
* La limitation des tentatives de connexion est en mémoire et repart de zéro
  au redémarrage.
* Hébergement gratuit (Render) : disque éphémère et mise en veille après
  ~15 min ; un disque persistant (offre payante) ou un VPS est nécessaire pour
  une utilisation réelle.
