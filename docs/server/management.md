# The management system, step 4: hs-control, Quests and Content

Status: built through M9 (phase two step 4, branch `phase2/step4-content-db`): slices M1 (the hs-control skeleton),
M2 (accounts, sessions, roles, tokens, the audit log, hsctl), M3 (the world link, `hs_audit` in the registry's audit
sink), M4a (`content.published`), M4b (quest change sets, review, merged delivery), M4c (the quests git export and
history), M5 (quest tests from hs-control), M6 (content change sets), M6b (client policy and AA change sets), M7 (the
WebSocket and GUI part one), M8 (GUI part two: Content, Policy, the change set page's diffs and conflicts, Admins) and
M9 (the quest data editors: conversations and turn-ins) (see slices 1 to 9 for what differs from the design). The
live scripts were run by the integrator at each wave's merge.
**Not run yet (by hand):** the browser checklists in `utils/control/smoke/gui.md` (sections 1-8 for M7, section 9 for
M8, and section 10 for M9). **Not done:** Node is not yet in the build image (owner's answer 37): `hs-control/web/tools/install-node.sh`
and the two Dockerfile lines in `gui.md` ("Before you start") still have to go into the image's Dockerfile, which is
in the hailstone-test-server repository (`docker/Dockerfile`); until then Node is installed into the running
container by hand. **Left for later:** Add-ons section and add-on API tokens (step 5, answer 31), process
supervision, Deploy, Cluster, Dashboard and backups (step 5), live operations, rules, logs, accounts and the in-game
tools (step 6).

This is the part of the management system (plan: "Management system (replaces Spire)") that step 4 needs: the
control service `hs-control`, its API, admin accounts and the audit log, the `hsctl` command-line tool, the web GUI,
and the two step 4 sections, **Quests** and **Content**. Process supervision, Deploy, Cluster, Dashboard and
backups are step 5. Live operations, rules, logs and accounts are step 6.

It builds on what step 4 already has:

- quests in `quest_scripts`, the git export and import, the header index ([quests.md](quests.md));
- the quest test runner ([quest-tests.md](quest-tests.md));
- the content feed and `#content apply` ([content-feed.md](content-feed.md));
- the four databases ([databases.md](databases.md)).

It leans on the content registry and change sets designed in parallel ([content-registry.md](content-registry.md)),
and on [quest-data.md](quest-data.md) and [hailstone-native.md](hailstone-native.md). [The interface it needs from
the registry](#what-this-needs-from-the-content-registry) is at the end, answered by the registry's design. Where
the two disagree, the registry wins and this document follows it. Shared numbers and the merged landing order
(slices `M1`...`M9` here) are in [step4-plan.md](step4-plan.md).

## What step 4 delivers, and what it doesn't

The minimum that makes editing real:

| In step 4 | Later |
|---|---|
| `hs-control` runs beside world. It serves the API and the GUI and talks to world | Supervising processes and replacing spire-launcher (step 5); hs-node (step 5) |
| Admin accounts, Argon2id passwords, TOTP, sessions, API tokens, five roles | Linking in-game GMs to admin roles for the Server Management window (step 6) |
| An append-only audit log, written in the same transaction as the change | Moving the audit log to an outbox once the logs schema gets its own server (step 5) |
| Quests: list, search, read, edit, Lua 5.5 check, header check, test runner, publish, reload live, git history, revert | Conversation and turn-in editors in the GUI (slice M9, owner's choice whether in step 4). The quest data format and the editor contract they build on are designed in quest-data.md (its slice Q9) |
| Content: generic row editors for NPCs, spells, loot, merchants, factions, tasks, spawns and fellowship kits; drafts as change sets; validate, publish, revert. Items and AAs become editable once the registry serves them (content-registry.md R3c and R5) | The spawn map view; the content git export (content-registry.md R8, run by world) |
| Client policy: `hs_client_policy` (designed in [hailstone-native.md](hailstone-native.md) section 1) edited as change set rows, live through feed domain 6, with a Policy page (slice 6b) | The in-game Server Management window as an API client (step 6, below) |
| `hsctl`: login, status, quests, change sets, audit, admin accounts | `hsctl deploy`, `hsctl cluster` (step 5) |
| Web GUI: Svelte + TypeScript, shipped with the release, served by hs-control | Dashboard, Deploy, Cluster, Database (step 5); Live ops, Rules, Logs, Accounts (step 6); add-on custom pages |
| | "A test world takes the change set first, live gets it after" (plan, "Live content changes"): step 5, with Cluster, because it needs two worlds under one hs-control. Until then the content git export/import moves a change set between worlds (content-registry.md section 12) |
| | Add-ons with the `admin` capability calling the API: step 5. Model: an add-on gets an API token (below) with a scoped role named `addon:<name>`, whose permissions are the intersection of a role the owner picks and the add-on's approved capabilities. No new auth path |

Two gaps found while reading:

- The plan puts the management system's **Add-ons** section in step 3. Step 3 built `#addon` and `hs.admin`
  ([addons.md](addons.md)), but no API or GUI. This document doesn't design that section. It fits as an extra slice
  after slice 8 (it wraps `hs.admin` through world). **Owner's choice:** now or in step 5 (proposed: step 5, with
  add-on API tokens, so both arrive together).
- The plan's Quests section lists "conversation and turn-in editors". quest-data.md designs their format and contract
  (form model, kind schema, `quest-data:put`, the `hs_quest` document descriptor; its slice Q9). The GUI pages
  themselves are slice M9 here, after M8 and Q9. **Owner's choice:** M9 at the end of step 4 (proposed in
  step4-plan.md) or in step 5.

## Architecture

```
 browser ──SSH tunnel──┐
 hsctl (on the server) ─┤ HTTP + WebSocket, 127.0.0.1:3010
                        ▼
                  ┌───────────┐  servertalk "HsControl" (SharedKey)  ┌───────┐ servertalk ┌───────┐
                  │ hs-control│ ───────────────────────────────────► │ world │ ─────────► │ zones │
                  └─────┬─────┘ ◄─── replies, events ─────────────── └───┬───┘            └───────┘
                        │ content DB: change sets, quest_scripts, source tables, feed journal
                        │ player DB: admin accounts     runtime DB: sessions     logs DB: audit
                        ▼
                     MariaDB
```

- **hs-control writes.** A publish writes the content DB in one transaction: the source rows, the feed journal,
  the change set's state and the audit rows. It then tells world.
- **World makes the change live.** World adopts the version hs-control journaled (content-registry.md `RunApply`
  kind `adopt`, on world's apply worker), tells the zones what to reload, and the zones tell their clients. These
  are the paths `#content apply` and `#reloadquests` already use.
- **World stays the hub for zones.** hs-control never connects to a zone. In step 5, zone hosts report to
  hs-control directly for supervision. The content and quest paths stay as they are.

Decision: hs-control writes publishes, not world. This keeps validation, the content DB transaction and the audit in
one process, and keeps world's main thread free of it. It also leaves hs-control in charge when world is down or
restarting.

Decision: hs-control talks to world over servertalk (a new connection identity), not through the DB or a new
channel. Servertalk is already authenticated by the shared key (`world/main.cpp:290-294`). World already routes
identities (`world/main.cpp:298-420`), and every reload already travels this way (`world/zonelist.cpp:938`).

### hs-control in step 4 and step 5

| | Step 4 | Step 5 |
|---|---|---|
| Started by | A restart loop beside Spire, in the server container's command (below) | It is the container's main process |
| Processes | None. Spire's launcher still starts world, zones, login and UCS | Starts, stops and supervises them (replaces spire-launcher); hs-node on each machine |
| World link | A servertalk client of world | The same, plus the zone hosts' own links |
| API sections | auth, admins, tokens, audit, status, quests, changesets, content, jobs | deploy, cluster, nodes, metrics, backups |

Because hs-control is a separate process, a world crash doesn't take the GUI down. A publish made while world is
down is committed, and world picks it up when it boots: its boot apply (`world/main.cpp:284`) and the hello below.
The reloads it needs are not lost: they are persisted per change set (`live_state`, below) and sent at the hello.

**One instance.** At start hs-control takes `GET_LOCK('hs_control_instance', 0)` on a connection it keeps open for
its life. If the lock is held, it logs "another hs-control is running" and exits 1. A second copy then cannot steal
the world link.

**Test server command (step 4).** `test-server/docker-compose.yml:70` becomes:

```yaml
command: ["bash", "-c", "rm -f /server/logs/*.pid; [ -f /server/.setup-done ] || exec sleep infinity;
  (while true; do /server/bin/hs-control --listen \"$(hostname -i | awk '{print $1}')\"; sleep 5; done) &
  exec /server/spire http:serve --port 3000"]
```

and the ports list gets `"127.0.0.1:3005:3010/tcp"`. `init: true` (already set) reaps the loop if Spire exits.
`hostname -i` can print several addresses (IPv4 and IPv6); the listen check refuses a list, so the command keeps the
first. `/server/hailstorm.json` gets `"control": {"allow_non_loopback_listen": true}`.

## Code layout

New top-level target `hs-control/` (added to `CMakeLists.txt` beside `world`, line 144). It links `common` and
`lua`.

| File | What |
|---|---|
| `hs-control/main.cpp` | Config, DB connections, event loop, CLI subcommands (`admin:create-owner`, `admin:token`, `quests:git-init`) |
| `hs-control/control_config.{h,cpp}` | The `control` block of `hailstorm.json` |
| `hs-control/http/server.{h,cpp}` | HTTP and WebSocket on one port: websocketpp over `EQ::Net::TCPServer` |
| `hs-control/http/router.{h,cpp}` | Routes, JSON bodies, errors, Host and Origin checks, bearer auth, rate limits |
| `hs-control/http/static_files.{h,cpp}` | Serves the GUI from `web_root`; checks its manifest version |
| `hs-control/auth/{password,totp,sessions,roles,tokens}.{h,cpp}` | Accounts, TOTP, sessions, API tokens, permissions |
| `hs-control/api/{auth,admins,audit,status,quests,changesets,content,jobs}.cpp` | One file per section |
| `hs-control/world_link.{h,cpp}` | The servertalk client, its request ids, and merged delivery of pending change sets |
| `hs-control/audit_sealer.{h,cpp}` | Seals the audit chain (one writer) |
| `hs-control/jobs.{h,cpp}` | The worker pool, job records and progress to WebSocket subscribers |
| `hs-control/quests/{lua_check,git,test_runner}.{h,cpp}` | Syntax and header checks, git history and commits, the test runner |
| `hs-control/web/` | The Svelte GUI's source (below) |
| `hsctl/main.cpp` | The CLI. Uses `httplib::Client` (`common/http/httplib.h`) |
| `common/hs_control_protocol.h` | ServerOPs and the JSON envelope shared with world |
| `common/hs_audit.{h,cpp}` | Writing and reading the audit log. world and hs-control both write it |
| `common/content_changes.{h,cpp}` | Change sets, table descriptors, canonical rows, publish (which calls the registry's `RunApply`, kind `publish`) |
| `world/world_control_link.{h,cpp}` | World's side of the `HsControl` connection |
| `common/hs_content_invalidate.{h,cpp}` | `ServerOP_HsContentInvalidate` encode, decode and merge (world and zone) |
| `common/content_feed.{h,cpp}`, `common/content_apply.{h,cpp}`, `world/world_content_feed.{h,cpp}` | **Not edited here.** `Plan(force_bump)`, `WriteJournalBody`, `RunApply` kinds `publish` and `adopt`, `Feed::Adopt(ApplyOutput&&)`, `WorldContentFeed::AdoptJournal()`, the publish lock in world and the audit sink hook are all content-registry.md slice R3a; this design calls them |
| `zone/worldserver.{h,cpp}` | The pending invalidation, merged and run at the tick; `ProcessReload(..., announce)` |

### Threads

hs-control has one libuv event loop. It runs HTTP, WebSocket, the world link and timers. It uses the same `EQ::Net`
classes as world, so it has the same model. Slow work goes to a worker pool, `EQ::Event::TaskScheduler`
(`common/event/task_scheduler.h:26`): DB queries, Lua checks, git and test runs. Results come back to the loop
through a `uv_async_t` queue (a new helper, `hs::control::LoopQueue`). Each worker owns its own `Database`
connection (MariaDB connections are not shared between threads).

Decision: 4 workers. Publishes are serialised in process (one at a time) and across processes by a DB lock (below).

Password hashing has its own pool of 2 threads, behind a queue of at most 8 waiting checks; a login that finds the
queue full gets 429. A slow or flooded login then never holds the 4 workers that publishes and tests use.

Decision: a separate 2-thread pool for Argon2id. Each check costs about 64 MiB and 0.1 s at `INTERACTIVE`, and a
bounded queue caps the memory an unauthenticated caller can make hs-control use (2 x 64 MiB).

## Configuration

`hailstorm.json` (read by `EQEmuConfig::parse_hailstorm_config`, `common/eqemu_config.cpp:34`) gets a `control` block:

```json
{ "control": {
    "listen": "127.0.0.1", "port": 3010,
    "allow_non_loopback_listen": false,
    "web_root": "hs-control/web",
    "secret_key_file": "hs-control/secret.key",
    "quests_git": "",
    "session_idle_minutes": 30, "session_max_hours": 12,
    "workers": 4
} }
```

- `listen` must be a loopback address. hs-control refuses to start on any other address unless
  `allow_non_loopback_listen` is true. That exception is for a container whose port is published on the host's
  127.0.0.1 only. Docker forwards to the container's own interface, so a container can't listen on its loopback and be
  reached from the host. The test server needs it: `127.0.0.1:3005:3010` in its compose file. With the flag set,
  `listen` must still be one address (the container's bridge address, read with `hostname -i` by the start loop
  and passed as `--listen`), never `0.0.0.0`. Other containers on the same Docker network can reach that address; the
  Host check does not stop them, because they can send any Host. Only the login and TOTP stand between them and the
  API. On the test server the only other container is MariaDB. When a stack adds containers, hs-control's server
  gets its own internal network (`networks: hsctl: internal: true`) shared with nothing but the published port.
- `quests_git` empty means the configured quests folder (the folder `quests:export` writes).
- `secret_key_file` holds 32 random bytes (mode 0600) that encrypt TOTP secrets. hs-control creates it at first start.

Decision: the listener refuses non-loopback addresses by default, and the only exception is the explicit container flag.
The plan's "over SSH only" then can't be broken by a typo.

## HTTP and WebSocket library

What the tree already has:

- cpp-httplib 0.11.2 (`common/http/httplib.h:11`), used by the zone sidecar. It has no WebSocket support, and it runs
  handlers on its own thread pool.
- websocketpp (`submodules/websocketpp`, `config::core`, `common/net/websocket_server_connection.h:31`). Its
  transport is EQEmu's libuv TCP (`common/net/websocket_server.cpp:55`).

Decision: hs-control uses websocketpp for both HTTP and WebSocket, on one port, in the libuv loop. Non-upgrade requests go to
websocketpp's `http_handler`, with `defer_http_response()` for answers that wait on a worker. The body limit
(`set_max_http_body_size`) is 8 MiB: a 1 MiB script can grow up to 6x when JSON escapes control characters
(`\u0001`), and the script limit is checked after decoding. This gives one port to tunnel, one thread model, and
no new dependency. `httplib::Client` is used only by `hsctl`.

Known limits of websocketpp's HTTP side: it answers one request per connection and then closes (no keep-alive), and
it has no chunked bodies (requests with `Transfer-Encoding: chunked` get 411). Through an SSH tunnel each GUI call
then opens a new forwarded channel. That costs a few ms on a LAN and is fine for an admin GUI; the GUI keeps its live
data on the one WebSocket. If it proves too slow, the cpp-httplib fallback below gives keep-alive.

hs-control does not reuse `EQ::Net::WebsocketServer` itself. That class logs in any connection from 127.0.0.1 with
no password (`common/net/websocket_server.cpp:99`, `:200`), and through an SSH tunnel every connection comes from
127.0.0.1. hs-control only reuses its transport pattern.

If websocketpp's HTTP side proves too thin, the fallback is a newer cpp-httplib for HTTP on the same port, with
websocketpp kept for WebSocket only. Both stay vendored.

## The API (version 1)

Every path starts with `/api/v1/`. A breaking change gets `/api/v2/`, and v1 stays while the GUI, hsctl or add-ons with
the `admin` capability use it.

### Conventions

- Bodies are JSON (UTF-8). Errors are `{"error": {"code": "conflict", "message": "...", "details": [...]}}` with
  the HTTP status: 400 invalid, 401 not logged in, 403 role, 404, 409 conflict, 422 validation failed,
  429 rate limited, 503 world not connected (only where world is needed).
- Lists use keyset pages: `?limit=100&after=<cursor>`, answered with `{"items": [...], "next": "<cursor>|null"}`.
- Quest paths contain `/`, so they are passed as `?path=`.
- Optimistic concurrency: a row's `base_hash` (below) must match what the client last read. If it doesn't, the
  answer is 409 and nothing is written. Scripts use the same `base_hash`; for `quest_scripts` it covers `path` and
  `body` only (see "Canonical row"), so a zone rewriting `attach` doesn't cause a conflict.
- Every request gets an `X-Request-Id`. It is logged and stored in the audit row it causes.

### Security on every request

- **Host check:** the `Host` header's name must be `127.0.0.1`, `localhost` or `[::1]` (any port, since the tunnel's
  local port varies). This blocks DNS-rebinding attacks from a web page in the admin's browser.
- **Origin check:** on every request and on the WebSocket upgrade, `Origin` must be absent (hsctl) or equal
  `http://` + the `Host` header exactly: scheme, host and port. A page on `http://localhost:3004` (Spire through the
  same tunnel) is refused when hs-control is at `localhost:3005`.
- **No cookies.** The session token travels only in `Authorization: Bearer <token>`. The GUI keeps it in
  `sessionStorage` (per tab, gone when the tab closes). Browsers scope cookies by host, not port, so a cookie would
  be sent to Spire and every other localhost service the admin opens through the tunnel. Without a cookie the browser
  never attaches credentials on its own, so there is no CSRF to defend against and no CSRF token.
- **WebSocket ticket:** browsers can't set headers on a WebSocket upgrade, so the GUI first calls `POST
  auth/ws-ticket`, which returns a random ticket valid for 30 s and usable once, bound to the session. The upgrade is
  `GET /api/v1/ws?ticket=...`. The socket lives as long as the session.
- **Headers:** `Content-Security-Policy: default-src 'self'; script-src 'self'; connect-src 'self'; frame-ancestors
  'none'`, `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer`, and `Cache-Control: no-store` on
  `/api`. The strict CSP is what protects the token in `sessionStorage` from injected script.
- **Rate limits:** 20 requests a second per session, a burst of 40. Before a session exists (`auth/login`,
  `auth/totp`, `health`): 5 requests a second per client address and 20 a second in total, plus the login limits
  below. Through a tunnel every client is 127.0.0.1, so the per-address limit is effectively global there; that is
  accepted.

Decision: bearer tokens from `sessionStorage`, not a cookie. It closes the cross-port cookie leak and removes CSRF;
the cost is that a new tab needs a new login, which is acceptable for an admin tool.

### Endpoints

| Method and path | Permission | What |
|---|---|---|
| `GET health` | none | `{"ok": true, "build": "<git sha>"}`. Nothing else is open without login |
| `POST auth/login` `{name, password}` | none | `{"stage": "totp", "ticket": "..."}` (ticket valid for 2 min) |
| `POST auth/totp` `{ticket, code}` | none | Returns `{token, admin, role, expires}`. At most 5 tries per ticket |
| `POST auth/logout`, `GET auth/me` | any | |
| `POST auth/ws-ticket` | any | `{ticket}` for the WebSocket upgrade |
| `POST auth/password` `{old, new}` | any | Ends the account's other sessions |
| `POST auth/totp/enroll`, `POST auth/totp/confirm` `{code}` | any | Re-enrolls TOTP. The old secret stays until the new one is confirmed |
| `GET/POST admins`, `PATCH admins/{id}` `{role?, disabled?}`, `POST admins/{id}/reset` | `admins.manage` | Reset sets a new temporary password and requires TOTP enrollment at the next login |
| `GET/POST tokens`, `DELETE tokens/{id}` | any (own tokens) | API tokens for hsctl and scripts |
| `GET audit?actor=&action=&target=&since=&until=` | `audit.read` | Pages of audit rows |
| `GET status` | `status.read` | World link state, feed set and version, zones (from world), Spire still running (yes/no), build |
| `GET quests?q=&prefix=&kind=` | `quests.read` | Paths, checksum, attach target, updated_at and updated_by. `q` searches path and body |
| `GET quests/file?path=` | `quests.read` | Body, checksum, attach |
| `POST quests/check` `{path, body}` | `quests.read` | Syntax and header results (below). Writes nothing |
| `GET quests/history?path=`, `GET quests/history/{sha}?path=` | `quests.read` | Git log for a path; one version and its diff |
| `POST quests/tests` `{changeset?, paths[]}` | `quests.test`; with a `changeset` holding scripts, `quests.edit` | Starts a test job. Returns `{job}`. Testing a draft runs its unpublished code |
| `POST quests/reload` `{zones: "*" or [short names], reset_timers: false}` | `quests.reload` | Reload without a change |
| `GET changesets?state=`, `POST changesets` `{title, description}` | `changes.read` / `changes.edit` | |
| `GET changesets/{id}` | `changes.read` | Rows with before and after, the last validation |
| `PUT changesets/{id}/rows` `{table, key, op, base_hash, row}` | `changes.edit`; for `quest_scripts`, `quests.edit` | Adds or replaces one row change in a draft (`partial` since M6; `rebase` since M8: moves a drafted row onto the current `base_hash`, a drafted insert whose key now exists becomes an update of it; a partial rebase fills from the row now) |
| `DELETE changesets/{id}/rows?table=&key=` | `changes.edit` | |
| `POST changesets/{id}/validate` | `changes.edit` (M4b: it takes the publish lock) | Runs every check in a transaction that is rolled back. Returns the problems |
| `POST changesets/{id}/publish` `{spawns: "next_boot"|"repop", reset_quest_timers: false}` | `changes.publish`; if it holds scripts, also `quests.edit` | Below |
| `POST changesets/{id}/abandon`, `POST changesets/{id}/revert` | `changes.edit` / `changes.publish` | Revert makes and returns a new draft holding the before values |
| `POST content/apply` | `content.apply` | Same as `#content apply`: publishes direct edits made to fed tables outside change sets |
| `POST content/published` `{version?, changesets?, reloads?, npc_types?, spawn_groups?, spawn_zones?, spawns?, quests?, reset_quest_timers?, summary?}` | `content.apply` | Sends world one `content.published` (slice M4a): adopt, invalidate every zone, one GM line. For publishes made outside change sets (`hs-control content:publish`) and to re-deliver by hand; change sets send it themselves (M4b) |
| `GET content/tables` | `content.read` | The table descriptors (below) |
| `GET content/{table}?q=&<column>=&zone=` | `content.read` | Search and filters from the descriptor |
| `GET content/{table}/row?key=` | `content.read` | The row and its `base_hash` |
| `GET content/{table}/refs?key=` | `content.read` | Rows that refer to this one (an item's loot drops and merchants, for example) |
| `GET policy?changeset=` | `content.read` | The client policy as rows plus `RenderForClient` text, as it is or as it would be after the draft; and `hs::policy::Validate`'s result |
| `GET quest-data?q=&after=&limit=` | `content.read` | Slice M9: the quest data drafts (`hs_quest`) with title, enabled, their say and trade rule counts, updated_at and updated_by. `q` searches name and title, case ignored |
| `GET quest-data/schema` | `content.read` | Slice M9: the kind registry as JSON Schema (`world quest-data:schema`'s output), for the editors' forms |
| `POST quest-data/check` `{document}` | `content.read` | Slice M9: one document checked as `quest-data:check` does (structure, compile, references), without writing: `ok`, `canonical`, `base_hash`, `errors`, `warnings`, `compiled_bytes`, and `scripts`, the published scripts calling `quest.data("NAME")` |
| `GET audit/verify` | owner | Walks the sealed audit chain; reports the first break and unsealed rows older than 10 minutes |
| `GET jobs/{id}` | owner of the job, or `audit.read` | State, output so far, result |
| `POST resume/rotate` | `cluster.manage` | Step 5, slice C5-1 (client-resume.md 5.3): a new current resume key in `resume.key`, the old current becomes the previous one; answers the key ids only; audited `resume.rotate`. `hsctl resume rotate`. hs-control also rotates the key when it is 7 days old (checked hourly), audited `resume.rotate` with source `system` and admin name `hs-control` |
| `GET ws` (upgrade) | any | The WebSocket (below) |

Quest edits are change sets too: a change set row on table `quest_scripts`, keyed by `path`. One change set can hold
scripts and content rows together, and they publish together.

Decision: one change set mechanism for quests and content, not a separate save path for scripts. A quest fix often
needs an NPC or loot change with it, and both then go live in the same publish and revert together. For a quick fix
of one script, the GUI's "Save and publish" makes a one-row change set and publishes it in one click.

### WebSocket

`GET /api/v1/ws?ticket=...`. The ticket from `auth/ws-ticket` is checked and used up at the upgrade (Origin
checked as above); hsctl gets a ticket the same way (built in M7: no `Authorization` on the upgrade). Messages are
JSON text.

Client to server:
```json
{"type": "subscribe", "topics": ["jobs/17", "content.version", "changesets", "world", "audit"]}
{"type": "unsubscribe", "topics": ["jobs/17"]}
```
Server to client:
```json
{"type": "event", "topic": "jobs/17", "data": {"state": "running", "output": "...lines..."}}
{"type": "event", "topic": "content.version", "data": {"set": "…", "version": 118, "changeset": 42}}
{"type": "event", "topic": "world", "data": {"connected": true, "zones": 31}}
```

`audit` needs `audit.read`. A session that ends (logout, expiry, disable) closes its sockets. In step 5 the same socket
carries logs, the player list and metrics.

## Admin accounts and auth

Admin accounts are separate from game accounts. A game GM status grants nothing in hs-control.

All tables of this design (`hs_admin_*`, `hs_audit_log`, `hs_change_sets`, `hs_change_set_rows`) are engine tables:
they are made when missing by their owner (hs-control at start; `hs_audit_log` by `common/hs_audit`, from world or
hs-control, whichever writes first), not by custom migrations (the step 4 rule in step4-plan.md).

### Tables

`hs_admin_accounts` (player DB; losing it locks admins out, so it gets the player DB's backups):

| Column | Type | |
|---|---|---|
| `id` | `INT UNSIGNED AUTO_INCREMENT PK` | |
| `name` | `VARCHAR(64) UNIQUE` | Case-insensitive collation |
| `password_hash` | `VARCHAR(128)` | `crypto_pwhash_str` (Argon2id) with `OPSLIMIT_INTERACTIVE`, `MEMLIMIT_INTERACTIVE`, the same call and limits as the login server (`loginserver/encryption.cpp:336-345`) |
| `role` | `ENUM('owner','admin','gm','content_developer','read_only')` | |
| `totp_secret` | `VARBINARY(64) NULL` | 20 random bytes, sealed with `crypto_secretbox_easy` under the key file. NULL until enrolled |
| `totp_pending` | `VARBINARY(64) NULL` | A secret being enrolled |
| `totp_last_step` | `BIGINT NOT NULL DEFAULT 0` | The last accepted time step. A code is accepted once only |
| `recovery_codes` | `TEXT NULL` | JSON array of SHA-256 hashes (hex) of 10 one-time codes. Each code is 20 random base32 characters (100 bits), so a fast hash is enough, and a check costs nothing |
| `game_account_id` | `INT UNSIGNED NULL` | The game account linked to this admin (`hs-control admin:link`): the in-game Server Management window authorizes by it (hailstone-native.md, N8c) |
| `disabled` | `TINYINT NOT NULL DEFAULT 0` | |
| `must_change_password` | `TINYINT NOT NULL DEFAULT 0` | |
| `failed_logins`, `locked_until` | `INT`, `DATETIME NULL` | Password and TOTP failures both count |
| `grants` | `SET('quests.edit') NOT NULL DEFAULT ''` | Extra permissions beyond the role (see Roles) |
| `created_at`, `created_by`, `password_changed_at`, `last_login_at` | | |

`hs_admin_sessions` (runtime DB; losing it logs everyone out, nothing more; added to `kRuntime`,
`common/database/db_roles.cpp:12`):

| Column | Type | |
|---|---|---|
| `token_hash` | `BINARY(32) PK` | SHA-256 of the 32-byte random session token (sent as `Authorization: Bearer`) |
| `admin_id` | `INT UNSIGNED` | |
| `kind` | `ENUM('web','cli')` | |
| `created_at`, `last_seen_at`, `expires_at` | `DATETIME` | Idle and absolute limits from the config |
| `user_agent` | `VARCHAR(255)` | |

`hs_admin_tokens` (player DB): `id`, `admin_id`, `name`, `token_hash BINARY(32)`, `role` (at most the
admin's role), `created_at`, `last_used_at`, `expires_at NOT NULL`, `revoked_at NULL`. A token is shown once, at
creation. It is `hst_` + 43 base64url characters.

- Every token expires: at most 90 days, and at most 30 days for an `owner` or `admin` token.
- On every request the effective role is the lower of the token's `role` and the admin's current role, and the
  request is refused if the admin is disabled. A demotion therefore caps the admin's tokens at once, and disabling an
  admin stops them. The same check applies to sessions. `PATCH admins/{id}` with `disabled` also deletes the
  admin's sessions.

### Login

1. `auth/login` checks the name and password. Wrong name and wrong password give the same answer and take the same
   time (a dummy Argon2id check runs for unknown names).
2. After 5 failures on a name, every further try waits 30 s. After 10, the account is locked for 15 minutes. The
   unauthenticated limits above apply too, and Argon2id runs on its bounded pool. Every failure is audited.
3. `auth/totp` accepts RFC 6238 codes: HMAC-SHA1 (OpenSSL), 30 s steps, 6 digits, one step either side. A code whose
   step is not above `totp_last_step` is refused. A recovery code works in place of a code and is used up.
   A ticket allows 5 tries, then it is void. Every wrong code also counts in the account's `failed_logins`, so the
   lockout after 10 covers TOTP guessing with a known password: at most 10 guesses per 15 minutes, against 3 valid
   codes in 10^6.
4. The answer carries the session token. The GUI keeps it in `sessionStorage`; hsctl keeps it in its session file.

Decision: TOTP is required for every role, read-only included. The plan says "TOTP two-factor login" without
exceptions, and a read-only account still sees every script and every content row.

Decision: SHA-1 TOTP. Every authenticator app supports it, and RFC 6238's SHA-1 form is not weakened by SHA-1's
collision attacks.

### Bootstrap

`hs-control admin:create-owner <name>` runs on the server (SSH access is the trust). It works only while no owner
exists. It prompts for a password, then prints the TOTP `otpauth://` URI and the recovery codes.
`hs-control admin:token <name> --role R --expires 1d` makes an API token for scripts such as the live tests. Both
are audited with source `cli-local`.

### Roles

| Permission | owner | admin | gm | content_developer | read_only |
|---|---|---|---|---|---|
| `status.read`, `quests.read`, `content.read`, `changes.read` | yes | yes | yes | yes | yes |
| `quests.test` | yes | yes | yes | yes | no |
| `quests.reload` | yes | yes | yes | yes | no |
| `changes.edit` | yes | yes | no | yes | no |
| `changes.submit` (send a change set for review) | yes | yes | no | yes | no |
| `changes.publish` (publish directly) | yes | yes | no | no (submits for review) | no |
| `changes.approve` (approve someone else's submitted change set) | yes | yes | no | no | no |
| `quests.edit` (draft, test and publish scripts) | yes | yes | no | no (no grant before step 5) | no |
| `content.apply` (publishes direct DB edits) | yes | yes | no | no | no |
| `audit.read` | yes | yes | yes | no | no |
| `audit.verify` | yes | no | no | no | no |
| `admins.manage` | every account | gm, content_developer, read_only | no | no | no |
| `cluster.read` (step 5) | yes | yes | yes | no | no |
| `cluster.manage` (step 5) | yes | yes | no | no | no |
| `deploy.read` (step 5) | yes | yes | yes | yes | yes |
| `deploy.run`, `deploy.rollback` (step 5) | yes | yes | no | no | no |
| `backups.read`, `backups.run` (step 5) | yes | yes | no | no | no |

The table is code (`hs-control/auth/roles.cpp`), tested as a whole. The step 5 rows are step5-plan.md 1.10's, added
by slice C5-1 for every step 5 path that needs them. The owner answered (step4-plan.md section 5,
answer 34): until the Lua sandbox in step 5, `quests.edit` is owner and admin only. So no grant can be given in
step 4. The `hs_admin_accounts.grants` column (`SET('quests.edit')`) stays for step 5, a grant stored in it adds
nothing, and the owner can only clear one.

**Quest editing is owner-level trust.** A script runs with the full Lua standard library in every zone:
`luaL_openlibs` (`zone/lua_parser.cpp:1175`), and even with `SANITIZE_LUA_LIBS` the `io` library stays
(`lua_parser.cpp:1189-1192` pushes nil but the `lua_setglobal` is commented out). `hailstone.lua` itself writes files with `io`. Whoever can
publish a script can read `eqemu_config.json` (DB credentials), the DB tables behind hs-control, and
`hs-control/secret.key`, and so can make themselves owner. Roles, TOTP and the audit don't hold against them. The
same goes for running a draft in the test runner, which executes the script in a process running as hs-control's
user. Hence the separate `quests.edit`, given only to owner and admin (and, by answer 34, to nobody else before the
step-5 sandbox).

Decision: split `quests.edit` from content edits and say plainly that it is owner-equivalent, rather than sandbox
in step 4. Sandboxing zone Lua (removing `io`, `os.execute`, `os.remove`, `os.rename`, `package.loadlib`,
`require` of C modules) breaks `hailstone.lua` until its file work is native (hailstone-native.md) and needs every
converted quest checked. **Owner's choice:** when to sandbox zone Lua (proposed: once hailstone.lua's file features
are native, late step 4 or step 5), and whether the test runner should run as a separate unprivileged user with
`io`/`os` removed from `runner.lua`'s environment before then (small: a `setpriv`/`runuser` wrapper in the container
and a stripped `_ENV`).

Review rule (owner's answer, step4-plan.md section 5): a content developer's publish (quests, content, policy) is
submitted for approval; an admin or owner approves and publishes it, and may publish their own change sets directly.
Hence `changes.submit` without `changes.publish` for content developers, and `changes.approve` for admins and owners.
The `submitted` / `approved` / `rejected` change set states, with the approver in the audit log, are M4b's and M6's;
they ask `hs::control::auth::PublishRouteFor` (direct, review or denied) and `MayApprove` (built in M2).

## The audit log

`hs_audit_log`, in the logs DB (added to `kLogs`, `common/database/db_roles.cpp:27`):

| Column | Type | |
|---|---|---|
| `id` | `BIGINT UNSIGNED AUTO_INCREMENT PK` | |
| `at` | `DATETIME(6)` | |
| `source` | `ENUM('web','cli','cli-local','ingame','world','system')` | |
| `admin_id`, `admin_name`, `role` | | Name and role as they were. For `ingame` and `world`: the game account and character |
| `request_id` | `CHAR(16)` | |
| `action` | `VARCHAR(64)` | `auth.login`, `auth.login_failed`, `auth.totp_failed`, `admin.create`, `admin.role`, `token.create`, `changeset.publish`, `changeset.revert`, `quests.reload`, `content.apply`, ... |
| `result` | `ENUM('ok','denied','failed')` | |
| `target_type`, `target_key` | `VARCHAR(64)`, `VARCHAR(512)` | For example `npc_types` and `{"id":1234}`, or `quest_scripts` and `{"path":"..."}` |
| `changeset_id`, `content_version` | `BIGINT NULL`, `INT UNSIGNED NULL` | |
| `before`, `after` | `LONGTEXT NULL` | The whole row as canonical JSON (below). The whole body for a script. NULL for an insert's before or a delete's after |
| `message` | `TEXT` | |
| `seal_seq` | `BIGINT UNSIGNED NULL UNIQUE` | Position in the chain. NULL until sealed |
| `hash` | `BINARY(32) NULL` | `SHA-256(hash of seal_seq - 1 || canonical JSON of the row's columns above)`. NULL until sealed |

- One audit row per changed row, plus one per action (the publish itself). A publish writes its audit rows in the
  publish transaction. The logs schema is on the same server as the content DB today, and `hs::db::QualifyTables`
  names the schema, so the content connection can write it.
- **Writers never chain.** World (main thread) and hs-control's workers only `INSERT` rows with `seal_seq` and `hash`
  NULL. No writer reads the chain head, so there is no lock and no fork, and world never waits on a publish.
- **One sealer.** hs-control (one instance, by its instance lock) runs a sealer every 5 s on one worker: it reads
  unsealed rows with `at` older than 60 s, `ORDER BY id`, and gives each the next `seal_seq` and its `hash`, in one
  short transaction. The 60 s margin is above the publish transaction's limit (`max_statement_time` and the lock
  wait limits keep it under 30 s), so rows are nearly always sealed in id order; a row that commits later than that
  is simply sealed later, at the head. The chain follows `seal_seq`, not `id`.
- The sealer's `UPDATE` of `seal_seq` and `hash`, once per row, is the only write after insert. Nothing else updates
  or deletes audit rows. Logs retention never touches this table.
- Step 5 (slice D5-9, hot-patch-ops.md 12.6) enforces it with grants on a split server: the game user has only
  `SELECT`, and `INSERT` of every column but `id`, `seal_seq` and `hash`, on `hs_audit_log`, and the sealer connects as its own user, `hs_sealer` (`SELECT`, and
  `UPDATE` of `seal_seq` and `hash` only), from `control.sealer_credentials_file` (default `hs-control/sealer.json`,
  `{"user": ..., "password": ...}`). Without that file the sealer uses the game user, as before the grants.
- `GET audit/verify` (owner) walks the chain by `seal_seq` and reports the first break, and any unsealed row older
  than 10 minutes (a stopped sealer, or a row edited before sealing).
- While hs-control is down, rows from world stay unsealed and are sealed when it starts.
- World writes audit rows too, through `common/hs_audit`. A GM's `#content apply` (and undo, rollback, import-apply)
  is written through the registry's audit sink (content-registry.md 8.1, `SetAuditSink`): on world's apply worker,
  inside the journal transaction, with source `world` (the GM's account and character) or `system` (boot). It is
  one action row with the counts and changed keys; the per-key before and after are in `hs_content_history`,
  linked by `content_version`. World's adopt of an hs-control publish writes no audit row (the publish wrote them).
  `#reloadquests` is written by world on its main thread. CLI tools that write content outside a publish
  (`quest-data:put`, `policy:import`, `content:import`) write their own row in their own transaction.

Decision: seal the chain afterwards with one writer, not chain at insert time. Chaining at insert needs a lock on the
head that a publish would hold for its whole transaction, stalling world's main thread. The cost is a 60 s window in
which a new row is not yet protected by the chain.

Decision: full before and after rows, not diffs. Rows are small (an `npc_types` row is about 2 KB), and a full row
is what a restore needs. The GUI computes the diff.

Decision: a hash chain, not DB grants, for tamper evidence in step 4. All processes share one DB user today.
A separate insert-only user for this table is a step 5 job, with the backups.

Later (step 5): when the logs schema moves to its own server, publishes write audit rows to an outbox table in the
content DB, and hs-control copies them to the logs DB. Until then one transaction is simpler and exact.

## Change sets

A change set is a named list of row changes, made as a draft, validated, then published in one transaction.

`content-registry.md` section 4 defines a change set differently: "what the content tables hold now, compared with
the journal", with no staging. The two fit, and the registry's section 4 says so too: hs-control's draft is a
staging layer above that. A publish writes the draft's rows into the content tables and then runs the registry's
apply pipeline (`RunApply`, kind `publish`) in the same transaction. What the registry calls a change set is what
this publish's plan finds. The tables below are hs-control's drafts only; the registry's journal and history stay
the record of what went live. If the owner approves the registry's selective apply, a publish selects only its
change set's keys, and direct edits wait for `#content apply` (see "Direct edits outside change sets").

`hs_change_sets` (content DB):

| Column | Type | |
|---|---|---|
| `id` | `BIGINT UNSIGNED AUTO_INCREMENT PK` | |
| `title`, `description` | `VARCHAR(200)`, `TEXT` | |
| `state` | `ENUM('draft','published','abandoned','failed')` | `failed`: the last publish was refused. It can be edited and published again |
| `created_by`, `created_at`, `updated_at` | | |
| `published_by`, `published_at` | | |
| `content_version` | `INT UNSIGNED NULL` | The version the publish made |
| `live_state` | `ENUM('none','pending','live') NOT NULL DEFAULT 'none'` | `pending` from the publish's commit until world confirms the reloads; then `live` |
| `live_at` | `DATETIME NULL` | |
| `effects` | `LONGTEXT NULL` | JSON: what must reload (reload types, NPC type ids, spawn group ids, spawn zones, quests, reset timers). Written in the publish transaction |
| `reverts_id` | `BIGINT UNSIGNED NULL` | Set on a revert's draft |
| `git_commit` | `CHAR(40) NULL` | The quests export commit, when scripts changed |
| `validation` | `LONGTEXT NULL` | The last validation's problems (JSON) |

`hs_change_set_rows` (content DB):

| Column | Type | |
|---|---|---|
| `changeset_id` | `BIGINT UNSIGNED` | |
| `table_name` | `VARCHAR(64)` | One of the descriptors' tables, or `quest_scripts` |
| `row_key` | `VARCHAR(512)` | Canonical JSON of the key columns, for example `{"id":1234}` or `{"path":"qeynos2/Guard_Bob.lua"}`. A 255-byte path with escapes fits (`utf8mb4_bin`, so the primary key stays under InnoDB's 3072-byte limit: 8 + 256 + 2048) |
| `op` | `ENUM('insert','update','delete')` | |
| `base_hash` | `BINARY(32) NULL` | Canonical hash of the row when the draft was made. NULL for an insert |
| `base_row` | `LONGTEXT NULL` | That row (for the diff and the audit) |
| `new_row` | `LONGTEXT NULL` | Whole row for insert and update. NULL for delete |
| `seq` | `INT` | Order of entry. Writes are applied by table order (below), not by `seq` |
| | | `PRIMARY KEY (changeset_id, table_name, row_key)` |

**Canonical row:** a JSON object of the row's hashed columns in name order. Values are the text MariaDB returns over
the **text protocol** (`Database::QueryDatabase`, never a prepared-statement read), a JSON string each, and NULL is
`null`. **Canonical hash:** SHA-256 of those bytes. hs-control computes both. Tests pin the format.

- Every read that feeds a hash (the row endpoint, the publish's `SELECT ... FOR UPDATE`, revert building) goes
  through the text protocol, so `FLOAT`/`DOUBLE` print the same way each time. Prepared statements are used only to
  write.
- **Hashed columns:** every column except the descriptor's `server_maintained` list. For `quest_scripts` the hashed
  columns are `path` and `body` only; `checksum`, `attach`, `attach_sum`, `handlers` (hailstone-native.md N5),
  `data_name` (quest-data.md Q6), `updated_at`, `updated_by` are maintained by the server (zones rewrite `attach`,
  `attach_sum`, `handlers` and `data_name` when they load, `common/database/script_store.cpp:490-532`). For content
  tables the list is empty unless a table has such a column (`hs_client_policy`: `updated_at`, `updated_by`).
- **Document descriptors.** A descriptor may carry `document` hooks instead of columns: a hash reader that builds the
  row's canonical document under `SELECT ... FOR UPDATE`, and a writer and deleter that rewrite whatever tables hold
  it, inside the publish transaction. `hs_quest` uses them (quest-data.md section 9: one quest is one row, its
  canonical JSON; Q9 provides the hooks). The hooks are part of slice M6.

### Publishing

`POST changesets/{id}/publish` runs on a worker:

1. `GET_LOCK('hs_content_publish', 10)` on the worker's content connection (MariaDB locks belong to a connection;
   the transaction below runs on the same connection). If the lock isn't free after 10 s, the answer is 409 `busy`.
   An RAII guard runs `RELEASE_LOCK` on every exit path, error or not; if the connection drops, MariaDB releases it.
   World's `#content apply` (and undo, rollback, check) takes the same lock in the registry's Applier
   (content-registry.md section 4, slice R3a), with timeout **0**: if a publish holds it, the GM gets "content is
   being published, try again in a few seconds" at once. Only the boot apply waits, up to 60 s. `quest-data:put`,
   `policy:import` and `content:import` take it too.
2. Create missing tables (DDL commits implicitly, so it runs before the transaction).
3. Check every `quest_scripts` row: Lua syntax and header (below). Problems mean a refusal.
4. `START TRANSACTION`.
5. For each row, in table order (parents before children for inserts, children before parents for deletes):
   `SELECT ... FOR UPDATE`. Its canonical hash must equal `base_hash` (and an insert's key must not exist).
   Otherwise the answer is 409, listing the rows that changed.
6. Write the rows with prepared statements. Columns come from the descriptor's list only, and names are never taken
   from the request.
7. Validate on the new state (reads in the transaction see its own writes), by calling the registry's
   `RunApply` with kind `publish` and `force_bump` in this transaction (content-registry.md 8.1): its read phase
   (`ReadJournal`, `ReadSource` with every registered `DomainHandler`), `Plan`, and validation, which is the feed's
   validation (content-feed.md, "Validation today"), the registry's validators (references, value limits, client
   limits; from R3b) and each domain handler's (`hs::policy::Validate`, kits, quest data). Plus, here:
   - the header index: no new collision between two quests' attach targets.
8. Write the journal at the next version, inside this transaction: `RunApply`'s write step (`WriteJournalBody`,
   `hs_content_meta`, `hs_content_versions` with kind 6 `publish`, and `hs_content_history` from R6, and each
   domain handler's `write`, for example `hs_quest_published`). No segment files: world builds them when it adopts.
9. For each script row: `checksum` = `ScriptStore::Checksum(body)` (MD5, `script_store.cpp:334`), `attach` =
   `ScriptStore::AttachStem(body)`, `attach_sum` = `checksum`, `handlers` and `data_name` from the same scan
   (`ScriptStore::Handlers`), `updated_at`, `updated_by = 'hs-control:<admin>'`. Zones then find every header
   current and don't run their `UPDATE ... CASE` (`script_store.cpp:520-528`) when 30 of them reload at once.
10. Mark the change set `published` with its version, `live_state = 'pending'`, and its `effects`. Write the audit
    rows (unchained, see the audit log).
11. `COMMIT`, then the guard's `RELEASE_LOCK`.

Any failure from step 4 on rolls back, so nothing half-applies. The change set is marked `failed` with the
problems, in a separate statement after the rollback.

After the commit (none of these undo the publish; each failure is reported and retried):

12. Tell world: `content.published` (below), built from every change set with `live_state = 'pending'`, merged.
    World **adopts** the journal hs-control wrote (it doesn't plan again), reloads what changed, and tells zones and
    clients. On world's reply, hs-control sets those change sets `live`.
13. If scripts changed: export them to the quests git folder and commit (below). The commit sha goes in
    `hs_change_sets.git_commit`.
14. Push `content.version` and `changesets` events to WebSocket subscribers.

Validate (`POST changesets/{id}/validate`) is steps 1 to 7, then a rollback.

Decision: every publish moves the content version by one, even when no fed row changed (for example an NPC-only
change). "Content version N" then names exactly one publish everywhere: GUI, audit, git commit, and later the
release manifest. Feed clients that hear of a version without fed changes fetch an empty delta (about 40 bytes).
This needs a `force_bump` option in the feed's plan (content-registry.md R3a).

Decision: optimistic concurrency per row (`base_hash`), not locks on drafts. Two developers can draft against the
same NPC; the second to publish gets a conflict and rebases in the GUI ("take theirs, reapply mine").

### Direct edits outside change sets

Spire's editors and plain SQL still write the content tables in step 4.

- Fed tables: a direct edit takes effect at the next publish or `#content apply`. The feed's plan picks up every
  difference, not only the change set's rows. The publish's audit lists those rows with action
  `content.direct_edit` and no admin (`before` from the journal is unknown, only `after` is recorded). The
  validate result shows them before publishing ("3 rows edited outside change sets will go live too").
- Spire and SQL don't take the publish lock. A direct edit committed while a publish runs is either in the publish's
  read (and journaled and audited as above) or not (InnoDB's snapshot of the transaction); either way it is not lost,
  it goes live at the next publish or apply. World adopting the journal (below) never picks it up unaudited.
- Other tables: a direct edit shows when that table's data next reloads.
- A change set row whose base changed underneath it gets a conflict, as above.

### Revert

`POST changesets/{id}/revert` makes a new draft. Each row gets the published change set's before value, and its
`base_hash` is the after value's hash. If anything has changed those rows since, the revert's publish gets a conflict,
row by row, and the developer decides. A script's revert is its body from the change set's base. Git history can also
revert a single script ("restore this version" in Quests makes a one-row draft).

## Talking to world

### The connection

hs-control is a servertalk client of world (`EQ::Net::ServertalkClient`, the way UCS and QueryServ connect), with
the identity `"HsControl"`. It reads the address and the shared key from `eqemu_config.json`. World adds
`OnConnectionIdentified("HsControl")` and `OnConnectionRemoved` beside the others (`world/main.cpp:298-420`) and keeps
at most one such connection. A second one replaces the first, and the replacement is logged.

### Packets

Three new ServerOPs in `common/servertalk.h`, after `ServerOP_HailstoneContentReply` (0x47A5, line 300). 0x47A6
(`ServerOP_HailstoneContentTaken`, content-registry.md) and 0x47A7 (`ServerOP_HailstoneGuildInvite`,
hailstone-native.md) are taken; 0x47A8-0x47AF stay free; this design takes the 0x47B0 block (all in step4-plan.md):

| Opcode | Value | Direction |
|---|---|---|
| `ServerOP_HsControlRequest` | `0x47B0` | hs-control → world |
| `ServerOP_HsControlReply` | `0x47B1` | world → hs-control |
| `ServerOP_HsControlEvent` | `0x47B2` | world → hs-control |

Each one has the same layout, little-endian:

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x43534854` (`THSC`) |
| 4 | `u16 format` | 1 |
| 6 | `u16 status` | Replies: 0 ok, 1 refused, 2 failed, 3 unknown op. 0 otherwise |
| 8 | `u32 request_id` | Set by hs-control, echoed in the reply. 0 in events |
| 12 | `u32 json_len` | At most 1 MiB |
| 16 | `json_len` bytes | One JSON object, UTF-8: `{"op": "...", ...}` |

A packet whose size is not `16 + json_len`, whose magic or format is wrong, or whose JSON doesn't parse is dropped and
logged.

Decision: a JSON body in a small fixed header, not a C struct per message. This traffic is rare and small. The
content feed doc warns that a grown struct forces world and zones to the same build; with JSON, fields are added
without that, and the hs-control and world builds can differ during step 5's rolling patches.

### Operations (step 4)

| `op` | Direction | Fields | What world does |
|---|---|---|---|
| `hello` | world → hs-control (event, on connect) | `build`, `feed_set`, `feed_version`, `feed_on`, `zones`, `last_published` (highest version world confirmed) | hs-control sends one merged `content.published` for every change set still `pending` (below) |
| `content.published` | request | `changesets` (ids), `version` (the highest), `reloads` (names of existing `ServerReload::Type`s), `npc_types` (ids), `spawn_groups` (ids), `spawn_zones` (short names), `spawns` (`next_boot`/`repop`), `quests` (bool), `reset_quest_timers`, `summary` (one line), `gtid` (a GTID position at or after the publishes' commits, step 5 D5-13: hot-patch-ops.md 12.7.1) | Adopts the journal at `version` (`WorldContentFeed::AdoptJournal()`, content-registry.md R3a: `RunApply` kind `adopt` on the apply worker, then `Feed::Adopt` on the main thread). Sends one `ServerOP_HsContentInvalidate` (below) to every zone. Repops `spawn_zones` if asked. Sends the GMs one line: `summary`. Replies with the adopt's message |
| `content.apply` | request | `admin` | The same as `#content apply`, audited as the admin |
| `content.status` | request | | `Feed::Status()` text and the numbers |
| `quests.reload` | request | `zones` (`"*"` or list), `reset_timers` | `SendServerReload(Quests)` to all, or `ServerOP_HotReloadQuests` per zone (as `ConsoleReloadZoneQuests` does, `world/console.cpp:931`) |
| `zones.list` | request | | Zone servers: id, short name, instance, players, port |
| `feed.version` | event | `set`, `version`, `by` (`gm`/`boot`/`control`) | hs-control pushes `content.version` to WebSocket subscribers. A GM's apply is audited by world itself |
| `zones.changed` | event | the list | Pushed to `world` subscribers |

**Delivery is persisted.** A change set stays `live_state = 'pending'` until world replies to a `content.published`
naming it. hs-control sends one merged `content.published` (union of reload types, ids and zones; `quests` if any
held scripts; `reset_quest_timers` if any asked; `version` the highest) at its own start once world is connected, at
every `hello`, and after each publish. World replies only once it has adopted and sent the invalidations, so
`GET jobs/{id}` for a publish shows "sent to N zones". Re-sending is harmless: adopting a version world already
serves changes nothing, and the reloads are idempotent. Neither a restart of hs-control nor of world loses a
reload. Zones that were up while world was down get them when world is back; zones that boot later load everything
fresh.

Decision: persist pending reloads in `hs_change_sets` rather than in memory. Zones survive a world restart, so
nothing else would tell them about publishes made meanwhile.

### Changes on world and zone

**Feed (common/content_feed): owned by content-registry.md slice R3a.** This design first proposed its own
`Feed::Adopt(Database&)`, `WriteJournal(own_transaction)` and `Plan(force_bump)`. They are folded into the registry's
split of the apply, so there is one set of changes to `common/content_feed.*` and one `Feed::Adopt`:

- Adopting a journal hs-control wrote is `RunApply` kind `adopt` (content-registry.md 8.1): on world's apply worker,
  `ReadJournal`, `ReadSource` and `Restore` in one snapshot; `Changes` are the rows above the version world served;
  never `Plan`, never a new version. The only write is the `resend` mark for withheld fed rows (rows a direct edit
  changed after the publish, `Feed::MarkResend`); those go live at the next publish or apply, audited then as direct
  edits. From R3c it also builds the registry's segments for that version. If the journal is not ahead of what world
  serves, it does nothing. It takes no publish lock: it only reads (and marks).
- `WorldContentFeed::AdoptJournal()` posts that to the worker; the result goes through `Feed::Adopt(ApplyOutput&&)`
  on the main thread, which sends `ServerOP_HailstoneContentVersion` to the zones as an apply does. So world's main
  thread never reads or hashes all content for a publish.
- Only `#content apply`, `content.apply` and the boot apply plan on world (`RunApply` kind `apply`/`boot`).
- `Plan(force_bump)` and `WriteJournalBody` (inside the caller's transaction) are R3a's; hs-control reaches them
  through `RunApply` kind `publish`.

**Zone invalidation: a new message, not new `ServerReload` types.** `ZSList::SendServerReload`
(`world/zonelist.cpp:938-946`) sends a fixed `ServerReload::Request` (`common/server_reload_types.h:156-162`) that has
no room for ids, and the zone's `WorldServer::QueueReload` keys its queue by type (`zone/worldserver.cpp:4618`), so a
second publish would replace the first one's request. Every reload also sends "X reloaded for <zone>" to every GM
(`zone/worldserver.cpp:4646`, `zone/zone.cpp:2878`), per zone and per type.

`ServerOP_HsContentInvalidate` = `0x47B3`, world → zones, little-endian:

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x49435348` (`HSCI`) |
| 4 | `u16 format` | 1 |
| 6 | `u16 flags` | bit 0: reload quests; bit 1: reset quest timers |
| 8 | `u32 version` | The content version this brings the zone to |
| 12 | `u64 reload_mask` | Bit `t` set: run reload type `t` (`ServerReload::Type`, all below 64). Used for `Loot`, `Merchants`, `Factions`, `Tasks`, `NPCSpells` |
| 20 | `u32 npc_type_count` | At most 65,536 |
| 24 | `u32 spawn_group_count` | At most 65,536 |
| 28 | `npc_type_count` x `u32` | NPC type ids |
| ... | `spawn_group_count` x `u32` | Spawn group ids |

Size must equal `28 + 4 * (npc_type_count + spawn_group_count)`, or the packet is dropped and logged.

In the zone (`zone/worldserver.cpp`, beside `QueueReload`): a `PendingInvalidate` (`std::set<uint32> npc_types,
spawn_groups; uint64 mask; uint16 flags; uint32 version`) under `m_reload_mutex`. Each packet is merged into it (set
union, mask and flags OR, version max), never replaced. The tick that processes `m_reload_queue`
(`zone/worldserver.cpp:103`) takes the pending set and runs it once:

- each bit of `mask`: `ProcessReload` with a new `announce = false` parameter, so no per-type GM line;
- `npc_types`: those entries move out of `zone->npctable` (`zone/zone.h:255`) to a retired list freed at zone
  shutdown. Live NPCs keep their `NPCTypedata` pointer (`zone/npc.h:640`), so the old entry must not be freed. New
  spawns load the new row (`zone/zonedb.cpp:1678`);
- `spawn_groups`: those groups are re-read into `zone->spawn_group_list` (`zone/zone.h:248`). `Spawn2` looks its
  group up by id at each spawn (`zone/spawn2.cpp:160`), so the next respawn uses the new group and entries. Slice 6
  must confirm nothing else keeps a `SpawnGroup*`;
- flags bit 0: the `Quests` reload (`:4757`, which re-reads the script index, `zone/quest_parser_collection.cpp:85`),
  or `QuestsTimerReset` with bit 1.

GMs get one line from world per publish (`summary`: "Content version 118 live: change set #42 'Guard fixes' (loot,
3 NPC types, quests)"), not one per zone and type. `ServerReload::Type` and its `Name[]` table are not changed.

Decision: a separate invalidation message rather than new `ServerReload` types. It carries ids, merges instead of
replacing, and keeps GM chat to one line per publish; the fixed reload struct and its by-type queue stay as they are
for `#reload`.

## Quests section

### Lua check

`hs-control/quests/lua_check.cpp`:

- **Syntax:** a fresh `lua_State` with no libraries, then `luaL_loadbufferx(L, body, size, "@<path>", "t")`. This is
  the zone's Lua 5.5.1 (`libs/lua`, with Hailstone Server's patch), so what compiles here compiles in a zone. The error's
  `path:line:` is parsed into `{line, message}` for the editor. Only `.lua` paths are compiled. `mods/load_order.txt`
  and other files are checked only for size and UTF-8.
- **Header:** `ScriptStore::AttachStem(body)` (`common/database/script_store.h:66`) gives the target. The check
  compares it with every other script's target as it will be after the change set. For another script it uses
  `quest_scripts.attach` only where `attach_sum = checksum`; where they differ (a stale header, see
  `script_store.cpp:490-532`) it computes `AttachStem(body)` itself. A new collision is an error. One that already exists is a warning. A computed header ("attaches by its path") is a
  warning.
- **Limits:** 1 MiB per script (measured after JSON decoding), a path of at most 255 bytes, `ScriptStore::SafeKey` (`script_store.h:73`).

### Test runner

`POST quests/tests` starts a job on a worker:

0. Testing a draft that holds scripts needs `quests.edit` (see Roles: the runner executes the draft's code as
   hs-control's user). Testing published scripts needs only `quests.test`.
1. hs-control keeps the git folder in step with `quest_scripts` (it is the export, below). For a test it makes an
   overlay: `cp -al` of the folder into `hs-control/tmp/test-<job>` (hard links, fast), then writes the change set's
   scripts over it as new files.
2. It runs `qtest.py check ROOT <paths>` for scripts with recorded cases (`.tests/`), and `qtest.py smoke ROOT
   <paths>` for every changed script. It uses `posix_spawn` with an argument list (no shell), a 120 s limit, and
   output streamed to `jobs/<id>`.
3. It parses the summary into `{script, cases, passed, failed: [{case, expected, got}]}` and deletes the overlay.

The release ships `quest_runner_lua` in `bin/`, and `qtest.py`, `runner.lua`, `mock_state.json` and
`constants.lua` in `tools/quest-runner/`. Python 3 becomes a runtime dependency of the test button only. Nothing
else in hs-control needs it.

Decision: keep `qtest.py` and don't port it. It is the tested runner (3,704 of 3,713 match). **Owner's choice:**
Python 3 on the server, or a C++ port later.

### Git export and history

- After each publish that changed scripts, hs-control runs `ScriptStore::Export(db, dir, ...)`
  (`common/database/script_store.h:59`). It then commits with `git` through `posix_spawn` (no shell, unlike
  `world/cli/cli_quests.cpp:110-113`): `git add -A`, then `git commit` with the author `<admin name>
  <admin-<id>@hs-control>`, the committer "Hailstone Server", and the message
  `change set #42: <title>` + `Content version 118`.
- One export at a time (a mutex in hs-control). If an export fails, it is retried at the next publish, which exports
  everything again.
- History is `git log --format=%H%x00%an%x00%aI%x00%s -- <path>`, then `git show <sha>:<path>` and `git diff`.
- If the folder isn't a git repository, history is empty with a reason, and `hs-control quests:git-init` creates one
  and commits the current export.

The quests folder is no longer edited by hand. `quests:import` still exists to rebuild the table from git. If someone
runs it, hs-control sees the change (checksums against its export) and commits it as "import".

### Reload

A publish reloads every zone (`ServerReload::Type::Quests`), without resetting timers unless asked. The zone re-reads
the table in one query, so it sees the whole publish or none of it. "Reload" alone (`POST quests/reload`) is for a zone
that missed one.

### The GUI's Quests page

A searchable tree of paths, with an attach column (NPC 1234 in qeynos2 …). The editor is CodeMirror 6 with Lua
highlighting. The check runs as you type (debounced 500 ms through `quests/check`) and marks lines. Buttons: Save to
draft, Test, Save and publish, History (list, view, diff, restore). An open script refuses to save over a newer
publish (409 on `base_hash`) and offers a 3-way merge view. Without `quests.edit` the page is read-only.

## Content section

### Table descriptors

`common/content_changes.cpp` holds a descriptor per editable table:

```cpp
struct TableInfo {
	std::string_view table;           // "npc_types"
	std::string_view section;         // "npcs", "items", "spells", "loot", "merchants", "factions", "tasks", "spawns"
	std::vector<std::string_view> key;     // {"id"}, or {"merchantid", "slot"}
	std::string_view label;           // column shown as the row's name
	std::vector<std::string_view> search;  // columns `q` matches (name LIKE, id =)
	std::vector<Reference> refs;      // {column, table, column, zero_is_none}
	Live live;                        // how a publish goes live (below)
	bool editable;                    // false: shown read-only in step 4
};
```

Columns and types come from `information_schema.COLUMNS` when hs-control starts. A schema migration then needs no
code change. A column that no row can be written to (generated, or unknown type) is read-only.

| Section | Tables | Live in step 4 | Editable |
|---|---|---|---|
| NPCs | `npc_types`, `npc_types_tint`, `npc_spells`, `npc_spells_entries` | Invalidation of those NPC type ids (`npc_spells*`: `NPCSpells` reload): new spawns use the new row. NPCs already up keep theirs (plan: "until they respawn") | yes |
| Spells | `spells_new` | The content feed: zones rewrite the shared spell record (until R3c; from R3c the registry's segments, built by world's adopt), and clients get the row. Running buffs see the new data (see Risks) | yes, flagged in the GUI "affects running buffs" (until content-registry.md R7, or for good if the owner takes its option B); an id above the loaded table is refused (content-feed.md; lifted by R3c) |
| Items | `items` | The registry (content-registry.md R3c: world's adopt builds the segments; R4: items in play follow) | read-only until R3c; then `editable = true` |
| AAs | `aa_ability`, `aa_ranks`, `aa_rank_effects`, `aa_rank_prereqs` | The registry (content-registry.md R5) | yes (slice 6b; read-only until R5) |
| Fellowship | `hs_fellowship_kit_categories`, `hs_fellowship_kits` (hailstone-native.md section 5) | The content feed: domain 7 to clients, domain 23 to zones | yes (M6, after hailstone-native.md N7a) |
| Loot | `loottable`, `loottable_entries`, `lootdrop`, `lootdrop_entries` | `Loot` reload: drops rolled from then on | yes |
| Merchants | `merchantlist` | `Merchants` reload | yes |
| Factions | `faction_list`, `faction_base_data`, `faction_list_mod`, `npc_faction`, `npc_faction_entries`, `faction_association` | `Factions` reload | yes |
| Tasks | `tasks`, `task_activities`, `tasksets` | `Tasks` reload (saves and reloads client task state) | yes |
| Spawns | `spawngroup`, `spawnentry` | Invalidation of those spawn group ids: next respawn | yes |
| Spawns | `spawn2` | Repop of the affected zones when the publish asks for it (`Zone::Repop`, `zone/zone.cpp:1954`, reloads spawn2 and groups); otherwise at the zone's next boot | yes |
| Policy | `hs_client_policy` (hailstone-native.md section 1) | The content feed: domain 6 to clients (capability bit 1 clients get it live), domain 24 (server keys) to world and zones. Validated by `hs::policy::Validate` | yes (slice 6b) |

Decision: items stay read-only until the registry is in (content-registry.md R3c). Publishing them before would
need `#hotfix`, which step 1 disabled because it frees memory still in use. **Owner's choice:** confirm. The
alternative is "publish, live at restart", which breaks the "live" constraint.

Decision: a `spawn2` change goes live by a repop of the zone, chosen per publish, or at the next boot. A live repop
despawns every NPC in the zone, and also clears every quest timer and zone timer (`quest_manager.ClearAllTimers()`
and `StopAllTimers()` in `Zone::Repop`, `zone/zone.cpp:1974-1976`), so running encounters break. Changing spawn
points in place, with NPCs up, is real work and better done with the registry. The GUI warns how many players are in
each zone it would repop and that encounters and quest timers there reset; hsctl's `--repop` prints the same.

### Validation before the registry

Until the registry's validators exist, `content_changes.cpp` checks every changed row:

- the column type: integer range from the SQL type (signed or unsigned, width), `DECIMAL`/`FLOAT` parse,
  `VARCHAR(n)` length in bytes, `NOT NULL`, enum values;
- references from the descriptor exist after the change. Examples: `lootdrop_entries.item_id` → `items.id`,
  `spawnentry.npcID` → `npc_types.id`, `merchantlist.item` → `items.id`, `npc_types.loottable_id` → `loottable.id`
  (0 is none), `npc_types.npc_faction_id` → `npc_faction.id`, `npc_types.npc_spells_id` → `npc_spells.id`,
  `task_activities.taskid` → `tasks.id`;
- deletes don't orphan references (an `npc_types` row still named by a `spawnentry`), unless the same change set
  removes those too;
- the feed's validation for spells (already in the feed's `Plan`);
- for `hs_client_policy`: `hs::policy::Validate` over the whole policy after the change, and the rendered client
  payload at most 16,384 bytes (hailstone-native.md, "Validation and rendering").

The registry's validators are added to this list when they exist (R3b; they run inside `RunApply`, publishing step
7). Nothing else changes.

### The GUI's Content pages

One generic page per table: search, filters (zone for spawns, NPC for loot), a result list, and a row form grouped
by the descriptor (columns with their types and limits checked as you type). References are links, and a row shows
what refers to it. Editing adds the row to the current draft (a selector in the header shows the open change sets).
The change set page shows every row's diff, the last validation, and Validate, Publish (with the spawn option),
Abandon and Revert.

Special editors (the loot tree, the spawn map, the task builder) are later. Step 4's forms edit every column of
those tables.

### Client policy

The plan puts the client policy in the content DB in step 4, edited through the API with roles and audit in place
of `hailstone.lua`'s lock directory and history folder. The table, its validator, its rendering, the feed domain
(6) and the client's capability bit 1 are designed in [hailstone-native.md](hailstone-native.md) section 1. This
document adds only the management side:

- `hs_client_policy` gets a descriptor: section `policy`, key `{section, name}`, `server_maintained`
  `{updated_at, updated_by}`, live = feed domains 6 and 24. Policy edits are change set rows like any other, so they are
  validated, published as a content version, audited per key, and revertible.
- `GET policy?changeset=` shows the rendered client text before and after a draft, with the validator's result.
- The GUI's Policy page lists sections and keys with the schema's descriptions (from `hs::policy`), edits values
  into the current draft, and shows the rendered text. Players with a bit-1 client get the change live through the
  feed; stock-server clients are unaffected because nothing changes for them.
- hailstone-native.md's `world policy:import/export` stay as CLI tools; an import done that way shows as direct
  edits at the next publish.

## hsctl

A small C++ binary (`hsctl/main.cpp`), installed in `bin/`. It talks to the API on the URL in `HSCTL_URL`, or the
`control` block of `hailstorm.json` in the server folder, or `http://127.0.0.1:3010`.

```
hsctl login [NAME]                 password + TOTP; keeps a cli session in ~/.config/hsctl/session (0600)
hsctl logout | whoami | status
hsctl --token TOKEN ...            or HSCTL_TOKEN: an API token, no session

hsctl quests ls [PREFIX] | grep TEXT | cat PATH | log PATH | show SHA PATH
hsctl quests check FILE [--as PATH]
hsctl quests edit PATH             $EDITOR on a copy, check, then a one-row change set published with -m
hsctl quests put PATH FILE [-m TITLE] [--draft ID]
hsctl quests test PATH... [--draft ID]
hsctl quests reload [ZONE...] [--reset-timers]

hsctl cs new TITLE | ls [--state S] | show ID
hsctl cs set ID TABLE KEY col=value...      (update; KEY as col=value[,col=value])
hsctl cs insert ID TABLE col=value... | cs delete ID TABLE KEY
hsctl cs validate ID | publish ID [--repop] | abandon ID | revert ID
hsctl content get TABLE KEY | find TABLE TEXT | apply
hsctl content published [--version N] [--reload TYPE]... [--npc-type ID]... [--spawn-group ID]... [--repop ZONE]...
    [--quests] [--reset-timers] [--summary TEXT] [--changeset ID]...   (M4a: tell world about a publish)

hsctl audit [--since 1h] [--actor NAME] [--action A] [--json]
hsctl admin ls | add NAME ROLE | role NAME ROLE | disable NAME | reset NAME
hsctl token ls [NAME] | new NAME [--role R] [--expires 30d] | revoke ID
```

Exit codes: 0 ok, 1 refused (validation, conflict, permission), 2 usage, 3 cannot reach hs-control. `--json`
prints the API's answer as is. Output is plain text for people.

Decision: hsctl uses the HTTP API like the GUI. It doesn't read the DB itself. Then there is one permission and audit
path, and hsctl works the same through a tunnel from an admin's own machine.

## Web GUI

- **Stack:** Svelte 5, TypeScript, Vite. Routing is a hash router (`#/quests/...`), so hs-control serves only
  `index.html` and `assets/`. CodeMirror 6 with `@codemirror/legacy-modes` Lua. No CDN: every file is bundled,
  because the GUI must work through a tunnel with no internet.
- **Source:** `hs-control/web/` (`package.json`, `package-lock.json`, `vite.config.ts`, `src/main.ts`,
  `src/App.svelte`, `src/lib/{api.ts,api-types.ts,ws.ts,session.ts}`, `src/routes/{Login,Status,Quests,
  QuestEdit,QuestData,QuestDataEdit,Content,Table,Row,Policy,ChangeSets,ChangeSet,Audit,Admins,Tokens,Account}.svelte`). `session.ts` keeps
  the session token in `sessionStorage` and `api.ts` sends it as `Authorization: Bearer`.
- **API types:** `api-types.ts` is written by hand beside the route list. A unit test in `tests/` checks that every
  route in `hs-control/http/router.cpp` has an entry (the route table is exported as JSON by `hs-control
  routes:dump`).
- **Build, offline:** the npm packages are vendored as tarballs in `hs-control/web/vendor/` (committed, made by
  `npm pack` from the locked tree; about 15 MB), and `.npmrc` sets `offline=true` and points the cache there. The
  build never reaches the npm registry, so the in-container build needs no network and the dependency set is the
  reviewed, committed one. Updating a dependency is a deliberate commit (`tools/web-vendor.sh` refreshes the
  tarballs from `package-lock.json`, with `integrity` hashes checked).
- **Build:** CMake option `HAILSTORM_BUILD_ADMIN_GUI` (on by default). With `npm` found, the target `hs_control_web`
  runs `npm ci --offline` and `npm run build` into `${CMAKE_BINARY_DIR}/bin/hs-control-web/`, then writes
  `manifest.json` (`{"build": "<git sha>", "files": {path: sha256}}`). Without `npm`, it warns and skips. hs-control
  then serves a page saying the GUI isn't built, and the API and hsctl still work.
- **Shipping:** a release copies `hs-control-web/` to `<server>/hs-control/web/`. hs-control serves it only if
  `manifest.json`'s build equals its own. Otherwise it serves the "wrong GUI version" page. GUI and server always
  match, as the plan requires.
- **Tests:** `npm test` (vitest) for `lib/` and form validation; `svelte-check` in the build.

Decision: vendored npm tarballs and an offline install, not registry access during the build. It keeps the build
reproducible without network and keeps unreviewed package updates out.

Decision: Node.js 20+ is a build dependency, not a runtime one, and the built files aren't committed. **Owner's
choice:** add Node to the build image (`hailstorm-server:24.04`), or build the GUI on the host for the test server.
The host has Node today.

## The in-game Server Management window, later

Today (step 4 changes nothing here): Hailstone's window sends `OP 0x143a` and receives `0x143b`. The header is
`{u32 'HSAM'; u16 version 1; u16 action; u32 id}`. Open is action 1. Save is action 2 and carries edits
(`src/net/server_management_packets.h:4-24` in the client). `hailstone.lua` answers by editing `client_files/hailstone.cfg` on
disk, with a lock directory and a history folder (`hailstone.lua:1616-1651`). It gates on game account status.

How it becomes an API client (step 6; in step 4 the zone drops `0x143a` if the owner takes hailstone-native.md's
proposal in "Server Management (0x143a/0x143b), later", otherwise the script keeps answering it until step 6):

1. The zone answers `0x143a` natively, with the same bytes, so the window needs no client change. It forwards the
   request to world, and world forwards it to hs-control as `ServerOP_HsControlRequest`
   `{"op": "ingame.request", "account": …, "character": …, "status": …, "payload": "<base64>"}`.
2. hs-control finds the admin account whose `game_account_id` is the sender's. No linked account, or a role without
   the permission, gets `Denied`. Behind it are the endpoints the GUI's Policy page uses in step 4 (`GET policy`,
   change set rows on `hs_client_policy`, publish). The lock directory and history folder are replaced by change
   sets and the audit log (source `ingame`).
3. Richer in-game tools (content and quest editing from the client's dev UI) get a new generic opcode pair carrying
   an API request, gated on a new handshake capability bit, so stock servers see no difference. The plan's review of
   the client's GM/dev framework comes first.

No TOTP in game: the game login is the factor, and in-game permissions are capped at the linked role. **Owner's
choice** when it's built: allow publishing from in game at all, or only drafts.

Built in step 4 (slice N8c, owner's answers 6 and 39): points 1 and 2 above, as hailstone-native.md "Server Management"
describes. The zone answers `0x143a` natively and forwards it to world (`ServerOP_HailstoneManagement` 0x47A8); world
sends hs-control a request the other way on the link, op `ingame.policy` (world keeps the routing and answers
Unavailable without hs-control); hs-control checks the GM status against `[management] min_status` and the admin
account linked by `game_account_id` (`hs-control admin:link NAME GAME_ACCOUNT|#ID|--none`), and a save is a change set
on `hs_client_policy` published by an owner or admin or submitted for review by a content developer, through the
same `Create`/`PutRow`/`Publish` as the API, audited with source `ingame` (plus one `ingame.policy.<open|save>` row per
save and per denial). Point 3 (richer in-game tools) stays in step 6.

## Spire in step 4

What Spire does on the test server today (`test-server/docker-compose.yml`, `runtime/eqemu_config.json`):

- It is the container's main process (`spire http:serve`) and its launcher starts shared_memory, login, world, UCS
  and at least 5 zones.
- It serves its admin UI on container port 3000, published on the host's 127.0.0.1:3004. It has its own users.
- Its content editors write the content tables directly.
- Its quest editor writes files in `runtime/quests`, and `web-admin.quests.hotReload: true` makes it send
  `reloadzonequests` over world's telnet console when files change.
- It rewrites `eqemu_config.json`, which is why Hailstone Server keeps its settings in `hailstorm.json`.

In step 4:

| Spire part | Step 4 |
|---|---|
| Launcher, restart schedules | Stays (until step 5) |
| Quest editor and file hot reload | **Turn off** (`web-admin.quests.hotReload: false`; don't use its editor). Its file edits don't load while the store is on, and hs-control's export overwrites them. Each export would also trigger its reload, which is harmless but doubles the work |
| Content editors | Still work, but they bypass change sets, validation and the audit. Fed tables go live at the next publish (listed as direct edits). Use hs-control instead. Spire stays for tables hs-control doesn't edit yet |
| Rules, accounts, server config, logs, player tools | Stay (step 6) |

Turning off Spire's quest hot reload is a config change on the test server. **Owner's choice:** when (proposed: the
end of slice 5). Taken as recommended: slice 5 ships `utils/control/smoke/spire_hot_reload_off.sh`, run once on the
test server.

## Slices

Each slice builds, passes its tests, and leaves the server working without the slices after it. In step4-plan.md
they are `M1`...`M9`. Dependencies on the other designs: M3 needs content-registry.md R3a (the Applier's publish lock
and the audit sink it plugs into); M4a needs R3a (`AdoptJournal`); M4b needs R3a (`RunApply` kind `publish`); M6
needs hailstone-native.md N7a for the Fellowship tables; M6b needs N8a; M9 needs quest-data.md Q9.

**1. hs-control skeleton.** Target, config, listener (loopback check, the container flag), instance lock, router,
Host and Origin checks, security headers, static files with the manifest check, `GET health`.
Tests: `tests/hs_control_http_test.h`: Host and Origin rules (Origin `http://localhost:3004` refused when Host is
`localhost:3005`; same host and port accepted; no Origin accepted), path traversal in static files (`..`, encoded,
symlinks), manifest mismatch, body limit (8 MiB), router matching.
Live: `curl` to health through `127.0.0.1`, a request with `Host: evil.example` refused, one with `Origin:
http://localhost:3004` refused, a second `hs-control` refused by the instance lock, and `docker port` shows
`127.0.0.1:3005` only.

Built (M1). Code in `hs-control/` (`main.cpp`, `control_config`, `instance_lock` (since step 5 W5-1a:
`common/hs_named_lock`), `http/{router,server,static_files}`,
`api/health.cpp`, `common/build_id.cmake`); tests in `tests/hs_control_http_test.h` (also a real-socket test: a 1 MiB answer
flushed before the close, a port in use refused); the live checks are `utils/control/smoke/skeleton.sh`. Where it
differs from the text above:

- The `control` block is read by hs-control's own parser (`hs-control/control_config.cpp`), not by
  `EQEmuConfig::parse_hailstorm_config`: same file and block, and the world and zone config code stays untouched.
  Wrong types and out-of-range values stop the start; unknown keys are logged.
- The GUI's files: hs-control serves only the files `manifest.json` lists. It reads them once at start, checks each
  against its SHA-256 and that it resolves (symlinks followed) inside `web_root`, and keeps them in memory (64 MiB cap).
  A request path is then a lookup, never a file system path. Three plain pages: not built, wrong version, damaged
  (a hash or path that fails). Files under `assets/` are sent `immutable`; the rest `no-cache`.
- The build id is `HS_BUILD_ID` in the generated `common/hs_build.h` (`hs::BuildId()`; every binary has it since step 5's
  D5-1, hot-patch-ops.md 3.6), written at every build by `common/build_id.cmake`: `HAILSTORM_BUILD_ID`
  (CMake or environment), else the short git sha with `-dirty` for local edits, else `unknown` (a worktree built in
  the container cannot see its git directory). The GUI build (M7) must write the same id into its manifest. A build
  whose id is `unknown` (or empty) matches no GUI, not even one whose manifest also says `unknown`: it shows the
  wrong-version page. To serve a GUI from a container worktree build, set `HAILSTORM_BUILD_ID` for the build
  (`docker exec -e HAILSTORM_BUILD_ID=$(git rev-parse --short=12 HEAD) ...`, or `-DHAILSTORM_BUILD_ID=` at configure).
- hs-control has its own libuv listener and connection instead of `EQ::Net::TCPServer`/`TCPConnection`: those ignore
  bind and listen errors, and closing a `TCPConnection` right after a write cancels the queued write. hs-control
  shuts the socket down (flushing the answer) and then closes it. At most 256 connections and 32 from one address;
  the request line and headers must arrive within 10 s, and every connection is closed 60 s after it opened. Over a
  limit, the new connection is closed without an answer. SIGPIPE is ignored (as world and zone do), so a peer's
  reset cannot kill the process.
- The listen rule also refuses IPv4 addresses written in IPv6 form (`::ffff:a.b.c.d`, `::a.b.c.d`): `::ffff:0.0.0.0`
  would listen on every IPv4 address. Write the IPv4 form.
- Every answered request is logged once: request id, remote address, method, path (control characters escaped),
  status and error code. `host_refused` and `origin_refused` are warnings, the rest info. Answers websocketpp makes
  itself before the request reaches hs-control (413 for a body over 8 MiB, a malformed request, a refused
  WebSocket upgrade) are not logged.
- The open-route rate limit (5 a second per address, 20 in total, 429 with `Retry-After: 1`) is built now, for
  `health`. Routes that need a session answer 401 until M2. WebSocket upgrades are refused until M2.
- Every refusal is a JSON error: `host_refused` and `origin_refused` (403), `length_required` (411),
  `method_not_allowed` (405 with `Allow`), `not_found` (404), `rate_limited` (429). Non-GET requests for the GUI's
  files get 405.
- The instance lock is checked again every 30 s: `DBcore` reconnects a dropped connection on its own, which loses
  the lock. hs-control takes it back, or exits 1 if another hs-control took it meanwhile.
- A new executable platform `ExePlatformHsControl` (log files `hs_control_*`).

**2. Accounts, sessions, roles, audit.** Tables, Argon2id on its own pool, TOTP with 5 tries per ticket, login flow,
lockouts counting TOTP failures, bearer sessions, WebSocket tickets, API tokens (expiry caps, effective role on every
request), the roles table with `quests.edit` and `grants`, `admin:create-owner`, `admin:token`, `common/hs_audit`
(unchained inserts) and the sealer, `GET audit`, `audit/verify`. Also `hsctl login|whoami|audit|admin|token`.
Tests: `tests/hs_control_auth_test.h`: RFC 6238 vectors (secret `12345678901234567890`: T=59 → `287082`,
T=1111111109 → `081804`, T=1234567890 → `005924`), the one-step window, step reuse, a ticket void after 5 wrong
codes, secretbox round trip, session idle and absolute expiry, the whole role matrix, the admin-may-not-touch-owner
rule, effective role after a demotion, a disabled admin's token refused, token expiry caps, WebSocket ticket used
twice refused. `tests/hs_audit_test.h`: canonical JSON, sealing in id order, a late row sealed at the head, chain
verification, a break detected, an old unsealed row reported.
Live: `utils/control/smoke/auth.sh`: create an owner (TOTP from the printed secret with `oathtool`), log in, a wrong
code refused, a replayed code refused, the sixth code on one ticket refused, a request with a cookie and no
`Authorization` refused, lockout after 10, `audit/verify` clean after 70 s.

Built (M2). Code in `hs-control/auth/` (`crypto`, `password`, `totp`, `roles`, `store`, `service`), `hs-control/api/`
(`auth`, `admins`, `audit`), `hs-control/workers`, `hs-control/audit_sealer`, `common/hs_audit`, `hsctl/`; tests in
`tests/hs_control_auth_test.h` and `tests/hs_audit_test.h`; the live checks are `utils/control/smoke/auth.sh`. Where it
differs from the text above:

- Roles: `changes.submit`, `changes.approve` and `audit.verify` are permissions of their own (table above); content
  developers submit instead of publishing (the review rule). `quests.edit` is owner and admin only (answer 34): no
  grant can be given before step 5, a stored one adds nothing, only an owner can clear one, and a role change drops
  it. Nobody changes their own role or disables or resets their own account, and the last enabled owner cannot be
  demoted or disabled: the check and the write are one transaction (`SELECT ... FOR UPDATE` over the enabled
  owners), so two owners demoting each other at once leave one.
- Account writes change only their own columns (role/disabled/grants, password, pending TOTP, TOTP confirmation,
  recovery codes, login success), never a whole row read earlier, so a concurrent `totp_last_step`, lockout or
  admin change is never written back stale. A TOTP confirmation and a recovery code are compare-and-set (one of two
  racing requests wins).
- A new TOTP secret (re-enrollment, or enrollment at the first login) is confirmed with any current code of the new
  secret, even of the step the login just used: none of its codes was used yet. The confirmation raises
  `totp_last_step` to its step, so the confirming code is not accepted again.
- Lockout: from the fifth failure on, every try waits 30 s (`locked_until` moves 30 s on); at the tenth the account
  is locked for 15 minutes and the count starts again, so at most 10 guesses per 15 minutes. A try during a wait or
  a lock, and a disabled account, get the same answer as a wrong password and are not counted. A full login, or a
  wrong old password in `auth/password`, are the only other things that touch the count (reset, and +1).
- New accounts (`POST admins`) and resets get a random temporary password, shown once. Their first login answers
  `{"stage": "enroll", "ticket", "secret", "otpauth"}`; the code confirms the secret and the answer carries the 10
  recovery codes. Until the temporary password is changed, only `auth/me`, `auth/logout` and `auth/password`
  answer; the rest is 403 `password_change_required`. `auth/password`, `auth/totp/enroll` and `/confirm` need a
  login session, not an API token.
- Tokens: a token's role defaults to its account's and must be a subset of it (gm and content_developer are not
  comparable); the effective permissions are the token role's cut to the account's current ones, and the role shown
  is the lower of the two (read_only when they are not comparable). Tokens are made from a login session (or
  `admin:token`), never with another token. `admin:token` defaults to `--expires 1d`; `--name` names the token.
- A reset, and disabling an account, end its sessions and revoke its API tokens (enabling it again brings none back).
  `GET tokens?admin=ID` lists, and `DELETE tokens/{id}` revokes, a token of any account the caller manages
  (`admins.manage`); without it only the caller's own. `hsctl token ls NAME` lists another account's.
- Account management (`POST admins`, `PATCH admins/{id}`, `POST admins/{id}/reset`) needs a login session: an API
  token, even an owner's, is refused (it could otherwise make an account, read its first-login TOTP secret, and so
  outlive its own expiry and revocation). Listing accounts and revoking tokens work with a token.
- Session and API tokens are stored as SHA-256 of the token text. `last_seen_at` and `last_used_at` are written at
  most every 30 s. Expired sessions are deleted every 10 minutes (on the sealer's timer).
- WebSocket: `POST auth/ws-ticket` issues tickets (30 s, single use, bound to the session or token) and their check
  is built, but the upgrade is still refused: the socket comes with its first topic (M3's world events, M7's GUI).
- The audit table is `utf8mb4_bin`; `role` is `VARCHAR(32)` and `message` `TEXT NOT NULL`. The canonical JSON is
  every hashed column (including `id` and `seal_seq`) in name order, each value the text-protocol text as a JSON
  string or `null`; escapes are `\"`, `\\` and `\u00XX` below 0x20, other bytes are copied as they are (exact for
  text that is not UTF-8). The sealer and the verifier read `target_key`, `before`, `after` and `message` as `HEX()`
  so the bytes are exact. The sealer seals at most 500 rows per transaction and repeats while there are more.
- `GET audit`: `actor` (exact name), `action` (exact, or a prefix ending in `*`), `target` (`type` or
  `type:key-substring`), `since`/`until` (`1h`, `2d` relative to the database's clock, or `YYYY-MM-DD HH:MM:SS`),
  `limit` (1-500, default 100) and `after` (the id cursor, newest first). `GET audit/verify` answers `{ok, checked,
  head_seq, break, problem, old_unsealed}`.
- hsctl always sends `Host: localhost:<port>` (it is not a browser; it reaches the container's bridge address on the
  test server). Beyond the list above it has `password`, `totp enroll`, `audit verify`, `admin enable|ungrant`
  (no `grant` before step 5) and `token ls NAME`.
  Its session file also keeps the URL it was made on.
- `hs-control admin:create-owner NAME --password-stdin` reads the password from stdin for scripts.
- The audit writer stores every text field as valid UTF-8 (`hs::audit::CleanText`: a byte outside a valid sequence
  becomes `?`, cuts never split a character), so a login with a name that is not UTF-8 is still audited.
- A full `database:dump` on a split server names only the runtime and logs tables that exist, so a server where
  hs-control never ran (no `hs_admin_sessions`, no `hs_audit_log`) still dumps.

**3. World link.** `HsControl` identity, the three ServerOPs, `hello`, `content.status`, `content.apply`,
`quests.reload`, `zones.list`, events, the reconnect. GM applies are audited by world: `common/hs_audit` plugged into
the registry's audit sink (the publish lock itself is already in the Applier, R3a). `GET status`, `POST
content/apply`, `hsctl status|content apply|quests reload`.
Tests: `tests/hs_control_protocol_test.h`: envelope encode and decode, wrong size, magic and format, JSON that isn't
an object, the 1 MiB limit.
Live: `utils/control/smoke/feed_via_control.sh` reuses `utils/content_feed/smoke/edit.sql` and
`feed_edit.quest`, with `hsctl content apply` in place of `say #content apply`. Then `busy.sh`: a `mariadb` client
holds `GET_LOCK('hs_content_publish', 0)` while the probe runs `say #content apply` and `expect-chat being
published`; the answer comes at once and world keeps serving (the probe zones once more).

Built (M3). Code in `common/hs_control_protocol` (envelope, field checks, the request table), `common/content_audit`
(the sink), `world/world_control_link`, `hs-control/world_link`, `hs-control/api/world.cpp`, `hsctl` (`status`,
`content apply [-m NOTE]`, `quests reload [ZONE...] [--reset-timers]`); tests in `tests/hs_control_protocol_test.h`
(also the request table and the audit row); the live checks are `utils/control/smoke/feed_via_control.sh`, `busy.sh`
and `journal_ahead.sh` (settings in `m3_env.sh`). Where it differs from the text above:

- **Audit.** World sets `hs::content::HsAuditSink()` at boot, after making `hs_audit_log` (`CREATE TABLE` would
  commit the journal's transaction); if the table cannot be made, applies fail rather than go unaudited. The row:
  action `content.<kind>` (apply, boot, undo, rollback, import), target `content` `{"set":"<hex>"}`,
  `content_version`, and in `after` the counts, domains and changed keys (cut at 2,000, with `keys_total`). Who:
  `ApplyInput.actor` (new, `hs::content::AuditActor`, copied to `AppliedVersion`): hs-control's `content.apply`
  passes the admin (source web or cli, id, name, role, request id); a GM's `#content apply` is source `world`,
  `"<account> (<character>)"`, account id and `status N`; the boot apply is source `system`. A `content.apply`
  from hs-control that writes no version (nothing to apply, a catch-up to a journal ahead of world, refused,
  failed, world down) gets its row from hs-control instead: world's answer carries `written` (this apply wrote a
  version and its row; `changed` only says the served version moved), so every answered request leaves exactly
  one. A request world does not answer in 30 s gets a `failed` row whose message says the outcome is unknown; if
  world still writes the version, its row with the same `request_id` follows (the one case with two rows).
  `quests.reload` is audited by hs-control. A GM's `#reload quest` (`#rq`, timers reset or not) is audited by world
  on its main thread when the zone passes it on: `ServerReload::Request` carries the GM's name (`gm_name`, new), and
  world writes `quests.reload`, source `world`, `"<account> (<character>)"`, target zones `["<zone>"]` or `"*"`.
- **policy:import** writes its `policy.import` row to `hs_audit_log` in its transaction (source `cli-local`, target
  `hs_client_policy`, the whole table before and after); the interim `<logs>/hs_policy_audit.log` file is gone
  (hailstone-native.md N8a). The CLI makes the table first.
- **No WebSocket yet.** hs-control keeps world's state (hello, then `feed.version` and `zones.changed`) and shows
  it in `GET status`; `WorldLink::OnEvent` is where the socket's `world` and `content.version` topics attach. The
  upgrade stays refused until the GUI (M7) is its first user.
- **`GET status`** answers `{build, spire_running, world: {connected, since, build}, zones, feed: {set, version, on,
  loaded, applying, text, last_by, current}}`: `feed` is asked from world (`content.status`, 5 s) when the link is
  up (`current: true`), else what world last said. There is no `GET zones`: the zone list is in `status`, kept by
  `zones.changed` (world compares its list every 2 s).
- **Answers.** `POST content/apply` `{note?}`: 200 `{ok, changed, written, busy, set, version, message}`, 409 `busy` (another
  apply, or "being published"), 422 `apply_failed`, 503 `world_not_connected`, 504 `world_timeout` (30 s; the
  apply may still have run). `POST quests/reload` `{zones: "*"|[...], reset_timers}` (zones default `"*"`): 200
  `{sent, zones, not_running, reset_timers}`; a named zone reloads only its zone servers, through the same reload
  request `#reload` uses (so `reset_timers` works per zone too). `ZSList::SendServerReload` keeps its packet in a
  static buffer: a request without a packet now starts from a clean one, so a local reload's `zone_server_id` no
  longer narrows every later global reload (world repop, console, `quests reload "*"`) to that zone server. Names are `[a-z0-9_]{1,32}`, at most 512.
- **The link.** hs-control connects to `world.address` (else 127.0.0.1) and `world.tcp.port` of
  `eqemu_config.json`, or `control.world_address` / `control.world_port` in `hailstorm.json`. It counts as up from
  world's `hello` until the servertalk connection drops (checked every 250 ms); requests then fail at once. A
  `hello` while up means world reconnected between two checks: the waiting requests fail at once too. World
  sends a reply only to the connection that asked, if it is still the link. `hello.last_published` is world's
  served version until M4a's `content.published` gives it meaning.
- **`hs-control content:publish [--note TEXT]`** (new, owner tool on the server): journals the direct edits of the
  content tables as one hs-control publish (`RunApply` kind `publish` in its own transaction, under the publish
  lock with a 10 s wait, the same domain handlers as world, its `content.publish` audit row in that transaction)
  and does not tell world. It is what M4b's publish does around its rows; R3a's live step 5 (a journal ahead of
  world) needed it, and `journal_ahead.sh` uses it. World serves the version at its next apply or boot until M4a.

**4a. Zone invalidation and `content.published`.** `ServerOP_HsContentInvalidate` (world sender, zone merge and
run, `ProcessReload(..., announce)`), and the `content.published` op in world, which calls R3a's
`WorldContentFeed::AdoptJournal()`. The feed refactor this slice first held (`force_bump`, the journal split, the
adopt) is R3a's, with its tests (`ForceBumpTest`, `AdoptTest`). `#content apply` is unchanged.
Tests: `tests/hs_content_invalidate_test.h`: encode and decode, wrong size dropped, two packets merge (ids union,
mask OR, version max); `tests/hs_control_protocol_test.h`: `content.published` merging of several pending change
sets.
Live: the existing feed smoke (`utils/content_feed/smoke`) passes unchanged.

Built (M4a). Code in `common/hs_content_invalidate` (the packet, `Merge`, the reload types a publish may ask for),
`common/hs_control_protocol` (`Published`: `ParsePublished`, `PublishedJson`, `MergePublished` for M4b's merged
delivery, `PublishedSummary`), `world/world_control_link` (`content.published`), `world/world_content_feed`
(`AdoptJournal(who, ResultReply)`), `zone/worldserver` (`QueueInvalidate`, `RunInvalidate`, `ProcessReload(...,
announce)`), `Zone::RetireNPCTypes`, `SpawnGroupList::ReloadSpawnGroups(ids)`, `hs-control/api/world.cpp` (`POST
content/published`) and `hsctl content published`; tests in `tests/hs_content_invalidate_test.h` and
`tests/hs_control_protocol_test.h` (parse, refusals, the merge of three pending publishes, the summary); the live
check is `utils/control/smoke/published.sh` with `published.quest` and `published_restore.quest`. Where it differs
from the text above:

- **`reloads`** take only content reload types: `AlternateCurrencies`, `BlockedSpells`, `Doors`, `DzTemplates`,
  `Factions`, `GroundSpawns`, `LevelEXPMods`, `Loot`, `Merchants`, `NPCEmotes`, `NPCSpells`, `Objects`,
  `StaticZoneData`, `Tasks`, `Titles`, `Traps`, `VeteranRewards`, `ZonePoints` (the enum name or the display
  name, any case). Anything else (rules, opcodes, quests, the feed's base data and zone data, repops) refuses the
  request; a zone drops mask bits it does not take. World reloads its own copy for `Tasks` and `DzTemplates`, as
  `SendServerReload` does.
- **Order.** World sends the invalidation after the adopt, so after the feed's version notice; the zone runs it at
  its next tick either way. The reply is `{ok, changed, message, set, version, changesets, sent, repopped,
  not_running}`; it is `ok` only when world serves at least `version` afterwards (else status failed, "not live",
  and the change sets stay pending). The invalidation and repops are sent even then: the tables are committed.
- **`spawns`.** `spawn_zones` are kept only with `"repop"`: each zone server running the zone gets its
  invalidation packet with the repop flag (bit 2), and repops at the end of the run, after the reloads, the retired
  NPC types and the re-read spawn groups, so the NPCs it spawns roll the new loot (a separate `WorldRepop` could run
  first). No GM line of its own. With `next_boot` the spawn group invalidation alone does it.
- **Merge.** `MergePublished` refuses (and the caller sends separately) a union over a limit, or one whose request
  would not fit in one 1 MiB envelope (`PublishedFits`; two full id lists do not); summaries are joined
  with `"; "` and a summary already among them is not repeated. An empty `summary` gets `PublishedSummary`'s line.
- **Zone.** The reload types run in ascending order, `StaticZoneData`, `Doors`, `GroundSpawns` and `Objects` as one
  `ReloadStaticData` (`RunTypes`). Only groups the zone holds are re-read (others load when a spawn needs them),
  with the boot load's entry query (`SpawnEntriesQuery`: `npc_types.spawn_limit` per entry, the content filter;
  not the stock `LoadSpawnGroupsByID`, whose entry query reads `spawngroup.spawn_limit` from an unjoined
  `spawngroup` and skips the filter), and swapped in only once read: a failed read keeps the old group, a group
  deleted from the table is dropped (`Spawn2::ForceDespawn` now copes with a missing group, as `Spawn2::Process`
  and `questmgr` already did; the spawn disables at its next spawn). A zone process with no zone loaded drops the
  invalidation. One log line per run: `Content invalidation ran for [zone]: ... NPC types retired [n] of [m], spawn
  groups re-read [n] of [m] (dropped [d], kept on a failed read [f])`, ending `; repopped` when it repopped.
  Nothing keeps a `SpawnGroup*` across ticks (`Spawn2::Process`, `ForceDespawn`, `questmgr` take it per call);
  slice 6 still re-checks with its descriptors.
- **`POST content/published`** is new: until M4b's change sets deliver by themselves it is how a publish made by
  `hs-control content:publish` reaches world (owner and admin; audited `content.published` with the request in
  `after`).

**4b. Quest change sets and publishing.** `common/content_changes` (canonical rows over the text protocol, hashed
columns, the publish transaction for `quest_scripts` rows only), `hs_change_sets` with `live_state` and `effects`,
merged delivery on start, hello and publish, the Lua and header checks, `changesets` and `quests` endpoints except
history, `hsctl quests` (no `log`/`show`) and `hsctl cs`.
Tests: `tests/content_changes_test.h`: canonical form, `quest_scripts` hashed over path and body only (an
`attach` rewrite doesn't change the hash), the conflict rule, table order for inserts and deletes, SQL built only
from descriptor columns, merging pending change sets' effects. `tests/quest_check_test.h`: a syntax error's line,
5.5 reserved words (`global` as a name), a new collision is an error, an old one a warning, a stale `attach`
recomputed.
Live: `quest_live.sh` (below), and `delivery.sh` (below).

Built (M4b). Code in `common/content_changes` (canonical rows, `Tables()` with `quest_scripts` only, the SQL built
from it, `CheckBase`, `WriteOrder`, the review rule `Decide`, `EffectsOf`, `MergePending`, `EnsureTables`),
`hs-control/quests/lua_check` (`CheckScript`: limits, UTF-8, a Lua 5.5 compile with no libraries; `CheckHeaders`),
`hs-control/changesets` (the endpoints' work, the publish transaction), `hs-control/delivery` (merged
`content.published` of `live_state = 'pending'` sets on start, world's hello, every publish and a 60 s retry),
`hs-control/api/changesets.cpp`, and `hsctl quests ls|grep|cat|check|put|rm|edit`, `hsctl cs
new|ls|show|validate|publish|submit|approve [--publish]|reject|abandon|revert`. Workers get a content database
connection of their own when `ContentDb*` is set. Tests: `tests/content_changes_test.h` (20) and
`tests/quest_check_test.h` (10). Live: `utils/control/smoke/quest_live.sh` (`quest_live.quest`) and `delivery.sh`
(`delivery.quest`, with the developer submit / owner approve and publish run and a rejected one), both on
`m4b_env.sh`, which makes the content developer `probe_m4b_dev` once. Where it differs from the text above:

- **Review states** (step4-plan.md section 5): `hs_change_sets.state` also has `submitted`, `approved`, `rejected`,
  `failed`, with `created_by_id`, `submitted_at`, `reviewed_by`, `reviewed_by_id`, `reviewed_at`, `review_note`.
  A publish by a caller with `changes.submit` but not `changes.publish` is a submit (202). Approve is its own step
  (`POST changesets/{id}/approve`; `hsctl cs approve --publish` does both); nobody approves or rejects their own
  set; only an approver publishes an approved set; a rejected set goes back to its author to edit or abandon.
  Sets holding scripts need `quests.edit` at every step (owner and admin until step 5). A failed check or conflict
  leaves the set `failed` (editable). Audited `changeset.<create|submit|approve|reject|abandon|revert|publish>`,
  `changeset.row` per published row, and one `content.direct_edit` row naming the journal keys it carried.
- **Approval covers the direct edits**: approve first validates (the publish lock, a rolled-back publish) and
  records `approved_direct_edits`, a SHA-256 over the journal keys and row hashes of the rows edited outside change
  sets that would go live with it; the stored validation lists their keys (`direct_edit_keys`, `hsctl cs validate`
  and `approve` print them). Publishing an approved set whose direct edits hash differently is refused (409, the
  set `failed`, to be submitted again). A validation that fails refuses the approval.
- **Validate** needs `changes.edit`, not `changes.read`: it takes the publish lock.
- **`spawns: repop`** is refused (400) until M6 puts spawn rows in change sets: quest rows name no zones to repop.
- **Concurrency**: the publish re-reads the set's rows under the set's lock (`FOR UPDATE`, rows `LOCK IN SHARE MODE`)
  and refuses (409) when they changed after its checks; row puts and removals take the same lock. Delivery marks
  sets live before it counts a request as answered, so a delivery kicked meanwhile never re-sends them.
- **`hsctl quests edit`** sends the `base_hash` it read (or `op: insert` for a new script): a publish landing while
  the editor is open is a 409, not overwritten. `quests put|rm --base HASH` does the same. The copy is a `mkstemps`
  file (0600) and `$EDITOR` gets its path as `$1`, never in the command text.
- **Revert** makes a draft (needs `changes.edit`, plus `quests.edit` for scripts) that goes through review like any.
- **Empty sets** publish: they journal the direct edits waiting in the content database (how a content developer's
  edit reaches review without table descriptors, until M6).
- **Writes** are escaped SQL text in one strict transaction on the worker's connection, not prepared statements
  (`DBcore::Prepare` is not safe off the main thread). Scripts must be UTF-8 (JSON transport).
- **Script columns**: `checksum`, `attach`, `handlers`, `updated_by = 'hs-control:<admin>'` are set at publish;
  `data_name` (Q6) is not, and when that column exists `attach_sum` is written NULL so zones recompute.
- **`control.debug_hold_delivery`** holds delivery in any build (with a warning at start), for `delivery.sh`.
- Not built here: `hsctl quests rm` is extra; `hsctl cs set|insert|delete` (M6), git export and history (M4c),
  the test runner (M5). The probe script is `hs_control/probe_player.lua` (a player script, `M4B_PATH`).

**4c. Quests git export and history.** Export and commit after each publish, `hs_change_sets.git_commit`,
`quests/history`, "restore this version" as a one-row draft, `hsctl quests log|show`, `hs-control quests:git-init`.
Tests: `tests/quest_git_test.h`: the commit message and author, the history parser on recorded `git log` output,
an export failure retried at the next publish (in a temp repository).
Live: after `quest_live.sh`, `hsctl quests log qeynos2/hs_control_probe.lua` lists v1, v2 and the revert.

Built (M4c). Code in `hs-control/quests/git` (`Run`: git through `posix_spawnp` with an argument list; the pure
`Author`, `CommitFor`, `InitialCommit`, `AdoptCommit`, the export's SQL, `ParseLog`, `ValidSha`, `ValidPath`,
`LayoutProblem`; `Repo` with `Adopted`, `CommitExport`, `CommitFolder`, `HistoryOf`, `At`; `ExportWith`, the export
on a recorded snapshot, and `ExportWaiting` on the content database),
`hs-control/changesets` (`QuestRestore`; the publish answer says whether it held scripts),
`hs-control/api/changesets.cpp` (`GET quests/history`, `GET quests/history/{sha}`, `POST quests/restore`,
`KickGitExport`), `hs-control quests:git-init`, `hsctl quests log|show|restore`, and `hsctl cs show` printing
`git_commit`. Tests: `tests/quest_git_test.h` (16; the repository cases run real git in a temporary folder and are
skipped when git is missing; the export's database side is `ExportWith` with a recorded snapshot and the SQL text,
since the unit tests have no database). Live: `utils/control/smoke/quest_git.sh` (`--after-live` right after `quest_live.sh`
adds the check above; the probe script's path is `M4B_PATH`, `hs_control/probe_player.lua`). Where it differs from
the text above:

- **Which change sets a commit carries.** The export runs on a worker after a publish holding scripts and at
  hs-control's start. It reads, in one snapshot of the content database, the change sets published with scripts
  that have no `git_commit` yet, the `quest_scripts` paths their `hs_change_set_rows` name, and the table. A publish
  commits its scripts and its `published` state in one transaction, so it is in all three reads or in none. The
  export then makes up to two commits:
  1. Everything that differs from HEAD except those paths: `import: quest_scripts changed outside hs-control
     publishes`, by the server. That covers a `quests:import`, the table edited by hand and the quest data drafts.
  2. Those paths: the change sets' commit. The newest set gives the subject and author, and the message lists the
     others ("published earlier, not committed until now"). Each of them gets that commit's sha. If their paths
     already match HEAD (world's `quests:export --commit` committed them first), they get the commit that holds
     them: HEAD, or the commit before step 1's import.
  A failed export or commit is logged and leaves `git_commit` NULL; the next export retries it. A path changed both
  by a waiting set and outside publishes goes into the set's commit.
- **Author** is the change set's creator (`created_by`, `created_by_id`: whoever wrote the change). The message
  body says who published it and, after review, who approved it. The committer is always `Hailstone Server
  <hailstone-server@localhost>`, set through `GIT_COMMITTER_*`. git runs with the inherited `GIT_*` variables dropped, hooks
  off (`core.hooksPath=/dev/null`, `--no-verify`), no signing, `GIT_TERMINAL_PROMPT=0` and a 60 s limit.
- **The repository must be the folder itself, and hs-control's.** A quests folder inside another work tree is not
  taken as a repository, so nothing is committed into the enclosing one. A folder that is not a repository is never
  exported into: its files are left as they are, history answers `{"repository": false, "reason": ...}`, and the
  `quests:git-init` hint is logged at start. A repository is only written when its own git config has
  `hailstorm.quests = true`, which `quests:git-init` sets when it makes the repository and `quests:git-init --adopt`
  sets on an existing one. Any other repository (a clone of ProjectEQ's quests, say) is read for history but never
  exported into or committed to; hs-control logs the hint at start.
- **Cross-process lock.** Every export and commit takes `GET_LOCK('hs_quests_git', 30)`. hs-control's workers,
  `hs-control quests:git-init` and world's `quests:export` all take it, so two writers never share the folder or
  git's index.
- **Layout with the content export (R8).** These are two repositories side by side. hs-control reads hailstorm.json
  `content.export_dir`, whose default is `content` beside the quests folder. If that folder is the quests folder,
  is inside it, or holds it, hs-control logs an error and refuses every export and `quests:git-init`. History still
  works. The reason is that an export deletes files the table does not have, so it would delete the content export.
  World's own refusal of an auto-export into the quests repository is R8's.
- **`quests:git-init [--adopt]`** makes the repository (branch `main`), marks it, and commits the export as "Initial
  export of quest_scripts". In a repository hs-control did not make it refuses unless `--adopt` is given; then it
  marks it and commits the export as "hs-control adopts this repository", by the server, onto its current branch.
  Change sets published before either commit get that commit as `git_commit` (the message counts them), so they
  are never shown as change-set commits. In a repository already marked it runs an ordinary export.
- **History endpoints.** `GET quests/history?path=&limit=` (newest first, at most 1000, default 100) answers
  `{path, items: [{sha, author, date, subject, changeset}], repository, reason?}`.
  `GET quests/history/{sha}?path=` answers `{sha, author, date, subject, changeset, body, diff}`, where `body` is
  null when that commit removed the script. A sha is 4 to 40 hex digits and a path must pass `ScriptStore::SafeKey`
  and not start with `-`. `POST quests/restore {path, sha, changeset?}` puts the script as it was at `sha` into the
  named draft, or into a new change set "restore PATH to SHA". It needs `changes.edit` and `quests.edit`, and it is
  published (or submitted) like any change set.
- Not built here: the GUI's History view (M7) and WebSocket events for commits (no WebSocket topics exist yet).

**5. Quest tests from hs-control.** The overlay, `qtest.py` jobs, output over WebSocket, `hsctl quests test`, the
`quests.edit` check for drafts. Ship the runner files in the release layout. Turn off Spire's quest hot reload.
Tests: the summary parser on recorded `qtest.py` output (pass, fail, Lua error, timeout).
Live: `hsctl quests test` on a converted quest with recorded cases (passes), then on a draft that breaks a say reply
(fails, naming the case), then the same draft with a content_developer token (refused, 403).

Built (M5). Code in `hs-control/quests/test_runner` (`PlanRun`, `QtestArgs`, `ParseOutput`, `Summarize`,
`SummaryText`, the overlay `MakeOverlay`/`PutFile`/`RemoveTree`, `RunQtest`, `RunJob`, and `Runner`, the job thread),
`DraftScripts` and `PublishedScripts` (the `quests.edit` and 404 rules), `hs-control/jobs` (the job records),
`hs-control/changesets` (`PrepareTest`: the draft's scripts and the published bodies; `AuditTest`: the audit row), `hs-control/api/changesets.cpp` (`POST quests/tests`, `GET jobs/{id}`),
`hsctl quests test`, `qtest.py check|smoke --json`, and the runner shipped by `utils/quests/runner/CMakeLists.txt`.
Tests: `tests/quest_test_runner_test.h` (21: the summary parser on recorded `qtest.py --json` output in
`tests/fixtures/quest_tests` for a pass, a failed case, a Lua error, the time limit, a run not started, hs-control
stopping and a Python traceback; the plan, the overlay with symlinks, the process run and its time limit, the
runner's files, the `quests.edit`/404 rules, the queue's reserved places, the job records, the settings, and a whole
job with the shipped runner). Live: `utils/control/smoke/quest_test.sh` (on `m4b_env.sh`), and `utils/control/smoke/spire_hot_reload_off.sh`
for the Spire setting. Where it differs from the text above:

- **No WebSocket yet** (hs-control has none before the GUI's slice): the output is read with `GET jobs/{id}?after=N`
  (the output from byte N, `next`, `state`, and `result` once finished); `hsctl quests test` polls it every 0.5 s and
  prints the output as it comes. The `jobs/<id>` topic is for the slice that adds the WebSocket. Another admin's job is
  404 unless the caller has `audit.read`. Jobs live in memory (a restart forgets them): 1 MiB of output each, the
  newest 64 finished jobs, for an hour. The WebSocket job stream (`jobs/<id>` topic) is built in M7 (slice 7); the
  GUI polls `GET jobs/{id}?after=N` only while its socket is down.
- **The overlay is a copy, not hard links.** `cp -al` shares the files' inodes, so a script under test that writes a
  file (scripts keep `io` until the step 5 sandbox) would write into the quests folder. Each file is reflinked
  (`FICLONE`: btrfs, xfs) and copied where the file system cannot. `.git` is left out. The overlay is
  `hs-control/tmp/test-<job>` under the server folder; leftovers are removed at start. A symlink in the quests
  folder is copied as the link itself (its place taken from its own path, never resolved).
- **What is tested:** the asked-for paths (`.lua` only), or with a change set and no paths every script it writes.
  Their bodies come from the database, not the export: the draft's rows, and for the others `quest_scripts` as
  published (the export may lag a failed commit). A draft's deleted script is removed from the overlay and skipped.
  `check` runs the scripts with recorded cases (`.tests/` in the quests folder, which the export leaves alone), and
  `smoke` runs every tested script, so a script fails on a recorded case that differs, a Lua error in any generated
  case, or a run that did not report it.
- **Its own thread**, not the 4 workers: one job at a time, 4 waiting, a fifth refused (429 `busy`). A worker reads
  the rows; the request then reserves a place in the queue (429 when there is none, with no audit row), a worker
  writes the audit row (`quests.test`, the job id, the paths and the change set), and only then is the job submitted
  (an audit row that cannot be written starts nothing). Stopping hs-control kills a running test's process group
  within a second; the job then reports that hs-control stopped, not the time limit. A run not started because the
  time was up counts as the time limit.
- **`qtest.py --json`** prints one `QTEST-RESULT {...}` line per script besides its text (at most 5 failed cases or
  errors in it); with it, `smoke` exits 1 when a script has errors. The result lines are kept out of the job's output.
  The job's result is `{passed, timed_out, cancelled, runner_error, scripts: [{script, ok, recorded, cases, passed,
  failed_count, failed: [{case, expected, got}], smoke_cases, error_count, errors: [{case, error}], problem}],
  skipped, totals}`.
- **Settings** in the control block: `quest_runner` (the runner's folder; empty is `tools/quest-runner` beside
  hs-control's `bin/`), `python` (`python3`, run with `-I -u -B`: `-I` ignores the PYTHON*
  variables, so unbuffered output and no bytecode are asked for with flags) and `test_timeout_seconds` (120, both runs
  together; the process group is killed at the limit). With the runner missing (any of `qtest.py`, `runner.lua`,
  `mock_state.json`, `constants.lua`, `lua/hs_perl.lua`, `lua/hs_quest_data.lua`, or `quest_runner_lua`),
  `POST quests/tests` answers 503 and the start log says what is missing.
- **Shipping:** the build copies `qtest.py`, `runner.lua`, `mock_state.json`, `constants.lua` and the zone's
  `hs_perl.lua` and `hs_quest_data.lua` (in `lua/`) to `build/tools/quest-runner/`, beside `build/bin/` (the test
  server's `bin/` is the build's); `install` puts them in `tools/quest-runner/` and `quest_runner_lua` in `bin/`.
  `runner.lua` looks for the zone modules in `lua/` beside it first, then in the source tree.
- **Spire's quest hot reload** is turned off by `utils/control/smoke/spire_hot_reload_off.sh` (sets
  `web-admin.quests.hotReload` to false in the server's `eqemu_config.json`; a restart of the server container makes
  Spire read it; `--check` reports it). Not applied to the test server by this slice: the integrator runs it.
- Not built here: quest data drafts in a change set (`hs_quest` document rows, quest-data.md Q9) are not written into
  the overlay; the overlay's `quest_data/` is the export's.

**6. Content change sets.** Table descriptors (with the `document` hooks), information_schema columns, validation,
references, NPC type and spawn group invalidation, the spawn repop option with its timer warning, the Fellowship
tables, `content` endpoints, `hsctl cs set|insert|delete`, revert.
Tests: `tests/content_changes_test.h` additions: type and range checks per SQL type, references, orphan checks,
revert row building, `FLOAT`/`DOUBLE` hashes stable across two reads.
Live: `content_live.sh` (below).

Built (M6). Code in `common/content_tables.cpp` (the descriptors, `ColumnFromSchema`, `CheckValue`, `InstallColumns`,
`LoadColumns`, `CheckRow`, `FillRow`, `RegisterTable`) and `common/content_changes` (`ReadCurrent` and `WriteChange`,
which dispatch to a document's hooks, `ReferencesOf`, `OrphansOf`, `CheckReferences`, `EffectsOf` with
`EffectOptions`), `hs-control/changesets.cpp` (content rows in `PutRow` and the publish), `hs-control/content.cpp`
and `api/changesets.cpp` (`RegisterContent`), `hsctl` (`content tables|get|find|refs`, `cs set|insert|delete|unset`,
`cs publish|approve --repop [--yes]`); tests in `tests/content_changes_test.h` (17 more); the live check is
`utils/control/smoke/content_live.sh` with `content_live.quest`. The review rule is M4b's, unchanged: a content
developer's publish of content rows is a submit, an admin or owner approves and publishes it. Where it differs from
the text above:

- **Descriptors.** `TableInfo` holds `section`, `label`, `search`, `refs`, `live` (an enum: scripts, feed,
  npc_types, npc_tint, spawn_groups, spawn2, reload, document), `reload_type`, `id_column`, `zone_column`,
  `editable`, the columns' `info`, and `document`. The key is the table's primary key from information_schema,
  or with none its smallest unique key of NOT NULL columns (PEQ's `items` has only `UNIQUE KEY ID (id)`)
  (read by hs-control at start, before any worker; a table added later needs a restart); references, search, label
  and id/zone columns the schema lacks are dropped. Generated columns, `ON UPDATE` timestamps and types the checks
  do not know (BIT, spatial) are server-maintained: never hashed, never written. AAs were read-only here (M6b made
  them editable); items are editable (R3c is in). `hs_client_policy` is M6b's.
- **Partial rows.** `PUT changesets/{id}/rows` takes `"partial": true`: an update takes the columns left out from
  the row as it is, an insert from the columns' literal defaults (a column with none, or an expression default,
  must be given). The column checks run at the put (422 with every problem) and again in the publish. hsctl's
  `cs insert --like KEY` copies another row first; `cs unset` takes a row out of a draft; a value `\N` is NULL.
  A put on a row the change set already holds changes that draft: a partial row fills from the draft's row, the
  draft's base (hash and row) is kept, and an update of a row the draft inserts stays an insert (a delete of it is
  409: unset it). The key is stored as the row stores it (`NormalizeKey`: the row as read, else an integer key in
  plain decimal), so `"03"` and `"3"` are one change set row. A `spawn2.zone` that is not a zone short name is
  refused at the put.
- **References** are counted after the writes, inside the publish transaction (`SELECT COUNT(*)` over at most 1000
  rows), so rows the same change set adds or deletes count. A missing target is an error, except one an update left
  as it was (PEQ data has broken references): that warns. `npc_types.merchant_id` is not a reference (an empty
  merchant list is valid). A table this database lacks is not checked against.
- **Read back.** After writing, the publish reads each row again and keeps that text as the published row (the
  change set row's `new_row` and the audit's `after`): a FLOAT drafted as `100.0` is stored and read as `100`, and a
  revert's `base_hash` must match the stored row.
- **Effects.** `npc_types` rows invalidate their ids; `npc_types_tint` rows invalidate the NPC types naming the tint
  (looked up in the publish); `spawngroup` and `spawnentry` rows their spawn group ids; loot, merchant, faction,
  task and NPC spell tables their reload type; journaled tables nothing (the adopt). With `spawns: repop` the zones
  are those of the change set's `spawn2` rows (before and after) and of the spawn points using its changed spawn
  groups; a repop without spawn rows is 400, one whose rows no zone uses 422. Validate and publish answer
  `spawn_zones` and a warning naming them (what a repop resets, or that they wait for each zone's boot); `hsctl cs
  publish --repop` (and `cs approve --publish --repop`) first validates, prints the players in each zone it would
  repop (from `GET status`), and with players there asks, or without a terminal needs `--yes` (else nothing is
  published). The publish refuses (422) effects that delivery could not read back (`ParsePublished`: more than
  65,536 NPC type or spawn group ids, a zone name that is not a short name), rather than delivering them as a bare
  quests reload; spawn points of a changed group in such a zone are left out of the repop with a warning. Nothing in the zone
  keeps a `SpawnGroup*` across ticks (`Spawn2::Process`, `ForceDespawn` and `questmgr` look it up per call), as M4a
  found.
- **Direct edits.** A change set's own rows of journaled tables (`spells_new`, `items`, the Fellowship kit tables:
  `TableInfo::journal_domain`, `JournalKeysOf`) are journaled by its publish and are not direct edits; only the
  journaled keys no change set row names are counted, hashed for the approval and audited as `content.direct_edit`.
- **Document hooks** are `read`, `canonical`, `write`, `remove` (`DocumentHooks`), registered with `RegisterTable`
  at start (Q9's `hs_quest`). A document row is `{"document": "..."}` in requests and answers; its hash is SHA-256
  of the canonical document. Q9 (quest-data.md 11.8) registers `hs_quest` (key `name`, journal domain 22, not a
  scripts table: `changes.edit` drafts it under the review rule) and adds `hsctl cs doc ID TABLE KEY FILE [--base
  HASH]` for whole document rows; `hsctl content get` prints a document as it is.
- **`GET content/{table}`**: `q` matches the search columns (text with LIKE, numbers with = when `q` is a whole
  number), `?<column>=` filters on descriptor columns, `zone` on the zone column; `next` is an offset (rows given),
  not a keyset cursor. `GET content/{table}/refs` lists, per reference to the table, up to 100 rows and the count.

**6b. Client policy.** The `hs_client_policy` descriptor, `GET policy`, `hs::policy::Validate` in the publish (its
domain handler, through `RunApply`). Needs hailstone-native.md N8a (table, validator, feed domain 6) first.
Tests: a policy change set with an unknown key in a known section **published with a warning** (hailstone-native.md:
unknown well-formed keys warn, they do not fail); a bad value of a known key refused; a rendered payload over 16,384
bytes refused.
Live: `policy_live.sh`: publish a change to one `qol` key; a probe checks the fed text with hailstone-native.md's
N0 verb `expect-policy` (any client with the feed), and, once N8c is in, `expect-rule` on a bit-1 client.

Built (M6b), with the wave 6 loose end of slice 6: the AA tables are editable. Code in `common/content_tables.cpp`
(the `hs_client_policy` and AA descriptors), `common/content_changes` (`TableInfo::journal_key`, `journal_keys`,
`journal_grouped`, `maintained`, `updated_by_column`, `check_row`; `GroupedJournalKeysOf`, `SourceMatchesJournal`),
`common/hailstone/client_policy_changes` (`EntriesAfter`, `Judge`), `hs::policy::KnownKeys`, `SourceHash` and `SourceHashOf`,
`hs::content::ReadAaKeyHash` and `AaKeyHashSql`, `hs-control/changesets.cpp` (`Policy`, the publish's grouped-key check and
`updated_by`), `GET policy?changeset=` (content.read), `hsctl policy [--changeset ID] [--keys]`; tests in
`tests/policy_changes_test.h` (descriptor, journal keys, `EntriesAfter`, and RunApply kind publish: unknown key
published with a warning, bad value refused, client form over 16,384 bytes refused), `tests/content_changes_test.h`
`AaChangeSetTest` and `tests/content_aa_test.h` `AaPublishTest` (CheckAa refuses a broken chain and the delete of an
applied ability in a publish); the live checks are `utils/control/smoke/policy_live.sh` with `policy_live.quest` and
`aa_control_live.sh` with `aa_control_live.quest` (`content_live.sh` no longer expects AAs read-only). Where it
differs from the text above:

- **Policy rows.** Key `{section, name}`; `note` is an ordinary column (hashed for conflicts, not fed); `updated_at`
  (ON UPDATE) and `updated_by` are server-maintained, and the publish writes `updated_by = 'hs-control:<admin>'`.
  Each row is judged alone at the put (`check_row`: the name rules and the value check of a known key; a bad value
  is 422, an unknown key of a known section is a warning in the put's answer). The whole policy (16 KiB client form,
  all keys together) is judged in the publish by the domain 6 handler inside `RunApply`, as before; its warnings are
  the publish's warnings.
- **Journal rows of a policy row.** A key moves the client form (domain 6, key `1`) unless it is the server's own
  (`client.min_build`), and the server form (domain 24, key `1`) when it is one of its two keys (`camping.client_fast_camp`
  moves both). AA effects and prerequisites journal by `rank_id` (one journal row per rank, content_aa.h).
- **Grouped journal keys and direct edits.** One journal row over several table rows (the policy's forms, a rank's
  effects or prerequisites) would hide an edit made outside change sets to another row of the same key. So the
  publish, inside its transaction and before its writes, compares each grouped key's source hash with the journal
  (`SourceHash`, `ReadAaKeyHash`): a key that differs is not the change set's own and goes live as a direct edit,
  with a warning, so an approval sees it (owner's answer 33). The split is `SplitOwnKeys` and `DirectKeysOf`
  (content_changes); the source hashes share their code with the journal's read (`SourceHashOf` builds the rows
  `ClientRows` and `ServerRows` build, `AaKeyHashSql` is `AaHashSql` with a WHERE on the key), and the tests pin that:
  `PolicyChangesTest::DirectEditSplitTest` (a clean change set claims domain 6, a sibling key edited by SQL makes it
  a direct edit, a server-key edit is direct on domain 24 only), `AaChangeSetTest` (the split over AA rows) and
  `ContentAaTest::AaKeyHashSqlTest`. Live: step 7 of `policy_live.sh` and step 8 of `aa_control_live.sh` edit a
  sibling row by SQL beside a change set and check `cs validate`'s `direct_edit` warning and `direct_edit_keys`.
- **`GET policy?changeset=`** answers `schema` (the known sections and keys with their check kind and whether the key
  is the server's; hs::policy has no descriptions, so the GUI's Policy page shows the kinds), `current` (entries,
  `ok`, `errors`, `warnings`, the client form with its size, the server form) and, with a change set, `after` and the
  change set's policy rows.
- **AAs.** The four tables are editable (`Live::Feed`, domains 18-21): `aa_ranks` (order 10) before `aa_ability`
  (15) before effects and prerequisites (20); references `aa_rank_effects.rank_id` and `aa_rank_prereqs.rank_id` to
  `aa_ranks.id`, `aa_rank_prereqs.aa_id` to `aa_ability.id` (`first_rank_id` and `prev_id`/`next_id` are -1 for none
  and are CheckAa's). CheckAa and CheckAaDeletes already ran in `RunApply` kind publish once R5 was in; hs-control's
  store reads the AA hashes, and world's adopt builds the AA file and resends the changed abilities.
- The in-game Server Management window (0x143a/0x143b, owner's answer 6) is not changed here: N8c makes its edits
  policy change set rows on this descriptor (built: hailstone-native.md "Server Management").

**7. GUI, part one.** Build integration (offline npm), login and TOTP enrollment, Status, Quests (tree, editor,
check, test, publish, history), Audit, Account and Tokens.
Tests: vitest for `lib/api.ts` (bearer header, 401 back to login, 409 handling), `lib/session.ts`
(`sessionStorage` only, no cookie) and `lib/ws.ts` (ticket, resubscribe after reconnect); `svelte-check`; the
route-coverage unit test.
Live: by hand through an SSH tunnel, following a checklist in `utils/control/smoke/gui.md`. It includes publishing
a quest and seeing it in game with playprobe, and checking in the browser's devtools that no cookie is set.

Built (M7). Server: `hs-control/ws_hub` (message parsing, topic permissions, the job stream from a byte offset,
`Hub`), `hs-control/api/ws.cpp` (`WebSocketGate`: the ticket at the upgrade, the job pump every 250 ms, a session or
token re-check every 15 s, the audit poll), `hs-control/api/routes.cpp` (`RegisterAll`, `RouteTable`, `DumpRoutes`
for `hs-control routes:dump`), the upgrade in `http/server` (`WebSocketHandler`, Host and Origin checked, a client
that falls 8 MiB behind is dropped), events published from world's link, change sets, delivery and logout, and
`AuthService::Revalidate`. GUI: `hs-control/web` (Login with TOTP and enrollment, Status, Quests and QuestEdit,
ChangeSets and ChangeSet with the review step, Audit, Account, Tokens). Tests: `tests/hs_control_ws_test.h` (10:
messages, topic rules, the job stream from an offset to `finished`, the job stream with multi-byte output, the hub,
the upgrade over raw bytes, the gate with a real ticket), `WebSocketLinkTest` in `hs_control_http_test.h` (the
WebSocket count, ping, idle drop and close timeout over real sockets), `tests/hs_control_routes_test.h` (2: the table, and route coverage both ways against
`api-types.ts`), and Revalidate in `hs_control_auth_test.h`. In the GUI: vitest (`api`, `session`, `ws`, `jobs`,
`diff`, `router`; 36 tests) and `svelte-check --fail-on-warnings`, both run by the `hs_control_web` target. Live:
`utils/control/smoke/gui_http.sh` (with `gui_ws.mjs`) and the checklist `gui.md`. `hs-control/web/walk` is a headless
walk of the built GUI against a mock API with hs-control's CSP (needs playwright-core, not vendored). Where it differs:

- **Ticket only.** The upgrade takes the ticket and never `Authorization`. hsctl gets a ticket from `auth/ws-ticket`
  like the GUI (a token may ask for one). A plain `GET ws` answers 426 `upgrade_required`.
- **Job topics take an offset.** `subscribe` may carry `"from": {"jobs/17": N}`, so a reconnect continues at byte N.
  An event carries `state`, `offset`, `output`, `next`, `truncated`, and `finished` with `result` only once all
  output has been sent. Finished topics are then dropped. A job that is gone sends one `gone` event. Offsets are
  UTF-8 bytes everywhere (`after` on `GET jobs/{id}` too): the server never cuts a piece inside a character, holds
  back a running job's last character until it is whole, and truncates at 1 MiB on a character boundary; the GUI
  counts bytes and moves to the server's `next` after each piece.
- **A refused or dropped topic is the subscriber's to handle.** The GUI's socket tells a topic's subscribers when
  `subscribed.refused` or a server `unsubscribed` (with `why`) names it, and does not subscribe to it again; a job view
  then polls `GET jobs/{id}`, and says so when the job is gone (404) or not readable (403).
- **Refusals are in the reply.** `subscribe` answers `{"type": "subscribed", "topics": [...], "refused": [{topic,
  why}]}`. `ping` gets `pong`.
- **Session end is noticed within 15 s.** Logout closes the session's sockets at once with 4401 and drops its unused
  tickets. A new socket is re-checked as soon as it opens (its ticket is a snapshot up to 30 s old). Expiry, disable,
  a demotion or a revoked token are found by the re-check: 4401, or the lost topics dropped with `unsubscribed`.
- **WebSockets are kept alive and counted apart.** An upgraded socket leaves the HTTP per-address count (every GUI
  user is 127.0.0.1 through the tunnel) for its own cap, `max_ws_per_address` (32). The sweep pings a socket quiet
  for 30 s, drops one silent for 75 s (a sleeping laptop, a half-dropped tunnel), and ends a close handshake the
  peer has not answered within 5 s.
- **`audit` sends only `{"latest": id}`**, from a 5 s poll that runs only while someone subscribes. The GUI shows
  "N new rows" and loads them with `GET audit`.
- **The merge view is two-way** (`@codemirror/merge`, theirs beside mine, with arrows to copy over), not 3-way.
- **CodeMirror runs in a shadow root.** The CSP has no `style-src`, so the `<style>` elements CodeMirror adds to a
  document are refused. In a shadow root it uses a constructed stylesheet, which the CSP allows. The CSP is unchanged.
- **Build.** Vendoring is `hs-control/web/tools/vendor.mjs` (`fetch`, `verify`, `cache`), not `web-vendor.sh`. It
  holds 74 tarballs, about 24 MB, linux-x64-glibc only (`HS_WEB_PLATFORMS` adds others). `tools/build.cmake` runs
  `npm ci --offline` against a cache made from `vendor/`, only when the lock changes, then `npm run check`,
  `npm test` and `vite build`. `tools/manifest.cmake` writes `manifest.json` at every build. Node 26.15.0 is the
  version tested (22.12 or newer is required). `tools/install-node.sh` installs it with a pinned sha256 for the
  image (owner's answer 37), and its two Dockerfile lines are in `gui.md`. The image's Dockerfile is in the
  hailstone-test-server repo, not changed here. The tests link `hs_control_lib` (all of hs-control except
  `main.cpp`) and no longer list its sources.
- **The build id.** A container worktree build has no git, so the id reads `unknown`, and hs-control matches no GUI
  with it. Build with `HAILSTORM_BUILD_ID` set (`gui.md`, Before you start).
- **What `hs-control/web` lists in the design but slice 8 builds:** Content, Table, Row, Policy and Admins (built
  in M8, below).

**8. GUI, part two.** Content pages (spells flagged "affects running buffs"), Policy page, change set page with
diffs and conflicts, Admins.
Tests: vitest for the row form's validation and the diff view.
Live: the content checklist in `gui.md`.

Built (M8). GUI: `routes/Content.svelte` (tables by section), `Table.svelte` (search, zone and column filters,
pages), `Row.svelte` (the row form, references, "refers to this row", copy as new, delete, rebase), `Policy.svelte`,
`Admins.svelte`, `ChangeSet.svelte` reworked, `components/RowDiff.svelte` and `components/DraftPicker.svelte` (the
header's current draft, per tab in sessionStorage); logic in `lib/columns.ts` (the column checks, a copy of
`CheckValue`), `lib/rowform.ts` (groups, defaults, the put a form makes), `lib/rowdiff.ts` (the diff view, the
three-way rebase), `lib/review.ts` (a copy of `Decide` and the buttons it allows), `lib/drafts.ts`, `lib/policy.ts`,
`lib/admins.ts` (a copy of `CanManage`). Server: `cc::ChooseBase` and `"rebase"` on `PUT changesets/{id}/rows`;
`GET content/tables` columns also carry `unsigned`, `utf8`, `octet_length`, `precision`, `scale`. Tests: vitest
(`columns`, `rowform`, `rowdiff`, `review`, `policy`, `admins`, `drafts`, and `api`/`router` additions; 79 in all),
`svelte-check`, `ContentChangesTest::RebaseTest`. `walk/` covers the new pages against `mock.mjs`. Live:
`gui_http.sh` (the new endpoints, section 1b), `gui_content_live.sh` with `gui_content_live.quest` (a spell renamed
through the GUI's requests, a conflict rebased, reviewed, published, seen in game, reverted), and the content
checklist (section 9 of `gui.md`). Where it differs:

- **Rebase.** "Take theirs, reapply mine" needed a server change: a put on a row the draft already updates kept the
  draft's base (slice 6), so a conflict could only be cleared by taking the row out and drafting it again. `PUT
  changesets/{id}/rows` takes `"rebase": true` with the row's current `base_hash` (checked as before: 409 if it moved
  again): the drafted update or delete moves onto it (`cc::ChooseBase`; 400 without a base_hash or a drafted
  change). A partial rebase fills the columns it leaves out from the row now, never from the draft's old copy
  (`cc::PartialFillFrom`), so the other side's changes are kept. The merge is by column: a column the draft changed
  is kept, the rest come from the row now, a column both changed differently keeps the draft's value and is shown.
  An insert whose key now exists becomes an update in one put (`op: update`, `rebase: true`, the row's
  `base_hash`): if it fails (409 when the row moved again, 422, a state change) the drafted insert is left as it
  was.
- **Column checks in the browser** mirror `CheckValue` (the server's checks still decide at the put and the
  publish); hence the extra column facts in `GET content/tables`. A 422 at the put marks the fields it names.
- **Spells** carry the note that running buffs keep the data they were cast with (owner's answer 15, R7), not that
  they change.
- **Document tables** (`hs_quest`) are listed but not searched or edited here: M9's editors and `hsctl cs doc`.
- **Policy page:** hs::policy has no descriptions, so keys show their check kind (as M6b said). Values are saved per
  key (a partial put of `value`); a key not set now is an insert.
- **Admins** follows `CanManage`: the owner manages every account, an admin the three lower roles; nobody changes
  their own role or state. Clearing a stored grant is offered to the owner (no grant can be given in step 4).

**9. GUI, quest data editors (owner's choice: end of step 4 or step 5).** The conversation and turn-in editors of
quest-data.md section 9 on its contract (form model = canonical JSON, forms drawn from `quest-data:schema`, check,
test, publish as an `hs_quest` change set row). Needs quest-data.md Q9 and M8.
Tests: vitest for the form model round trip (JSON in, JSON out byte-identical), the reply byte counter against each
form's limit, the dead-link warning.
Live: by hand, `gui.md`: edit Tillin's hail reply in the editor, publish, `hail Captain_Tillin` shows it.

Built (M9). GUI: `routes/QuestData.svelte` (the list, a new quest by name), `routes/QuestDataEdit.svelte` (tabs
Conversation, Turn-ins, Quest, Links, JSON; save to the header's draft, save and publish or submit for review, the
conflict view, delete, take out of the draft, test, history, the Lua panel), `components/StepList.svelte` (conditions
and actions drawn from the schema), `components/ReplyEditor.svelte` (token buttons, `{link:...}`, the preview, the
byte counter), `components/RefPicker.svelte` (item, faction, spell, task and NPC type pickers over `GET content/...`);
logic in `lib/questdoc.ts` (the form model: a copy of the canonical JSON writer of quest-data.md 3.2 and of the
structure checks and defaults of `Parse`), `lib/questlint.ts` (a copy of `ParseTemplate` and `TemplateMaxLength`, the
byte counter against each form's limit, dead links, unreachable and unlinked rules, the hooks the rules use against
the ones the script defines, the link graph), `lib/questkinds.ts` (the schema read into kinds, arguments, forms and
the required and refused arguments of its `allOf`), `lib/questedit.ts` (the `hs_quest` row puts). `QuestEdit.svelte`
takes `?data=NAME` and starts a new script as `quest.data("NAME")`; the change set page links `hs_quest` rows to the
editor and shows a line diff of their documents. Server: `hs-control/quest_data.{h,cpp}` and three routes (`GET
quest-data`, `GET quest-data/schema`, `POST quest-data/check`, in `api/changesets.cpp`), and the test runner puts a
change set's `hs_quest` documents in its overlay (`DraftData`, `quest_data/NAME.json`), so a test of a draft runs its
data. Tests: vitest `questdoc` (round trip byte-identical over fixtures that the C++ test also canonicalizes),
`questlint` (byte counter, dead links), `questkinds` (against `fixtures/quest-schema.json`, which the C++ test checks
is `SchemaJson()` byte for byte), `questedit`, `router`; 120 in all; `svelte-check`;
`tests/hs_control_quest_data_test.h` (the fixtures, the schema, check, references, `DraftData`). `walk/` covers the
pages against `mock.mjs`. Live: `gui_http.sh` (section 1c), `gui_quest_data_live.sh` with `gui_quest_data_live.mjs`
(the edit made with the GUI's own form model) and `gui_quest_data_live.quest` / `gui_quest_data_live_after.quest`
(Tillin's greeting edited and a topic added through the GUI's requests, as the developer, stale put refused, submitted,
approved and published by the owner, hail and the topic seen in game, reverted and seen as before), and the checklist
(section 10 of `gui.md`). Where it differs:

- **Three endpoints.** The design has the GUI use `quest-data:schema` and `quest-data:check`, which are world CLI
  commands; hs-control answers them itself (`GET quest-data/schema`, `POST quest-data/check`, the same C++ code), plus
  `GET quest-data` for the list (the generic `content/hs_quest` search is not offered for document tables). The check
  is of the document in the form, not of the stored draft, and it also names the scripts that run the quest.
- **The form model is a TypeScript copy** of the canonical writer and the template rules, not the server's code. The
  server still decides (the check while you type, the put, the publish); the copies are kept equal by shared fixtures
  in both test suites.
- **Saves go to the header's draft** (M8's `DraftPicker`), or a new change set that becomes it, as the row pages do.
- **A conflict is two-way**: theirs (canonical) against mine as a line diff, then "keep mine, based on theirs" (mine
  put again on their `base_hash`; a rebase put when the draft holds the quest) or "take theirs". A quest is one row, so
  there is no column merge: keeping mine drops their change unless it is redone. "Take theirs" puts theirs in the form;
  when the draft holds the quest, the next save (or delete) is a rebase put onto theirs, since a plain put would keep
  the row's drafted base (`cc::ChooseBase`) and conflict again at publish. A quest the draft updates or deletes that
  was deleted since opens in the conflict view (theirs: deleted), and a save refuses to re-create it as an insert; only
  "keep mine" makes it a new quest.
- **Test** runs the test runner over the scripts naming the quest, with the draft's documents in the overlay; it does
  not export to a separate folder. **History** is `git log quest_data/NAME.json` in the quests repository (M4c);
  `#content history 22 NAME` is not offered in the GUI.
- **Dead links** in the browser follow the compiler's rule (only with say rules; a regex the browser cannot build and
  a Lua pattern count as matching); the browser also notes unlinked rules and rules that can never fire.

### Live tests in detail

The probe (`playprobe --quest`) can't run commands on the server, so each live test is a shell script that runs the
probe in the background, watches its output for a marker check, then runs `hsctl` and lets the probe's later checks
wait for the result. Feed checks (`expect-spell-name`, `expect-policy`) wait up to 60 s. `expect-chat` does not
wait: it checks the lines since the previous check (`tools/quest_probe.h:507-512`), so every `expect-chat` after a
publish comes after a `wait`.

`quest_live.sh` with `quest_live.quest`:

```
# quest_live.sh: before the probe, publish v1 of a test script for a quest NPC in the probe's zone
#   hsctl quests put qeynos2/hs_control_probe.lua v1.lua -m "probe v1"   (header: quest.npc({zone="qeynos2", name=…}))
# start the probe. Marker 1, "QUEST PASS chat \"Control test one\"": publish v2 the same way (change set B).
# Marker 2, "QUEST PASS chat \"Control test two\"": hsctl cs revert B, then hsctl cs publish <the revert's id>.
zone qeynos2
hail Guard
expect-chat Control test one
wait 20
hail Guard
expect-chat Control test two
wait 20
hail Guard
expect-chat Control test one
# after the probe exits: revert and publish v1's change set (removes the test script), and check
# hsctl cs show on all three reports live_state live.
```

`content_live.sh` with `content_live.quest`. One change set holds the spell row and the loot rows, so it also tests a
mixed publish (fed and non-fed rows in one version):

```
expect-spell-name 3 Summon Corpse
# marker 1 passed: hsctl cs new "probe content" ;
#   hsctl cs set ID spells_new id=3 name="Control Test Spell" ;
#   hsctl cs set ID lootdrop_entries lootdrop_id=L,item_id=I chance=100 (and the loottable rows that tie L to N) ;
#   hsctl cs publish ID
expect-spell-name 3 Control Test Spell
# world sends the zone invalidation before the feed version notice; the wait covers the zone's next tick
wait 5
say #find spell 3
wait 2
expect-chat Control Test Spell
say #npctypespawn N
kill <N's name>
loot I
expect-item I
# marker 2 ("QUEST PASS item I in the inventory"): hsctl cs revert ID, publish the revert
expect-spell-name 3 Summon Corpse
```

`delivery.sh` (persisted reloads): start hs-control with `control.debug_hold_delivery: true` (publishes commit but
`content.published` isn't sent; debug builds and this flag only). Publish two change sets: a quest change (script v1
to v2 as above) and the loot change. Check `hsctl cs show` says `pending` for both. Restart hs-control without the
flag. The probe then checks both: `hail` / `wait 20` / `expect-chat Control test two`, and the loot steps as above.
`hsctl cs show` says `live`. A second run kills world instead (the Spire launcher restarts it) between the two
publishes, and the same checks must pass.

The test values (zone, NPC, ids) are in `utils/control/smoke/config.sh`, for the test server's PEQ data.

Two probe verbs would make the content tests better: `expect-merchant-item ITEMID` and `expect-npc-name ID TEXT`.
They are changes to `tools/quest_probe.h` in hailstone-client. **Owner's choice:** approve them, or keep to
the existing verbs as above. If approved, they are built in hailstone-native.md's slice N0, the one client tools
branch for every step 4 verb.

No hailstone-client change is needed for any of these slices (6b's `expect-rule` check relies on hailstone-native.md's
client change C1, slice N8c).

## What this needs from the content registry

`content-registry.md` was designed alongside. This document assumed the following; each item now says how the
registry answers it.

1. **One content version.** `hs_content_meta.version` is the version for all content, fed or not. A publish moves it
   by one (`force_bump`). The registry's snapshots are named by it. *Answered:* yes (registry section 5, `force_bump`
   in R3a; the publish is version kind 6 in `hs_content_versions`).
2. **Change sets as rows.** Change sets are row changes on content tables (table, key, op, before, after), stored
   as above, so hs-control, `#content apply` and in-game dev tools share them. *Answered:* the registry's change set
   is "tables against the journal"; hs-control's drafts are a layer above it (registry section 4 says so).
3. **Validators callable in a transaction.** *Answered:* not a separate `Validate(Database&, const ChangeSet&)`, but
   `RunApply` kind `publish` run inside hs-control's transaction after the rows are written (registry 8.1); its
   `ApplyOutput.problems` and `warnings` carry domain, key, column and reason, which hs-control maps to
   `{table, key, column, message, error}`.
4. **Live effects.** `Effects Effects(const ChangeSet& cs)` says what must reload: `ServerReload` types (as the
   invalidation's `reload_mask`), NPC type and spawn group ids. *Answered:* stays hs-control's (the descriptors'
   `live` field). Feed and registry domains need no effects entry: the adopt's `Changes` carry their domain mask, and
   zones reload or swap from `ServerOP_HailstoneContentVersion`.
5. **Who builds snapshots.** *Answered:* world, on its apply worker, in `RunApply` kind `adopt` after
   `content.published` (registry 8.1, from R3c). hs-control writes no segment files. When items and AAs become live
   through the registry (R3c, R5), their descriptors change to `editable = true` and nothing else here changes.
6. **Id ranges.** If the registry gives developers id ranges, `hs_admin_accounts` gets the range columns and
   inserts outside the range are refused in `Validate`. *Answered:* not in step 4 (registry section 1, "Later").
7. **Adopt, not re-plan.** When world hears of a version someone else journaled, it adopts it. *Answered:* `RunApply`
   kind `adopt` (registry 8.1, R3a for the feed, R3c for segments).
8. **Server-maintained columns.** Tables with columns the server rewrites on its own list them, so the hash and
   the conflict check leave them out. *Answered:* hs-control's descriptors (above); the registry's own hash column
   lists (`kItemBuiltColumns`) serve the journal, not the conflict check.

## Risks

- **The publish holds a transaction while the feed plans every fed row** (about 88,000 rows, 1 to 2 s). Row locks
  are only on the change set's rows. Other hs-control publishes and `#content apply` wait on (or are refused by) the
  publish lock; Spire and plain SQL don't take it and are not blocked: their edits land either in this publish's
  read or the next one (see "Direct edits"). Measure in slice 4b. If it's slow, cache the source payloads in
  hs-control between publishes.
- **World's adopt reads all content** (it reads and hashes every fed row, about 1 s, like `#content apply`). It runs
  on world's apply worker (content-registry.md R3a), so the main loop keeps answering. A GM's `#content apply` never
  waits on a publish (lock timeout 0).
- **Live spell edits change running buffs.** Until content-registry.md R3c the feed rewrites the spell record in each
  zone's shared memory in place, while other zone processes read it, with no cross-process synchronisation
  (content-feed.md). A buff already running sees the new data, against the plan's rule that running buffs keep the
  data they were cast with. The GUI flags spell edits "affects running buffs" until content-registry.md R7 ("running
  buffs keep their spell data"); if the owner takes the registry's option B, the flag stays.
- **Quest editing is owner-level trust** until zone Lua is sandboxed (see Roles). `quests.edit` is limited to owner
  and admin, and by the owner's answer 34 no one else gets it before the step-5 sandbox (a grant would hand them the
  DB credentials).
- **Session token in `sessionStorage`** is readable by script in the GUI's origin. The strict CSP (no inline script,
  no other origins) and no third-party code at run time are the defence.
- **The audit's 60 s sealing window**: a row can be changed before it is sealed by whoever holds the DB credentials.
  `audit/verify` can't detect that. The step 5 insert-only DB user closes it.
- **The retired `NPCType` entries** grow per edit until the zone shuts down. That's acceptable (about 2 KB each) until
  the registry's handles replace raw pointers.
- **Spawn group invalidation** is safe only if nothing keeps a `SpawnGroup*` across ticks. Slice 6 checks every use. If
  one is found, that table's live path falls back to repop.
- **Direct edits** through Spire or SQL bypass validation and audit until Spire's editors are retired. Publishes
  show and audit them. The feed's own validation still stops bad fed rows.
- **websocketpp** is old (2022 here) and its HTTP side is basic: one request per connection, no chunked bodies.
  Every GUI call is a new SSH channel. It only listens behind SSH, and the cpp-httplib fallback is in the library
  section.
- **Container networking** forces a non-loopback listen inside the container. The flag, the bridge-address-only
  listen and the 127.0.0.1-only publish keep it off the LAN. A compose file that publishes on 0.0.0.0 would expose
  it. Other containers on the same Docker network can reach it (the Host check doesn't stop them); only the login
  stands in their way, so hs-control's stack keeps no other containers on its network but MariaDB, or gets an
  internal network. The slice 1 live test checks the published address.
- **Spire's own channels stay open meanwhile:** world's telnet console (`world/console.cpp:1372`, game-account login)
  and each zone's WebSocket API, which logs in any 127.0.0.1 connection without a password
  (`common/net/websocket_server.cpp:99`; started in `zone/main.cpp:510-515`). Neither is published by the test
  server's compose file. They go when Spire goes (steps 5 and 6).
- **Audit and logs on one server:** the same-transaction audit write depends on the logs schema sharing the content
  DB's server. The step 5 split must switch to the outbox first. `world database:split` should refuse a
  cross-server logs schema until it does.
- **Python and Node:** two new tool dependencies, one at runtime (the test button) and one at build time (the GUI).
  Both are owner's choices above.

## Decisions made here

Every "Decision:" above, in one list:

1. hs-control writes publishes; world only makes them live.
2. hs-control ↔ world over servertalk, identity `HsControl`.
3. Four worker threads, publishes serialised by a DB lock.
4. Loopback-only listen, with one explicit container exception.
5. websocketpp for HTTP and WebSocket on one port; httplib only in hsctl.
6. One change set mechanism for quests and content; "Save and publish" for quick script fixes.
7. TOTP for every role.
8. SHA-1 TOTP.
9. Content developers submit for review; admins and owners approve, and publish their own directly (owner's answer).
10. Full before and after rows in the audit.
11. Hash chain for tamper evidence; DB grants in step 5. The chain is sealed afterwards by one writer (hs-control),
    not at insert time.
12. Every publish moves the content version by one.
13. Optimistic per-row concurrency instead of draft locks.
14. A JSON body in a fixed servertalk header.
15. Keep `qtest.py` (Python at runtime for tests).
16. Items read-only until the registry.
17. `spawn2` changes by repop or next boot.
18. hsctl uses only the HTTP API.
19. Node at build time; built GUI not committed; GUI served only when its build matches.
20. Argon2id (`INTERACTIVE`) on its own bounded 2-thread pool.
21. Bearer session tokens from `sessionStorage` and WebSocket tickets, no cookies (no CSRF).
22. `quests.edit` split from content edits and stated as owner-level trust; no Lua sandbox in step 4.
23. Pending reloads persisted per change set (`live_state`, `effects`) and sent merged.
24. Zone invalidation by a new message with ids (`ServerOP_HsContentInvalidate`), not new `ServerReload` types.
25. World adopts the journal hs-control wrote (`RunApply` kind `adopt` on its worker, content-registry.md R3a); only
    applies plan.
26. Vendored npm tarballs and an offline GUI build.

## Owner's choices, in one list

1. Management Add-ons section: step 4 or step 5 (proposed step 5).
2. Conversation and turn-in editors: the contract is in step 4 (quest-data.md Q9); the GUI pages (M9) at the end of
   step 4 (proposed in step4-plan.md) or in step 5.
3. Review step before a content developer's publish: answered yes (step4-plan.md section 5).
4. When to sandbox zone Lua (`io`, `os`), and whether to run the test runner as a separate user before then:
   answered (step4-plan.md section 5, answer 34): the sandbox is in step 5; until then `quests.edit` is owner and
   admin only, and the test runner runs as the server user.
5. Python 3 on the server for the test runner, or a C++ port later.
6. Items read-only until the registry: confirm.
7. Node in the build image, or the GUI built on the host.
8. When to turn off Spire's quest hot reload (proposed: end of slice 5).
9. Publishing from in game (step 6): allowed, or drafts only.
10. New probe verbs `expect-merchant-item` and `expect-npc-name` (a hailstone-client change).

## Review notes

Answers to the design review of this document, all taken in:

- Reloads with ids: new `ServerOP_HsContentInvalidate` with merge in the zone and one GM line ("Talking to world").
- Quest editing runs any code: `quests.edit`, stated as owner-level trust; sandbox is an owner's choice ("Roles").
- Cookie leaks across ports: bearer tokens, exact Origin with port, WebSocket tickets ("Security on every request").
- Two audit writers forking the chain: unchained inserts, one sealer ("The audit log").
- World re-planning on publish: `Feed::Adopt`; the Risks line corrected.
- Reloads lost across restarts: `live_state` and merged delivery; `delivery.sh`.
- False conflicts on `quest_scripts`: hash over path and body; the publish sets `attach`/`attach_sum`.
- Client policy missing: the Policy part of Content and slice 6b, on hailstone-native.md section 1.
- TOTP guessing and Argon2 DoS: 5 tries per ticket, failures count to lockout, SHA-256 recovery codes, bounded pool.
- World blocking on the lock: timeout 0 in world, per-connection lock with a guard.
- Slice 4 too big: split into 4a, 4b, 4c. (`Plan` is already pure, at `content_feed.cpp:370`, not `:1124`;
  `force_bump` is a parameter on it, so there is no `Stage`.)
- Live test races: spell and loot in one change set, loot after the waiting feed check, revert steps written out.
- Spell edits change running buffs: in Risks, flagged in the GUI.
- Roles and tokens: sentence fixed; effective role and expiry caps.
- Smaller points: `row_key` 512, 8 MiB body, text-protocol reads, stale `attach` recomputed, repop timer warning,
  websocketpp limits noted.
- Build and run: offline npm, the compose command, instance lock, bridge-address listen and network note.
- Test world first and add-on API auth: in the "Later" table with their step.
