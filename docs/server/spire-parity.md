# HS Control compared with the latest Valorith Spire beta v6.0.0

**Keep Spire available.** The dashboard comparison started at Hailstone `dd4b076`.
GitHub's public release API and read-only tag refs were rechecked December 25,
2026. The API lists v6.0.0 first as a published prerelease, and sorting all
version tags confirms no version tag newer than v6.0.0.
The release metadata identifies
[v6.0.0](https://github.com/Valorith/spire/releases/tag/v6.0.0) as a published
prerelease from December 21 at commit `5161f5c66c86df90258bb403f4d299a17a4735ae`,
newer than the previous v5.11.0 beta from December 15. A read-only tag query
returned the same commits as the release metadata, and the local source checkout
at `/tmp/valorith-spire-v6.0.0` is detached at the exact v6.0.0 tag. The
`/releases/latest` endpoint selects stable releases and is not a beta selector.
The first local v6 ZIP was incomplete (4,191,525 bytes) and failed archive
validation. A fresh download is at
`/tmp/spire-v6.0.0-linux-amd64.verified.zip`; its SHA-256 matches GitHub's
published asset digest `01233db289d2e2c433040276ee30a157d01496cd9325692610e8e511f23e04f0`,
and `unzip -t` passed. The release binary has been executed in an isolated
disposable container (loopback-only binding, synthetic schema), verifying API
startup, route-list availability and the embedded SPA shell; browser parity
and operational behavior remain unverified (see the 2026-12-24 'latest beta and
crash-alert revalidation' entry below).
The checks include source review, offline tests and isolated local installations.
This comparison does not identify which features are in use on a particular installation.
The dedicated local disposable Compose project runs Hailstone services without
Spire and has a separate synthetic database. Its latest runtime check showed
all six `hs-node` processes running and ready, both zone hosts ready, health
`ok: true`, and dashboard HTTP 200. Health reports build
`dd4b0765bfc6-dirty`; that ID is shared by earlier and current dirty builds and
does not identify their source contents. This project is separate from the
original server. On December 21, the offline cutover/rollback harness
passed 92 cases, including refusal while running, byte-for-byte file restoration,
protection of later edits and discard behavior. The isolated Compose/setup
harness passed all six cases. These simulated tests establish script behavior;
they do not verify a live service retirement, rollback or recovery.
On December 22, Qwen4 reviewed the live-action audit intent path and found
that recording intent as `ok` would misstate it as a successful action. The
audit enum now has distinct `requested` and `unknown` values. The D5-9 grant workflow
expands the enum for split Logs and unsplit Player schemas; the unsplit path
passed dry-run, applied its additive ALTER on the disposable database and
passed a repeat dry-run. The configured game DB user inserted and read back a
`requested` row; HS Control sealed it, then authenticated audit verification
returned `ok: true` (148 rows checked). `HsAuditTest` passed 10/10. A second
Qwen4 review
timed out, and Claude's review CLI could not reach its API server (DNS
`EAI_AGAIN`); neither received credentials.
On December 22, the disposable synthetic account credential was rotated in
both Login Server and the world account store after an earlier local test
command exposed the old synthetic credential in its error output. The private
isolated environment file remains mode `0600`; Login Server credential update
and check commands both completed successfully. The first fresh client
attempts used the older `build-main/playprobe`, which reached World without the
required Hailstone protocol handshake and timed out on the bridge path. Those
attempts were not ban evidence. The current Hailstone client build logged into
the synthetic account, entered `Hparitytest` and camped successfully.
An end-to-end acceptance then kept that character online, applied the audited
HS Control `POST players/ban`, read back account status `-2`, and attempted a
fresh login before unbanning. The current client reported `login: This account
is banned.`. HS Control unban restored status `0`; a fresh login and camp then
succeeded. The live-action rule was returned to effective/stored `false`, the
short-lived test token was revoked, and authenticated audit verification
returned `ok: true` with 180 rows checked. The latest audit rows include
`player.ban.request` / `requested` followed by `player.ban` / `ok`. The World
log did not emit its `UserToWorldStatusBanned` marker for this client refusal;
the explicit client refusal is observed, while that server-side corroboration
remains absent. No real account or player state was changed.
On December 22, after the temporary source/runtime mount had been cleared, the
disposable stack was reconstructed from the current checkout and its existing
synthetic database. A host build compiled the server targets but its zonehost
binary required a newer glibc than the Ubuntu 24.04 runtime. The documented
in-container build then compiled all server targets; the optional GUI target
was unavailable because Node/npm is not installed in that image, so the
already-tested host GUI bundle was retained. An incremental container build
compiled the final World, HS Control and Zone sources after the refusal
allowlist change. The stack now reports all six services ready with zero
restarts and `/api/v1/health` returns `ok: true`. This is startup recovery
evidence, not player-action acceptance.
On December 22, the disposable source checkout was synchronized with the
current ICU dependency declarations and matching `zone/worldserver.h`. The
first build attempts exposed those stale-sync gaps; after correction, the
container build completed for World, zone, HS Control and `hs_control_web`.
Svelte diagnostics reported zero errors and warnings and Vitest passed all
562 tests in 87 files. The focused host `player_inspect_api_test` passed.
Restarting the disposable server restored all six processes to ready, including
both zone hosts, with zero restarts; health returned `ok: true` and the
dashboard returned HTTP 200. The build ID remains ambiguous because it is
shared across dirty source contents. No authenticated inspection request was
made: the stack has no logged-in game client session. Qwen review requests
remain blocked by sandbox networking and Claude timed out; neither received
credentials.
On December 21 the dedicated host-path build also compiled the `zone` target and
the `tests` binary. The offline wrapper then reached `ContentExportTest`'s real
Git subprocess case and was interrupted after making no further progress; the
suite is incomplete. The first attempt used the container-built test binary,
whose compiled fixture path points to `/src` and is unavailable on the host.
The rebuilt binary's focused `RulesAnyThreadTest` passed all four checks. This
confirms separate thread-local rule values and publication behavior, not the
loading or runtime application of different database rulesets in live zones.
Qwen is configured at the local endpoint recorded in the operator's private
Unsloth note. A credentialed `/models` check from this session was blocked by
sandbox networking (`Operation not permitted`); the credential was not printed
or sent to a reviewer. Claude's latest thread-safety review call did not return
and was stopped after repeated waits. The earlier Claude review and fixes are
described below; independent review of the latest teardown changes is pending.

On December 22, a fresh host build was configured in `/tmp` after clearing the
inherited compiler-launcher environment that pointed `ccache` at a read-only
cache. HS Control and the complete C++ test runner compiled. `HsControlWsTest`
passed 10/10, including exact host allowlist and denied-host subscriptions;
`ZoneHostClusterTest` passed 12/12; `HsControlAuthTest` passed 27/27; and
`HsControlRoutesTest` passed 2/2; `HsControlHttpTest` passed 18/18 after
running with localhost socket access. `live_positions_delta_test` and the
extended `player_inspect_api_test` passed; that route test now verifies an
unconfigured live-position host gets 403 before listener checks and a
configured host reaches the unavailable-listener response. No authenticated
game-client session or live position feed was available at that checkpoint;
later disposable runtime acceptance is recorded below.

On December 22, the current host binaries were rebuilt incrementally and the
focused Play/stream suites were rerun: `HsControlWsTest` 10/10,
`ZoneHostClusterTest` 18/18 and `HsControlRoutesTest` 2/2. `git diff --check`
passed. Read-only inspection confirmed the disposable Compose project is still
running with MariaDB healthy, HS Node reporting all six processes ready and
both zone hosts ready; its dirty build ID remains ambiguous. The first Qwen
review CLI attempt failed before sending because sandbox networking returned
`Operation not permitted`; the authorized retry reached the configured
endpoint but got `Connection refused`. Claude review timed out in this turn.
No provider received the local Unsloth credential. Runtime acceptance was
still pending at this checkpoint; later results are recorded below.

The Zone Map now opens the live position topic for an active version-zero base
zone and renders validated player, NPC, pet and corpse deltas against a fixed
published-map projection. It offers an explicit Play lease subscription only
when a current dynamic boot token and `cluster.manage` are available. The
status API now redacts that token from `cluster.read` responses. Svelte checks
report zero errors and warnings, and all 567 web tests pass in 88 files,
including three new live-frame tests and a projection-stability assertion. The
production Vite bundle builds; its main bundle exceeds the 500 kB advisory
threshold. Gemini's independent review found seven UI lifecycle, permission,
delta and projection defects; the connect race, stale state, permission notice,
Play/feed status collision, tuple validation and sparse-map projection cases
were corrected and rechecked. Qwen's configured endpoint refused the
connection; Claude timed out before returning a review.
The UI still lacks Spire's Play movement/item actions and client model view.
Runtime feed and lease acceptance results are recorded below; an actual UI
walkthrough and permission revocation remain open.

The Zone Map now adds **Go to player** and **Follow player** for live player
markers. Both are local 2D camera operations; they do not send a movement
command to the game server. Follow recenters on each validated position delta
and stops when the target leaves, is filtered or cannot be plotted, the feed
disconnects, or the operator pans, zooms, changes projection, selects a
different point or resets the map. Operator documentation describes these
limits. The `centerView` camera transform test passes; Svelte diagnostics report
zero errors and warnings, Vitest passes 568 tests in 88 files, and the
production Vite build succeeds with the existing large-bundle advisory.
This does not provide Spire's 3D client rendering, camera-driven Go To or
Summon, Give Item, or the rest of its Play Mode. A separate same-zone
coordinate-driven Summon was added later in this ledger; its runtime acceptance
remains open. A browser interaction walkthrough against the disposable cluster
also remains open.

The next live action is a same-zone player teleport from the Players page.
`POST players/teleport` uses the dedicated `live.actions.manage` permission,
the existing one-use selector and exact-session/world-epoch/deadline/replay
checks, and the same default-off `Zone:EnableHailstoneLiveActions` rule as
heal. Coordinates are bounded (X/Y/Z ±100,000), the owning zone requires
collision geometry with a floor within 20 units of the requested Z, and the
action snaps to that floor using owner-thread `GMMove` while preserving the
player's heading, matching Spire's three-coordinate request. It has no zone or
instance fields, so it cannot transfer the player. The focused C++ `player_inspect_api_test` passes, including dedicated-permission
denial, exact three-coordinate schema, X/Z range rejection and finite-boundary
checks. Host CMake builds for HS Control, World, zone and the focused test pass;
the disposable source-container build finished all 345 Ninja steps. Svelte checks
report zero diagnostics, Vitest passes 568 tests in 88 files, and the production
Vite build succeeds with its large-chunk advisory. A Docker-authorized restart of
the isolated server completed. HS Node then reported all six processes ready,
both zone hosts ready, the server container running and dashboard HTTP 200.
However, `playprobe` could not connect through the isolated bridge gateway and
exited with status 1. No live player session was available, so teleport acceptance
remains pending. Qwen review was blocked by sandbox denial of the LAN endpoint;
Claude did not return before this checkpoint. Do not count this action as verified
runtime parity until live acceptance passes.

The next v6 live action now has an audited `POST players/kill` route and a
confirmed Players control. It uses `live.actions.manage`, the same short-lived
selection/session/epoch/replay chain, and the default-off
`Zone:EnableHailstoneLiveActions` rule. Execution calls the ordinary in-zone
`Client::GMKill` path on the owning zone thread, matching the existing
`ServerOP_KillPlayer` behavior; the confirmation names the GM kill action.
The shared dispatcher preserves World failure details in the outcome audit and
labels a lost reply as an unknown outcome. Focused route tests cover permission
denial and strict request shape. The selection remains bound to the
authenticated operator and target. Player live commands now use RAII-held
admission slots keyed by stable HS Control admin ID, held through the outcome
audit. Limits match the beta's `liveCommands` budget: two concurrent commands
per operator at 5 starts/second with burst 8, and 16 globally at 16
starts/second with burst 24. Bounded idle cleanup caps retained operator
entries. Focused unit coverage exercises per-operator concurrency, both token
bursts, refill and the global concurrency ceiling. The disposable acceptance
below verified both the default-off refusal and applied kill paths. This
admission work does not cover missing inventory or other live actor operations.

A later disposable run brought `Hparitytest` online, enabled and reloaded the
rule, and sent one kill request. The zone returned a refusal; the audit records
`denied` / `Player unavailable`, so the action was not applied and was not
retried. The rule was restored to false and the temporary owner token revoked.
The generic refusal prevented identifying whether the zone gate or the target
session check failed. The follow-up change sends only bounded static refusal
reasons through the internal result path. The host build now compiles HS
Control, World and zone with that change, and the focused limiter test passes.
The final binaries are deployed in the disposable cluster and all six services
are ready.

Qwen4's review found that World accepted any zone-supplied text up to 160 bytes
for this response. World now forwards only the seven known static refusal
messages and substitutes `Player unavailable` for any other value. The focused
host test accepts a known refusal and rejects markup and a control-character
suffix. Qwen4's separate concern that the zone replay cache could grow without
bound was incorrect: `RecentActions` already caps it at 4096 entries. Claude
did not return a review before timeout.
Qwen4's focused follow-up found no missing refusal in the allowlist. The source
comparison covers all seven static zone refusal strings. The zero-capacity
question prompted removal of a redundant guard and a test that a zero-capacity
replay cache rejects inserts.

The Players page now includes a coordinate-driven `POST players/summon` route.
It reuses the audited live-action dispatcher, dedicated `live.actions.manage`
permission, one-use selector, exact-session validation, request deadline,
replay protection, rate limit and default-off zone rule. World and the owning
zone accept the action only with finite bounded coordinates; the zone resolves
a nearby collision floor and applies `GMMove` while preserving heading. Route
permission coverage and a frontend request-shape test were added. This is an
operator-entered same-zone coordinate action, not Spire's camera-driven 3D
Play Mode Summon. Runtime success and refusal cases are still pending, so no
parity row is promoted.

For this implementation pass, the focused host build compiled `hs-control`,
World and Zone; `HsControlRoutesTest` passed 2/2; Svelte diagnostics reported
zero errors and warnings; Vitest passed 588 tests in 89 files; the production
GUI build completed with its existing large-bundle advisory; and
`git diff --check` passed. Qwen4 returned HTTP 400 for both the focused diff and
a short sanitized design prompt, so it did not provide a review. The Claude
review request produced no result before its CLI process exited. These are
unavailable reviews, not approval. Live summon acceptance, stale-selector and
rule-off refusal, collision failure, and browser walkthrough remain open.

The Summon code was then synced to the authorized disposable source mount and
built in its Ubuntu container. Runtime staging initially missed the separate
`/container-build/bin` target and the dashboard therefore served its prior
bundle; that path mismatch was found by checking the fetched asset and
corrected. Only `world`, `zone`, `hs-control` and the generated web bundle were
staged, then the disposable server container was restarted. All six managed
processes and both zone hosts reported ready with zero restarts, health
returned `ok: true`, and the fetched dashboard JavaScript contained both the
Summon button and `players/summon` route. The focused host
`player_inspect_api_test` now checks the dedicated permission, out-of-range
coordinates, and rejection of a non-beta heading field for Summon; it passes.
This verifies deployment and request guards, not a successful live player
movement. No live Summon command was sent; success, stale-selector, rule-off
and collision-failure acceptance remain open.

The follow-up Claude review returned `EAI_AGAIN` reaching its API; the
follow-up Qwen4 review returned HTTP 400 for a short sanitized invariant
prompt. Neither produced review findings. The health and browser bundle checks
were repeated after the latest restart and passed. Authenticated live-player
success-path acceptance remains open.

The focused `player_inspect_api_test` also exercises a valid Summon request
through the API's audit gate: it is accepted asynchronously and fails closed
with the expected unavailable audit store in the isolated unit fixture, without
dispatching a player action. It verifies dedicated permission denial, strict
three-coordinate shape, and finite coordinate bounds. A live session is still
required to verify that World and Zone apply the movement and refusal paths.

Reviewing the exact v6 Play Mode browser tests clarified the larger gap:
`tests/sage-preview-ui.spec.ts` expects `play_feet` to equal the moving 3D
camera player's feet, converted to EQ axes, and asks “Summon to your
character?” before sending. The Hailstone XYZ form does not produce a camera
position and must not be counted as that feature. The row remains Partial.
Any faithful replacement needs a real 3D Play scene with a local camera and
coordinate conversion, a live target selection bound to the current zone and
instance, and the audited default-off server action. The beta's separate
`frontend/eqsage-embed` implementation uses Babylon and client assets; no
Spire source or asset has been copied into Hailstone.

Gemini's independent review also raised possible selector and float-bound
problems. Source tracing confirmed `dispatch_player_action` rejects any
selector other than 32 lowercase hexadecimal characters before auditing or
dispatch, World binds it to account, character, zone, instance, server, session
and caller, and `FinitePositionComponent` caps each double at 100,000 before
float conversion. New focused tests cover non-string/empty selectors and huge
finite doubles. A separate target-name token and a water rejection were not
adopted as requirements: the existing selector binds the exact live session,
and beta's Play camera supports swimming. The 3D camera-source gap remains.

For live acceptance, a short-lived owner token was created from the existing
disposable owner, used for one roster read, and revoked. The synthetic target
was offline. The local `playprobe` then exited before connecting because
`EQ_GAME_DIR` was unset. A bounded search of the configured test assets, client
checkout and common local test directories found no `eqgame.exe` plus required
game data; a full-home search timed out. No game action was sent. Live Summon
acceptance requires the authorized client assets to be available to this
session.

An initial client attempt omitted the login port. `playprobe` defaults to UDP
5997, while the isolated cluster publishes UDP 5999; it therefore reached a
different local login service and produced an unrelated world ticket. No
player action was sent. Retrying with the explicit isolated gateway and port
5999 reached the Hailstone world, entered `qcat`, and camped successfully.

With `Hparitytest` online in `qcat` instance 0, the route confirmed the zone's
live-action rule was false. One kill request returned HTTP 409 with
`Live actions are disabled in this zone.` The audit contains a matching
`player.kill` / `denied` row, and the action was not retried. For the success
path, the audited API temporarily set the rule true, requested a Rules reload,
and waited for the zone's completion log before sending one new kill request.
It returned `Applied`, and the audit contains `player.kill` / `ok` / `Applied`.
The test restored the rule to false, waited for the second zone reload to
complete, revoked the owner token and confirmed all six server processes were
ready with zero restarts and health `ok: true`. The GM kill changed only this
disposable synthetic character. This verifies the two kill result paths; it
does not establish inventory, ban or summon parity.

At an earlier checkpoint, `playprobe` completed a 300-second
`Hparitytest` zone session and camp, but the CLI-created owner token received
HTTP 401 and authenticated roster verification did not complete. That
checkpoint preceded the corrected 5999 login invocation and token flow above.
The current action sources were subsequently rebuilt in the Ubuntu container
and verified in the disposable runtime.

### v6.0.0 beta delta and acceptance gates

The v6.0.0 source checkout matches the published prerelease commit. Use this
section and the workflow inventory as the current target; recheck release
metadata before retirement. v5.11.0 evidence below remains historical.

First live-action slice: `POST players/heal` accepts `heal` under the dedicated
`live.actions.manage` permission, granted to GM, admin and owner roles. The
existing audited selector, exact-session validation, world epoch, deadline and
replay protection are reused. The zone must also enable
`Zone:EnableHailstoneLiveActions` (default false); execution calls
`RestoreHealth()` on the owning zone thread. Kick and message retain
`players.manage`. The Operations page exposes Restore health to the dedicated
permission.

The disposable acceptance used the rebuilt `/tmp/hs-spire-parity-source/tree`
checkout, synthetic account and authorized local RoF2 client assets. The
synthetic `Hparitytest` session entered zone 45 and passed live player
inspection. With the default-off rule, heal was refused by the owning zone.
After an audited `POST rules` set the rule to true and an audited Rules reload,
`POST players/heal` returned `Applied`. The rule was then restored to false
through the audited API, reloaded, and read back as false from the disposable
database. The temporary owner token was revoked; the disposable HS Node,
World, Control and both zone hosts remained ready. A full live-heal mutation
from damaged to full health was not demonstrated because the synthetic
character was already at full health. This verifies dispatch and rule gating,
not parity for the beta's broader live actions, inventory writes, or Play Mode.

The source also exposes the beta's player `kill` action through the same
permission, caller-bound single-use selection, audited dispatch and default-off
zone rule. The owning zone revalidates the session and request deadline before
calling the existing `Client::GMKill()` path. Host C++ and web checks passed
after this addition. The initially pending runtime gate and success checks were
completed in the disposable cluster; see the recorded refusal and applied
result above.

The new beta expands Sage into **Game Editor** and adds an interactive Norrath
map, live zone/instance views, local race-model rendering and Play Mode. Its
release notes also describe live player and NPC search/inspection, audited GM
actions, live player inventory edits, rolled NPC/corpse loot edits, offline base
zone start and dynamic-zone hold/stop/restart, and expanded encounter editing
and undo. These functions are implemented by the checked-out beta's
`eqemuserver/live-positions`, `live-inspect`, `live-action`, `live-inventory`,
`live-zone-start` and `live-zone-control` APIs. They require a companion server
update, the `Game Editor Live Positions` and `Game Editor Live GM Actions`
permissions, and two rules that default off:
`Zone:EnableSpireLivePositions` and `Zone:EnableSpireLiveActions`. The audited
actions include player teleport/heal/kick/kill/ban; NPC teleport/heal/depop/kill;
NPC corpse move/remove; and player corpse move/return/one-time XP restore.
Play also offers Go To, Follow, Summon and Give Item. Player inventory editing
covers coin, equipment, carried/cursor slots and open bags with charges,
attunement, tint and augments; NPC/corpse actual loot is separate from database
loot tables. These functions are not covered by the earlier v5.11.0 parity
results.

The v6 Game Editor action inventory includes a permanent player ban. Hailstone's
`POST accounts/moderate` blocks future login for ordinary accounts owned by this
tool, but its source treats current-session termination as a separate operation.
The new `POST players/ban` reuses caller-bound one-use selections and World/zone
session validation. The owning zone commits an account ban reason, rejects
protected HS Control accounts and already-changed accounts, propagates the
account flag to World, then calls `WorldKick`. The route and dashboard require
`live.actions.manage`, and the zone's default-off `EnableHailstoneLiveActions`
rule gates the operation. Request audit stores the reason before dispatch and a
separate outcome audit records the result; state and outcome audit are not in
one database transaction, so an audit failure after a committed ban is an
unknown reporting outcome. Request intent rows now use an explicit `requested`
audit result. The prior schema accepted only `ok`, `denied` and `failed`, so
`hs::audit::Write` had converted the intent into a failed row. The result enum
is expanded by the repeatable privileged D5-9 grant workflow for both split
Logs schemas and unsplit Player schemas. Its unsplit dry-run and additive
ALTER were verified on the disposable database. A disposable synthetic account ban
was applied and confirmed as status `-2`, then unbanned and the default-off rule
restored. The ban outcome audit recorded `ok`/`Applied`. At this earlier
checkpoint, login refusal and retry behavior remained unverified; later
authenticated v6.0.0 acceptance evidence near the start of this ledger
supersedes that limitation. Focused route and validator tests pass. The
source-level beta contract was recovered from
the earlier local v6 checkout, whose source is no longer available; a fresh
v6.0.0 checkout is now at `/tmp/valorith-spire-v6.0.0`, detached at the exact
v6.0.0 tag (December 25, 2026 recheck above). The updated audit writer accepts `requested`; `HsAuditTest` adds
coverage for the result allowlist and generated DDL. A host test build is still
running. The updated World and HS Control targets built in the disposable
container. After restarting the updated controller, a synthetic `requested` audit row was
inserted and read back through the configured game DB user. HS Control sealed
it, and authenticated audit verification passed for the 148-row chain. A live
ban was not repeated after the enum expansion, so its action intent row remains
unverified.

Hailstone has a bounded live-position capture and read-only WebSocket topic.
HS Control polls each subscribed zone every 200 ms and shares one in-flight
request per topic. Cursor requests now carry `since`; a `SnapshotCursor` owned
by the zone thread returns a sequence, full baseline or changed rows and
removed IDs. It resets when a Zone object is constructed or the feature rule
is disabled. REST and older Control callers omit `since` and retain the legacy
full-row response. HS Control accepts that legacy response as a full snapshot,
validates cursor sequence continuity, clears stale cache on failure, and asks
for a new baseline after gaps or recovery. Live-position host routing is now
restricted to the exact, case-sensitive `control.live_position_hosts` set,
which defaults to deny all and is checked for REST and WebSocket requests.
Users with `live.positions.read` share that configured set, so Spire's
per-game-connection grants are still not reproduced. Topic parsing rejects
leading-zero instance aliases. The host build and focused cursor, WebSocket,
zone-host and auth suites pass. Live cluster acceptance remains open. Live player actions/inventory,
local 2D/3D Play Mode, dynamic-zone control and runtime checks remain open.
HS Control now exposes `POST zones/{zone}/start` with explicit confirmation for
offline base zones. It sends one request through World, which validates the
canonical zone, checks leadership/handover and uses the existing placement
boot path. A missing World acknowledgement returns an unknown outcome and tells
the operator to inspect Cluster before retrying. The Cluster page exposes this
action to `cluster.manage`.
The host HS Control library, World executable and HS Control executable compile
with this path. `hs-control routes:dump` confirms the start route requires a
session with `cluster.manage`. Offline `npm ci` succeeded, all 562 frontend
tests passed in 87 files, and `npm run check` reported zero errors and
warnings. The fresh full C++ test executable did not finish linking in this
run. A new `GET zones/control/status` route asks the selected zone host for
owner-thread occupancy and static-state data; status queries are guarded per
zone and handle timeouts, disconnects and late completion. A focused standalone
`zone_host_cluster_test` target now runs these host cases without compiling the
monolithic runner. All 14 cases pass, including active/static/occupied state,
inactive and stopping states, World peer refusal, malformed requests, and
one-reply timeout cleanup. Production objects for HS Control, World, the zone
host and zone main compile. The route dump confirms `cluster.read` access.
Frontend tests and Svelte checks pass. Live status acceptance remains open.

The beta's destructive dynamic-zone controls require an opaque per-boot token
minted by World and rechecked before dispatch. A World-owned UUID now travels
in `zone.start`, stays on the pending World boot through `exists` retries, and
is retained by the owning host for that Runner lifetime. HS Control's status
reply returns it only when the host has that World-issued token; legacy starts
without one remain readable but cannot establish a token for future controls.
Protocol parsing rejects malformed and nil UUIDs. Focused protocol (12/12),
World host-list (14/14) and zone-host (14/14) suites pass; World, HS Control and
the host test target build. The monolithic test target did not complete, so its
result is not claimed.

A `POST zones/control/stop` operation now accepts only an explicit token and
confirmation under `cluster.manage`. The host compares the token with the
current runner, refuses static or non-running zones, and performs the occupancy
check and shutdown request together on the owner thread. It returns success
only after the stopped report; timeout is reported as unknown and is never
replayed. After writing audit intent, HS Control requests a fresh World zone
list and requires one unique, ready base-zone row with zero players. The host
then checks local occupancy and requests shutdown on the zone owner thread.
HS Control records the result after dispatch. The legacy stop route also
refuses a running dynamic base, so it cannot bypass token confirmation. The
dashboard exposes this control only after status reports an active, non-static
base zone with a token and zero reported occupants. An independent source
review found no concrete dispatch-path defect. Route tests still do not
exercise audit failure, malformed/duplicate/occupied World rows, the legacy
refusal, or timeout mapping. The focused host suite covers stale token,
occupancy, success and timeout with a late owner-thread completion; static
refusal, owner-thread occupancy-reader unavailability and old-token rejection
after a second boot remain without focused assertions. These behavioral cases
remain open for acceptance coverage. Qwen4 independently reviewed the host
handler and withdrew its initial findings after checking the shared zone key,
owner-thread serialization and stopped-report cleanup; its review identified
no demonstrated defect.

Spire v6's **Keep active** operation is a renewable, per-boot lease for a
running dynamic base. It keeps an empty zone simulating; the explicit `keep`
operation renews the 20-second lease. A separate per-viewer Play grant starts
only for an authorized base-zone stream with the explicit Play flag, and is
rechecked every 10 seconds with a 13-second grant TTL. Only that Play stream
renews from position activity; passive maps and monitoring streams do not.
Stopping or restarting invalidates the current boot's Play grants. Lease expiry
returns the zone to normal idle/shutdown rules.
**Release hold** ends the current editor's renewals; it does not immediately
stop the zone, and multiple editors can renew the same boot. The beta's API
`keep` can reopen an expired lease while the base remains running. Hailstone's
existing `Runner::MakeHold(epoch)` is a migration fence that freezes game ticks
and cannot implement this behavior.

The v6.0.0 source defines a distinct confirmed `restart` operation on
`POST /api/v1/eqemuserver/live-zone-control`. It requires the current base-zone
boot token, both zone-control and zone-start capabilities, and an empty dynamic
base confirmed from a fresh World zone list. Spire sends one stop. If the zone
returns a pending action ID, it polls only that stop result and never resends
the mutation. After confirmed stop it invalidates the old boot's streams and
Play grants, waits for the old World port reservation to disappear, rechecks
access and capabilities, then sends one start. If replacement start is not
confirmed, the response marks `previous_stopped`; uncertain outcomes are never
automatically retried. Hailstone now exposes a matching confirmation-gated
`POST zones/control/restart`: it verifies the selected host and an empty, unique
World base reservation, sends one token-bound owner-thread stop, retires that
boot's exact Play topic, polls read-only World reservations, and sends one
replacement start after the old port disappears. It holds the shared zone
operation lease across the flow and reports partial outcomes when stop succeeded
but start is not confirmed. Focused route coverage verifies session and
`cluster.manage`; WebSocket stale-topic coverage passes 11/11; operation limit
coverage passes. HS Control and its linked control library build. Disposable
end-to-end restart, boot-token refresh, client recovery, static-zone refusal and
lost stop/start response acceptance remain open. Hailstone now has a separate 20-second
owner-thread lease on dynamic base zones. Its timer suppresses empty shutdown
and the `seconds_before_idle` simulation transition; expiry restarts the normal
idle delay. HS Control exposes `POST zones/control/keep` to `cluster.manage`,
bound to the World boot token. The Cluster page renews every 5 seconds while
visible and stops renewal when hidden, closed or released. Multiple operators
share the lease; status reports whether it is active and its remaining time.
The generic Hailstone position topic does not renew retention. Beta renewal is
tied to an explicit Play grant, so a passive map or monitoring subscription
must not keep a zone awake. HS Control now recognizes a separate
`live/play/{host}/{zone}/{boot-token}` topic requiring both
`live.positions.read` and `cluster.manage`. It rechecks socket permissions
every 10 seconds and requests a 13-second zone-owner lease renewal after each
successful check while the same socket also holds the matching base-zone
position topic. The token is part of the topic, and
the host rechecks it against the current dynamic-base Runner. A failed renewal
publishes `status: stale` and stops retries until the Play topic is dropped and
explicitly resubscribed.
If the auth store is unavailable, Play topics are removed until permission can
be checked again by a new subscription. The passive feed remains independent.
Zone Map now resolves the active version-zero base-zone host, subscribes to the
live position topic, applies validated full/delta frames to player, NPC, pet
and corpse markers, and offers an explicit Play lease control only when a
dynamic boot token and `cluster.manage` are available. Live marker updates do
not change the published map's projection frame. This is a live map and zone
retention control, not the beta's full Play Mode: Go To, Follow, Summon, Give
Item, 2D/3D client rendering and editor interaction are still absent. Live
WebSocket renewal acceptance is complete; permission revocation remains open.
Automatic retention after operator start or restart, restart itself, and
direct Zone timer/expiry integration coverage remain open.
The legacy `POST zones/{zone}/0/stop` route now refuses a running dynamic base
zone, so it cannot bypass the token-bound path. Static zones and non-base
administrative stop behavior remain on the existing route. Protocol,
boot-retry and host suites pass (12/12, 14/14, 18/18); route tests pass 2/2;
World, HS Control and host targets compile, and all 563 dashboard tests plus
Svelte checks pass. The Play topic has since been exercised against a connected
World and host in the disposable cluster; the subscription received two active
lease renewal events. A GM could read positions but was refused Play
subscription without `cluster.manage`; the status API omitted its boot token.
Permission revocation and stale-token acceptance still need integration
coverage.

The host keeps an accepted stop pending for at most 10 seconds. A timeout
returns an unknown outcome, clears the latch and does not cancel or replay the
owner-thread stop request; a later status check is needed to determine the
result. Hold must not reuse `Runner::MakeHold(epoch)`:
that numeric value fences World ownership moves. Keep still needs Game Editor
integration, start/restart integration and stronger lifecycle acceptance.
Qwen's review request was blocked by sandbox networking
(`Operation not permitted`); Claude did not return before its session stopped.
No credentials were included in either review request.
The earlier disposable source mirror was stale and was replaced with a
copy-on-write snapshot of the current source. SHA-256 checks matched the
running `hs-control`, World, zone, login and `hs-node` binaries to that snapshot;
the dashboard manifest also matched. The bridge publishes RoF2 login on UDP
5999 and keeps TCP 5998 internal for World-to-login traffic. A headless
Hailstone client using the copied authorized RoF2 assets logged into the
synthetic account, created `Hparitytest`, entered Qeynos Aqueduct, saved and
camped cleanly. The authenticated REST position snapshot returned 161 rows.
WebSocket subscription returned a position baseline. The dynamic `qcat`
Play topic received two `active` renewal events with positive retention time.
An independent GM token could read positions but was refused Play renewal for
missing `cluster.manage`; its status response omitted the boot token. The
temporary host allowlist and live-position rule were restored afterward;
the full disposable stack returned to ready and the feed again denied access.
After the lease ended and the player camped, the zone reported `retained=false`
and its log showed the configured 60-second empty-zone timer completing. The
live retention-expiry path is verified; direct Zone timer tests remain open.

The v6 source review makes this a server integration, not a dashboard-only
feature. `GET eqemuserver/live-positions` supports check, instance discovery,
atlas and an on-demand NDJSON stream. The stream is bound to an authorized game
connection, zone/version/instance and running World port; read and write grants
are separate (`SAGE_LIVE_POSITIONS`, `SAGE_LIVE_GM_ACTIONS`). Positions are
served by the zone's live socket path. Inspection and inventory/action calls
are separate request paths, with bounded bodies, per-user operation limits and
audit records for mutations. Base-zone start and dynamic-zone control use
confirmed, token-bound World operations and recheck live permissions and rules.
See the beta source for [position and access handling](https://github.com/Valorith/spire/blob/v6.0.0/internal/eqemuserver/live_positions.go),
[actions](https://github.com/Valorith/spire/blob/v6.0.0/internal/eqemuserver/live_actions.go),
[inventory](https://github.com/Valorith/spire/blob/v6.0.0/internal/eqemuserver/live_inventory.go),
[start](https://github.com/Valorith/spire/blob/v6.0.0/internal/eqemuserver/live_zone_start.go)
and [zone control](https://github.com/Valorith/spire/blob/v6.0.0/internal/eqemuserver/live_zone_control.go).

The first Hailstone design review rejected adding position payloads to
`zone_thread::Report`: that bounded FIFO is reserved for lifecycle and command
completion, and losing or coalescing a report can strand a start, stop or
freeze request. The implemented path uses a dedicated bounded HostLinks
request and `Driver::Find(spec)->Exec(fn)` to read entities on the owning zone
thread and return through the distinct `ExecDone` completion. Its pending
table uses `(zone spec identity, Runner Exec ID)`, handles timeout and late
completion, and caps the result below the 1 MiB control envelope. The broad
`get_mob_list_detail` and `get_client_list_detail` calls remain unsuitable
because they expose administrative fields and require in-game account
privileges. Spire's zone feed returns packed full/delta rows with a sequence
and removal list; its service samples at roughly 200 ms and shares feeds among
viewers. Hailstone now has the same basic full/delta/removal shape, but still
needs live acceptance and connection-scoped authorization.

The v6 feed's internal zone request is `get_live_positions` with `zone`,
`version`, `instance`, `since`, and optional `play`, `play_boot`, and `combat`.
Each reply carries `status`, `seq`, `full`, packed `rows`, `removed`, and
optional `play_active`; the receiver rejects sequence gaps and frames over
4 MiB. The receive-side source also confirms this is a server-mediated,
same-zone WebSocket stream, with separate action/inspect/inventory requests.
Spire's permissions are per game connection; the beta does not spatially
filter each viewer's actor rows. These details correct earlier draft notes
that treated a one-shot response or per-viewer proximity filter as beta parity.

The dedicated request validates host, zone and instance and resolves
`entity_list` only inside the queued zone-thread callback. It handles peer
disconnect, zone end before callback execution, timeout, late completion and
inbox refusal without leaving a pending request or answering twice. Cursor
state is separate from the lifecycle report FIFO.

The control envelope is capped at 1 MiB, below the beta's 4 MiB frame. Hailstone
caps zone capture at 6,000 actors and 900 KiB and HS Control events at 1 MiB.
Its parser validates the 17/18-field actor row schema, finite positions,
numeric 0/1 combat column and bounded IDs. The default-off zone rule is checked
on the owning zone thread. Hailstone still uses role-wide operator permissions
instead of Spire's connection-scoped `SAGE_LIVE_POSITIONS` grant.

A first protocol foundation adds an optional JSON `data` member to
`hs::hosts::Reply`; old replies still omit it. The zone collector now keeps a
`SnapshotCursor` on the zone thread. Cursor requests get a full baseline on
first use, stale cursor or row-schema change; otherwise they get changed rows
and removed IDs. Requests without `since` preserve the legacy full-row payload
for REST and older Control versions. The new focused
`live_positions_delta_test` covers baseline, unchanged snapshots, changes,
removal, cursor mismatch, schema change and reset. Updated host builds compiled
`zone` and HS Control, and the cursor and player inspection tests passed. The
transport test source checks owner-thread execution, optional numeric combat
column, malformed input and `since` delivery; the full C++ test binary was not
rebuilt in this run.
`HsHostProtocolTest` passes 12/12, including payload round-trip and old-peer
omission. The fresh test binary also passes `ZoneHostTest` 12/12,
`ZoneHostClusterTest` 12/12, `HsControlAuthTest` 27/27 and
`HsControlRoutesTest` 2/2. The earlier host-suite crash was a failing new
assertion: the test stand-in did not mark its runner as a zone thread. The
stand-in now applies the same `zone_thread::Mark` lifecycle as production, and
the owner-thread assertion passes. The December 22 cursor test covers pure
baseline/delta state, not a running zone thread, host RPC or WebSocket consumer.
Connection-scoped authorization, authenticated feed acceptance, live actions,
inventory writes and other v6 editor workflows remain open. The Qwen endpoint
connection was refused even through the authorized elevated call; Claude's
review requests have timed out. No credentials were sent.

`HostZone.epoch` is parsed and serialized but `ClusterOps::ZoneOf()` does not
populate it; the real fencing epoch is owned by World zone routing. Do not
label the world connection epoch or a lifecycle report's `epoch` as a zone
epoch. Spire's read and write permissions are connection-scoped ACL resources
(`SAGE_LIVE_POSITIONS`, `SAGE_LIVE_GM_ACTIONS`), while Hailstone's API
permissions are role-wide bits. Simply adding role bits would not reproduce
connection scope; reusing `players.read` or `players.manage` without a narrower
authorization boundary could overexpose live player inventory and location.
The current branch has a default-off `EnableHailstoneLivePositions` zone rule,
a Control-only `zone.live_positions` request, and a new `GET live/positions`
route with separate `live.positions.read` and
`live.actions.manage` permission names. The read route is assigned to GMs,
admins and owners; write access uses `live.actions.manage`, which the role
table (`hs-control/auth/roles.cpp`) also grants to GMs, admins and owners. These are HS Control
operator role permissions and do not reproduce Spire's per-game-connection
grants. The REST route remains a one-shot snapshot. The WebSocket topic now
passes its cursor into the zone-owned incremental feed, with legacy full-row
fallback for older hosts. The route and WebSocket sources compile; earlier
focused suites passed `HsControlWsTest` 10/10,
`HsControlAuthTest` 27/27 and `HsControlRoutesTest` 2/2. Review found that a
same-count A-to-B subscriber handoff could miss the unchanged shared cache.
The cache now tracks connection IDs and forces a full baseline for every new
subscriber, including when an RPC is already in flight. Capacity notices are
sent once per over-capacity interval instead of on every 200 ms poll. Read-only
player inspection and audited live actions are implemented. A first CAS-guarded
whole-item move/swap is now wired through HS Control, World and the owning zone;
the wider beta inventory editor and live persistence/failure acceptance remain
open.

### Live player inspection implementation gate

The v6 `live-inspect` contract identifies an actor by zone/version/instance
plus the live entity ID, kind, token and name; a player inspect returns live
coin and item data as well as the editable flag. Hailstone's closest existing
safe path is the World-owned Players roster selection: `Current()` binds a
selection to character, zone, instance, owning zone server and Hailstone play
session; `PlayerAction()` rechecks that binding before sending a command, and
`WorldServer::HandleCluster()` checks it again on the owning zone thread.
Extend this path with a distinct read request and response, not the mutation
route. World must validate the opaque selection immediately before routing and
match the response serial to the selected zone server. The zone must resolve
the character again and recheck the captured play session before reading
inventory. Return only the explicit live-inspection projection, cap serialized
bytes below the 1 MiB HsCluster envelope, and mark it non-editable for a
read-only operator. Do not forward game account IDs or client-supplied
inventory fields as authority. Acceptance needs stale-zone/session and wrong
zone-server denial, missing/disconnected character, response timeout, bounded
large-inventory behavior, and reader versus manager editable status. This
A first read-only Hailstone inspection slice is implemented across HS Control, World and the owning zone. `players.inspect` is a distinct permission: GMs receive inspection without player mutation, while administrators and owners have both. The roster issues short-lived opaque selections to authorized inspectors. The new POST route writes an audit intent before requesting data. World revalidates the selector and exact current target, checks a separate zone capability, and correlates the response by world epoch, serial and zone server. The zone snapshots carried coin, equipment, carried slots, cursor items and open-bag contents on its owning thread. Its allowlisted payload is capped at 256 items and 64 KiB and marks truncation. It excludes bank, shared-bank, trade, account, network, session and custom data. The Players page displays the snapshot and does not offer writes. Hailstone's role-wide operator permissions still do not reproduce the beta's connection-scoped game permissions. The affected `world`, `zone` and `hs-control` targets compile and link. The dedicated `player_inspect_api_test` passes, including an authorized valid request reaching the audit gate; its disposable DB endpoint is deliberately unavailable, so it does not test audit success or live dispatch. The GUI passes `svelte-check` with no diagnostics and all 562 Vitest tests; Vite reports the existing large-chunk advisory. `git diff --check` passes.

The follow-up position-feed hardening now validates packed host rows before REST
or WebSocket use. It rejects malformed row shapes, zero or out-of-range actor
IDs, duplicate IDs, invalid field types, non-finite position values, invalid
actor kinds and malformed combat flags, and snapshots above the zone's
6,000-actor bound. This closes an unchecked `uint64` to `uint32` conversion in
the WebSocket callback.
The inspection response reports `editable: false` until an inventory write
route exists. Later disposable runtime acceptance logged a synthetic Hailstone
player in, entered a zone, and returned a seven-item live inspection with
`editable: false` through the authenticated audited route. The updated HS Control
build and focused
`player_inspect_api_test` pass, including new actor-ID boundary and malformed
row and field-type cases, plus REST host-allowlist denial and admission.
Repeated feed failures are deduplicated by status;
a transition between failure statuses is still published. On December 22 the updated HS Control binary also rebuilt and
restarted successfully in the disposable cluster: all six supervised processes
were ready, both zone hosts were ready, health was `ok: true`, and the dashboard
returned HTTP 200. The WebSocket now drops cached rows and emits one `stale`,
`disabled` or `too_large` status when polling fails, then requires a full
baseline after recovery. The disposable runtime returned a 161-row REST
snapshot and a WebSocket baseline, and dynamic Play renewal produced active
lease events. Zone-native sequence/delta production and the configured host
boundary passed their focused offline suites and authenticated runtime checks.
Per-game-connection authorization remains open.

The live player action selection path now uses a CSPRNG token bound to the
control caller key and character, expires 30 seconds after creation, and is
consumed once after rechecking account, character, zone, instance, zone server
and play session. Roster polling does not extend the expiry. World leader and
handover state are checked before dispatch; JSON fields are type/range checked,
free-text roster values are sanitized, and the owning zone repeats target and
message validation. Each cluster action carries the leader world epoch and an
absolute system-clock deadline. The zone rejects expired or wrong-epoch actions
and deduplicates valid `(epoch, serial)` pairs; the deadline is four seconds
with one second of tolerance when the zone clock is behind the world clock.
The world action map is bounded, keyed by `(epoch, serial)` and uses
collision-safe request IDs. Its timeout includes the same clock-skew allowance,
so a valid zone response can reach the dashboard before the request is retired. Result messages carry the same epoch, so stale
results cannot resolve a new world’s request. Clocks must be synchronized and
the zone advertises epoch/deadline support in its current-epoch resync and the
world refuses actions for a zone that has not advertised it. The selector and epoch-binding slice was compiled in the World, zone and test targets. The `ServerManagementTest` focused suite passed 23/23, including deadline-boundary and epoch-scoped replay cases; database integration suites were skipped because no disposable schema was configured. A later HS Control rebuild compiled the pre-dispatch audit change, and `world_lock_api_test` passed. The API now writes a sanitized player action intent audit row before dispatch and refuses to send the action if that write fails. The intent omits selector tokens and message text; a second audit row records the world response. Audit persistence failure and end-to-end dispatch ordering remain unverified. Qwen calls were blocked by sandbox network policy, and the Claude review command hung without responding; no provider received credentials. Full disposable-cluster acceptance, clock skew and mixed-version behavior remain unverified.

At this earlier implementation checkpoint, the inspection route and bounded snapshot had not yet been tested with an authenticated player; later authenticated seven-item inspection evidence is recorded above and supersedes that statement. Audit failure refusal, wrong-server responses, expired selections, disconnects and old or unresynced zone capability refusals still need runtime acceptance. The first writable `move_item` slice supports whole-item move/swap for distinct equipment or top-level carried slots. Beta v6 allows `expected_to_item_id: 0` for an empty destination; `PlayerInventoryMoveMatches` and focused tests accept that case and reject changed source or destination IDs. The zone applies the action through the EQEmu strict inventory/achievement transaction path. An audited `remove_item` slice now uses a second zone-side item-ID compare and the strict transaction/achievement path for those same equipment and top-level carried slots. Empty bags can be removed normally; nonempty bags require the explicit beta-compatible `force_empty` confirmation because durable deletion removes the parent plus the full child-slot range. The refusal guard scans that complete range, including malformed rows beyond the item's declared `BagSlots`. A further `set_coin` operation edits carried platinum/gold/silver/copper with beta's 2-billion-per-denomination bound, persists through a strict transaction and restores or disconnects on failed/uncertain outcomes. All inventory writes, including move, remove and coin, use the default-off `Zone:EnableHailstoneLiveActions` rule. Audit carries an explicit `outcome_unknown` status rather than inferring uncertainty from message text. At this ledger point, full item set/update, cursor and bag-slot operations remained excluded; the subsequent item-edit implementation is recorded below. Focused slot/CAS/coin-bound tests, route permission coverage and dashboard payload coverage were added. The container build completed all 241 steps and a final six-step incremental build; the dashboard passed 574 tests in 88 files with zero Svelte diagnostics. An earlier host build completed all 240 steps; its final incremental build passed, `hs_control_routes_test` passed 2/2, and `git diff --check` was clean. The disposable server was restarted; MariaDB remained healthy, `/api/v1/health` returned `ok: true`, and the dashboard returned HTTP 200. Its build ID remains the generic `dd4b0765bfc6-dirty`, so the response does not prove an exact source revision. Authenticated client persistence, bag-content, coin and forced-failure acceptance remain pending. Qwen4's configured local endpoint is reachable; the installed review wrapper used a stale port/model. Direct review of the slot-bound change identified a truncated-destination concern and cross-layer evidence gaps. Full-source inspection verified the zone-side CAS and slot helper bounds; the move UI now refuses unknown truncated destinations, removal has a matching explicit zone range guard, and compile-time assertions plus boundary tests cover every excluded slot family. A Qwen4 full-evidence follow-up timed out. Claude's earlier removal review returned no findings; later item-edit review attempts returned no text and are not counted as reviews. Exercise capability refusal for old, unresynced and disconnected zones.

Qwen4 reviewed the item-edit design and confirmed the shared slot policy matches the beta editor scope: equipment/carried, cursor-front and general bag children are allowed; cursor-bag children and bank/shared/trade/world slots are excluded. Source inspection confirmed `PutItem` deep-clones, `SaveCursor` rewrites the full cursor queue, and `SaveInventory` recursively saves bag contents. The new `POST players/inventory/item` route is permission-gated by `live.actions.manage` and carries set/update fields through World to Zone. Zone rechecks item-ID CAS and cursor queue size, validates equipment and bag compatibility, preserves omitted fields by cloning update targets, handles explicit augment replacement, saves inside a strict transaction, and synchronizes the client after commit. HS Control now exposes update and set/replace controls, blocks cursor edits while the queue is locked, and refuses to infer an empty destination from a truncated snapshot. The host C++ targets `hs_control_routes_test`, `live_command_limits_test`, `world`, and `zone` built; both focused C++ suites passed. The dashboard passed all 580 tests in 89 files, `svelte-check` reported zero errors and warnings, and the Vite production build completed with the existing large-chunk advisory. No authenticated player edit, relog persistence, mixed-version or forced transaction-failure acceptance has been run yet. Qwen4's larger handler review timed out; Claude's focused handler review also timed out without returning findings. Credentials were excluded from reviewer prompts and output. A follow-up aligns removal with beta slot scope: the shared, HS Control and World validators now permit general bag children and the unlocked cursor-front slot while excluding cursor-bag contents and bank/shared/trade/world slots. The dashboard exposes removal for visible eligible bag children and cursor-front items, with truncated bags requiring explicit destructive confirmation. `live_command_limits_test` covers these slot boundaries; runtime persistence and client resync remain unverified. On December 22, the latest dashboard validation passed 581 tests in 89 files, Svelte diagnostics reported zero errors and warnings, and the production build succeeded with the existing large-chunk advisory. A focused source check confirmed `Client::UpdateAchievementForOwnItem` ignores the item ID and defers full inventory reconciliation, so its zero argument on item updates is intentional. No authenticated item mutation has yet been sent. The Qwen4 endpoint was reachable, but two focused review calls returned no findings; a Claude review call also did not return. These are not counted as independent review results. A further v6 slot audit found that its public general-bag child IDs are dense 251–350, while EQEmu native storage uses a 200-wide stride from 4010. The API now keeps v6 IDs and Zone translates each parent/child pair to the native slot before lookup, save, delete, packet sync and rollback; boundary tests cover the first child, last child, next parent, middle parent and final child. Zone now also checks the client possessions mask, omits disabled slots from inspection, and refuses bag children past the bag's declared capacity. The bag-removal confirmation lookup uses the translated native slot. Authenticated set/update, bag-child removal, relog persistence and client resync remain unverified.

The beta slot map and RoF2 constants show 23 equipment slots (0–22) and 10
general slots (23–32), with cursor at 33. The initial Hailstone live move and
remove controls stopped at 29, omitting three carried slots. Current shared
validation and dashboard controls now include slots 30–32; cursor remains
excluded from moves. Focused coverage checks slot 32 and rejects slot 33. The
slot constants are tied to the RoF2 enum with compile-time assertions, and bank
and cursor exclusion have separate boundary checks. A move from a truncated
snapshot is blocked when the destination slot is not present in the snapshot,
avoiding a guessed empty-slot CAS; helper tests cover occupied, confirmed-empty
and unknown destinations. The host C++ build and link completed all 609 steps;
`live_command_limits_test` and `hs_control_routes_test` passed. The dashboard
passed Svelte checks with zero diagnostics and all 577 tests. Qwen4's first
review found the truncated-destination concern and observed that Spire permits
some cursor item edits while separately blocking cursor moves. The move safety
issue is fixed. Qwen4's full-evidence follow-up timed out; its listed source
concerns were checked locally, and concrete findings were addressed with
explicit dispatch bounds, cursor/bank/shared-bank/trade/world assertions,
truncated-destination tests, and a busy-preserving refresh path. Nested bag and cursor moves remain incomplete; item set/update and removal of general bag children and an unlocked non-bag cursor-front item are now implemented but lack authenticated client acceptance. Item editing preserves the beta cursor distinction. On December 22 the configured `agent-review qwen` wrapper was retried for set/update validation and transaction design, but its request failed with `Operation not permitted`; separate direct reviews timed out. Claude reviews returned no findings and are not counted as verification. No provider received credentials.

**Disposable cluster crash triage (December 22):** HS Node status later reported one
restart of `zonehost-2`, now ready. The local record at
`logs/crash/zonehost-2-82.rec` identifies SIGSEGV (signal 11) in the host thread,
with no zone attribution. `logs/crashes/crash_zone_82.log` says GDB could not
attach; supervisor status has no core path. The previous process log shows
startup, World and HS Control connections, but no zone start before the crash.
The cause is unknown and no source change is attributed to this event. Preserve
the record and inspect future reproductions with core capture or a permitted
debugger. The current isolated cluster uses an older ambiguous dirty build ID;
this event does not validate the current source.

The current source was rebuilt in the disposable container after restoring
the repository-pinned Node.js 26.15.0/npm 11.21.3 at the builder's cached path.
`hst-build` completed all 28 Ninja steps. The dashboard passed `svelte-check`
with zero diagnostics and all 573 tests across 88 files; Vite emitted the
existing large-chunk advisory. The runtime binary symlink points to
`/src/build/bin`. Restarting only the isolated server container returned all
six services to running/ready, both zone hosts ready, health `ok: true`, and
dashboard HTTP 200. The health build label remains `dd4b0765bfc6-dirty` and
does not uniquely identify the source. No authenticated player inventory
operation was sent; acceptance still needs a fresh build identifier and test
operator/client session.

Qwen4 reviewed complete source sections after its first diff-based answer had
mistakenly reported missing code from truncated excerpts. It then found no
actionable bag-preservation, force-empty, CAS, transaction, or mixed-version
defect. Its note about audit classification matching an exact English string
was valid: uncertain zone transactions now carry an explicit `outcome_unknown`
boolean through World, map to `protocol::Status::Failed`, and are audited as
failed without string matching. The follow-up host build for this protocol
change completed: the host build linked World, zone, HS Control and both
focused C++ test binaries; both operation-limit and route-permission suites
passed. The disposable container then rebuilt all 14 incremental steps,
including the 573-test web suite, and restarted successfully. After an early
readiness poll raced startup, the next poll showed all six services ready, both
zone hosts ready, and zero restarts; MariaDB was healthy, health returned
`ok: true`, and the dashboard returned HTTP 200. The runtime build label is
still ambiguous. Claude's review process exited without returning findings.
No authenticated inventory mutation was attempted.
Test clock skew, frozen delivery, serial replay across ownership changes and
the mixed-version fallback. The response must be an allowlisted copy
made on the zone thread, capped with an explicit truncation result; do not
return account, LSID, address, session or arbitrary custom data. Required
regression coverage includes caller/key isolation, each target field mismatch,
relog/zoning/admin changes, malformed input, old World/zone combinations,
handover and frozen queues, shutdown, audit failure, rate and in-flight caps,
and full-inventory bound behavior.

The current worktree's changed sources were copied to the dedicated
disposable build checkout and the World, zone and HS Control targets compiled
and linked. On restart, HS Control crashed while `ws::Hub::Publish` iterated
its connection map during a zone-host event. GDB located the fault in the
host-event-to-`PublishEvent` path. The source thread was not proven to be
outside the event loop, so marshalling through the thread-safe `LoopQueue` is
a defensive ownership boundary; the original race still needs a live
concurrent-socket reproduction. The live-position RPC completion also posts
its cache and Hub work to that loop and uses an atomic teardown flag.
`LoopQueue` keeps its mutex through `uv_async_send`, preventing close from
racing a post. Link destructors now unregister their `ControlListener`
identity callbacks, and queued Hub publications are disabled before Hub
destruction. After the latest rebuild and restart, HS Control has zero
restarts and no exit record; all six processes are ready, both zone hosts said
hello, health returned `ok: true`, and the dashboard returned HTTP 200. A
request without credentials to `live/positions` returned 401. No authenticated
feed request was made because the disposable container has no HS Control CLI
session, and no synthetic zone was running. Add authenticated snapshot,
multi-subscriber baseline, delta/removal and denied-role acceptance after a
test operator session and test zone are available. Claude recommended the
live-position loop post, identified a same-count subscriber handoff bug and a
listener teardown risk; these fixes are in place. The worker-thread regression
checks deferred delivery, and ID-set tests cover A-to-B handoff.
`HsControlWsTest` passes 10/10; auth and routes pass 27/27 and 2/2; host
protocol and zone-host suites pass 12/12 each. The credentialed Qwen endpoint
check was blocked by sandbox networking; no reviewer received the credential.
`git diff --check` is clean.

### Per-zone ruleset acceptance gate

The rules page and save route use `rules.list` from World
([`world_control_link.cpp`](../../world/world_control_link.cpp)); they report the
World process `RuleManager`. Zone threads load the global `RuleSet` variable or
their zone-specific `zone.ruleset` during boot
([`zone/main.cpp`](../../zone/main.cpp), [`zone.cpp`](../../zone/zone.cpp)) and
hold separate rule managers. A World reload is broadcast to zones. The new
optional report returns each reporting zone's selected ruleset ID, but no
applied rule generation or effective values. Older zones omit the field.
Therefore current dashboard status is not evidence of per-rule application.
An authenticated live API check and isolated zone boot now verify distinct
active IDs and one effective zone-local timer value in each zone. Closing this
gate still needs to verify values after HS Control save, reload and host
reconnect. Until then keep ServerRules partial; do not claim a save or reload
was applied to all live zones.

An independent Claude design review recommended a read-only zone report and
preserving `rules.list`, which the rule-save path uses for conflict checks. A
local implementation now extends the existing `resume.metrics` report with an
optional active ruleset ID and adds a `rules.read` API projection and a separate
table on the Rules page. Older zone builds omit the field and appear as
unreported; the report refreshes when the ID changes and on its existing
heartbeat. This avoids a new cluster op or hello capability. The ID is not a
digest and the UI does not claim that effective values match.
`RuleManager::LoadRules(..., reload=true)` now calls `ResetRules(true)` before
loading current default and selected rows. This restores compiled defaults for
values removed from both rows while preserving the two World expansion
settings. A focused test checks reset and preservation, but a database-backed
reload that removes a stored value remains unverified. Parser compatibility
tests cover old and new report shapes. On December 21 the current workspace
sources were copied into the disposable container mount and the full
`hst-build` completed. An authenticated live `GET rule-zones` returned
`qeynos`/30 and `qeynos2`/31; startup logs confirmed 11,000 ms and 17,000 ms
campsite buff timers. Both zones were stopped, mappings restored to 1, and the
exact fixture rulesets and values deleted. Temporary tokens were revoked and
verified inactive. No client or Spire process was used. Claude's prior design
review was source-only; its current follow-up failed on API/DNS connectivity.
Qwen review could not run because the credential file is malformed and the
wrapper's LAN request was blocked by the sandbox.

`Zone::Bootup` now loads the process `RuleSet`, applies database options and
takes ownership before `Zone::Init` overlays `zone.ruleset`. `RuleManager`
preserves the process `Hailstorm:UnitMode` on zone threads when a different
ruleset is loaded, and the zone boot checks that it did not change before
startup completes. Rules reload now reloads the process set and then the
zone-specific overlay before applying connection options. A synthetic boot
used global UnitMode 0 and a zone override requesting 2; the override was
ignored while its independent 11-second campsite timer applied. This proves
the boot guard in the disposable source build. A live reload through HS
Control, host reconnect, ownership moves and mixed-version behavior remain
open. `ServerRules` stays Partial.

The rules reload reports failure when a zone ruleset cannot be resolved or
cannot be read; an empty valid zone ruleset continues to inherit process rules.
`RuleManager::LoadRules` now fetches process, default and zone overlay rows
before changing live rules, so a database read failure preserves the prior
in-memory state. Boot now refuses to continue when its configured zone overlay
cannot load. The staged path rebuilt `zone` and `hs-control` in the disposable
source container. A synthetic Qeynos boot selected fixture ruleset 33 and its
12-second timer. HS Control accepted a Rules reload and World logged generation
1 dispatch, but the zone log contained no matching reload receipt or completion;
per-zone delivery is therefore unverified. The short-lived token was revoked,
Qeynos was stopped, and the ruleset, overrides and synthetic console account
were removed. Database failure injection and live reload propagation remain
unverified. The prior synthetic UnitMode
fixture was stopped and removed; Qeynos is mapped back to ruleset 1. A later
Qwen review attempt reached the configured route but was refused by the LAN
service, and Claude remained unavailable through the API/DNS path.

## Workflow inventory

Partial means an operator can perform some related work in HS Control.
Gap means no corresponding dashboard workflow was found. Review means the
purpose or applicability needs a separate decision. Excluded means the
operator explicitly removed the whole component from the retirement criteria.
On December 20 the operator excluded Spire publishing, hosted download
analytics and demos. Operator documentation and server crash triage remain
required, including on views previously grouped with analytics.
Twenty-seven rows were historically marked Verified after v5.11.0 comparison,
but those results predate later source and dashboard changes and are not current
acceptance evidence. The current v6.0.0 source inventory has 96 router entries,
92 unique components, 87 Partial and 5 Excluded, with zero Verified. The
verifier confirms the current beta router fingerprint and component coverage;
`--require-verified` correctly fails. Neither those counts nor historical
v5.11.0 results establish current parity. Revalidate each workflow against
v6.0.0 and current HS Control, and attach current evidence before marking it
Verified. The first column uses component names from the [v6 beta router](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/router.ts).
Repeated routes for a component share a row.

| Spire views | Finding | What needs verification or implementation |
| --- | --- | --- |
| `Dashboard, ZoneServers` | Partial | Source comparison against the [v6 Dashboard](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/views/admin/Dashboard.vue) and [ZoneServers](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/views/admin/ZoneServers.vue) confirms that HS Control's live [zone dashboard](management.md#live-zone-dashboard) shows host OS/architecture/kernel/CPU count/uptime, sanitized Linux distribution ID/version and a process count in the node PID namespace, per-zone process CPU/RSS/uptime, host CPU and per-core CPU, memory percentage, disk read/write rates, and network receive/send rates. The GET `processes` endpoint enforces `cluster.read`; the GET `players` endpoint enforces `players.read`. Spire separately shows world public and LAN addresses, hostname, virtualization role/system, total process count, per-zone server IP and a one-second per-core CPU refresh. HS intentionally omits raw addresses and hostnames; its process count is explicitly limited to the node's visible PID namespace. Source review found optional telemetry reads were reset on every world report, and roster reads could be superseded while clearing the displayed roster. Process telemetry is now independent of world reports. Roster refresh is independent of world reports, runs every 10 seconds, retains the old rows while loading, then replaces them from page zero so departed players are removed. `NodeSummaryTest` passed with safe metadata and malformed-field cases; Svelte check passed with zero errors/warnings, `zoneDashboard.test.ts` passed 14/14, and Vite build succeeded. The documented loopback Chromium comparator now passes against the v6 source and packaged dashboard using synthetic data: four zone filters and searches, two roster pages, shared-host display, host utilization and logical-CPU details, stale and replacement metrics across world reports, lock cancellation/conflict/lost-reply/disconnect and unlock paths, and status-only access. A Dec 25 live disposable-cluster check confirmed that GM tokens can read both process and player routes, read-only tokens receive 403 from both, and read-only status access remains 200; all temporary tokens were revoked. Exact refresh cadence and parity with Spire's separate grants remain unverified live. HS host samples refresh every 10 seconds and Spire CPU every second. Maintenance and restart acceptance remain open; this row is not verified. |
| `RestartSchedules` | Partial | [Scheduled restarts](management.md#scheduled-restarts) support one-time and recurring zone host and single-node game server restarts with warnings, cancellation, durable history and recovery. [Snapshot review](management.md#spire-restart-snapshot) copies beta timing into paused drafts. Isolated weekly recurrence and missed-deadline downtime acceptance now pass. One-time schedules now accept a local wall time and IANA zone, reject daylight-saving gaps and choose the first repeated-time occurrence for new schedules; imported snapshots preserve their exact instant and zone. Focused restart helper and snapshot tests pass 12/12. The synthetic Chromium acceptance passed the local-time editor, DST-gap refusal, save/edit round trip and local snapshot copy. Controller reply classification distinguishes requests never sent from sent requests whose replies were lost, `UnknownOp`, refusal, non-running and confirmed-running replies. The loopback ServerTalk test refuses simulated older and newer protocols, confirms a compatible node receives the positive-control request, and waits for queued messages before asserting the incompatible peer received none. The focused `restart_api_test` now also checks unhealthy and mismatched host links, disconnected nodes, stopped or unready zone-host processes, and duplicate links falsely standing in for two hosts. A fresh full Chromium walk against the synthetic API mock passed 1,484 assertions, including scheduling, snapshot transfer, crash triage, configuration and permission views. The walk's stale expectations were corrected to check the current read-only filtering and inventory controls. Live one-time zonehost and `@installation` restarts passed in the disposable stack with zero players, all services recovered, and schedule/token cleanup; an older Hailstone binary remains untested. |
| `ServerUpdate` | Partial | HS Control covers signed release verification, staging, deployment, rollback and recovery. The v6.0.0 beta retains Linux self-compiled build controls for branch, source location, clean, cancel and parallel jobs ([beta source](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/views/admin/server-update/ServerUpdate.vue)). HS Control shows read-only branch or detached HEAD, commit SHA and dirty state for a fixed configured `control.source_dir`; it omits the checkout path and file names. Focused source-status tests cover clean, dirty, detached, empty and missing checkout cases, fsmonitor non-execution and route permissions. A single-worker source builder builds the clean configured HEAD, rechecks it before spawn, refuses existing output paths, runs `utils/release/hs-release` without signing credentials, validates the unsigned partial release manifest SHA and supports owner-bound cancellation. Host tests passed for the builder and status service. The disposable container compiled HS Control and built the dashboard; Svelte checks and all 562 web tests passed at that earlier revision. The installed dirty binary predates the current workspace. A Dec 25 read-only `GET source/status` acceptance temporarily pointed the disposable runtime at `/src`, matched branch, commit, detached and dirty fields against independent Git status, then restored the original configuration after two HS Control-only restarts. No build or deployment was run. Safe selection among already-present local branches is built in the source, with live acceptance open; parallel builds and clean-cache controls remain open. Windows is unsupported. The noninteractive signing key stays off the server. |
| `DatabaseBackup, Backups` | Partial | The [v6 database backup page](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/views/admin/tools/DatabaseBackup.vue) offers full or content/player/bot/state/system/login table selections, optional compression and an immediate dump download; its Backups page downloads quest and map archives. Hailstone's [backup service](management.md#backups) also provides scheduled full dumps, binary-log archives, LAN copies, retention and isolated restore tests. HS Control runs selected dumps and quest/map tar archives as supervised, cancellable jobs and transfers them in authenticated 1 MiB chunks. Archive paths are fixed under the server, quest `.git` content is excluded, and artifacts have private permissions and a one-hour expiry. The repaired disposable Player-category export passed end-to-end through the authenticated API: all 12,792 gzip bytes arrived in complete chunks and passed `gzip -t`. A later headless Chromium run against the live isolated API selected Player only in the real Status UI, streamed 12,793 compressed bytes through the actual authenticated chunk endpoint to a stubbed file writer, and validated gzip in memory; its temporary owner token was revoked and its export workspace removed. Content, state, system and login CLI categories also generated dumps individually. After applying the official bot-table bootstrap and migrations to version 9057 in the disposable DB, the compressed all-category authenticated export passed: 34,157,919 bytes arrived in complete chunks and passed `gzip -t`. The real disposable quest archive downloaded in five chunks and passed `tar -tzf`. The complete map archive download passed across 1,006 chunks (1,054,293,813 bytes); `gzip -t` and `tar -tzf` succeeded with 2,038 entries. Temporary tokens, downloaded files and server artifacts were removed. Synthetic tests cover quest/map archives, cancellation, owner checks and symlink rejection. `api.test.ts` passed 32/32, including `Retry-After` handling and malformed chunk checks. Linux build, route coverage and GUI checks pass. Native browser file-picker interaction and Windows support remain open. Spire v6 exposes dump and archive downloads but no restore UI; Hailstone restore-test workflows are separate operational coverage, not a beta restore-parity claim. |
| `Motd` | Partial | [Runtime comparison](#runtime-comparison) covered variable refresh, stale edits, rule precedence and a fresh client login. |
| `ServerRules` | Partial | [Runtime comparison](#runtime-comparison) covered active numeric edits and world reload. HS Control supports audited edits to existing visible int, real, bool and compiled string values in active and inactive rulesets with stale-value checks and explicit confirmation. World advertises compiled string names but never returns their free-form values over the control link; HS Control reads stored overrides only for authorized `rules.read` users. Runtime string values and per-zone effective string readback are unavailable. Zone threads use separate RuleManager instances; an interleaved unit test confirms distinct values stay isolated. Authenticated live reporting and separate zone ruleset boot values are verified. The UnitMode startup boundary now has a compiled guard and synthetic boot evidence. Full beta editor coverage, current browser/client acceptance of string rules, live save/reload and reconnect propagation, database failure injection, and mixed-version behavior remain open. |
| `ServerConfig, DiscordWebhooks` | Partial | [Configuration](management.md#startup-settings-and-webhooks) shows selected startup settings, webhook names, configuration state and numeric routing references without exposing URLs. Authenticated admin-only API and UI create/update/delete validate and audit safe metadata, check stale state, and refuse deletion while routes reference a hook. The isolated empty MariaDB fixture passed webhook create, rename, replacement, clear, stale state, reference refusal, soft-delete and audit-redaction cases. A loopback Chromium browser run passed synthetic create, rename, URL redaction and reference-aware delete interactions. Running-process log reload, quest dependencies and synthetic delivery acceptance remain open. |
| `DiscordCrashWebhook` | Partial | Spire v6.0.0 watches new `logs/crashes` files and sends cleaned full reports with server and filename metadata. HS has audited, permission-checked destination set/clear and status, plus a local helper with redacted `.rec` alerts by default and opt-in `--include-reports`. It accepts supervised UUID reports and legacy `crash_<zone-or-process>_<pid>.log` files, requires the POSIX completion marker, rejects unsafe entries, skips pre-activation reports, caps at 1 MiB and resumes numbered payloads within 1,800 UTF-8 bytes. `--watch` rereads the private destination, retries failures, and stops on SIGTERM/SIGINT. The Python helper and loopback TLS suite pass 27/27, including continuous delivery, receipt suppression and v6 cleanup parity; the C++ crash harness verifies actual supervised and legacy report creation, private mode and completion. A disposable zone-host SIGABRT/restart and authenticated destination management were also verified. HS Control now supervises one Linux poller child; an isolated graceful restart verified its startup, restricted environment, six managed services and HTTP 200 health. The destination file was absent in that container, so that startup check did not exercise delivery. A Dec 25 isolated acceptance then routed a synthetic Discord-shaped destination to a verified loopback TLS receiver inside the disposable container. The supervised poller sent one synthetic alert and nine bounded full-report chunks; each body received one 503 then one 204, receipts persisted, repeat polling sent no duplicates, and the destination, files, receipts, temporary owner token, CA and hostname mapping were cleaned. No real Discord request was made; delivery to a real external webhook remains unverified. |
| `QuestHotReload, ServerReload` | Partial | [Server reloads](management.md#server-reloads) dispatch supported types through world. Rules and Logs report per-zone handler completion when the peer supports the corresponding receipt version. Logs receipts do not prove a database load succeeded; old peers remain untracked instead of pending. Verify Lua publish, file watcher behavior, older World/zone combinations and overlapping operations. |
| `FileLogs, ZoneLogs, LogSettings` | Partial | [Log categories](management.md#log-categories) support console, file, GM say and Discord level plus webhook routing. The settings API validates active configured destinations, redacts URLs, rejects unsafe new routes and permits stale routes to be disabled and cleared. Saves request a Logs reload when the operator has `cluster.read`; otherwise the UI explains the required operator action. DB and browser fixtures cover route assignment, stale state, permission behavior and reload requests. An isolated HTTP smoke assigned a configured destination while Discord stayed disabled, confirmed redacted readback, refused deletion while referenced, dispatched Logs reload, cleared the route and deleted the test webhook. Servertalk v4-compatible zone hosts report handler completion for Logs; status marks this as `handler_returned` because loader DB reads are void. Gap catch-up now queues Logs through the shared handler, with a regression test for catch-up before the delayed live packet; the version matrix and catch-up suites passed 47/47. On Dec 25 the rebuilt disposable runtime accepted a Logs reload with one active synthetic `qeynos2` zone peer and returned generation 81 succeeded with that zone server ID reported succeeded. The zone log confirmed generation 81 was loaded. The synthetic zone was subsequently stopped through the confirmed token-bound route, verified inactive, and the cleanup token was revoked. Runtime health returned `ok: true` and dashboard HTTP 200. [Local log review](management.md#local-log-review) covers selected files. Remote file access, per-zone streams, older World/zone acceptance and live Discord delivery remain open. |
| `PlayerEventLogSettings, PlayerEventLogs` | Partial | [Player events](management.md#player-events) support collection, retention and filtered metadata. The [runtime checks](#runtime-comparison) cover collection, search and retention. Ten detail routes are configurable. Verify QueryServ, delivery, payload handling and throughput. |
| `PlayersOnline, PlayerOperations` | Partial | The [roster](management.md#live-zone-dashboard) includes class, race, guild and client version. Message, kick and login blocking exist. v6 Game Editor additionally offers live Go To, Follow, Summon and Give Item plus audited teleport, heal, kick, kill and permanent ban actions. HS Control has a zone-owned sequenced position feed, a one-shot REST view, read-only player inspection, audited heal, bounded same-zone teleport, guarded kill, live ban, CAS move/swap, confirmed CAS removal, audited carried-coin edits, and CAS item set/update for equipment, carried slots, general bag children and an unlocked non-bag cursor-front item. Inventory writes use the default-off zone live-action rule and strict currency/item save paths. Teleport, kill and ban use caller-bound short-lived selectors and recheck the live session in World and zone. Teleport is collision-floor checked, default-off and cannot change zone or instance; kill follows normal death consequences; ban persists account status and reason, protects HS Control accounts, propagates the flag and disconnects the session. A disposable ban was applied while the synthetic character was online; a fresh client login was refused with “This account is banned.” HS Control unban restored account status 0, and a fresh login/camp succeeded. The default-off live-action rule was restored to false and the temporary token revoked. Authenticated audit verification returned ok with 180 rows, including `player.ban.request` / `requested` and `player.ban` / `ok`. The World log did not emit its banned-status marker, so server-side refusal corroboration remains open. Live positions require the exact `control.live_position_hosts` allowlist plus `live.positions.read`; permitted operators share that host set, so beta per-game-connection grants are not reproduced. Authenticated feed and read-only inspection acceptance passed in the disposable cluster. Authenticated client persistence and acceptance for item set/update and bag-child/cursor-front removal, nested bag and cursor moves, forced-failure recovery for move/remove/coin, summon, character relocation and transfers, retirement and restoration, currency repair, guild membership and the retirement rehearsal remain open. |
| `PlayerSupport` | Partial | [Petition triage](management.md#petition-triage) adds assignment, aging, notes, categories, escalation and claim history. [Player storage](management.md#player-storage) repairs answer a petition by in-game mail, close one that is not checked out, move an offline character to a zone and restore a soft-deleted one; these passed on a disposable server with a headless client on 2026-12-25. Verify in-game checkouts, the dashboard panels in a browser and a real client. Spire history migration remains excluded from this pass. |
| `InventoryKeyringEditor, MailParcelsEditor` | Partial | [Player storage](management.md#player-storage) shows saved slots, snapshots, keys, mail metadata and parcel contents, adds and removes keyring entries and offline inventory items, and sends item or money parcels and mail. Keys, items and parcel and mail rows passed on a disposable server on 2026-12-25; collecting a parcel and reading the mail in a game client are unverified. Editing an item in place while offline, augments and bank slots remain open. |
| `ChatAdministration` | Partial | [Direct API and browser comparisons](#direct-chat-api-comparison) passed. [Chat administration](management.md#chat-administration) includes audited channel, ownership, reservation and saylink changes. The [UCS test](#runtime-comparison) confirmed joins, ownership, status and reservations after restart. Filters, clickable totals, keyboard navigation, active character lookup, conflict checks, draft review and per-record HS Control history are implemented. Managers with `accounts.read` can also find owners by account name or ID. Others retain character-only lookup. Operators can copy a channel, reservation or saylink into a new draft. [Spire chat history](management.md#spire-chat-history) reads a separate single-connection archive. Protected deletion requires separate consent for system ownership. Operators can set, replace, preserve and clear channel passwords. The [client and beta checks](#isolated-game-and-beta-comparison) passed. The beta can compare a stale draft with current values and preserve it for review. HS Control also offers this comparison after a save conflict that returns current values, with **Use current** and **Keep draft** choices. The reason limit is 240 UTF-8 bytes. Links restore the directory and selected record. The pager shows filtered totals. Operators can refresh the current directory or reload the selected record by ID. Channel and reservation drafts check names automatically and block known conflicts. Saving repeats the checks under lock. |
| `AchievementEditor, CharacterAchievementEditor` | Partial | [Achievement inspection](management.md#achievements) covers seven definition tables and five character views. Definitions are edited through change sets, and [achievement repairs](management.md#achievements) grant credit and settle unconfirmed rewards for offline characters. |
| `Items, ItemEditor, Spells, SpellEditor, AaEditor` | Partial | [Row forms](management.md#the-guis-content-pages) for items, spells and AAs have named sections, value lists, flag checkboxes, an item preview, a spell effect slot summary and an AA rank chain. Search, effect descriptions in words and a full comparison with the beta editors remain open. |
| `NpcSearch` | Partial | [NPC search comparison](#npc-search-comparison) covered the full projected dataset, query results, sorting, copy, edit and delete. [Operator guide](management.md#npc-search) |
| `NpcSpellsEditor, NpcSpellListEditor` | Partial | [NPC spell comparison](#npc-spell-comparison) covered list and entry browsing, editing, inheritance, live publication and revert. [Operator guide](management.md#npc-spell-lists) |
| `NPCs` | Partial | [Zone NPC comparison](#zone-npc-comparison) covered exact version selection, bulk edits, review and revert. [Operator guide](management.md#zone-npcs-and-bulk-edits) |
| `NpcEditor` | Partial | [NPC editor comparison](#npc-editor-comparison) covered combat, range, abilities, loot, appearance, respawn and all six assignments. See the [operator guide](management.md#npc-editor). |
| `SpawnEditor` | Partial | [Spawn comparison](#spawn-comparison) covered groups, entries, points, status, publication and reversion. [Operator guide](management.md#spawn-editor) |
| `Merchants, MerchantEdit` | Partial | [Merchant comparison](#merchant-comparison) covered full inventories, linked searches, prices, restrictions, swaps, purchase, deletion and reverts. See [merchant lists](management.md#merchant-lists). |
| `Loot` | Partial | [Loot comparison](#loot-comparison) covered linked search, cloning, probability, cash, item delivery and rollback. See the [loot editor](management.md#loot-editor). |
| `FactionEditor` | Partial | [Faction comparison](#faction-comparison) covered both directories, references, modifiers, NPC assignments and live reloads. See [faction editor](management.md#faction-editor). |
| `TaskEditor` | Partial | [Task comparison](#task-comparison) covered the directory, objective and reward edits, active progress, completion, history protection and rollback. |
| `NpcEmotesEditor` | Partial | [NPC emote comparison](#npc-emote-comparison) covers all lines and groups, draft review, publication, live delivery, revert and restart. [Operator guide](management.md#npc-emotes) |
| `BotSpellsEditor, BotSpellListEditor` | Partial | [Bot spell comparison](#bot-spell-comparison) covered class counts, spell entries, inheritance, active casting, command summaries and rollback. |
| `EvolvingItemsEditor` | Partial | [Evolution comparison](#evolution-comparison) covered chains, startup, XP progression, kill filters, stage replacement and rollback. |
| `TradeskillList, Tradeskills, TradeskillRecipeEdit` | Partial | [Recipe comparison](#recipe-comparison) covered skill counts, searches, whole recipe cloning, validation, success and failure, history and rollback. |
| `MercenaryEditor` | Partial | [Mercenary checks](#mercenary-checks) covered all 12 beta API routes, the matching [offline operations](management.md#mercenaries), audit history and isolated game logins. |
| `AlternateCurrencyEditor` | Partial | [Currency lookup](management.md#currency-lookup) covers definitions, items, NPC/task links, holder search and replacement previews. See the [comparison](#alternate-currency-comparison). Queued adjustments include history and retries. Immediate edits, definition changes, migration and historical Spire audit access remain open. |
| `AuraEditor` | Partial | [Aura comparison](#aura-comparison) covered casting, visibility, expiry, rollback, group membership and range with two clients. |
| `TitleEditor, ContentFlagEditor` | Partial | [Titles and flags](management.md#titles-and-flags) 784 single and 793 split database suite checks passed. Online Lua probe observed no title/flag, then both after grant/enable/reload, then neither after revoke/disable/reload. Read-only grant returned 403 and last assigned title deletion returned 409. |
| `DataBucketEditor, QGlobalEditor` | Partial | [Quest state](management.md#quest-state) filters metadata by key, scope and expiry across both bucket tables and quest globals. Clickable totals match the beta filter controls. [Summary checks](#quest-state-summary-checks) cover both database layouts. Audited [value inspection](#quest-value-inspection) passed fixture tests. A [manual bucket reload](#bucket-cache-reload) passed browser checks. [Runtime creation, editing and deletion](#runtime-bucket-value-edits) cover global and NPC-only buckets. Other writes, live comparison and automatic cache synchronization remain open. |
| `Zones, Zone` | Partial | [Zone map](management.md#zone-map) now exposes the beta's zone type, minimum level, can-bind, can-combat, cast-outdoors and hotzone list filters, and displays levitation alongside the other zone capability flags. Frontend check (zero diagnostics), focused map tests (8 passed), production build, and `definitions_db_test` compilation passed. The full disposable `definitions_db_test --disposable-fixture` suite then passed all 1,790 checks, including zone list filters, version projections, location mapping and path pagination. The temporary DB container was separate from the running game cluster and removed after the run. Existing map inspection and shared-path behavior remain. HS Control has confirmed base-zone start through World placement, zone status, per-boot-token keep/stop/restart controls, and live position/Play leases. The dynamic qcat lease-expiry path and Play renewal were exercised in the disposable cluster; restart source and route build, route permissions, exact Play-topic retirement and operation-limit tests pass. End-to-end stop→start→new-token→client-session recovery remains unverified. Zone rows can be edited and [copied to a new version](management.md#zone-rows-and-versions), and [NPC paths](management.md#npc-paths) authored through change sets. Doors, traps and zone lines stay read-only, and a zone copy does not include them. |
| `Sage` | Partial | The map projects stored coordinates and links to spawn editing. HS Control shows bounded live NPC and NPC-corpse details from its zone snapshot, including type, spawn point, level, race, appearance, size, engagement state, loot and distinct NPC/player corpse labels. Audited heal, kill and depop actions for selected ordinary NPCs have permission-gated routes, default-off zone rules, zone-thread identity checks and focused API/host tests. Heal and kill passed disposable-cluster action checks; depop returned HTTP 200 in the disposable cluster, the selected actor incarnation disappeared from the feed, and request/outcome audit rows were verified. A client-generated NPC corpse also passed HS Control loot add/remove acceptance with revision and audit verification ([evidence](#2026-12-23-client-generated-npc-corpse-loot-acceptance)). The selected depop actor did not reappear during the 45-second observation window, so runtime respawn remains unverified. The supported actions remain a narrow implementation slice: NPC movement has collision-ground snapping, a default-off rule, an allowlisted host, exact live-incarnation checks, refusal while engaged or running, unchanged heading, no persistent guard-spot update, and request/outcome audit. Play terrain now supports a bounded owning-zone raycast and click-to-move callback after confirmation; native/frontend source checks pass, but browser and isolated live acceptance are pending. Pet heal passed the isolated accepted-action and audit path, though the pet was already at 80/80 before and after, so a health increase was not demonstrated. Other pet actions and current-beta browser comparison remain outstanding. HS also has audited live player actions and inventory operations documented above. v6 adds a Norrath map, local 2D/3D live Play Mode, richer player/NPC inspection, live player inventory and actual NPC/corpse loot edits, audited GM actions, encounter editing and broader undo. HS still lacks local game-model asset rendering, richer beta-style NPC detail, other NPC actions, encounter editing and beta-style undo. See the [v6.0.0 delta](#v600-beta-delta-and-acceptance-gates). |
| `StringsDatabase` | Partial | [String comparison](#string-comparison) covered typed rows, legacy export, publication and connected client rollback. |
| `ClientAssets, ClientFiles` | Partial | [Client files](management.md#client-files) supports four legacy downloads and single-row spell and string import review. Bulk import, distribution, version checks and installed client compatibility remain open. |
| `ItemIconViewer` | Partial | [Icon comparison](#icon-comparison) covered authorized client sheets and every slot and type mapping. |
| `RaceViewer, ItemViewer` | Partial | [Asset comparison](#asset-comparison) covered model sheets, appearances, zones, location copies, item catalog filters and all slot and type maps. |
| `SpellAnimationViewer, PlayerAnimationViewer, EmitterViewer` | Partial | [Asset comparison](#asset-comparison) covered every available clip and checked playback, name lookup, nimbus selection and preview timing. |
| `Connections, UserManagement, AuditLog, Login, Logout, AuthCallback, SpireInitialize` | Partial | Reconcile administrator roles, sign-in providers, connection scope and historical audit access. Test denied actions. |
| `QuestApiExplorer` | Partial | [Lua comparison](#lua-quest-api-comparison) covers bindings, player and NPC callbacks, examples and independent source refresh. [Direct GitHub refresh](management.md#select-public-github-quest-sources) requires an enabled Linux helper. |
| `Expansion` | Partial | [Expansion comparison](#expansion-comparison) covers all 20 supported tables in the fixture, all 27 beta headings and the two additional IDs in saved data. |
| `Calculators` | Partial | The current v6 source comparator verifies all 136 mask entries, six paired slots, all 57 NPC ability IDs and the beta's 53 parameter positions. Hailstone's editor now exposes ability 37's two stored fields and beta ability 41's named field, correcting prior parameter-count deltas. Their runtime meanings still differ: Hailstone uses ability 37 level as the flee HP threshold and ability 41 level as the allow-tank flag; beta presents level as enabled state and includes the related values in parameters. IDs 4 and 11 have Hailstone-specific extra fields; ID 51 uses Hailstone's server-defined block/parry order. Hailstone retains Type 31 outside the beta's 1–30 preset. Loopback Chromium component acceptance covers ability 37 and 41 field rendering, warnings and edits, plus active-count behavior for negative levels and Quadruple Attack ordering. Remaining calculator schema and runtime differences keep this row Partial. |
| `ModelRelationshipExplorer` | Partial | [Model relationship comparison](#model-relationship-comparison) matched every selectable model and path, including links beyond the editable catalog. |
| `Releases, Release` | Partial | The v6 [Releases](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/views/server-developer/Releases.vue) page mixes published release metadata and download totals with per-release crash totals; hosted download analytics and Spire release publishing are excluded by the operator's scope decision. The [Release detail](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/views/server-developer/Release.vue) filters reports by release, displays raw crash reports and allows resolving/reopening them. [HS Control crash triage](management.md#crash-triage) groups local supervisor events by release and cause and supports audited resolve/reopen. The [fixture](#evidence-and-limits) covers decision history and exact release totals. [Historical crash reports](management.md#historical-crash-reports) group exported fingerprints across releases. [Stored crash metadata](management.md#stored-crash-metadata) now has exact release filtering and audited per-record or cross-release fingerprint-group decisions over imported metadata. Its fresh MariaDB archive-only fixture passed all 259 checks, including exact-release paging, stale and no-op rejection, single-record and group decisions, audit rollback, and the 1,000-row bound. The focused Chromium walk covers filtering, paging and record/group actions. A Dec 25 live-browser acceptance rendered an exact event-matched synthetic report and a populated two-event stack group, then verified a v6-equivalent release summary and exact-release drilldown. Live browser review/resolve/reopen of the populated group remains open. Source inspection of v6 `internal/crashreporting/fingerprint.go` confirms Spire's MD5 uses matching stack-report lines and preserves the path after ` at `, while HS computes a separate SHA-256 key from validated normalized basenames and line numbers; the operator guide now explains that archive fingerprints and local stack groups are distinct identifiers. The [live migration rehearsal](#evidence-and-limits) passed with synthetic beta records. New supervisor events with recognized frames group across releases. Operators can resolve and reopen matching local events together. A native host-thread crash record and recovery event appeared in HS Control on the disposable cluster. `ZoneWatchdogTest` passed 22/22, including `RecordFromRealFaultTest`, which forks a process, marks its faulting thread as a zone thread, raises SIGSEGV and verifies the structured record. This proves local capture and parser behavior for that fixture; it does not verify a zonehost supervisor restart, live zone attribution, stack symbolication or alert delivery. HS does not ingest the hosted Spire crash feed; local server crash triage remains in scope. |
| `Changelog` | Partial | [Release notes](management.md#operator-release-notes) groups local Hailstone commit summaries. All 19 non-merge commits from `50c491f..dd4b076` appeared exactly once. The committed release and local targets supply the range. Markdown mode links Hailstone pull requests and accepts optional public handles in a local TSV. The optional [checkout helper](management.md#discover-the-latest-stable-release) discovered a simulated stable release and reproduced all 19 summaries byte for byte in the same range. The dashboard parser accepted all 19. GitHub returned no public releases and the live helper stopped with an empty output and manual range guidance. Verify a published stable tag end to end and compare beta generation without a separate checkout. |
| `Doc, DocLayout` | Partial | [Operator documentation](#operator-documentation) covers 45 searchable chapters, navigation, examples and direct links. |
| `SpireChangelog` | Excluded | Spire publishing is outside the agreed server scope. |
| `Home, MainLayout, AdminLayout` | Partial | Check navigation, role visibility and operator links. |
| `Components, Test, Coffee, Break` | Excluded | UI demonstrations and intermission screens. |

## Evidence and limits

The beta's `DiscordCrashWebhook` view configures an operator Discord webhook;
it is distinct from hosted crash ingestion. Its v6 watcher sends full report
contents with server and filename metadata. Hailstone keeps crash logs,
fingerprints and supervisor events locally and does not upload stack traces or
server metadata to Spire. The legacy `Analytics:CrashReporting` rule remains
for configuration compatibility, defaults off and does not enable uploads.
Hailstone's [local helper](management.md#zone-crash-alerts) sends redacted
process summaries by default and full completed reports only with explicit
`--include-reports --deliver`. Dashboard destination management is available
when its private absolute file path is configured. The disposable cluster has
produced a real `.rec` record and completed report after an intentional crash;
synthetic receiver tests do not establish live Discord delivery. Do not use an
operator Discord destination for acceptance.

The dashboard stores the destination only in the configured private file and
returns a boolean status. The UI clears its password field after either save or
clear and does not use browser storage. File validation requires a private,
same-owner directory and a single-link mode-0600 regular file; symlinked paths,
FIFOs and hard links are rejected. Each HS Control Configuration read now checks path readiness and configured
state on a worker; a disposable runtime check observed parent-path removal and
restoration without restarting the service. C++ storage and route suites, API
authorization and
GET redaction checks, and the full dashboard check/test/build passed. The
browser build still reports a large JavaScript chunk warning. Authenticated
set, replacement, status and clear passed against the disposable database; the
persisted replacement audit contained distinct SHA-256 fingerprints and no
URL substring. A deliberately unsafe file mode was refused and left unchanged;
a safe malformed file could be repaired. Storage failure injection, external Discord delivery and exact
Spire full-report delivery parity remain open.

* [Operations API](../../hs-control/api/operations.cpp) and [dashboard](../../hs-control/web/src/routes/Operations.svelte) cover a subset of the [beta controllers](https://github.com/Valorith/spire/tree/v6.0.0/internal/http/controllers). The [Player Support guide](https://github.com/Valorith/spire/blob/v6.0.0/docs/player-support-chat.md#what-each-server-gets) distinguishes stock behavior from server extensions. Test each integration on Hailstone before assuming compatibility.
* Historical catalog snapshot: the [catalog](../../common/content_tables.cpp) then had 49 SQL descriptors, and the beta inventory comparison found 35 matching names and 33 absent among 68 explicit `eqemu_content` models. The later v6 inventory at the end of this ledger reports 63 Hailstone SQL descriptors, 49 shared names and 19 Spire-only content models. Either count comparison excludes default and log database models, custom controllers and Lua scripts. A shared name establishes neither edit capability nor field coverage.
* The [world login path](../../world/client.cpp) reads the World MOTD rule before falling back to the variable edited by [Spire](https://github.com/Valorith/spire/blob/v6.0.0/frontend/src/views/admin/configuration/Motd.vue). Test both cases with a fresh login.
* The [cutover manifest](../../utils/node/cutover/cutover.json) disables Spire's launcher but still starts the HTTP service. The [legacy migration tool](../../utils/node/cutover/hs-cutover) requires the executable. On the synthetic fixture, preflight passed with the executable and failed with `no runtime/spire` after it was moved aside. This concerns the migration path. It does not prove a running game depends on the executable.
* [Restart schedules](https://github.com/Valorith/spire/blob/v5.11.0/docs/server-restart-schedules.md) depend on Spire HTTP. Check for the schedule file and active countdowns before stopping it. The
  [HS Control process API](../../hs-control/api/processes.cpp) can operate on named
  processes. [World handover](../../hs-control/world_restart.h) and
  [rolling restarts](../../hs-control/host_roll.cpp) use different scopes.
  The [scheduler](../../hs-control/restarts.cpp) checkpoints each claim separately
  from in-memory jobs. It targets one zone host or all running game services on a single node.
  The node checks process identities before signalling any child. Test daylight saving transitions, missed triggers, an interrupted countdown and a concurrent manual restart. Verify exactly one scheduler acts and a stopped installation stays stopped.

### Isolated supervisor crash triage

In the new Hailstone-only cluster, with zero active zones and players, a single
`SIGKILL` to an idle zone host caused hs-node to restart it and record one
signal-9 process event. The real HS Control crash page displayed the event;
the operator resolved it, reopened it and resolved it again. The database
contained three consecutive action revisions and the final state was resolved.
This verifies supervisor-event triage and audit history on a disposable
database. A separate disposable SIGSEGV test against an empty zonehost wrote a valid
signal-11 host-thread record, and the supervisor restarted that host. HS
Control's real crash page returned the corresponding supervisor event and,
after a focused API change, displayed signal 11 by extracting only the bounded
numeric signal from the JSON breadcrumb. The breadcrumb, stack and free-form
detail remain absent from the response. An operator resolved, reopened and
resolved that event; revisions 1, 2 and 3 were observed. The static test zone moved to the second host and was stopped
afterward. This test used an earlier build, whose default crash rule posted a
report to the Spire analytics endpoint; it returned a non-200 response, but
the request body was sent. The current source removes that upload path. On
December 22, `zone`, `hs-control`, `hs-node`, `stack_key_test`,
`hs_control_routes_test` and `live_command_limits_test` rebuilt successfully.
The focused C++ route and operation-limit checks passed, `stack_key_test`
passed, and all six crash alert Python tests passed, including the loopback
HTTPS retry and receipt checks. A source and binary scan found no former Spire
crash endpoint. This verifies the local source path, not a newly installed
cluster build, forced crash recovery, Windows capture or live Discord delivery.
After rebuilding the current checkout in a container-compatible build directory,
the disposable server container was recreated with that build and the existing
synthetic database. All 571 dashboard tests passed across 88 files, and the
focused inventory operation-limit test passed. A native `SIGSEGV` was then sent
to idle `zonehost-2` while the online-character count was zero. Its local record
reported signal 11 on the host thread; `hs_process_events` recorded crash event
392 and restart event 393, and `hs-node status` showed the replacement ready
with one restart. The event table's `signal` field is zero because the crash
handler exits with code 1; the structured local record is the signal evidence.
After recovery, the health endpoint returned `ok: true`, the dashboard returned
HTTP 200 and all six supervised processes were ready. This used the rebuilt
current source, not the earlier build referenced above. The current server
binary contains no former Spire crash-upload endpoint. The health build label
still says `dd4b0765bfc6-dirty`, which does not uniquely identify these dirty
source contents. No authenticated crash-page read or resolution was performed
for this new event, and player login, zoning, saving and client recovery were
not tested by this crash check. Qwen4 review attempts first hit sandbox
network denial and then returned HTTP 400 from the configured service, including
for a minimal request. Claude's independent source review failed with DNS
`EAI_AGAIN` before it returned findings.
The full disposable MariaDB definitions suite passed 1,788 checks after the
HS Control regression fixture covered valid signal extraction, malformed
breadcrumb JSON and an out-of-range signal, with assertions that raw
breadcrumb content is absent. The temporary database container was removed. Zone-thread
capture, symbolication, and live delivery of crash alerts remain unverified. Spire was not running as
a local process in this cluster.

## Runtime bucket value edits

The [runtime cache rules](../../common/data_bucket.cpp) bypass the zone
cache for global and NPC-only buckets. HS Control can update existing,
active, non-null values in those two scopes. The [update route](../../hs-control/api/quest_state.cpp)
locks the row, compares the inspected value and metadata, verifies the
stored replacement and commits the audit entry in the same transaction.

[Single and split MariaDB fixtures](../../tests/definitions_db_test.cpp)
passed edits in both scopes, including an ID above 32 bits. A concurrent
same-size edit, expiry after inspection, a zone scope, player mode and a
blank reason all prevented writes. A forced audit failure rolled back the
replacement. Test audit rows omitted keys and values. The route rejected
an anonymous request and a caller without publishing permission.

The Chromium walk used synthetic data to verify the reason requirement,
submission and re-inspection. Values containing carriage returns stayed
read-only. A simulated late success refreshed the unchanged list after
the 60-second timeout cleared the draft.

The v5.11.0 bucket editor offers local time, four relative shortcuts and
permanent storage. The Chromium mock verified a one-day expiry-only save,
restoration to permanent, rejection of a past date and omission of expiry
on a value-only save. Both database layouts preserved the timestamp on
value-only edits, rejected stale expiry metadata and out-of-range seconds,
and rolled back both fields on audit failure.

Deletion requires confirmation, an unchanged inspected row and a reason.
The Chromium mock required separate approval for referenced keys and
removed the row after approval. Both database fixtures rejected stale and
repeat deletes and verified a single audit entry without the key or value.
Missing required reference tables blocked deletion. A failed audit restored the row.

The split fixture checked spell conditions on Player and merchant and bot
spell conditions on Content. The counts are a snapshot. Concurrent content
changes can alter references before the runtime transaction commits.

With `content.read`, audited inspection includes up to six examples for
each source. Single and split fixtures returned totals of eight with six
ordered examples, verified item names and missing-item fallbacks, and
omitted usage without the permission flag. Missing required reference tables
returned unavailable usage. Chromium checked all three groups, literal
rendering and comparison labels. Hailstone follows its own comparison
codes, including “At least” for code 2, where the beta displays “>”.

The [creation form](../../hs-control/web/src/components/NewBucket.svelte)
supports global and NPC-only runtime buckets. Both database layouts
created the same key in two distinct scopes, rejected a duplicate without
overwriting the original and preserved IDs above 32 bits. A forced audit
failure rolled back the insert. The audit omitted the key and value.
The Chromium mock blocked dotted keys and missing reasons, searched for
the new key after creation and reloaded the saved value. The editor
reserves dots for Hailstone's nested key syntax. In each disposable MariaDB layout
(single and split), eight simultaneous same-key creates across two sessions
alternated global and NPC scopes. Each race left one winning row and one
matching audit. Retrying the losing request returned 409.

Bucket history requires `audit.read` alongside quest metadata permissions.
Both database layouts passed runtime history pagination (25 then 2 events),
scope isolation and snapshot omission checks. Both fixtures returned a
player inspection and showed a deleted runtime bucket’s deletion reason
followed by the two preceding inspections, newest first. Neither response
contained the tested bucket values. Chromium mock tests covered
deleted IDs, exact large cursors, overflow rejection and metadata-only
access. Legacy Spire events appear separately for player buckets.

The synthetic export test produced nine events across three verbs with zero
wrong fields and zero marker leaks. A missing connection and a repeat run were
both rejected, and the count remained nine.

Both layouts returned archived events in pages of 25 and 5, preserved
unsigned 64-bit IDs and rejected mixed connections. Chromium mock checks
covered source switching, exact cursors and the absence of the archive
button for runtime buckets. A restored operator archive has not been
tested. See the [staging checklist](../../utils/control/smoke/gui.md#spire-bucket-history).

The Valorith v5.11.0 beta binary ran on isolated MariaDB with synthetic
minimal tables, a fixture account, the preview asset check skipped and no game
server. Global bucket ID 1 was created with PUT, read as v1, updated with
PATCH from expected v1 to v2, confirmed with GET and deleted with expected v2.
The audit returned three actions, newest first (delete, update, create).
Running `spire_bucket_history.sql` with connection 0 against the same
synthetic Spire DB showed exactly three matching DATA_BUCKET verbs with
correct reasons, newest first, and the source `data_buckets` table was empty.
A GET after deletion returned 404.

A separate fresh MariaDB instance was restored from the Hailstone disposable
backup and migrated through custom migration 43. Only
`hs_spire_bucket_history` was imported from the beta fixture by dump. HS
Control was accessed with a new synthetic owner account using a normal
password and TOTP session. `/api/v1/quest-state/spire-history` returned
exactly three rows for player bucket ID 1, newest first, with an empty `next`
cursor and no extra fields. The rows matched the expected IDs, `DATA_BUCKET_*`
actions, reasons, UTC times at whole-second precision, `Spire user #N` actor
labels and `Spire` result. Bucket ID 2 returned no rows. No production data or
game server was used.
See the [comparison helper](../../utils/control/smoke/compare_bucket_history.py).

The disposable HTTP comparison matched the beta's global bucket workflow
against HS Control's runtime table. Both APIs created the bucket, read it,
updated it and rejected a stale update (409) and an unconfirmed delete (400).
The saved value survived those rejections. Confirmed deletion removed the
row. After excluding inspections, the three write actions and reasons
matched in order. No game server was running.

The restored fixture had bots disabled and no bot spell table. Probing that
table inside a strict transaction caused deletion to fail with 503. HS
Control now checks for its absence before starting the transaction. Both
database layouts verified committed deletion, retained spell reference
checks and blocked deletion for a malformed table or a missing table with
bots enabled. This confirms the synthetic database behavior. The enabled-rule
case was set in-process and does not verify startup rule loading. The absence probe can log MariaDB error 1146.

Player and cached zone writes, game-server verification and quest global
updates remain open.

The read-only player bucket comparison helper is covered by five unit tests
and a live HTTP comparison against separately initialized v5.11.0 beta and
HS Control services on disposable MariaDB fixtures. A shared synthetic global
row matched on ID 7001, key, scope, permanent expiry, 13-byte value size and
inspected value. HS Control omitted the raw value from its listing and
returned it from the separately permissioned inspection route. The comparison
made no player writes. Player bucket writes, cached zone writes, game-server
verification and quest global updates remain open.

### Player bucket write safety boundary

The existing `POST quest-state/update` mutates only
`runtime_data_buckets`. `data_buckets` contains character, account and bot
progress, and `DataBucket::SetData` updates a zone thread's cache before its
database write. A direct HS Control update could therefore race a live zone
writer. The Data Buckets Cache reload clears each zone cache but does not
confirm that a live owner has no pending stale write. Player edits need an
owner-routed operation or an equivalent lease-fenced protocol, plus a test
that races an operator edit with a zone write. Until that exists, player
bucket mutation remains disabled.

The existing Hailstone management packet is not a generic command channel:
world validates its `open`/`save` payloads and routes them to HS Control's
in-game policy handler. A bucket edit needs a distinct validated operation
and reply path. World tracks each online character's current client entry and
zone server, which gives a routing point, but the new operation must still
verify that the zone owns the target character and perform the write on that
zone's thread. A timeout or disconnect must report an unknown outcome and
prevent blind retries. Mixed world and zone protocol versions also need an
explicit compatibility result.

## Quest value inspection

The [route tests](../../tests/definitions_api_test.cpp) rejected anonymous
access, each missing permission and a malformed selection. In fresh single
and split MariaDB fixtures, [database tests](../../tests/definitions_db_test.cpp)
read player and runtime buckets and distinguished globals with the same
name in different scopes. Inspections rejected missing, ambiguous and
stale selections. Tests covered SQL NULL, embedded NUL, 16,384 bytes and
an oversized value. Two names sharing a scope produced distinct audit
targets. A forced audit failure returned 503 without the value.

The [Chromium walk](../../hs-control/web/walk/walk.cjs) used a mock player
bucket. It checked literal rendering, explicit hiding and clearing on search
edits. With an isolated Playwright clock, the value remained visible at
59,999 ms and disappeared at 60,000 ms. A delayed response after a search
edit stayed hidden. A metadata-only reader sent no inspection requests.
A simulated 403 showed an error without a value. A 401 cleared the session
and returned to login. These responses simulate denial and expiry. Changing
a live operator's role during an outstanding request remains unverified.

### Bucket cache reload

The same walk checked the manual cluster reload on both bucket sources.
The control uses the server's **Data Buckets Cache** entry and has no
general reload selector. The mock received one dispatch with a trimmed
reason. Readers without cluster access made no reload requests. Quest globals
showed no bucket control. The [zone handler](../../zone/worldserver.cpp)
calls [DataBucket::ClearCache](../../common/data_bucket.cpp) on the zone
thread. A live multi-zone rehearsal and beta comparison remain open.

## Quest state summary checks

The v5.11.0 data bucket and quest global controllers calculate totals
before applying directory filters. HS Control now does the same for player
buckets, runtime buckets and quest globals. The
[database tests](../../tests/definitions_db_test.cpp) passed in single and
split MariaDB fixtures. A literal percent search returned one player bucket
while the summary counted three. A missing key returned no quest globals
while the summary counted three, including two active and one expired.

Chromium against the mock API confirmed that **Total** retained a literal
key search and cleared both filters. **Expired** then selected the one
expired match while retaining the key.

The controls follow the Hailstone runtime at expiry boundaries. The beta
counts a zero quest global expiry as permanent. Hailstone treats it as
expired. A bucket expiring in the current second is still valid in Hailstone.
These checks used beta source and synthetic fixtures. A live side-by-side
comparison remains open.


## Direct chat API comparison

We ran the beta v5.11.0 binary and a built HS Control as two live,
network-isolated APIs on separate disposable schemas. Both held three synthetic
channels with the same IDs, names, owners, minimum statuses and protected flags.

The comparison covered all five filters and their totals, active reservations
and conflicts, duplicate saylinks, reload by numeric ID, owner selection by
character and account, and name validation including self-exclusion and a
missing owner.

Both APIs rejected stale edits with HTTP 409 for channels, reservations
and saylinks. The tests compared the reloaded values, retried against the
new snapshots and restored each record. In the `Dualblue` sequence,
minimum status changed from 0 to 7, a stale write of 8 was rejected, reload
showed 7, the retry saved 8, and the value was restored to 0.

Before the search fix, HS Control returned zero channels for `Dual%`
while the beta returned three. The rebuilt controller matched the beta
on name and wildcard searches and all eight partial-ID searches. Both
returned no matches for an absent term in all three directories. Both
returned the same 51 reservation IDs and names in pages of 50 and 1. After four stale-edit cycles,
each API returned 12 entries with the comparison reason. HS Control
reported all 12 as successful.

The [comparison checks](../../utils/control/smoke/compare_chat.py) take
authenticated test adapters for two disposable schemas. Seed matching IDs
in both. Use the account `dualacct` and active character `Dualtester`.
Set `Dualamber` to that owner, status 80 and a synthetic password. Set
`Dualblue` and `Dualcedar` to system ownership with no password and
statuses 0 and 100. Reserve `Dualhold` and `Dualcedar`. Include one
`Dualsingle` phrase, two `Dualphrase` rows and 51 reservations named
`Pageprobe001` through `Pageprobe051`. Use IDs above nine for all eight
`Dual` records and leave UCS stopped. Run `compare_chat_admin`,
`compare_extra` and `compare_patterns` before the two write checks,
`compare_stale` and `compare_other_stale`. Both write checks restore
the initial values and retain the audit trail.

The [live browser comparison](../../utils/control/smoke/compare_chat_browser.cjs)
ran in Chromium with signed-in sessions on both dashboards. A fresh HS
Control installation used a separate schema with the same synthetic chat
records. The beta used its own schema. Run `compareUI` with both chat
directories open. The test searches for `Dual`, opens `Dualamber`, selects
`Dualtester` from owner lookup and reloads the editor.

For `compareConflict`, supply a callback that updates only the minimum
status of `Dualamber` in both disposable schemas. With a draft of 100,
external changes to 95 and then 90 caused two conflicts in each dashboard.
Keeping the draft retained 100 and the reason. Loading the current version
showed 90 and cleared the reason. Neither choice submitted another save.
`compareRefresh` then confirmed both directories retained the search and
showed 90 (EQ Support) with no POST or PATCH observed. The observer now
also checks PUT and DELETE. Those two methods await a repeat run. The harness restored 80 in both
schemas on exit. The operator-facing tests used Chromium. No other browser
engine was tested. Server retirement still requires the separate rehearsal.

## Reproduce the inventory

The following commands reproduce the current v6.0.0 source inventory. Run
from the Hailstone root after extracting that source outside this repository.

```sh
python3 utils/control/spire_inventory.py /path/to/valorith-spire-v6.0.0
python3 utils/control/spire_inventory.py /path/to/valorith-spire-v6.0.0 --runtime-routes-json /path/to/spire-runtime-routes.json
node --experimental-strip-types utils/control/smoke/compare_assets.mjs /path/to/valorith-spire-v6.0.0
```

The second command counts a previously captured authenticated `GET
/api/v1/routes` response. It ignores Echo's two `echo_route_not_found`
placeholders and prints unique registered method/path pairs, registered paths
and method counts. `--require-verified` remains an independent gate and still
checks workflow classifications when combined with the runtime route option.

The second command uses Node.js 22.12 or newer. It feeds the beta's
metadata into the actual preview indexers with placeholder file sizes.
All 7,681 filenames were accepted, including 2,913 item models, 3,386
race variants, 110 player clips, 659 spell clips and 613 emitters. The name
map covers 454 spell clips. Other clips are available by number. These
counts test index compatibility, independently of playback.

Router SHA-256 `39f54005c42606e51eeef086804e6ded0b7ebfa63261c5137a5f1c1ab68c434a`
uses UTF-8 with normalized newlines. Add `--require-verified` to fail if that
router changed or any required component still has an open finding. This option checks
the documented comparison. It cannot test a deployment or authorize removal.

The check compares the first column above with 96 router entries using 92 distinct
component names. It strips comments before validating lazy imports, refuses static
or otherwise unrecognized component fields, and flags same-named views imported
from different paths. Its Go model scan also ignores commented declarations. It
reports differences in content table names for manual review. It exits nonzero
for malformed, unclassified, stale or duplicated component rows.
A zero exit means component coverage only. Changes inside views, server-only endpoints,
standalone utilities and installer behavior need separate review.

The Linux amd64 ZIP passed archive testing and matched the GitHub asset SHA-256
`486c43253a8ecb0d874f76b9cdc8edc56971faa49b4e3c32172c0c856e105d02`.
The extracted beta ran `--help`, `routes:list` and `http:serve` as an unprivileged user on an isolated network
with disposable MariaDB and temporary settings. Startup attempted an external
asset download, so the successful run used `SKIP_ASSET_CHECK=1`. This leaves
automatic asset installation and interactive beta operation untested.
The historical v5.11.0 beta reported 2,002 route registrations across 1,471
unique paths. The current v6.0.0 runtime count is recorded in the latest
revalidation below.
The HTML entry point and eight static metadata endpoints responded. The
race inventory parser accepted all 731 race IDs.

The initial Hailstone offline web build passed Svelte checks
and 136 unit tests. Chromium passed 68 checks with a mock API. The existing
cutover fixture passed 92 checks. The emote update passed 140 dashboard unit
tests and 73 mocked Chromium checks. The [recipe and currency update](../../utils/control/smoke/gui.md#tradeskill-and-currency-acceptance-check)
passed 144 dashboard unit tests and 80 mocked Chromium checks.

A disposable MariaDB 11.8 probe confirmed recipe filtering, entry roles,
currency lookup, refusal of currency mutations and unauthorized recipe edits,
and rollback for a moved ingredient and a missing item. It validated a good
edit, published a recipe and emote together and restored both through a revert.
It also rejected a stale draft and rolled back an eleven-component recipe
while allowing a ten-component quest recipe without a success item.
The [bot spell update](../../utils/control/smoke/gui.md#bot-spell-acceptance-check)
passed 147 dashboard unit tests and 87 mocked Chromium checks.
The restart snapshot update passed 152 dashboard unit tests and 91 mocked
Chromium checks. Synthetic files covered a disabled one-time schedule with
a pending cancellation and an active record alongside malformed history.
The browser test checked for the fixture marker in requests and browser storage.
The bot spell probe verified name search with class and type filters, rejected
unauthorized edits, invalid types and dangling spell and list references, and
published and reverted priority alongside the recipe and emote.
It also validated teleport and aggressive and defensive discipline entries.
These checks used the controller library and synthetic data. [In-game checks](../../utils/control/smoke/gui.md#npc-emote-acceptance-check)
and live deployment remain open.

The single and split fixtures compared 51 release groups and 51 decision
revisions. Tests cover latest-state counts, development suffixes, unknown
builds and exact release drilldown. In the browser, closing a report
discarded late replies. Causes shared by a process or release do not
establish a shared stack fingerprint. Release totals count a stack as resolved only when all its events in that release are resolved.

The [event fixture](../../tests/event_etl_db_test.cpp) ran the real batch
writer on synthetic events. It checked separate sequences for ordinary,
named and raid kills, retained a base event when its destination was missing,
and verified compact loot and trade payloads, augments, bag membership and
timestamps for both directions of trades and hand-ins. The sequence query
uses the configured Logs schema. Historical links and NULL timestamps have
not been rewritten. The writer now uses database-assigned IDs within a
strict transaction. Both fixtures exercised an intervening insert, an ID
above 32 bits, child rejection, recovery and setting changes across reloads.
A rejected child rolled back the detail rows and preserved the original
base event without a link. An uncertain commit is never automatically
replayed. Two simultaneous writers preserved all 256 links in both layouts,
including IDs above 32 bits. A rejected base insert rolled back mixed loot
and trade details. Test sustained load, disconnects and throughput
before deployment. Each parent detail insert now requires an extra ID read.

The [native scheduler](management.md#scheduled-restarts)
passed calendar checks, 87 simulated scheduler checks and 37 offline API,
storage and supervisor checks. Private sleep processes exercised replacement, stopped
service preservation and partial failure. The dashboard passed 158 unit tests and 103 mocked
Chromium checks. The [cluster acceptance check](../../utils/control/smoke/gui.md#scheduled-zone-host-restart-acceptance-check)
still needs mixed-version links, a failed restart with recovery and
verification of active player state during shutdown.

The [aura workflow](../../utils/control/smoke/gui.md#aura-acceptance-check)
passed 160 dashboard unit tests and 110 mocked Chromium checks. The disposable
MariaDB probe passed 64 checks across the content editors, including aura
search by linked names, permission
denial, radius overflow, dangling references, a spell without `player_1`,
updates, creation and rollback. Reverting an insertion preserved both the
NPC template and the effect spell. The dashboard checks used synthetic data.

### Runtime and content checks

The packaged dashboard passed 347 unit tests and 612 Chromium checks with
synthetic responses. The browser checks cover server definitions, reloads,
typed rules, logs, support actions, calculators, the offline Lua index,
evolving stages, strings, storage, chat, configuration, client files, icons,
achievements, asset previews, crash redaction and zone maps.

### Lua quest API comparison

The [Lua comparison](../../utils/control/smoke/compare_quest_api.mjs)
checked 2,769 methods, 1,902 functions, 41 properties, 1,701 constants,
1,124 rule keys and 142 callbacks, including 205 explicit handler
assignments and 257 entity/event combinations. Three callback names
differ from names inferred by the beta. The Hailstone parser determines
the generated handler names. A disposable zone also passed 15
[player](../../utils/control/smoke/quest_api_player.lua) and six
[NPC](../../utils/control/smoke/quest_api_npc.lua) assertions for `event_say`.
These covered callback fields, client and entity methods, a rule, an event
constant and both overloads of `CalculateDistance` and `spawnbotcount`.
The initial hail timed out without permission for the probe’s `#goto`.
With the fixture’s minimum movement permission, both callbacks passed
and the client camped. The synthetic account’s status was restored.
Other signatures and callback contexts have only static coverage here.

The GitHub selector walk checked separate branch and tag commands, invalid
inputs, saving and forgetting each choice in a disposable browser profile.
A public download of Hailstone Server main produced 7,679 definitions that
round-tripped through the dashboard reader. The ProjectEQ quest master
archive failed strict UTF-8 validation. With Windows-1252 fallback enabled,
the helper converted four files. The dashboard loader accepted all 4,213
scripts and matched 1,831 for `event_say` by path or text. Both live imports
used the dashboard modules under Node. Chromium used synthetic data.
The [checkout selector](management.md#compare-lua-definitions-from-another-checkout)
also round-tripped all 7,679 entries from the working tree and from `dd4b076`.
[Local examples](management.md#choose-a-quest-example-source) were checked for
folder filtering, cancellation, literal rendering and switching to published quests.

The Linux controller now supports **Refresh from GitHub** for each source.
The compiled launcher fetched both public repositories through the opt-in
[helper](../../utils/control/quest_sources.py). Dashboard parsers accepted
the two JSON responses. An isolated controller replayed the same responses
through authenticated jobs and returned identical JSON. Synthetic jobs
verified owner-only collection, pending and busy responses, single use,
failure recovery and expiry. API tests checked denied and disabled calls.
Chromium used mock responses for direct refresh, retention after failure
and preview without editor links. No live browser was connected to GitHub
through the isolated controller. This comparison covers Hailstone Lua,
with compatible definition layouts and public repositories. The helper
is disabled by default and was enabled only in the disposable fixture.

The disposable MariaDB 11.8 tests passed 423 checks in one schema and 430
with separate Player, Runtime, Logs and Content schemas. Synthetic fixtures
exercise cross-schema display names, exports, icon references and map
version selection. They applied custom expand migrations 40 and 41 twice,
checked competing support edits, checkout changes and staff permissions,
and simulated audit failure. Another isolated probe passed 73 content checks.
It rejected an inconsistent evolution chain and published and reverted a
multiline string while preserving another type with the same ID. These
checks do not establish what an installed client sees. Follow the
[acceptance steps](../../utils/control/smoke/gui.md#definitions-runtime-state-and-player-events)
on an isolated cluster.

### Isolated game and beta comparison

On December 20, 2026 two separate network-isolated MariaDB fixtures started
from the same PEQ seed with empty account, character and login tables.
The beta served HTTP with asset installation disabled. HS Control ran with
hs-node, login, world, UCS and two zone hosts on an independent loopback
network. The Hailstone database applied custom migrations through 40, then applied
expand migration 41 and repeated the expand check.
Spire was absent from the process list. The zone hosts initially stopped
because the test setup lacked the Lua hand-in module. After installing the
repository fixture module, the operator API restarted both hosts.

| Exercise | Observed result | Remaining limit |
| --- | --- | --- |
| Zone search | All 620 rows matched the beta across 13 projected fields, with tolerance for floating point coordinates. | No geometry or 3D placement check. |
| Map points | All 620 zone versions matched the expected ordered kind and ID lists, 149,969 visible entries after applying Hailstone version rules. A mixed latin1 and UTF-8 query failure was corrected and retested. | Coordinates and live visibility were not compared for every point. |
| Paths | The beta returned 859,842 grid entries. All 620 per-version lists matched by grid and number. Across versions 1,054,102 entries were visible because versions share grids. Continuation recovered all nodes for the 58 selections with over 5,000. | This checks stored order. Actual pathing depends on movement rules and geometry. |
| Channels | All 28 IDs, names, owners and minimum statuses matched. Hailstone created, renamed and removed synthetic reservations and saylinks and rejected stale deletes. | This list comparison excluded passwords. Separate game client checks covered password changes. |
| Model lookup | All 5,918 numeric IDs matched the beta exactly. Four filtered searches matched independent SQL counts, including a valid empty combination. | The later asset checks used the separate preview release. |
| Greeting | Both HTTP implementations saved and restored single and multiline greetings. HS Control denied read-only writes, rejected a stale retry, recorded four successful changes and refreshed world. The client displayed both lines after a controller restart. | HS Control limits greetings to 512 UTF-8 bytes. The separate rule override still needs live comparison. |
| Supervisor stack groups | On two launches of the disposable cluster, five supervised test processes supplied synthetic GDB and StackWalker reports, a changed line, a missing stack and a clean exit. The second run used the game handler’s shared save function. The live API grouped four matching reports, separated two changed lines and omitted the missing stacks and clean exits. No handoff files remained. Both hosts rejoined. | Single and split database tests verified cross-release totals and latest decisions. The simulated browser checked paging, old responses, retries and stale results. Synthetic exits do not test native Windows exception handling or debugger attachment to a failing game process. |
| Chat owner lookup | Single and split database fixtures covered literal searches, deleted characters, missing accounts and 51 matches across two pages. The HTTP tests denied anonymous requests, readers and a manager without `accounts.read`. Chromium found the same synthetic character by account name and ID and verified that owner selection discarded the prior draft check. | The disposable API with two zone hosts verified names, IDs, literal searches, offsets, deleted exclusions and the character-only response. In simulated Chromium, a manager without `accounts.read` selected a character without requesting account data. Only the WebSocket ticket used POST. |
| Spire chat history | The [MariaDB fixture](../../utils/control/smoke/spire_chat_history.sql) retained nine distinct event types and excluded six invalid or unrelated rows. A dump and restore transferred only the archive table. Both database suites checked filtering, 26 events across two pages and rejection of missing or mixed archives. HTTP tests denied anonymous and unaudited readers. | Chromium used a mock to verify source switching, paging and ID reset. Actors are numeric and reasons are limited to 255 characters. Raw snapshots and Spire user records are excluded. A separate test imported nine events generated by the beta API. No operator database was converted. |
| Chat reload and refresh | Single and split fixtures returned one exact channel, reservation or saylink and rejected invalid IDs and conflicting filters. A browser mock simulated an external status change. Cancel kept the draft, acceptance fetched the changed row once and Refresh retained the search and filter. No writes were observed. | The [live comparison](#direct-chat-api-comparison) also covered refresh, owner selection and stale recovery in Chromium. |
| Channel access levels | All 18 values and labels matched the beta source. Chromium exercised both directions between the numeric input and four preset groups, retained custom values and observed no write on selection. | The browser used a mock API. It did not save every access level in game. |
| Automatic draft checks | Browser checks with the mock API verified a 220 ms delay after name and owner changes, including selection from a character lookup. A delayed conflict response could not replace a newer result. A known name conflict disabled Save. Password and reason edits neither started another validation request nor exposed those values in the validation URL. | The live comparison covered validation responses. Timing was tested with a mock. |
| Filtered chat counts | Single and split database tests verified totals for matching and missing owners, filtered reservations, duplicate saylinks and empty pages beyond the last match. The browser mock simulated a shrinking result set and verified a single retry on the last page. Failed searches retained the attempted URL. | Shrinking-result retry and failed-search URL were mock-tested. Filtered totals matched in the live comparison. |
| Chat links and name conflicts | Mock browser tests opened the selected record for a manager, highlighted it without write controls for a reader, and preserved a dirty edit when navigation was declined. Accepting navigation applied the linked search without a POST. From a conflicting reservation, declining preserved the checked draft. Accepting opened matching channels with one unfiltered search and no writes. | The live comparison covered filters and paging. URL behavior used the mock. |
| Chat directory and keyboard controls | Browser tests with the mock API opened all five totals on the first page with the search cleared. Arrow keys wrapped between modes, Home and End moved focus and slash focused search without intercepting text entry. Canceling Ctrl+S kept the edit without submitting. Ctrl+S and Cmd+S issued no delete request even after protected deletion was enabled. | Mock API only. No beta comparison or macOS Cmd+S run reported. |
| Chat draft reset and navigation | In Chromium with the mock API, Reset restored the selected channel, cleared the reason and password and issued no write. Declining Back preserved the draft. After replacing a status URL and opening the same status route again, declining a two-entry Back preserved all history URLs, the index and the draft. This passed with the Navigation API enabled and with it hidden. Other browser engines remain untested. | Chromium with mock API only. Other engines remain untested. |
| Stale edit recovery | Live tests passed in a disposable UCS-offline cluster across channels, reservations and saylinks. Two successive stale edit conflicts returned the current projection. A 240-byte reason was accepted and 241 bytes were rejected. A stale delete returned 409 without details. A browser test with the mock API retained the draft and URL after a declined navigation, allowed departure after confirmation and omitted the previously entered password from the retry after **Keep draft**. | Live browser recovery covered channel edits. The live APIs covered all three record types. Delete conflicts require cancel and manual review. |
| Channel passwords | The disposable API created a protected channel, replaced its password, preserved it during a status change and cleared it. Stored values matched after each step. Four successful audits recorded two replacements, one metadata change and one removal. No synthetic marker appeared in audit rows or application logs. Both database suites verified rollback on a forced password write failure. | Chromium used the simulated API for validation, cancellation and reload. UCS was offline for the live writes. Protection state alone cannot distinguish simultaneous password replacements. |
| Protected channel deletion | With UCS offline, the disposable API rejected partial consent, stale names and unnecessary flags. Confirmed player and system channel deletions produced exactly two successful audit entries matching their IDs and names, with no synthetic password marker. The open channel remained unchanged. | Single and split database suites checked malformed flags and changes in ownership or protection. Chromium verified cancellation resets consent and deleting the source leaves its copy intact. The snapshot compares password presence only. |
| Chat draft copies | Chromium with the simulated API verified editable fields, acknowledgment and reset for a protected source, then saved and reloaded all three copy types. The originals remained visible. | With UCS stopped on a disposable cluster, live API saves created separate channel, reservation and saylink rows. The protected source kept its password and the copy had none. Duplicate phrase and password input returned 409 and 400 respectively. Each copy had one successful audit entry matching its new ID. No synthetic password marker appeared in the audit messages or snapshots. |
| Linux debugger frames | Passed outside the sandbox. `native_frames.sh` launched a temporary C++ program under Linux GDB three times with SIGABRT and fed the backtraces to `stack_key_test`, which uses the production stack parser and handoff writer. The script checks expected source lines, matching 64-character hex keys on stdout and in 64-byte handoff files, equal keys for the repeated call site and a different key for the other. | Does not cover attachment to a running game or native Windows. Requires permission to trace an owned child process. |
| Supervisor stack decisions | On a disposable cluster, matching synthetic GDB and StackWalker events resolved together. A restart added two open events. Resolving again changed only those two. Reopening changed all four. A forced failure on the last audit insert rolled back the whole decision. Read-only, stale and partial requests failed. | The simulated browser covered 51 events, paging, retry after a conflict, release percentages, zero stacks and missing counts from older servers. Native exceptions and debugger attachment remain untested. |
| Crash archive migration | Restored a synthetic backup at custom version 0 and applied migrations through 43 with world. Exported three reports from a separate MariaDB schema using the documented SQL. The running controller refused a stale group after a second import, resolved two releases together and retained both decisions after a full node restart and identical reimport. Both zone hosts rejoined. Reopening advanced both reports to revision 2. The third report stayed at revision 0. | Read-only import and reopen returned 403. Two additional reports with the beta’s empty-input fingerprint remained ungrouped. Group lookup and resolution returned 400. Audit totals were four imports, one resolve and one reopen. Source records were unchanged. This used the beta table shape with synthetic data, without a hosted crash feed. |
| Crash triage | Four crashes and two supervisor stops at the crash limit appeared. A read-only write and a stale retry were refused. A resolution survived controller restart. Reopening created a second revision. Both transitions were audited. | Page counts group by event metadata. The simulated browser grouped local stacks by ordered source locations and kept incomplete traces separate. The export query returned only the expected five fields for two synthetic reports in MariaDB 11.8. The browser grouped two releases, kept missing fingerprints distinct, rejected raw report fields and made no requests during archive review. Single and split database fixtures verified migration 43, stale membership rejection, cross-release decisions, unchanged reimports and rollback on audit failure. Chromium sent only row 101 for the second import range and submitted both reviewed revisions on resolve against a mock API. Local stack comparisons do not establish a beta fingerprint. |
| Lifecycle | A synthetic character entered a zone, saved and camped. The client received the countdown and cancellation messages. A countdown was cancelled, an old revision rejected and a scheduled installation restart succeeded. Both hosts rejoined. The same character logged in again with creation disabled and camped. Controller restart preserved run history. Another scheduled restart into the migration 41 binaries preserved the six events and the character completed another login and camp. | No production traffic, complete quest tree or operator-specific dependencies were exercised. |

The offline run passed all 1,756 server tests, 87 scheduler simulations
and the separate controller API, calendar, host metric and restart programs. The browser
checks included local stack comparison, release note generation, the
operator guide and read-only and stale crash selections.
The HTTP checks included all fifteen storage views and four file exports.
A successful read of an empty view gives no assurance about populated data.
Five alert tests exercised mock delivery, redaction, retry, receipt handling
and destination restrictions. No external webhook was contacted.

### Fresh installation without Spire

The [control-only template](../../utils/test-server/README.md#fresh-installation-with-hs-control)
uses a separate runtime and database. Six offline tests covered configuration,
missing dashboard files, repeat setup and refusal to convert a legacy runtime.
In a network-isolated container, setup used a disposable local database,
prebuilt binaries and staged test assets. No Spire binary or administrative
credentials were supplied. World built the content registry before either
host booted a zone. The standalone zone command formerly used during
setup could not load this registry before world started.

All six supervised processes became ready, including both zone hosts.
The dashboard returned HTML, health reported the running build and the
authenticated status reported Spire absent. A new synthetic character
entered Qeynos Aqueducts and camped. After a graceful stop, repeat setup
and restart, the same character entered and camped again. This exercise
used an isolated network namespace and loopback. Host port forwarding,
a clean image build and migration or rollback of
an existing installation still need separate checks.

On a separate, empty MariaDB fixture the setup program unpacked the
authorized PEQ archive and migrated from the supplied schema to 9330,
custom 42. The fixture started with zero game accounts and characters.
The first migration skipped its automatic backup because the MariaDB
client reported its native name through the mysql alias. After correcting
that check, the login schema dump contained the expected table DDL.
After the client and UCS tests, the stopped single-schema fixture produced
a full dump using `world database:dump --all`. A second, empty MariaDB
restored it. All 332 base tables matched by name and extended checksum.
This was a database test. It did not cover the file archive, split schemas
or restoration of a previous server installation.

### Runtime comparison

On a new network-isolated MariaDB 11.8 fixture with no player or login
accounts, we started a local Hailstone world, two zone hosts and a
synthetic RoF2 session. The [cluster check](../../utils/control/smoke/compare_cluster.py)
matched six processes, two accepting hosts and one occupied dynamic zone
with 39 free slots. The rebuilt roster included class, race, guild state,
client version and long zone name. The first login snapshot had a live
player before the zone appeared in Status. A later snapshot agreed across
all four endpoints. Allow the two-second world report interval to pass.

With a synthetic player connected, an operator locked world. A second
write with a stale prior state returned HTTP 409. The first player stayed
connected while a second ordinary account was refused entry. That account
entered after unlock and camped successfully. The audit recorded three
requests, two applied changes and one refusal. A separate fixture confirmed
that the same lock allowed a synthetic account at the configured minimum
status of 100 to enter a zone and camp. We restored its original status
and unlocked world.
The [browser comparison](../../utils/control/smoke/compare_dashboard_browser.mjs)
uses synthetic data for lock visibility, lost replies, read-only access,
population filters, roster refresh and suppression of stale host samples.

The Linux node reported the OS, numeric kernel version, architecture,
logical CPU count and host uptime. The updated controller returned fresh
aggregate CPU, per-core samples, memory usage and disk and network rates.
A second snapshot with an online player matched both hosts, all six
processes, the occupied zone and all five utilization groups. HS Node
samples every ten seconds and uses the first recognized whole disk.
The beta refreshes more frequently and enumerates mounted partitions.
We have not established equivalent disk selection or CPU model display.
Configuration shows only whether world and local addresses are set.
The beta can display and copy their values.

During a second client session, Status reported one online client
and no players in zones at character selection. Both counts became one
in the zone. During camp the client count reached zero before the next
zone report. Both counts settled at zero and world uptime never decreased.

Using the process API, we stopped UCS before creating one player-owned
channel, a channel with minimum status one and a reservation. After UCS
started again, a normal client joined the player channel, listed its
members and received the correct owner in the operator list. The client
was refused entry to the restricted channel and could not create the
reserved name with mixed capitalization. After camp and another UCS stop,
deleting the system channel without explicit confirmation left it intact.
The confirmed delete succeeded. We removed the remaining two records
and started UCS again. This used synthetic records only.

On a fresh disposable cluster the game client joined the system-owned
`Fixturehall` channel after HS Control set, replaced and cleared the
password. UCS was stopped for each change. In both protected phases a
bare join failed, then the configured value worked. After removal a bare
join worked. The [offline check](../../utils/control/smoke/check_chat_joins.py)
verified membership, system ownership and camp in order. The first run
exposed synthetic join values in UCS logs. After replacing the raw
world-message log with a fixed debug message, a fresh run passed all
three phases without either marker in the collected server logs.

The Valorith beta binary created, edited and deleted a synthetic channel,
reservation and saylink through its authenticated API on a separate
isolated database. The archive script ran against a restored copy of its
event log for connection zero. With the game cluster stopped, we imported
only the projected table. After restart, HS Control returned the same nine
events in the same order as the beta, matching IDs, numeric actors, actions,
timestamps to the second and reasons. Both zone hosts rejoined.

The [event browser check](../../utils/control/smoke/compare_player_events_browser.mjs)
exercised a 53-event synthetic set, UTC filters, settings search, retention
presets, concurrent edits, read-only users and a separate Logs reload.
The browser clock checked event type suggestions, refresh intervals,
pauses for unapplied filters, older pages and hidden tabs, and recovery
after a failed read.
After a lost reply, cancelling the retry sent no second request.

The published `qcat/player.lua` example was returned by both the
quest search and file APIs. The synthetic client received the expected
entry and speech markers. The test checked a Client method, an event
constant, both `quest.spawnbotcount` overloads, `eq.get_rule`, a vararg
function and the player speech language field. It did not exercise
all inferred signatures or the newly documented trade item aliases.

The [log viewer comparison](../../utils/control/smoke/compare_log_browser.mjs)
checked process history, category conflicts and read-only access in a
synthetic browser session. Local checks included a timestamped rotation
over 64 MiB, filtered search, append, replacement, truncation and recovery
after read failure. The browser sent no file content to the server.

In the isolated game, we enabled Went Online, Say and Went Offline, changed
their retention from seven to eight days and changed Quest Debug console
output. Four stale requests failed. World dispatched Logs and a running
zone reported the reload. A synthetic character entered, spoke and camped.
The API returned all three events with seven metadata fields each. Name,
character, zone, type and inclusive time filters matched. A payload search
returned nothing. We restored the four settings and reloaded again.
Audit counts matched eight saves and two reload requests.

In a fresh isolated game, a global Logs reload sent to idle hosts initially
missed the first zone. A repeat after zone boot delivered the setting. The
host now checks retained global Logs generations at zone boot. After the
fix, a reload with no zone links enabled speech on the first login. The
database joined the synthetic message to its detail by ID. A separate
running-zone check disabled ETL, kept collection enabled, and produced a
base event without a detail while retaining the earlier link. We verified
restoration of the original setting and closed the disposable cluster.
A second fresh game with the revised base-only transaction also recorded
three linked speeches with routing enabled and three base rows with routing
disabled. We restored the original settings and checked them after restart.

The fresh game also returned chat totals, resolved the synthetic owner,
accepted all eleven filters and validated a draft. A temporary saylink
was created and deleted through HS Control. Record history still returned
both changes after deletion.

With retention back at seven days, we seeded two synthetic details aged
six and ten days. The world summary command checked the older day against
its detail before restart. Startup cleanup removed the older detail, kept
its summary and retained the newer detail and all three session events.

With zero players, one host accepted
a temporary console detail level, Off and its saved level. Database
settings stayed unchanged. The same host drained, resumed and restarted
under a different PID. We checked all six audit entries. The host
returned to accepting new zones.

The catalog returned 1,175 numeric and boolean rows across
eight available ruleset IDs. Seven notes were hidden. All 1,111 active
entries matched the stored keys from world. Per-set filtering and
case-insensitive searches, including literal percent and underscore,
matched the full result set.

HS Control's stored rules editor can change an existing visible int, real,
boolean or compiled string value in an inactive ruleset. The endpoint requires
`cluster.manage`, a reason, affirmative confirmation, and the exact prior
stored value. It locks the ruleset and value rows, rejects stale or missing
baselines, verifies the saved value, and records the audit entry in the
same transaction. It does not create new overrides or apply runtime reloads.
The active ruleset is queried again immediately before the database worker
is queued. This is a point-in-time check, not an atomic lease: world can
restart or change active rulesets after the reply and before commit. The
backend and UI tests do not cover that interleaving. There is a second
scope limit: `rules.list` reports the world process's `RuleManager`, while
zone threads own separate managers and `Zone::Init` loads the ruleset
configured for that zone. Thus the current inactive check does not establish
that a ruleset is inactive on every running zone; a zone may currently use
the edited ruleset even when world reports another one. The isolation unit
test does not establish live zone usage. Do not treat inactive edits as
race-proof until world/control can report and fence the active ruleset
generation for all affected zones (including zone startup/reload), or
otherwise safely reserve the target set through commit.

String support is additive and preserves the World-link privacy boundary.
`rules.list` now includes only compiled string identifiers in `string_names`;
the existing typed `values` object still contains numeric and boolean runtime
values only. HS Control accepts an active string save only when the connected
World advertises that exact compiled identifier, so an older mixed-version
World safely refuses the new active-string path. Stored string values are
returned by the rules catalog and active stored-override view under
`rules.read`; arbitrary names and uncompiled string rules remain excluded.
String values are capped at 65,535 UTF-8 bytes and reject NUL and unsupported
control characters. The runtime editor labels string values as unreported by
World; it does not claim that a save or reload changed a process's effective
value.

Web checks pass: Svelte reports zero errors and warnings, Vitest passes 606
tests in 91 files, and the production Vite build succeeds with the existing
large-chunk advisory. The disposable Ubuntu container compiled the `world`
and `hs-control` targets. The focused C++ database/runtime test binary compiled
successfully in the host build, with an existing unrelated warning in
`TestClientFiles`; it was not run because it requires a fresh empty disposable
MariaDB fixture. Browser acceptance,
mixed-version behavior and per-zone string-value verification remain open.

The single and split disposable DB suites pass 1,788
and 1,797 checks, respectively, including stored-rule update and conflict
cases. The rules API test passes. The web build, 562 unit tests and browser
walk pass; the walk checks the editor request, active runtime isolation and
canceling confirmation.

Zone-specific runtime state uses `RuleManager::Instance()`'s thread-local
manager on marked zone threads. `Zone::Init` loads the zone's configured
ruleset, and the Rules reload handler reloads that zone thread's current
ruleset. `RulesAnyThreadTest` interleaves two zone threads with distinct
`Character:MaxLevel` values and confirms both remain isolated. This verifies
the thread-local storage boundary, not a live zone boot or reload against
beta data. `RuleBAnyThread` remains process-wide for crash reporting and
logging; per-zone overrides of those two settings have not been tested. A
beta editor walkthrough and live per-zone boot/reload comparison remain
open, so this does not close overall `ServerRules` parity.

World reported 1,111 runtime entries. A stale `World:MaximumQuestErrors`
edit failed. Changing 30 to 31 left the runtime unchanged until a Rules
reload. Both the change and restoration to 30 reached world, with two
save and two reload request records in audit. Dispatch does not prove
that every zone reloaded the rule.

The stored greeting accepted an audited edit and rejected a stale one.
With an empty `World:MOTD`, world refreshed the variable and effective
greeting. After a restart with a nonempty rule, the variable still
refreshed and the rule remained effective. A fresh client saw the
override in chat and camped. We restored both fixture values.

### NPC search comparison

The [NPC search comparison](../../utils/control/smoke/compare_npc_search.py)
matched all 67,532 NPCs across the 16 fields selected by the beta on the
same disposable content. The first 500 results or the entire shorter
result matched for six cases covering exact ID, two name fragments, level
and class, body type with race and level, and HP with maximum damage.
All nine sortable columns in both directions matched independent SQL for
the first 50 rows, including equal values. Separate queries combined class
and race lists with level and body type and matched literal underscores.
The controller preserves numeric values as decimal strings.

The Chromium checks covered permission boundaries, search bookmarks,
sort changes, paging, reset, pending edits and the row and copy links.
The fixture editor copied all 131 columns of a synthetic NPC with a new
ID and name. An independent reviewer approved publication. A second
change altered HP, and a third removed the unspawned copy. The search
reflected each publication and the source remained unchanged. These checks
do not cover editing active spawns, the full NPC editor or bulk changes.

### Zone NPC comparison

The [zone comparison](../../utils/control/smoke/compare_zone_npcs.py)
used beta point and membership records to reconstruct the distinct
NPCs for each version. Twelve queries matched 1,186 results, including
multiple versions of the same zone, a name and level filter, shared
version −1 and empty pages. A separate SQL fixture covered nonempty
−1 placements. Uppercase-first grouping matched. Within each group
the dashboard uses database collation and an ID tie-breaker. Punctuation
and accented characters can sort differently from browser locale order.

Chromium checked exact version selection from the zone map, filtering,
bulk range and percentage previews, staging and selection locks. The
dashboard edits an explicit selection of up to 500 per page. On a
disposable server the editor selected 48 synthetic NPCs on an isolated
zone version. Scaling HP to 150 percent with integer rounding left
published values unchanged during staging. Independent approval and
publication changed only the desired projected values. A reviewed
revert restored all 48 search results.

### NPC editor comparison

The [editor](management.md#npc-editor) supports the beta's combat and
level suggestions, ability codes and range visualization. Five loot
responses matched independent SQL counts covering 22 drop links and
121 item rows, including an NPC with no table. Chromium covered missing
links, stale selection, estimates, ability editing and draft boundaries.
Local face, race and equipment sheets from the preview archive rendered
in Chromium without uploading files. Changing face and armor RGB updated
the form. The archive contained 16 hair or beard layers with style 255
and no color. Their selection preserves the existing color field.

The disposable editor published 23 fields on a level-20 synthetic NPC.
All 23 read back correctly. On a fresh spawn the client received the
zone observer's expected level, race, gender, face, hair and beard
styles and colors, both eye colors, aggro and assist radii, attack
delay, ability 24 and base HP. The reviewed revert restored the entire
original row. This checks the values loaded by the zone. The local
sprite test does not establish pixel equivalence with the game renderer.

The six assignment searches matched SQL totals of 26,514 loot tables,
2,676 merchant inventories, 1,479 faction lists, 1,896 spell lists,
30 spell effect lists and 56 currencies. Checks covered numeric lookup,
empty results, missing references and overlapping spell and effect IDs.
The disposable cluster published all six assignments together. Independent
reads confirmed the linked records and a reviewed revert restored the
original NPC row. The local race inventory also supported named selection
in Chromium.

### Mercenary checks

The isolated Valorith v5.11.0 executable matched the downloaded archive.
The API run used Spire's own migrations and skipped asset downloads.
Before migration, a missing audit table prevented creation and left the
roster empty. After migration, all 12 mercenary routes passed. The test
looked up owners and spells, created a suspended mercenary, edited its
name, HP and deadline, filtered the directory and read back the detail.
It added and updated spell 269, copied the record, removed the original
buff and confirmed that the copy kept 173 ticks. It transferred and
activated the original, checked the audit history and deleted both rows.

HS Control passed the equivalent sequence on a separate disposable
roster. The first run revealed that copying cleared the deadline. After
the fix both applications retained the suspended source deadline of
`2000000000`. HS Control also copied an active source into a suspended
slot with no deadline. Each application used its first free slot. The
beta history had seven entries before deletion. HS Control had ten,
with separate offline actions for the deadline, transfer and activation.
After deleting the test records and restoring the previously active
mercenary, all HS Control mercenary and buff rows matched the starting
snapshot byte for byte. The beta retained nine audit events per completed
run and no test mercenaries or buffs. Browser checks covered HS Control
with mocked responses. The running beta comparison used its API.

The directory fixture passed on both database layouts, including owner
search, suspension, paging and saved buff counts. Review found that loading
multiple buffs overwrote the first slot and then deleted all saved rows.
The full zone and controller build passed. On an isolated cluster with
553 mercenary templates, a client saw two distinct spells with 180 ticks
each. After fading the first and camping, the second persisted with 174
ticks and an initial duration of 360. The next login showed only that
spell at 174 ticks. Fading it and camping cleared all saved rows. A third
login showed the same mercenary with no buffs and camp left no rows.

The [evidence checker](../../utils/control/smoke/gui.md#mercenary-buff-persistence)
passed 34 synthetic tests. The client probe exposed remaining ticks only,
so the active initial durations are unverified. The updated offline suite passed 1,758
tests plus the standalone copy planner checks. Database fixture suites
preceded the engine change.

A second client sequence verified rejected activation. The mixed valid and
invalid spell pair, an over-capacity set and a forced database delete error
each left every saved field unchanged after camp. The first size test
loaded 61 buffs successfully because the fixture configured 85 slots.
Repeating with 86 rows verified rejection. Removing the failure trigger
allowed the same single buff to load and save normally.

The copy planner checks slot availability and shortens the name at a UTF-8
boundary to fit the 64-byte packet field including the terminator.
An offline API rehearsal copied a mercenary
into slot 1 under the same owner. The copy was suspended, and both rows
retained spell 269 with 174 ticks remaining, initial duration 360 and
instrument modifier 10. The audit table recorded the new ID. A read-only
caller, malformed owner ID, invalid reasons, modified buff snapshot and
replay were refused. A forced audit failure rolled back both inserts and
left the preview unchanged. Normal mode refused both actions even when
the request included a maintenance flag. The simulated browser walk
checked confirmation, byte limits, conflict recovery and list refresh.
The same disposable cluster refused deletion by a reader, a short reason,
a wrong-case name and a stale buff snapshot. A forced audit failure left
the roster and buffs unchanged. Successful deletion removed only the copy
and its buff, wrote one audit record and rejected replay. The original
mercenary and buff rows were byte-identical before and after. Chromium
also simulated a lost response and verified the roster refresh and
uncertainty warning, followed by a successful deletion without the warning.
A timed suspension blocked activation and left the original active.
The API rejected a wrong name, a reader and a replay. Activation,
suspension and reactivation each produced an audit record. A client then
loaded the active copy with 174 ticks remaining. Fading the copied buff
and camping left the original at 174 ticks. The first save stripped a
space from the stored copy name. After separating explicit renames from
routine saves, a fresh copy kept its stored name through login and camp.
The grouped display still omits spaces. A one-time script grant allowed
an explicit rename. A pending client dialog prevented a second request
in that session. On a new login the client submitted a second rename
without another grant. The first name persisted through camp and the
grant remained absent. Chromium checked the previous
active name, case-sensitive confirmation and refresh.
The beta lists direct targets and sources of copies. On the disposable
cluster the original ID returned all three copies and the deleted ID
returned its copy and deletion. Activation events also appeared under
the previously active ID. After 26 further status changes, pages of 25
and three returned 28 unique events in descending order with matching
reasons and totals. Read-only access, noncanonical IDs and overflowing
cursors were rejected. History covers HS Control events only.
On a suspended copy, the disposable API changed name, HP, mana, endurance, timer, face, size, hair
color and Drakkin details, then restored the original. It denied read-only
access, invalid fields and stale replay. Forced audit failure left mercs
and buffs byte-identical.
Reasons of 8 and 200 bytes passed. The API rejected 7 and 201 bytes.

Disposable synthetic API tests passed slot and owner round trips, restoring
the original preview, including saved buffs. Transfers were denied for an
active source, an occupied slot, an out-of-range slot, or a replay. Reader
access was also denied. A forced audit failure left mercenaries and buffs
unchanged.

In a disposable cluster, a suspended mercenary with an identical buff
snapshot was transferred through HS Control and activated for the new
owner in slot zero. The first headless game client login grouped
correctly, but the script assertion failed because the fixture read quests
from the content database. On a repeat login with a database probe, Lua
matched the receiving owner ID and mercenary ID and found spell 269 at 168
ticks. Camping left one saved buff at 162 ticks under the same new owner
and slot. The original quest was restored.

Headless client login and camp runs on a disposable cluster with a forced
buff insert failure each produced two attempts to update the mercenary and
two rejected buff writes. The original code in UnitMode 0 kept the test
name change. After the strict transaction change in zone, the test name
change rolled back in both UnitMode 0 and UnitMode 1. Default UnitMode 0
left no buff row because login had already consumed it. UnitMode 1 also
rolled back enclosing world objects and client tick units and retained a
buff row. Offline testing recorded 1,758 passes. After removing the
triggers and restoring the default rule and fixture, normal camp saved
spell 269 at 157 ticks, down from 162. New hires and retries remain
unverified.
See the [failed save procedure](../../utils/control/smoke/mercenary-save.md).

The API rejected a read-only account, template IDs `0`, `04` and an
unknown ID, stances −1 and 10, and a stale replay. An isolated headless
client and Lua verified the owner ID, mercenary ID, template 4, stance 5
(Aggressive) and buff 269. After camp, the saved row matched and the buff
had 151 ticks left.

The first hire into an empty disposable roster produced one audit record.
The API rejected a reader, occupied slot, modified preview and replay.
Forced audit failure left mercenary and buff rows byte-identical. Headless
login after activation showed the mercenary grouped at 1% HP, with camp
preserving name, slot, owner, active state, template and stance. Chromium
checked one preview and one commit, the 7 and 8 byte reason boundary and
display of the ID. A 200-byte reason reached the forced audit failure. The
API rejected 201 bytes before insertion.

The disposable cluster audited each add, edit, delete and second add by
mercenary and buff ID. Stale previews, cross-owner IDs and capacity
overflow were rejected, and an audit failure left saved data unchanged. A
headless game loaded spell 269 with 180 ticks onto a newly created
mercenary, and camping persisted 174 remaining ticks with an initial
duration of 360. Chromium verified the add request and preview.

Isolated API testing covered exact and partial searches, case handling,
whitespace trimming, result counts, spell metadata and the result limit.
It also covered blank queries, an invalid kind, queries over 100 UTF-8
bytes and denial of `read_only` access. Chromium verified owner selection
for creation and transfer. Selecting a spell filled a zero duration
formula and preserved a nonzero value.

The isolated API rejected deadline changes for active mercenaries,
malformed or overflowing values, stale replay, a wrong name and reader
access. Denied activation left the sibling unchanged, and a forced audit
failure left saved rows unchanged. Chromium verified seconds. On the
patched zone, login and camp with one suspended mercenary preserved the
`4294967295` timestamp and generated a `2497147122`-second cooldown, where
the old signed difference would overflow. Clearing preserved the separate
cooldown. The exact test timer was then removed and the original active
state restored.

### String comparison

The [string comparator](../../utils/control/smoke/compare_strings.py) matched
44,580 rows in 37 types across 90 pages and ten searches. Legacy export
matched all 6,323,565 bytes. No original records contained literal newlines.
Separate beta writes preserved newlines and HTML line breaks. The browser
walk checked safe preview and conflicting IDs. A connected feed client
received two new types at one ID. Editing type 6 and reverting it left
type 1 unchanged. A second revert removed both new records.

### Aura comparison

The [comparison](../../utils/control/smoke/compare_auras.py) matched 26
auras including both spell links, NPCs and icon data. Each casting spell
used effect 351. None of the secondary spells created another aura.
The isolated beta exercised creation, editing and deletion. On a disposable
game cluster a client observed an aura entry, icon 9, a buff and a visible
entity. All expired. Changing visibility hid only the entity on recast.
Reverting restored it. After removal, recasting no longer created the aura.

Two synthetic game clients on an isolated cluster tested a group aura fixture
with a radius of 45. A nearby nonmember had no buff, and joining the group
granted it. Moving 70 units away removed the buff, returning restored it, and
leaving the group removed it again. An initial GMMove range assertion failed,
so the fixture movement was replaced with same-zone MovePC. On the rerun, all
3 host checks and all 10 guest checks passed, and both clients then camped. No
production code was changed.

### Evolution comparison

The same comparison matched 560 stages in 97 chains. Six item links were
missing and 34 linked item records disagreed with the stage metadata in
the source data. These discrepancies remain visible. After publishing a
temporary XP threshold and starting fresh zones, a non-GM client equipped
an active cloak and gained XP. Item 85612 evolved once into 85613. The
old record was soft-deleted and one inactive successor remained on the
cursor after restoring the original threshold and reconnecting.

A second isolated run used eight equipped starters on a non-GM character.
With objectives seeded at 10, one credited level 2 kill of race 36 in
zone 45 advanced the minimum-level 2, race `9.36`, zone `1.45` and active
minimum-level 0 cases to 10%. Minimum level 3, race 136, zone 145 and
the inactive control stayed at zero. All eight persisted after camp.

The fixture lowered six required levels for the test character. HS Control
rejected a preexisting negative clairvoyance value on one edited item.
After correcting it to zero in the disposable database and checking the
six direct edits, the test operator approved a race threshold of 2.
On a fresh zone thread the next kill advanced 86930 to 86931. The other
three matching items reached 20%. Reverting through HS Control restored
the threshold to 10. After restart and reconnect the original record
was soft-deleted, exactly one inactive successor occupied cursor slot 33,
and the four negative controls still had zero progress.

### Bot spell comparison

[Bot spell editing](management.md#bot-spell-editing) uses the optional
migrated bot schema. The [snapshot comparison](../../utils/control/smoke/compare_bot_spells.py)
matched all 16 class lists, 2,839 entries and 2,839 linked spell names
with mana and recast values. The beta created, edited and deleted a
synthetic entry without changing siblings. Browser checks covered direct,
inherited and overridden spells, the selected draft, cast cost, bucket
requirements, sorting, ID suggestions and reader permissions.

A fresh local world loaded the repository bot tables and migrations
through version 9057. A synthetic owner created a cleric, spawned it and
invited it to the group. The [client log check](../../utils/control/smoke/check_bot_spell_reload.py)
matched five phases on the same bot entity. Its reported minimum level
for Regular Heal went from 1 to 2 and back to 1. True North was initially
unavailable, cast through the published parent, disappeared under an
out-of-level direct override, cast again after reverting the override
and disappeared after reverting the parent. All 18 assertions passed.
The test held the bot during help requests and released it for actual
casts. Four reviewed publications reported live NPCSpells reloads.
Permanent proc changes still require a respawn. Mid-cast deferral and
cooldown preservation have no separate timing measurement.

### Offline publication check

[Offline maintenance](management.md#offline-maintenance) applies to task
structure and recipe retirement. On a disposable two-host cluster the
approved reversal of an unused task and disabled recipe returned 409
during normal operation and kept its approval. After a clean shutdown,
standalone control published that same reversal. Both headers were absent,
the leadership lock was free and publication reached live after restart.
Single and split database tests also blocked a competing leader with no
character leases and expired owners without clean release.

### Recipe comparison

[Recipe editing](management.md#recipe-editing) and the [acceptance check](../../utils/control/smoke/gui.md#whole-recipe-comparison)
cover all three beta routes. The [comparator](../../utils/control/smoke/compare_recipes.py)
matched 22,775 recipes across 13 skills, 228 directory pages, 11 filtered
pages and 60 detailed recipes with 449 entries and 429 item links. The
isolated beta created, updated and removed a header and its entries.
Browser tests covered roles, sorting, item selection, cloning, editing,
deletion and draft overlays. The offline editor planned edits and clones
for 22,769 headers. Six malformed recipes require a valid success item
in place of zero. Synthetic tests covered zero expansion bounds.

A fresh game cluster published an original and a disabled copy. Validation
blocked a conflicting activation. With a distinct ingredient a non-GM
client combined the copy twice across a reconnect. Two ingredients were
consumed, two products persisted, the bag remained and the made count
reached two. An unmatched input stayed in its bag. A failed attempt
consumed its ingredient, returned the configured item and left the count
at two. The failure check used a single portable oven after discovering
a duplicate lore bag was removed on login. Reverting the edits restored
the original setup. The original combined successfully, the learned
recipes resisted deletion and a separate unused clone reverted cleanly.
The combine command ran in a temporary client probe built outside both
repositories.

### Task comparison

[Task editing](management.md#task-editing) and the [acceptance procedure](../../utils/control/smoke/gui.md#task-editor-acceptance-check)
cover the beta task editor. Both isolated installations used the same
content. The [offline comparator](../../utils/control/smoke/compare_tasks.py)
matched 490 tasks, 2,118 ordered activities, 14 task set links and nine
filtered pages. The beta reported no class restriction support. Its API
created a task, updated its title and one of two objectives independently
and deleted the rows. The browser walk checked reader access, objective
unlocking, preview reset and draft edits. Hailstone selectable reward sets
remain read-only here.

On a fresh two-host cluster a developer staged a two-objective quest and a
separate reviewer approved publication. A game client accepted it, reached
1/1 on activity zero and kept that counter under the revised title after a
live Tasks reload. The client finished the second objective and repeated
the final signal. After camp the database had one completion, one reward
item and no active task. The title reverted successfully. Validation
blocked deletion of that history. A separate unused copy and both children
were published and reverted. Single and split database tests rejected
cycles, missing prerequisites, zoning conflicts and saved solo and shared
progress. The client check exercised an individual quest.

### Faction comparison

The [comparison](../../utils/control/smoke/compare_factions.py) matched
2,104 positive player faction IDs, 1,479 NPC templates, 62 detail
records and 18 search pages. The zero sentinel is excluded. Hailstone
resolves zero-amount task rewards against NPC templates and other
rewards against player factions. Standing update labels follow the
zone's behavior for temporary and silent changes. The beta exercised
creation, edits, transfer, unassignment and deletion with synthetic IDs.
Chromium and database tests covered a template with 8,295 assignments.
The interface pages 100 at a time and stages up to 500 selected moves.
The backend refuses more than 10,000 assignments without truncation.

An isolated seven-row publication linked a test NPC, a template and
a standing entry to a player faction with bounds and two modifiers.
On one connected client a zone quest reported the expected effective
standing of 127, then 227 after a reviewed base change. The two reviewed
reverts produced 127 and finally zero. Raw standing stayed at zero
throughout, and both NPC faction IDs returned to zero. Separate database
tests rejected retiring an ID with standings added after drafting,
reusing an orphaned standing ID and retiring either task reward type.
The Player lookup is a read-only check, not a lock on concurrent game
saves. No player records are included in the directory responses.

### Loot comparison

The [comparison](../../utils/control/smoke/compare_loot.py) used beta
exports of 26,514 tables, 55,339 links, 51,943 drops and 482,577 item
entries. All table summaries matched, along with 13 searches, 10
selector queries and 75 detailed samples covering 183 links and
1,531 item entries. Samples included the largest NPC assignment list
and the table with the most item entries. Chromium covered table and
drop cloning, nine draft actions, stale previews and missing links.
The database suites exercised empty definitions, invalid charges, orphan
protection and global references. Beta creation, edits and deletion
passed on a separate synthetic table, drop, link and item.

The isolated cluster published five linked records including a test NPC.
The client spawned and defeated the NPC, looted item 13002 and confirmed
delivery to inventory. The reviewed revert restored the NPC and removed
the four loot records. A second publication assigned a cash-only table
with minimum, maximum and average all 1,234 copper. After the cache fix,
the zone reported exactly 1,234 copper on the fresh NPC. A separate
reviewed revert restored the original assignment. These deterministic
checks do not measure the distribution of random rolls.

### Merchant comparison

The [offline comparison](../../utils/control/smoke/compare_merchants.py)
matched all 2,676 inventories, 64,260 slots, 2,968 linked NPCs, 2,931
NPC-zone pairs and 13 filtered or paginated searches against the beta.
All item labels, base prices, icons, stack sizes and slot fields matched.
Five legacy slot-zero records and 48 missing item references are
read-only. Single and split database tests checked invalid rows,
stale item references, permissions and sibling preservation.

Both installations exercised creation, restriction edits, reorder and
removal on a disposable two-slot list. The beta used a temporary item
during a swap. HS Control releases the affected unique keys inside the
locked publication transaction and writes the full reviewed rows.
Chromium exercised draft creation, stale selections, cancellation and
whole-list removal. In the isolated game a level-one character bought
a torch for ten copper. The [shop check](../../utils/control/smoke/check_merchant_shop.py)
confirmed the price, balance change, item delivery and inventory.
After a swap and a level-ten restriction on the iron ration, only the
torch in slot two remained visible. A reviewed revert restored both
original entries. Removing all slots showed an empty shop. Reverting
the removal and then creation restored the empty baseline. These checks
cover permanent inventory. Temporary sales and character-specific
pricing formulas are separate game behavior.

### Spawn comparison

The [comparison script](../../utils/control/smoke/compare_spawns.py)
used private snapshots of 67,532 templates, 123,855 groups, 167,166
entries and 165,711 points on the beta. Eleven HS Control search pages
matched, including offsets, exact ID, names, multiple zones, missing
results and unassigned NPCs. Seven detail queries covered five groups,
ten entries and eight points. They matched across all 42 group, entry
and point fields, allowing for floating point storage precision.
The beta separately created, updated and removed a synthetic group,
entry and point and disabled and reset a synthetic point setting.

Chromium checked zone selection, the map link, group cloning, weight
balancing, removal, draft isolation, composite entry keys, point copying,
stale selection, permission boundaries and instance overrides. Clone and
balance were tested through staging in the browser fixture. Single and
split MariaDB tests checked rollback on audit failure, inherited and
explicit settings, stale base and point identity, index and engine
requirements and 64-bit override IDs.

The [isolated client checks](../../utils/control/smoke/gui.md#spawn-editor-acceptance-check)
published six rows together through an editor and independent reviewer.
The client saw the new NPC after repop, matched the point ID and
coordinates, then confirmed absence and zero matching points on revert.
After reapplying the draft, instance 33 could override a disabled base
while 34 inherited it. The running NPC stayed until repop, disappeared
then returned on repop after reset. Both overrides and the synthetic
content were removed. A separate 513-zone repop failed before commit
and left the group unchanged. All tests used disposable installations.

### NPC spell comparison

On matching disposable installations, the [offline comparison](../../utils/control/smoke/compare_npc_spells.py)
matched 1,896 list headers including parent IDs and direct counts, 5,126
entries across all 15 non-key fields, all 5,126 linked spell names,
assignments counted from 67,532 NPCs and six searches. Both APIs created,
edited and deleted a synthetic list and entry. HS Control used reviewed
drafts for each pair of changes. Chromium checked access, current-page
sorting, paging, parent overrides, NPC links, spell type suggestions,
level validation and staging two entries without changing the preview.

The [live check](../../utils/control/smoke/gui.md#npc-spell-list-acceptance-check)
kept a single client in the zone with two NPCs at levels 1 and 2.
The child suppressed the matching parent spell even at level 1. Lowering
the child's minimum level to 1 and increasing its priority changed the
loaded counts from 2/3 to 3/3 after the NPCSpells reload. Reverting
returned them to 2/3. The [transcript check](../../utils/control/smoke/check_npc_spell_reload.py)
matched the IDs, order, priorities and types in all six lists.

HS Control uses explicit type suggestions and a default maximum level of
255. The beta creates entries with a maximum of zero, which excludes
positive-level NPCs. The fixture included 36 entries with reversed level
ranges. Those remained visible and unchanged. Correct the range before
editing such a row. This comparison covers NPC lists. Bot AI and the
full spell definition editor have separate checks.

### NPC emote comparison

The [comparison](../../utils/control/smoke/compare_npc_emotes.py) checked
the Valorith beta HTTP response against six HS Control pages on matching
isolated fixtures. All 2,654 lines matched by ID, group, event, delivery
and text. All 17 result lists matched the beta editor's filtering rules,
including nine events, four delivery types, two text searches, a numeric
fragment and an exact group. One stored row used event 9, outside the
supported 0–8 range. The list displays its numeric value. HS Control
requires a supported value when editing the line.

The controller returned 10,831 NPCs in all 1,522 populated groups over
1,687 pages. NPC IDs, names and distinct lowercase spawn zones matched
an independent join on the beta fixture. The largest group had 321 NPCs.
The group view links to NPC rows. Stored spawn points cannot establish
where a quest will spawn an NPC.

Both tools created, changed and removed synthetic lines. HS Control
suggested available IDs without reserving them. The read-only token could
not save a draft. Invalid event, delivery, zero group and oversized text
each failed with 422. Two drafts used the same published row. The first
was submitted, approved by a separate operator and published. The second
failed validation with 409 and was abandoned. The reviewer approved the
revert separately. Both publications appeared in the audit log and
triggered the NPCEmotes reload. The group's spawn line stayed unchanged.

The [game check](../../utils/control/smoke/gui.md#npc-emote-acceptance-check)
hailed two quest-spawned NPCs sharing one group. Both delivered the original
greeting while the edit was in draft, then the published greeting with
literal percent, target name, plural class and NPC name. Both delivered
the original again after the revert and after restarting the cluster.
The first three checks used the same zone without a repop. Eight client
assertions passed. A missing Lua hand-in module initially stopped the
fixture hosts. We loaded the staged module and recovered both through
HS Control before testing.

### Operator documentation

The Chromium run checked all 45 chapters, three tables and seven code
samples. Navigation, search, history and direct links passed without
API requests. The three new Lua examples ran with simulated bindings.
This covers operator reference access, not live quest behavior.

The beta routes `Doc` and `DocLayout` request a page list and pages
under `/api/v1/doc`. The downloaded server registered no such route.
HS Control packages the [guide](management.md#operator-guide) with
the build. The quest sections cover attachment, conversation, testing,
event fields, return values, dialogue markup and prepared statements.
The [browser comparison](../../utils/control/smoke/compare_guide_browser.mjs)
checks each chapter against the source documents, tables, fenced
examples, direct links, history, search and absence of API writes.

### Asset comparison

Run `node --experimental-strip-types utils/control/smoke/compare_assets.mjs BETA_SOURCE`
with the build's Node runtime. The December 20 run indexed 7,681 preview
names from the beta metadata. No downloaded client artwork is distributed.

* The 731 races included 133 without images and 3,386 appearances.
  Membership matched for all 465 zones with and without globals. The
  comparison checked 1,697 model location strings, 21 combined searches
  and all 670 beta alias searches with the optional names file.
* The 2,913 item models include seven previews above the beta ID limit.
  The slot and type maps covered 20 and 60 groups. The intersections with
  the beta gallery contained 1,577 and 4,219 group memberships.
* The 110 player, 613 emitter and 659 spell clip names were indexed.
  Of 30,844 spell tuples, the comparison found names for 454 available
  clips. All 146 available nimbus IDs matched.

The beta's `internal/assets/spire_assets.go` downloads a separate
[preview archive](https://github.com/EQEmuTools/eq-asset-preview/releases/tag/v1.0.2).
We checked the SHA-256 of `build.zip` against release metadata
(`7dbe3470bd3076d5ad2b73027509a525f6346983c2b4e47643b17382275eabc3`).
In system Chromium, [the playback check](../../utils/control/smoke/compare_clips.mjs)
loaded the original H.264 files from disk. Every one of the 1,382 clips
played muted and loop-enabled in manifest order with no upload requests.
Separate synthetic VP9 clips tested pause, resume, dialog playback,
zero and three second start times, invalid media, reset and name filtering.

[Race browser checks](../../utils/control/smoke/compare_race_browser.mjs)
verified all 731 IDs, 16 playable labels, all zone counts, global inclusion
and exclusion for three representative zones, restored selections and the
manual fallback when the clipboard was unavailable.

[Model browser checks](../../utils/control/smoke/compare_model_browser.mjs)
matched 2,913 item frames and 3,386 race frames in each of two sheet sizes
against the beta manifests. All 48 sampled thumbnails and enlarged views
matched the corresponding sheet pixels. The disposable cluster's 145,149
published items produced 5,918 model IDs. The endpoint matched independent
filtering for all 23 slots, 56 stored types, a combined name/slot/type
query, mixed case, numeric IDs and literal percent and underscore searches.
The model maps and images stay local. A matching database ID need not
have artwork.

### Icon comparison

Chromium loaded 222 authorized client sheets and checked all 7,992 icon
positions, then compared every page of the 20 slot groups and 60 type
groups to the beta mappings intersected with those positions. The
[comparison script](../../utils/control/smoke/compare_icons.mjs) checked
that no write requests occurred. No client files are packaged. Local
availability determines which icons can be displayed, including empty
frames. The beta uses a hosted sprite. This test checks matching IDs and
filters, without claiming that the hosted artwork is pixel-identical.
With the optional beta `item-icons-map.json` manifest, the same run
matched all 9,025 catalog IDs. Of those, 7,516 had a local frame and
1,509 showed a missing artwork label.

Synthetic browser checks covered column order and color samples, missing
images, PNG and DDS duplicates, name search, reset, restoring URL filters
and optional map selection. Both schema layouts checked the published
metadata lookup, including name filtering with literal wildcard characters.

### Model relationship comparison

A fresh isolated beta returned 207 models from `GET /api/v1/models`.
[The comparison](../../utils/control/smoke/compare_models.mjs) checked
all 41 selectable models, their table names and all 5,899 nested paths.
The longest path has 13 links. HS Control derives the paths locally
from 140 direct links and stops after including a return to an ancestor.
Chromium verified model switching, path selection, filtering, cycle termination and empty results. The metadata contains no account or character records. This is separate
from the live Hailstone editor's incoming and outgoing table references.

On December 24, 2026, the same comparison was repeated against the v6.0.0
release source at commit `5161f5c66c86df90258bb403f4d299a17a4735ae` by
capturing the exact `models.GetModels()` and `GetModelNames()` response shape.
It again matched all 41 relationship models and 5,899 paths among 207 models.
The source-pinned comparison passed; browser interaction evidence remains the
earlier packaged Chromium run.

To repeat, save the endpoint's JSON response locally and run
`node --experimental-strip-types utils/control/smoke/compare_models.mjs MODELS_JSON`
with the dashboard build's Node executable.

### Expansion comparison

The beta's `query/expansion-stats` and HS Control's `expansion-stats` returned
identical grouped counts on two isolated installations. All 20 tables,
including empty results, matched. In packaged Chromium the 27 beta columns
matched by name and position and all 540 cells agreed, including zeroes.
The beta API also returned expansion IDs 70 and 99. HS Control displayed
both additional columns and all 40 of their cells matched the data.

To repeat, save the two aggregate HTTP responses as local JSON, start
the dashboard mock on loopback port 33107 and set `PLAYWRIGHT_CORE` to
the local module path. Run
`node utils/control/smoke/compare_expansions.mjs BETA_SOURCE BETA_JSON HS_JSON`.
The [comparison](../../utils/control/smoke/compare_expansions.mjs) reads
the beta's names and replays the HS response in the packaged UI.
HS Control intentionally limits discovery to supported Content tables.
Private and custom schemas are outside this stock Hailstone comparison.

### Calculator comparison

Run `node --experimental-strip-types utils/control/smoke/compare_calculators.mjs BETA_SOURCE`.
The [comparison](../../utils/control/smoke/compare_calculators.mjs) reads
beta source constants and checks the seven calculator operations against
HS Control. On December 24, 2026, the v6.0.0 comparison passed for all 136
mask entries, the three equipment pairs, 57 ability IDs and the beta's 53
parameter positions across 15 configurable abilities. It models beta
operations without executing beta JavaScript. It checks named-field count
deltas against Hailstone's editor schema: beta ability 4 has eight
parameters while Hailstone adds range as a ninth; beta ability 11 has four
parameters while Hailstone exposes attacks, maximum range, hit chance, damage
and minimum range. Ability 37 has two stored parameters in both editors, but
Hailstone uses the level as the flee threshold while beta presents level as
the enabled ability value and puts flee threshold and chance in parameters.
Ability 41's beta parameter is now exposed by the HS editor, but its level
alone controls Hailstone's allow-tank behavior. Ability 51 has the same count
but beta orders parry before block while
Hailstone's server metadata orders block before parry. These differences are
explicitly asserted by the comparison and are not a claim of exact editor
parity. Unknown bits survive edits. Augment types 18, 19 and 22 use beta
labels. Hailstone retains its server-specific Type 31 Test bit; beta v6.0.0
lists types 1–30, and its Types 1–30 preset excludes that extra bit. Full
unsigned masks remain accepted.

Focused current tests passed 10/10 in `bitmasks.test.ts` and
`abilityTools.test.ts`; `npm run check` reported zero diagnostics. Existing
packaged Chromium checks covered the paired and independent inventory slots,
combined Rain of Fear mask, all three beta presets, live ability edits,
round trips, invalid input recovery and group counts. I could not repeat those
browser interactions against the current UI because this checkout has no
resolvable Playwright Core module. A current Chromium component harness then
verified the ability 37 labels and warning, and edited its level and first
parameter while checking the exact generated code. The ability 37 runtime
semantic difference and ability 4, 11, 41 and 51 schema differences remain, so
the matrix row stays Partial.

On December 24, a source review caught a false ability 37 parameter-count
delta: `zone/npc.cpp` declares two stored fields, `Health Percentage` and
`Chance`, but the calculator had left them unnamed. The editor now displays
those fields and labels level as the Hailstone flee HP threshold. `zone/fearpath.cpp`
confirms gameplay uses the level value; no current gameplay call reads those
two parameters. The v6 comparator now reports only the real parameter-count
deltas for IDs 4, 11 and 41, and separately retains the ability 37 runtime
semantic difference. Qwen4 generated a focused test for the two labels and
exact code round-trip. The source-pinned comparator passed, Svelte diagnostics
reported zero issues, the focused ability tests passed 6/6, and the production
build succeeded with its existing large-chunk advisory. A temporary loopback
Chromium harness verified field rendering, the warning and edits that produced
`37,21,80,42`; its files and browser profile were removed afterward. Claude's
independent follow-up failed before review with DNS `EAI_AGAIN`.

The follow-up ability 41 source pass found a second display gap: beta labels a
stored parameter for the allow-tank setting, while Hailstone gameplay uses
only the level as its allow-tank flag. The HS editor now exposes the beta field
and warns that its value is preserved for code compatibility but ignored by
Hailstone's hate-list check. Qwen4 generated a focused round-trip and level
separation test; the updated comparator expects count deltas only for IDs 4
and 11. The source-pinned comparator passed with those two deltas, the focused
ability tests passed 7/7, Svelte diagnostics remained clear and the production
build succeeded with the existing chunk-size advisory. Chromium verified both
ability warnings and generated code after editing ability 41's parameter to
produce `37,20,75,42^41,1,0`. Both temporary files and the browser profile were
removed.

### Alternate currency comparison

Two isolated MariaDB installations started with no player accounts or characters.
The beta and HS Control both counted 53 synthetic balances worth 8,589,936,018
units. All 52 rows returned by the beta matched by character ID and amount.
Its list joined to existing characters. HS Control also showed the 53rd row
as missing, distinguished the deleted character and returned the active
character’s saved balance through Player storage.

After a controller restart the HS Control replacement preview identified two
overflows among four overlapping balances. The beta rejected the same merge
with HTTP 409 and retained the original usage. A sum of exactly 4,294,967,295
passed the boundary check. With a second target, the preview reported two
overlaps and no overflow. The beta initially refused the write because its
audit schema was empty. After `spire:migrate` in the disposable beta installation,
it moved 53 balances, updated 133 tasks and recorded one audit event. SQL
confirmed 12,884,903,319 units on the target. Both original sets of balances
remained unchanged on the HS Control side.

HS Control only previews replacement. For individual adjustments the beta
applied 0 → 37 → 25 → 0 immediately and rejected a stale add with HTTP 409.
HS Control queued the corresponding changes for a synthetic character.
Three client reconnects and camps with migration 42, strict delivery and
enforced leases produced the same saved amounts. The final zero removed
the row. Replays returned the same receipt, a stale request returned 409,
and three applied receipts matched three queue audit entries. Restarting
the disposable cluster with delivery enabled and enforcement disabled
refused admission and left the balance and history unchanged. Restarting
with delivery off and the default lease and unit modes restored allowed
another login and camp. The balance and three receipts remained unchanged.

These checks verify persisted state across real client sessions. They
do not establish the amount displayed by a particular client UI. Delivery
uses the token mapping captured by the acquiring zone. Drain and reload
all hosts together before changing that mapping.

### Inventory slot mapping and edit guards

HS Control uses the beta's dense public possession IDs 251–350 for the ten
general bags and their ten displayed children. The World handler translates
those IDs to EQEmu native IDs using the native 200-slot parent stride; for
example, 251→4010, 260→4019, 261→4210, 294→4813 and 350→5819. Inspection
returns the possession mask as a decimal string, and the dashboard hides
disabled parent and child slots. Move, remove and item edits enforce the mask,
actual bag capacity and item fit before changing the inventory. Unsigned
World→Zone fields are range-checked before narrowing.

Focused C++ regression coverage includes the public/native boundary mappings,
disabled possession bits, short bags and oversized unsigned fields. A
clean-ccache build of the regression target, World and Zone completed, and
`live_command_limits_test` passed. Live client acceptance for inventory
move, remove, set/update and relog persistence is recorded below; beta parity
for multi-item transaction behavior and forced-failure behavior remains open.

The first authenticated runtime attempt exposed a World/Zone contract mismatch:
Zone emitted `cursor_locked` and decimal `possessions_mask`, while World still
required the earlier five-field response and HS Control consequently returned
neither field. World now validates the seven-field response, requires a boolean
cursor-lock state and parses the mask as a complete, non-overflowing uint64
decimal string. `live_command_limits_test` covers the maximum, overflow,
signed, malformed and empty mask cases. World and Zone rebuilt together in the
Ubuntu 24.04 container and the focused test passed. The container source mirror
had fallen behind the checkout, so the directly affected World, Zone, shared
helper, test and HS Control changes were synced into its private `/tmp` build
tree before installation to the disposable runtime; this fixed the previous
stale-binary test result.

Authenticated client acceptance now passed against the disposable cluster:
inspection returned the decimal mask; an enabled empty bag child accepted
set, update and remove; a carried item moved from slot 23 to 28 and back; the
full inventory snapshot matched afterward; and a clean client camp/relogin
retained the original snapshot. The default-off
`Zone:EnableHailstoneLiveActions` rule was enabled only in the disposable DB
for this test, then its exact prior row was restored and the cluster restarted.
The earlier test harness left one fixture after misreading the successful API
response; that item was removed from child 291, and an inspection comparison
confirmed the remaining inventory exactly matched the pre-cleanup snapshot.
The disposable health endpoint returned `ok: true` after restoration. The
initial 409 (the inspection consumed its one-use selection) and the default-off
refusal made no inventory change. A harness response-shape mismatch followed
one successful fixture write; that residual fixture was later removed and the
remaining inventory compared with the pre-cleanup snapshot.

Qwen4's focused review call timed out at the local endpoint, and the Claude
review command returned no usable response. Neither is counted as an
independent review. Beta parity for multi-item transaction behavior,
forced-failure/reconnect behavior and broader live operational workflows
remains open.

Source review also found a separate high-impact existing barter rollback risk.
World routes a purchase request to the buyer's zone and failure/completion
messages back to the seller's zone. Buyer checks run before insertion or debit,
but the seller-zone failure handler still credits the buyer and removes the
sold item when it can find that buyer. On a same-zone inventory insertion
failure, the buyer zone credits money before any debit and the seller-zone
handler may credit it again and remove a matching pre-existing item. For a
cross-zone purchase the seller zone cannot find the buyer to undo the buyer
zone's change. Stacking may also mutate an existing stack before a later
placement failure.
The seller's compensation-space check also dereferenced an empty inventory
slot after counting it when the available count was still insufficient; a
null guard now prevents that crash.

After buyer insertion and debit succeed, a seller-check failure was previously
assigned to `action` instead of `sub_action`; that route was corrected, then
changed to `Barter_FailedAfterBuyerMutation` to avoid guessed compensation.
The buyer's pre-mutation checks use the distinct
`Barter_FailedBeforeBuyerMutation` result. Insertion, debit and seller-check
failures after buyer mutation use `Barter_FailedAfterBuyerMutation`, which
does not enter the old rollback handler that refunds money and removes an item
by ID. The separate local barter path still removes seller items before all
replacement insertions are confirmed. A durable, idempotent cross-zone
transaction design and failure/retry coverage remain necessary before
retirement.

The internal `Barter_FailedBeforeBuyerMutation` distinction is covered by
`BarterProtocolTest`, which passed 1/1. The full Zone target also rebuilt
successfully in the disposable Ubuntu 24.04 container. That latest Zone binary
was not installed or live-tested; the running disposable cluster remains on
the previously verified inventory build.

The buyer-side post-mutation failure path has since been narrowed away from
the old guessed rollback. Insertion failures no longer add the purchase price
before it was debited, and now use internal result
`Barter_FailedAfterBuyerMutation`; a debit failure and a seller validation
failure after buyer success use the same result. World reports the failure to
available participants without refunding a full amount or deleting an item by
ID. This avoids double-refunds and deleting a pre-existing matching stack in
those paths. It does not make barter atomic: a partial insertion or failed
seller validation can still leave buyer and seller state inconsistent, and a
durable transaction journal with exact, idempotent compensation remains
required. A source regression was added for this routing and compensation
exclusion; the handler also emits a server error log with participant entity
IDs, item, quantity and cost for manual reconciliation. The current source
changes have not compiled or run: the retained
`/tmp/hs-parity-container-build` Ninja cache points at `/container-build` and
`/src`, which are unavailable from this session, and Docker access is denied.

On December 22, source review confirmed that the new pre-mutation result is
excluded from the rollback branch, but also exposed why the remaining barter
paths cannot be repaired with a local enum change. Buyer item insertion may
partially mutate inventory (especially stacking or multi-item purchases) before
returning failure. At the time of this review, that path locally refunded the
full cost, and a same-zone World failure route could refund again and remove an
item by ID; the later change above removes that guessed compensation and the
local premature refund, but does not undo partial insertion. Across zones, the
seller zone cannot directly reach the buyer to compensate. A seller validation
failure after buyer success also remains a cross-zone inconsistency risk. These
outcomes require a transaction protocol that records exact mutations and
supports durable, idempotent compensation; until then barter remains a
state-safety blocker and is not accepted as parity.
Qwen4's review request was denied by sandbox networking (`Operation not
permitted`). Claude's review command produced no response before its 60-second
timeout. Neither is counted as review evidence. The public Valorith releases
page available to the browser tool is stale and only showed v5.7.x; direct
GitHub API access was unavailable. Therefore the already downloaded and
source-checked v6.0.0 remains the current comparison baseline. Recheck the
public prerelease list before retirement to catch a later beta.

In a later host verification attempt, the checkout's `/tmp/hs-parity-build`
reconfigured successfully with `CCACHE_DISABLE=1` after its default ccache
location failed read-only. Extracting individual commands revealed that the
first direct test translation-unit compile used the wrong working directory;
rerunning from the build directory compiled `tests/main.cpp` and linked the
tests binary. `BarterProtocolTest` passed 2/2. Its source regressions verify
that pre-mutation failures bypass rollback and post-mutation failures do not
guess at refunds or remove items by ID. A direct WorldServer compile initially
used a stale zone PCH and failed with duplicate declarations and missing enum
values. Rebuilding that PCH exposed the current enum, and
`zone/worldserver.cpp` compiled. The normal four-job Zone target then rebuilt
all 200 steps and linked `bin/zone` successfully. These are host compile and
source-regression results; the binary was not installed into a disposable
runtime and barter was not live-tested. Docker remains inaccessible from this
session. Qwen4 review was again refused by sandbox networking (`Operation not
permitted`); Claude returned no review text within its 25-second wrapper call.
Neither is counted as independent review.

The first host-built Zone binaries were rejected by the Ubuntu 24.04 container
because they required a newer glibc. The disposable server was restored to its
previous binaries and both zone hosts became ready again. The current parity
build completed inside the container using a private `/tmp` build directory;
the checkout's shared `build/` and production database remain untouched. The
container was restarted on the rebuilt runtime, and all disposable services
recovered with MariaDB alive and health `ok: true`.

## Before retirement

1. Inventory actual schedules, integrations, client downloads, external API users, historical records and required workflows privately. Record any accepted exclusions explicitly.
2. For each required workflow, reproduce the outcome on disposable data with both tools. Check permissions, stale edits, audit history, failure recovery and persistence across restart. For player changes verify ownership and atomicity, including duplicate requests and a reconnect during the operation.
3. Rehearse a clean install, upgrade and rollback without relying on a running Spire service. Preserve the legacy migration path for existing installations. Check supervision, setup scripts, exposed ports, health checks, backups and the dashboard status indicator.
4. Keep a restorable copy of configuration, schedules, data and binaries. Verify login, zoning, saving and recovery with Spire stopped in rehearsal before considering removal on the target server.

## December 23 continuation: barter failure containment

The World-side failure handler no longer attempts to refund currency and remove
an item by ID for `Barter_FailedBuyerChecks` or
`Barter_FailedSellerChecks`; those legacy results can arrive from a mixed
version peer after buyer mutation. It now handles
`Barter_FailedAfterBuyerMutation` and `Barter_SellerCouldNotBeFound` through a
manual-reconciliation log and tells any connected participants not to retry
until an administrator checks both inventories and balances. The buyer-side
insertion path no longer applies the old pre-debit refund. This avoids the
known guessed-compensation paths, but leaves possible partial buyer insertion,
unpaid seller, or buyer debit/item inconsistencies unresolved. Barter remains
blocked on a durable cross-zone transaction journal with exact mutation
receipts and idempotent recovery.

The regression was updated to reject the unsafe rollback calls and cover the
pre-mutation message, seller-missing and no-retry paths. Qwen4 reviewed the
current source excerpts through the authenticated local endpoint. Its primary
finding, partial nonstackable insertion before failure, matches
`PutItemInInventoryWithStacking` and the current loop. It also correctly caught
the missing explicit result-56 case; that was fixed. Qwen4's other claims were
checked separately, including a stackability assertion that is not established
by the supplied code. The Qwen wrapper remains misconfigured (HTTP 400), so
this review used a direct local authenticated request. Claude's independent
review timed out after 180 seconds and provided no usable findings.

The host test target rebuilt and `BarterProtocolTest` passed 3/3, including
source checks for pre-mutation item creation failure, post-mutation compensation
exclusion, same-zone deduplication, both-zone failure delivery, seller-offline
fallback and name validation. World and Zone targets rebuilt successfully in
the disposable Ubuntu 24.04 container. Their binaries were atomically installed
after preserving rollback copies, and the disposable World and both zone hosts
restarted. The post-restart status reported them ready with zero restart
counts, and the mapped loopback HS Control health endpoint returned `ok: true`
for build `dd4b0765bfc6-dirty`.

The failure router now delivers a failure to each online participant's zone,
once when both share a zone and instance. If the seller disappears before the
buyer-complete packet can be routed, World sends it to the buyer's zone, where
seller identity is checked before any seller mutation and the existing
seller-missing failure is returned. Failure receivers verify entity IDs
against participant names before messaging clients, avoiding a cross-zone ID
collision being treated as the other player. Qwen4 independently checked this
route and confirmed no loop or duplicate state mutation in these paths. The
manual-reconciliation path remains necessary for any failure after buyer
mutation.

A synthetic `playprobe` to the documented isolated bridge gateway and mapped
login port could not connect. The test `.env`'s `SERVER_ADDRESS` was confirmed
not to match that authorized gateway; automatic review rejected retrying
against that different destination, so no test credentials were sent there.
Client login, zone entry and camp after these binary updates remain
unverified. The cluster is still disposable and Spire retirement remains
blocked.

Qwen4 proposed a durable journal with a transaction identity, prepare and
commit states, per-mutation idempotency records and recovery that resumes or
releases reservations. Treat this as a design lead, not an accepted protocol:
its suggestions for forward recovery, transaction identifiers and mutation
logging have not been checked against the database role/ownership model,
existing strict transaction API, inventory persistence behavior, or mixed
version boundaries. No journal schema or behavior is implemented yet.

A source-constrained follow-up confirmed that each World message runs in its
own Hailstone DB unit on the receiving zone's connection; the unit gathers
character participants, checks their leases at commit, and rolls back its SQL
writes as a group. The buyer and seller mutations therefore commit in separate
units across the network. Qwen4's revised proposal still had the seller zone
write the buyer's inventory, which violates this ownership boundary; it is
rejected as written. A valid design must keep every player write on that
character's owning zone and atomically persist that side's journal transition
with the mutation. It also needs exact item escrow/slot reservation, a way to
abort and restore in-memory inventory after a failed unit, and a commit-aware
response path so clients do not receive success before the unit outcome is
known. These primitives and their cross-zone recovery tests are not present.

### December 23: optional live actor health detail

The read-only Zone Map snapshot now accepts an explicit `health=true` option.
The WebSocket feed requests this extension and selected NPC/pet markers show
current and maximum HP. The existing default `GET live/positions` response
retains its 17/18-field actor tuple; extended rows append one bounded object (or
`null` for players and corpses), and the server rejects malformed or
out-of-range health values. Changing the cursor schema forces a full baseline.
This remains snapshot inspection only: Spire's full live inspection fields,
NPC/corpse actions, actual corpse loot, terrain-backed placement and broader
Play interactions remain open.

Svelte diagnostics reported zero errors and warnings; the two focused map suites
passed 13/13, and the production web build succeeded with the existing large
bundle advisory. The `zone`, `hs-control` and aggregate `tests` binaries built
with a writable ccache directory. `live_positions_delta_test` and
`player_inspect_api_test` passed, along with `ZoneHostClusterTest` 18/18,
`HsHostProtocolTest` 12/12 and `HsControlRoutesTest` 2/2. Database-dependent
tests were skipped by the runner. The current `zone` and `hs-control` binaries
were installed only into the disposable control cluster after preserving the
previous binaries and web bundle under `/tmp`; their SHA-256 hashes match the
build outputs. The container reports MariaDB healthy, HS Control listening on
its private container interfaces, the node-control link connected, and both
zone hosts ready. The host-side mapped-port probe was not reachable in this
command context, and no client session supplied a live NPC/pet snapshot, so
live feed and visible HP acceptance remain unverified.

The complete current web source was also built in the disposable build tree:
Svelte diagnostics reported zero errors and warnings, Vitest passed 587/587 in
89 files, and Vite produced the production bundle with its existing chunk-size
advisory. The in-container C++ build completed 86/86 targets. Qwen4 was
requested as the primary reviewer, but its configured wrapper returned
`Operation not permitted` before producing a review. Claude's diff review was
still running at this ledger update and is not counted. Earlier Qwen4 and
Claude findings on this feature were addressed and independently checked in
the source in this turn history; this new runtime install does not establish
Spire parity. Continue with authenticated live actor-feed acceptance and the
remaining inspection, action, loot, placement and Play workflows.

### December 23: v6 live-inspection contract audit

The v6 `GET eqemuserver/live-inspect` route is an on-demand, read-only
snapshot for selected NPCs and NPC corpses. Its selection includes zone,
instance, actor ID, kind, token and name; player corpses are excluded. The
response includes actor kind, editability, coin denominations and bounded item
entries with index, item ID, display name, icon and charges. HS Control's
existing `POST players/inspect` is player-only; the live-position feed, even
with HP, does not provide NPC or corpse loot. These are separate capabilities,
not parity.

The read-only `GET live/inspect` route is now wired through its own host request
and zone-thread callback. It revalidates actor kind, ID, per-object token and
name at the point of reading, refuses player corpses, and returns a capped
coin/item snapshot. The response is bounded to 256 loot entries and 64 KiB.
The route has its own `live.inspect.read` permission, separate from edit access,
and is not part of the polling feed. The Zone Map selection panel exposes the
snapshot button to authorized operators. Runtime acceptance and retirement
gates remain open.

To close the stale-selection prerequisite, live NPC, pet and NPC-corpse rows
now populate the beta-compatible actor token slot. Each `Mob` object receives
a process-unique, randomly seeded incarnation token at construction, so an
entity ID or allocator address reused by a later object does not inherit the
old token. The token is exposed in the Zone Map actor details and accepted by
the HS Control live-row validator. Legacy rows with token zero remain valid,
while player corpses and clients carry no NPC inspection token. The token is
an identity check, not an authorization credential. The owner-thread inspect
callback compares it with the current actor before returning loot.

The focused C++ build completed for `zone`, `hs-control` and `tests`; the
player-inspection and live-position delta executables passed. The focused
frontend suites passed 13/13 and Svelte diagnostics reported zero errors and
warnings. Qwen4's focused review identified pointer-address ABA as a defect in
the first draft; that draft was replaced with per-object tokens. Qwen4 follow-up
requests on the corrected excerpts returned empty completions after exhausting
the output budget, so the corrected design has no completed external review.
Claude's review command timed out after 180 seconds. Live acceptance of token
stability across spawn/despawn and reuse is not yet performed.

The v6 live-inspection route received another local hardening pass: HS Control
now rejects extra fields and negative/out-of-range kind values in zone-host
snapshots, maps invalid selection and invalid loot statuses explicitly, and the
host preserves those status results across the zone-thread reply. The focused
host build and `player_inspect_api_test` pass after these changes. This remains
source and unit-test evidence only; the container service was not reachable
from this shell because Docker socket access was denied, and no positive live
NPC/corpse loot snapshot has yet been captured. Qwen4's review invocation again
failed before sending (`Operation not permitted`); Claude's review request is
still pending and has not been counted as evidence.


The Zone Host live-inspection wire-path audit found the final runtime blocker: `HostLinks::Request` injects an `op` property into the JSON body, while `ClusterOps::OnZoneLiveInspect` previously rejected that field as unknown. The handler now requires the exact `zone.live_inspect` operation and allows it in the envelope whitelist. The focused test now sends the real operation field for success and invalid-kind cases, and rejects a missing operation. `ZoneHostClusterTest` builds and passes 18/18. Runtime acceptance is still pending: in this turn the Docker socket and local HS Control port were inaccessible from the shell, so the disposable service could not be restarted or exercised. Qwen4 and Claude review requests were attempted; Qwen's LAN endpoint returned `Operation not permitted` and Claude did not return within the command wait, so neither is counted as a completed review. Spire remains installed; parity and retirement gates remain open.


### December 23: disposable live-inspection acceptance

The request-envelope fix was built inside the Ubuntu 24.04 disposable server container with `hst-build zone`; the host-built binary could not run there because the host glibc was newer. After atomic installation and a server-container restart, HS Control health returned `ok: true` and both zone hosts registered ready. A synthetic client logged in with the authorized local client assets and entered the disposable test zone. With `Zone:EnableHailstoneLivePositions` temporarily enabled and Rules reloaded, the authenticated live feed returned 162 actor rows, including 159 NPC rows. `GET live/inspect` returned 200 with `status: ok` and `editable: false`; the selected NPC had an empty item list, so this confirms the live dispatch and empty-loot projection, not a non-empty item payload. Reusing its ID/kind/token with a changed name returned 409 `stale_selection`. Cleanup restored the stored rule to `false`, reloaded Rules, verified the value, and revoked the temporary owner token (DELETE 200). `ZoneHostClusterTest` remains 18/18. Qwen4 reviewed the handler and tests and found no concrete defect; Claude's independent review is still running. The non-empty live NPC/corpse loot fixture, broader beta workflows, full isolated retirement/rollback rehearsal and Spire removal remain open.


The request-envelope test now also supplies a mismatched operation string and requires a bad-request refusal. The focused `ZoneHostClusterTest` rebuild passes 18/18 after this addition. The disposable cluster's supervisor reports every configured process ready, both zone hosts included, and `/api/v1/health` remains `ok: true`. Qwen4's concise review completed with no concrete defect. Claude's independent request terminated with an API DNS error (`EAI_AGAIN`), so no Claude finding is available.


### December 23: corpse acceptance follow-up

A disposable combat-probe attempt did not produce a confirmed zone-in: its captured output stopped at world authentication. During the same window the host feed exposed a kind-3 corpse selection, but `GET live/inspect` returned 409 `stale_selection` before any loot projection was returned. The temporary feed rule was again restored to `false`, Rules reload returned 200, the stored value was verified, and the temporary token was revoked. This is evidence that the stale-selection refusal path ran, not evidence that the probe created that corpse or that corpse loot was read. Qwen4 traced the refusal to the owning-zone token/name recheck and suggested an actor-token comparison as the discriminator; source confirms that check. A successful non-empty NPC/corpse projection and authenticated client combat/zone-in remain open.


### December 23: disposable crash-triage recovery rehearsal

The disposable crash list returned HTTP 200 with 22 existing rows. A single `SIGSEGV` was sent to the ready `zonehost-1` process inside the isolated server container. HS Node restarted that host with a new PID and restored `host_ready`; the other supervised processes remained running and ready. The crash list then contained one new `zonehost-1` event with `kind: crash`, `signal: 11`, and `state: open`. HS Control health returned `ok: true`, and the temporary owner token was revoked (DELETE 200). This verifies local structured crash ingestion, list visibility and zone-host service recovery for one synthetic signal. It does not test crash-loop exhaustion, world attribution for a zone-thread fault, stack symbolication, alert delivery or retirement rollback.


Qwen4's follow-up source review noted that `hs-node` includes a tick-page projection only after `SIGKILL`; it does not include that projection on `SIGSEGV`. Source inspection confirms the condition. Ordinary crash records still retain the signal and may carry a zone breadcrumb, and the public list projects the sanitized zone and signal fields while keeping raw detail private. This is a Hailstone watchdog-diagnostic limit; no beta source evidence currently makes tick-page data a required crash-triage field. Claude's independent check again failed with API DNS error `EAI_AGAIN`.


The same synthetic event was then exercised through crash triage: `POST crashes` resolved it at revision 1, the refreshed event was reopened at revision 2, and a final resolve left the test event closed at revision 3. Each decision returned HTTP 200 and used a fresh `before` row; each temporary token was revoked. No other crash row was selected or changed.


### December 23: World zone-start envelope fix

Source tracing of the refused `POST zones/qcat/start` request found that
`WorldLink::Request` adds `op` to the body, while the World handler required
exactly three fields (`zone`, `instance`, `confirm`). The shared protocol now
validates the four-field envelope, exact `zone.start` operation, canonical
zone name, explicit confirmation and integer base instance zero (signed or
unsigned); it rejects wrong/missing operations, negative or nonzero instances,
false confirmation and extra fields. A protocol regression case covers these
acceptance and refusal cases. `HsControlProtocolTest` passes 16/16, and
`git diff --check` is clean for the patch.

The World target built successfully inside the Ubuntu 24.04 disposable server
container. Its binary was staged and atomically installed into that disposable
runtime, then only the disposable server container was restarted. Health
returned `ok: true`, and the supervisor readiness check passed for all six
configured processes, including both zone hosts. The end-to-end zone-start
call is not yet verified: the stack's first owner account was provisioned by
an interactive name that is not present in repository configuration, and the
conventional smoke account `probe_owner` does not exist. No account or token
was created or changed. Complete authenticated start/status/restart/stop
acceptance after identifying the existing synthetic owner through the
authorized local operator remains open. Qwen4 could not be reached from this
shell (`Operation not permitted`); Claude failed with API DNS error `EAI_AGAIN`.
Spire remains installed and parity/retirement gates remain open.


### December 23: disposable zone lifecycle acceptance and start audit

The first authenticated start attempts after the initial build still returned
`refused`. Investigation showed that the disposable container builds from
`/tmp/hs-spire-source-v2`, not this checkout; those builds had compiled stale
source. Only the protocol and World files needed for this workflow were copied
to the isolated mirror before rebuilding. With the updated World binary,
`POST zones/qcat/start` returned 200 with a World boot ID and `starting`;
host 1 then reported the zone active, empty, non-static, with a control token.
The first confirmed restart returned 202 `starting`; polling observed the
zone active under a fresh token. A token-bound confirmed stop returned 200 and
the following status was `inactive`. No player was present. Each temporary
owner token was revoked.

Claude's focused static review identified that a host-capacity failure had
been returned by World with envelope status `Ok` and body status `unavailable`,
which could make HS Control report false success. World now refuses that
request, logs the reason, and returns a message. Duplicate starts during zone
boot report `starting`. Refusal bodies include operator-readable messages.
HS Control now records a final completion audit for answered and unknown start
outcomes; the initial audit row is marked `requested`. A final disposable
start/stop cycle on these builds returned start 200, active/empty/non-static,
stop 200 and inactive. The two newest synthetic `zone.start` audit results
were `ok` and `requested`, confirming completion plus intent records. The
temporary API token was revoked. Qwen4's endpoint is reachable, but both
focused review attempts consumed their generation budget without returning a
final review; no Qwen finding is claimed. Claude's findings were checked
against source and the no-capacity response was corrected. The focused
`HsControlProtocolTest` passes 16/16, and the host build completed for World,
HS Control and tests. This closes only the tested zone-start and dynamic
restart/stop lifecycle slice. No-capacity runtime refusal, full retirement and
rollback rehearsal, other beta workflows, and Spire removal remain open.

The current sender now includes the standard actor fields in `zone.start`;
World validates them and attributes the host boot to the operator name. The
legacy four-field envelope remains accepted during rolling upgrades. Focused
protocol tests cover attributed valid and invalid-source/role requests. The
current binaries were rebuilt and restarted in the disposable cluster. A final
actor-attributed start returned 200, status reported an empty non-static
active zone, confirmed stop returned 200, final status was inactive, and the
temporary API token was revoked. `HsControlProtocolTest` passed 16/16 after
the actor validation tightening. The full inventory helper still reports
87 `Partial` components and 5 excluded components (no verified components);
`--require-verified` correctly refuses retirement. Overall parity is not
reached.

Qwen4's final focused review called out the noninteger diagnostic and a
possible callback lifetime issue. The parser now rejects noninteger instance
types explicitly and tests strings and booleans. The lifetime concern was
checked against `hs-control/main.cpp`: the `Services` object outlives the HTTP
server/event loop and its pending callbacks, so the reference is valid. The
standalone protocol target avoids the monolithic runner's missing header
dependency record and passes all 16 tests. The final common protocol build was
loaded in the disposable server; after both zone hosts rejoined, the full six
process readiness predicate passed. The initial immediate post-restart check
ran before all supervisors had reported, and was not counted as readiness.

### 2026-12-23: current-source isolated build follow-up

To avoid the existing `/src` container mirror, a fresh tracked-plus-visible
working-tree source copy was made under `/tmp/hs-spire-current-20261223` in the
disposable server container. It reused the existing vcpkg installation without
changing the mirror. Current-source `hs-control`, `zone`,
`player_inspect_api_test`, and `zone_host_cluster_test` built successfully.
The direct route test passed, and the zone-host suite passed 18/18. The
current-source `world` target also built successfully. This establishes build and focused unit evidence. A later step in this turn staged
these binaries separately, switched the disposable `/server/bin` symlink while
preserving its old target, and restarted World, HS Control and both zone hosts.

Qwen4's authenticated model list confirmed a Qwen4 model was listed. A
sanitized review request for the NPC live inspection/heal implementation was
sent to the configured endpoint and remained pending at this update. Claude's
review request failed before analysis because its API host could not resolve
(`EAI_AGAIN`); no Claude finding is claimed. The Qwen4 review is still
outstanding. Spire parity remains incomplete and retirement is still blocked
by the strict inventory result above.


### 2026-12-23: current-source disposable runtime follow-up

The current-source `hs-control`, `world` and `zone` binaries were copied to a
separate staged directory; the already-built and tested web bundle was staged
there too. The original `/server/bin` target was preserved at
`/server/bin.pre-parity-20261223`. World, HS Control and both zone hosts were
gracefully stopped, the symlink was switched, and those processes restarted.
The supervisor reported them ready, HS Control health returned HTTP 200, and
`routes:dump` listed `live/positions`, `live/inspect` and `live/action`. The
read-only authenticated player roster count was zero; the temporary token was
revoked.

The two live-action rules were confirmed stored as `false`. A temporary write
request first failed because the harness passed the catalog's string ruleset
ID where the endpoint requires a JSON integer; no rule changed on that attempt.
After correcting the request, both rules were temporarily enabled and Rules
reloaded. qcat started as an empty, unoccupied dynamic base zone. With the corrected rule ID type and status field handling, the current-source
feed returned 159 actor rows from host 1, including one damaged ordinary NPC
at final verification. `GET live/inspect` with the required actor name returned
200, `editable: false`, and one loot item. `POST live/action` returned 200; a
subsequent health snapshot for the same actor incarnation showed current HP
equal to maximum HP. An exploratory request to host 2 correctly returned
`unknown_zone`, since cluster status placed qcat on host 1. qcat was stopped
with its fresh boot token through `POST zones/control/stop`, returned 200, and
status verified it inactive. Both rules remain false and all temporary tokens
were revoked. This verifies the current-source live feed, non-empty NPC loot
inspection and NPC heal workflow against the isolated cluster. Qwen4 returned no review text for this request; Claude
failed to resolve its API host (`EAI_AGAIN`). The previous binary symlink remains
available for rollback. The cluster is healthy, Spire remains installed, and
feature parity plus the retirement and rollback rehearsal remain open.

### 2026-12-23: review-driven live-operation hardening

Claude's focused review identified two correctness issues in the current-source
NPC live workflow. `Capture` used strict JSON serialization for actor names,
which could throw on invalid UTF-8, and the outcome audit described an
`outcome_unknown` timeout as though the heal definitely failed. The audit
`result` column is constrained to `ok`, `denied`, `failed` and `requested`, so
unknown outcomes retain `failed` but now carry explicit unknown wording.

A follow-up found that replacing invalid name bytes in the feed could make the
same actor fail the stale-selection name check. Actor names now pass through a
shared UTF-8 replacement helper for both wire output and NPC, pet and corpse
name comparisons. The delta-size check and final legacy/delta serialization use
the same replacement serializer. Regression coverage checks safe serialization,
wire-name matching, and the four heal audit message cases.

The current-source Ubuntu 24.04 disposable build completed for `zone`,
`hs-control`, `live_positions_delta_test`, `live_command_limits_test` and
`player_inspect_api_test`. The live-position delta and command-limit/audit
message executables passed; the player inspection API test passed; and
`ZoneHostClusterTest` passed 18/18. The resulting Zone and HS Control binaries
were installed in the disposable runtime after preserving the previous pair in
`/container-build/parity-before-review-fixes-20261223`. World remained running;
HS Control and both zone hosts restarted, all reported ready, health returned
HTTP 200, and all three live routes remained registered.

Claude confirmed the UTF-8 serialization and timeout-audit fixes, then pointed
out the actor-name comparison edge case; that was source-confirmed and fixed.
Qwen4 initially raised two findings against a partial reading of the cursor
method. Its recheck confirmed both were incorrect: the size check precedes
state mutation, and the full key/value loop detects actor ID changes. Qwen4's
focused review of the serialization and audit fixes returned “Both fixes are
correct.” A later review confirmed the shared raw-name limit and replacement
encoding behavior after the helper implementation and the 43-byte invalid
UTF-8 expansion case were supplied. Claude confirmed there was no remaining
name-expansion defect. A final whole-slice Qwen4 request in this session could
not reach the LAN endpoint (`Operation not permitted`); Claude's independent
whole-slice review was still pending at ledger update.

The final build was installed into `/container-build/parity-current-20261223`
with its prior Zone and HS Control pair preserved in
`/container-build/parity-before-name-limit-20261223`. SHA-256 hashes of both
installed binaries match the tested current-source build. World, HS Control
and both zone hosts report running/ready; HS Control returned HTTP 200 from
its configured listener with the required localhost Host header. The initial
probe to port 8080 was incorrect for this runtime (HS Control listens on
3010), and a probe without the localhost Host header correctly returned 403.
`git diff --check` passed for the in-scope source, tests and ledger. Spire
parity, full beta workflow coverage, and the isolated retirement/rollback gate
remain incomplete.

### 2026-12-23: audited NPC kill action

The existing guarded NPC heal route now supports a confirmed kill action through
the same permission, default-off Rules, audit-intent, owner-zone dispatch and
identity recheck path. The owning zone invokes the standard NPC death handler;
dead, depop-pending, corpse-queued, stale and refused actors do not report a
successful action. Audit events distinguish heal and kill, and timeout responses
say the outcome is unknown so an operator checks the actor before retrying.

Focused C++ checks passed: `live_command_limits_test`,
`player_inspect_api_test`, and `zone_host_cluster_test` (18/18). The web check
reported no errors or warnings, all 589 frontend tests passed, and the
production bundle built. On the isolated disposable cluster, an ordinary NPC
in Qeynos was killed through HS Control and the matching actor incarnation
disappeared from the subsequent feed. The two live-action Rules were restored
to `false`, reloaded, and the temporary owner token was revoked. HS Control
health and both zone-host readiness checks passed after install; the prior
runtime binary/web set is preserved for rollback. This verifies the kill slice,
not parity or retirement. NPC/corpse loot editing, other NPC actions, broader
beta workflows and the full isolated Spire retirement/rollback rehearsal remain
open.

### 2026-12-23: NPC depop action implementation

The Sage live-action route now accepts `depop` alongside heal and kill. It
retains the audited intent/outcome path and owning-zone actor identity check.
The zone calls `NPC::Depop(true)`, which uses the normal despawn hooks and
starts the existing spawn's respawn timer. The Zone Map asks for confirmation
and states the respawn behavior. Focused validation covers the action name,
audit labels and message, route validation, and zone-host forwarding. The
dashboard passed Svelte checks and 589 tests; the C++ `zone`, `hs-control`,
`live_command_limits_test`, `player_inspect_api_test` and
`zone_host_cluster_test` targets built, and the three focused executables
passed (18/18 host tests). The first host test run exposed an unextended
heal/kill-only transport allowlist; that allowlist was fixed and the rerun
passed. Qwen4 reviewed the action and caught the test assertion mistake and
the need for runtime evidence; both were handled. Claude's independent review
timed out, so no completed Claude finding is claimed. In the disposable
cluster, with an empty player roster, both default-off Rules were temporarily
enabled and reloaded. `POST live/action` returned HTTP 200 for an ordinary
NPC; the selected ID/token disappeared from the feed, and separate
`npc.depop.request`/`requested` and `npc.depop`/`ok` audit rows were read back.
The selected actor did not reappear within 45 seconds, so this confirms the
depop and audit path but not the respawn timer. The test zone was stopped, both
Rules were restored to `false` and verified, and the temporary token was
revoked. HS Control health returned `ok: true` and both zone hosts reported
ready. The prior runtime pair and web bundle are backed up at
`/container-build/parity-before-npc-depop-20261223`. NPC movement, actual loot
edits, remaining beta workflows and retirement/rollback stay open.

### 2026-12-23: crash alert and beta workflow review

Rechecked the v6.0.0 beta `Release.vue` and crash list API against HS Control's
crash page and local alert helper. Both expose release-scoped crash lists,
report details, and resolve/reopen controls; HS adds paged release/state search,
audited decision history, and local stack tools. The current-beta browser walk
and representative beta database acceptance remain open, so source comparison
alone does not close this parity row. The bounded local Discord alert helper
passed all six `test_crash_alerts` and `test_crash_delivery` cases, including
redaction, private destination validation, HTTPS retry after 503, and receipt
suppression after success. The dashboard Svelte check reported zero errors and
warnings, and Vitest passed all 589 tests in 89 files. A Qwen4 review attempt
was blocked before sending by sandbox networking (`Operation not permitted`);
Claude did not return a completed independent review. No live webhook or
current-beta browser acceptance was performed. Crash alert destination
management and beta browser acceptance remain open; Spire remains installed.

### 2026-12-23: selected crash log navigation

The selected crash panel now derives the expected local
`logs/crashes/crash_<zone-or-process>_<pid>.log` path from its event, validates
the path component and numeric PID, handles zone instance suffixes, and links
to **Logs**. It explicitly says that the raw file can contain private paths
and is not loaded or transmitted by HS Control. Missing, removed, clean-exit
and forced-kill records can lack this file. The operator guide documents this
availability limit. This gives an operator a direct route to the retained
local report while preserving the API's raw-detail exclusion; it does not
provide Spire's in-page report rendering. `npm run check` reported zero
diagnostics, Vitest passed 590 tests, the production build completed with the
existing large-chunk advisory, and `git diff --check` passed. The browser
walk harness is not installed in the available local Node paths, so the new
detail interaction has only source and helper-test coverage. Qwen4 requests
again failed before review (sandbox network denial, then HTTP 400); Claude
provided no completed review. A trustworthy in-app report view and current-
beta browser acceptance remain open.

### 2026-12-23: event-matched in-page crash report

The selected event now loads its local raw report in HS Control. `hs-node`
assigns a random per-launch ID, passes it to the child process, and persists it
in the abnormal-exit event. The logger uses that ID for a new report filename,
so a reused PID cannot bind an older event to a later process report. HS
Control validates the event ID and report ID, reads only the expected file,
rejects symlinks and non-regular files, and caps the returned text at 1 MiB.
The route requires both `logs.read` and `cluster.read`; the UI warns that
reports may contain private paths. The API anchors lookup to the configured
server directory rather than the service's working directory. Older events
and events without a retained file report that the local report is unavailable.

`crash_report_test`, `stack_transport_test`, and `definitions_api_test` passed
after the configured-root correction; `git diff --check` passed for the
focused files. `npm run check` reported zero diagnostics, Vitest passed 590
tests, and the production web build completed with its existing large-chunk
advisory. The browser walk mock asserts event-matched report rendering, but no
browser harness ran. Claude's earlier independent review found that supervisor re-exec dropped the carried
process's crash ID and stack handoff path, custom process working directories
could put reports outside HS Control's lookup directory, descendants inherited
the report ID, and Windows reader sharing could interfere with the writer.
Source inspection confirmed these findings. The process table now preserves
and validates both IDs against the configured state directory across re-exec;
the supervisor passes an absolute server report directory; the logger captures
and removes crash ID/directory variables before child creation; and the
Windows reader allows concurrent read/write/delete sharing. The reader also
rejects multiply linked report files. The component now ends loading with a
permission error if mounted without both required permissions. Focused
regression coverage now checks event-to-file lookup rooted at a configured
server directory and report ID survival across re-exec. A full container-native
build completed all 461 steps, including the changed `hs-node`, `hs-control`,
and `zone` targets. This was needed because host-built binaries require a newer
glibc than the disposable Ubuntu 24.04 runtime; the failed host Zone start was
recovered using the preserved known-good Zone binary. Qwen4's authenticated
LAN review later completed after correcting the stale helper configuration. It
found a Windows parent-path TOCTOU in the reader; normalized final paths are
now checked at each `root/logs/crashes/file` handle boundary. Qwen4's focused
re-review found no bypass in that chain, though Windows compilation and native
runtime testing remain unverified. Qwen4 also raised a buffer-size concern
that conflicts with the documented API return semantics. Claude's independent
review timed out.
### 2026-12-23: live crash report acceptance

The disposable Hailstone cluster was inspected and updated with the
container-native build. The host build had been incompatible with the
container's older glibc; container-native `hs-node`, `hs-control`, `world`,
`zone`, `loginserver`, and `ucs` now match the staged artifacts by byte
comparison. The supervisor re-exec hash matched the staged binary, all six
services came up ready, and the HS Control health endpoint returned `ok: true`.

Before fault injection, the authenticated player roster returned zero rows.
A short-lived owner token was revoked immediately after the check. With core
dumps disabled for one disposable Zone Host, a controlled SIGSEGV produced a
matching crash event and a nonempty local report with mode 0600. HS Control's
authenticated event-matched report endpoint returned `available: true`, 230
bytes, and `truncated: false`; the temporary token was revoked immediately.
The Zone Host restarted and all six services remained ready with health `true`.
Report contents were not copied into logs or shared output. The CMake web
target then passed Svelte diagnostics (0 errors/warnings) and all 590 Vitest
tests, emitted a manifest matching the native HS Control build, and was
installed in the disposable runtime with a preserved prior bundle. After the
HS Control restart, the dashboard entry and health endpoint both returned
HTTP 200. This is HTTP-level asset acceptance, not a browser interaction
walkthrough. The report panel now also distinguishes a retained empty file
from a missing report. Windows compilation/runtime and general Spire parity
remain unverified. Spire remains installed and the isolated
retirement/rollback rehearsal remains open.

### 2026-12-23: scheduled restart recurrence and downtime

In the same empty disposable cluster, an enabled weekly UTC restart schedule
targeted only `zonehost-1`. Its due occurrence completed as `succeeded`, the
Zone Host returned ready under a new PID, and the probe schedule was deleted.
A separate one-time schedule was saved, HS Control was stopped before its
deadline, and HS Control was restarted after the deadline. The scheduler
recorded `skipped` / `Missed deadline`; it did not restart the game process.
Both short-lived owner tokens were revoked, no probe schedules remain, and all
six services are ready. `restarts_test` passed 101 checks and
`restart_calendar_test` exited successfully; those tests cover stored-state
recovery and calendar edge cases. Qwen4 compared the schedule name limits and
found that HS counted UTF-8 bytes while Spire counts Unicode code points.
HS now trims surrounding Unicode whitespace, accepts 80 code points and
rejects 81 for one-, two-, three- and four-byte UTF-8, rejects malformed UTF-8,
rejects values above U+10FFFF, and normalizes stored names on recovery.
`restart_api_test` also passed. The updated HS Control was rebuilt natively in
the container, installed atomically, and
restarted; its hash matches the build output, all six services are ready, and
health and dashboard entry return successfully. This verifies recurrence and
downtime in the isolated Linux runtime. The deployed authenticated API also
accepted an 80-code-point / 160-byte schedule name and rejected 81; the
disabled test schedule was deleted. Source inspection confirms that a node
returning `UnknownOp` is recorded as skipped with an hs-node upgrade message, without
retrying through an unguarded restart. The restart API test also confirms that
a node marked incompatible is not offered as a restart target. An actual
mixed-build wire test, browser interaction, and Spire retirement/rollback
remain open. Claude's independent review timed out.


### 2026-12-23: restart reply compatibility guard

The scheduled-restart controller now classifies node replies through a small
tested function. It distinguishes an incompatible protocol from another
pre-send failure and from a request sent with no reply. Eight cases cover
those states, `UnknownOp`, refusal, stopped and malformed state replies, and
confirmed `running`. The classifier type-checks the state
field before comparing it, so malformed JSON cannot throw during reply handling. An old node that
returns `UnknownOp` is classified for a skipped upgrade outcome; the guarded
restart path contains no fallback to the legacy unguarded restart operation.
The focused `restart_api_test` target built and passed, including its isolated
supervisor restart checks. Existing coverage also excludes incompatible
announced node protocols from restart targets and checks stale process IDs and
deadlines before the supervisor acts. This is controller and supervisor
coverage, not proof of an old binary's behavior over the real ServerTalk wire;
a mixed-build acceptance remains open.

### 2026-12-23: mixed-protocol restart transport check

`node_links_mixed_protocol_test` opens a real loopback ServerTalk listener and
clients using the normal HsNode identity and shared-key handshake. It announces
simulated older and newer node protocols and a compatible current protocol.
HS Control reports the older node incompatible; requests to both mismatched
nodes are refused before send. The compatible peer positively receives the
same restart operation. The test waits briefly after all checks so any queued
request to a mismatched peer can be observed before asserting none arrived.
The standalone target built and passed eight assertions with loopback access.
Its compatible positive-control request intentionally times out without a
reply, verifying `request_sent` remains true after transport dispatch and
keeping the event loop alive to observe any incorrectly queued request to a
mismatched peer. Pre-send refusals carry a typed protocol-incompatibility flag
instead of requiring consumers to parse error text. `restart_api_test` passed
with eight reply-classification cases;
pre-send refusals are distinguished from requests sent whose replies were
lost. This proves the current HS Control transport gate and request-state
classification with protocol simulators. It does not run an older Hailstone
binary or prove that binary's actual response behavior; that mixed-build
acceptance remains open.

Qwen4 review caught that a local envelope-encoding failure resolved the
pending request as though a peer had answered. The send path now forgets that
pending ID and reports a pre-send failure directly. The test still obtains an
ephemeral port by probing and closing a socket before the ServerTalk listener
binds; this small local race remains, so a busy host can fail setup before
testing protocol behavior. The loopback run passed on this host.

### 2026-12-23: database export and bounded download

HS Control now exposes an owner-bound database export job from the Backups
panel. Operators may select all tables or Content, Player, Bots, State, System
and Login categories, and choose compression. The worker starts
`world database:dump` as a supervised child process, uses a private
`state/hs-control/backup-exports` workspace, and serves the result through
authenticated 1 MiB chunks. The job owner or an operator with `audit.read` may
download; the download endpoint does not buffer a complete archive in the
server. Export starts, refusals, cancellations and download starts are audited.
The export subprocess is cancellable by its owner. Database dump shell
arguments are quoted, and the temporary credentials file is created owner-only
on POSIX. Export files are owner-only and expire after one hour. Publishing and
hosted analytics remain excluded from this workflow.

Validation: `hs-control` and `hs_control_routes_test` built; the route test
passed 2/2. `backup_export_test` used a fake world executable and synthetic
archive, verified owner-only download, denied a different operator, checked
chunk metadata and confirmed the artifact and export directory have no
group/other access.
The web target passed Svelte diagnostics (0 errors/warnings), 590 Vitest tests,
and the production build. No live database export or real player data was
used. Qwen4 could not connect to its LAN inference service and Claude review
timed out, so this change has no independent agent review. A disposable-cluster
UI download walkthrough, large-file browser memory behavior, cancellation
race testing, and Windows parity remain open. Spire remains installed; parity
and retirement/rollback are not complete.

### 2026-12-23: disposable cluster export acceptance

The isolated HS Control Compose project initially built from its dedicated
`/tmp/hs-spire-source-v2` checkout rather than this workspace. I ported the
export-related source changes into that checkout while preserving its other
uncommitted parity changes. Its Linux build completed, including the HS Control
binary and web bundle. The build reported 0 Svelte diagnostics and 589 Vitest
tests passed. A versioned runtime bundle was staged with the old bundle retained;
only `world`, `hs-control` and HS Control web assets were replaced. HS Control
alone was restarted. All six disposable processes returned ready, the health
endpoint reported the expected dirty build ID, and the dashboard returned HTTP
200. The installed HS Control binary hash matched the build output.

An authenticated API export of the Player category completed as a passed job.
The entire 11,617-byte archive was retrieved through the 1 MiB chunk endpoint
and validated with `tar -tzf`, without printing archive contents. The short
lived owner token was revoked (no active tokens with the temporary test name
remain), and the downloaded copy and server-side export artifact were deleted.
This verifies a real database read and authenticated HTTP workflow against the
disposable database. It does not verify all categories, large archives, browser
interaction, or Spire retirement. The prior versioned runtime bundle remains
available for rollback; a rollback rehearsal is still required before removal.

### 2026-12-23: export hardening follow-up

The export worker now rejects symlinks in every existing component of its
private output path, cleans partial artifacts on exceptions, expires completed
artifacts after one hour, and supports owner cancellation through both API and
Status UI. The fixture test verifies child-process cancellation, rejects a
non-owner's cancel request and confirms a symlinked output path fails before
running the fake world command. The browser chunk client now validates size and
offset headers and clears an expired session on HTTP 401. Browsers with the
File System Access API stream each authenticated chunk to the chosen file;
other browsers use a Blob fallback and may need memory proportional to the
archive size.

The latest workspace checks passed: `hs-control`, `backup_export_test` and
`hs_control_routes_test` built; the export fixture passed including cancellation
and symlink rejection; route coverage passed 2/2; the web target reported 0
Svelte diagnostics and 592 tests passed. The disposable checkout build reported
0 Svelte diagnostics and 591 tests passed (its separate working tree does not
include one unrelated workspace test). Its final streaming UI bundle was staged
with rollback bundles retained and returned the expected build manifest. The
previous authenticated Player-category archive test passed, but the browser
File System Access interaction itself has not been exercised. Qwen4's LAN
review call hung and was interrupted; Claude's review timed out. Independent
review remains open.

### 2026-12-23: quest/map archive acceptance and large-file guard

The disposable authenticated API generated a quest archive from the configured
quest tree. Its 3,797,168 bytes transferred in five chunks and passed a tar
listing check with no contents printed. The map archive completed generation
from the 1.1 GB map tree; its compressed archive measured 1,054,293,547 bytes.
Only its first 1 MiB chunk was retrieved. The temporary owner token, local
archive copies and server export artifacts were removed; the service reports
all six disposable processes ready, and health/dashboard return HTTP 200.

The Status UI streams chunks to a user-selected file where the browser supports
File System Access. It refuses to buffer archives above 128 MiB in fallback
browsers and requests job cancellation after a download error. The updated
frontend passed Svelte checks (0 diagnostics) and 591 Vitest tests in the
disposable checkout; the workspace suite passed 592 tests. The browser file
picker and its large-file path have only compile-level coverage so far. The
1.05 GB archive has not been fully downloaded or extracted.

### 2026-12-23: chunk integrity and browser streaming walkthrough

The authenticated chunk client now checks that each response body contains
exactly `next - offset` bytes, in addition to validating the advertised bounds.
A regression test rejects a short body with otherwise valid headers. The
workspace Svelte check reported 0 diagnostics and all 595 Vitest tests passed;
the production bundle built with the existing large-chunk advisory.

A headless Chromium walkthrough against the repository's isolated mock UI
granted only the synthetic operator the backup permissions needed for this
screen. The File System Access picker was stubbed with a counting writer. The
UI streamed 129 sequential 1 MiB chunks (135,266,304 bytes total), closed the
writer, and did not call the Blob fallback or cancellation. This verifies the
large-file client loop and its writer lifecycle against synthetic responses;
it does not verify a browser transfer of the actual 1.05 GB map archive, archive
integrity/extraction, or interaction with the disposable cluster's live API.
Claude independently reviewed the chunk helper and identified interrupted body
reads that could escape as raw errors and, for HTTP 401, skip session invalidation.
The helper now tolerates a lost error body so status-based handling still runs,
and wraps interrupted successful downloads as `ApiError`. Tests cover both
cases. The chunk endpoint has no 409 response path, so its plain error handling
does not use the editor-specific `ConflictError`. Qwen4's escalated review
request reached the wrapper but failed with HTTP 500. Independent Qwen review,
full live large-archive transfer, Windows parity, and retirement/rollback
rehearsal remain open.

### 2026-12-23: full disposable map archive transfer

The disposable cluster's existing runtime was stopped. Starting it first
exposed a missing `/server/bin` link (the server exited 127); I restored the
retained versioned bundle mount and verified the supervisor reported all six
processes ready and `/api/v1/health` returned `ok: true`. Using a fresh
30-minute admin-scoped token created from the synthetic owner, the export API
generated a new map archive and the complete 1,054,293,547-byte artifact was
downloaded in 1,006 authenticated chunks. The initial burst hit the API's 429
limiter; the retry paced requests and completed. The client verified every
advertised offset and body length. Reading the gzip stream to EOF validated its
CRC and yielded 1,153,024,000 decompressed bytes. The tar reader validated 2,038
entries, including 2,025 regular files, and rejected unsafe member paths. No
archive content was extracted or printed.

The temporary API token was revoked with HTTP 200; the private token file and
local archive were removed. The server export directory had zero remaining
entries, and all six disposable processes remained ready. This verifies the
full server-side map export and authenticated chunk transfer with authorized
local test assets. It does not verify the browser's file-picker against the
live API, Windows behavior, archive restoration into a production install, or
overall Spire parity. Retirement and rollback rehearsal remain open.

### 2026-12-23: live browser export and rate-limit retry

The completed API transfer exposed a separate UI issue: the browser requested
chunks faster than HS Control's authenticated route limiter permits. The
chunk helper now retries HTTP 429 using the response's bounded `Retry-After`
value (at most five retries), cancels each discarded response body, and still
surfaces a final rate-limit error. A focused test covers a 429 followed by a
valid chunk. Svelte reported 0 diagnostics, all 596 Vitest tests passed, and
the frontend production build succeeded with its existing large-chunk advisory.

I staged the new GUI into a separate versioned bundle, retained the old bundle
for rollback, and restarted only the disposable server. Its health endpoint
reported `ok: true` with the matching dirty build ID and the dashboard returned
HTTP 200. Headless Chromium used a synthetic 30-minute admin token and a stub
File System Access writer against the live dashboard and API. It completed
1,006 chunk writes totaling 1,054,293,547 bytes, retried 46 HTTP 429 responses,
and closed the writer. The temporary token was revoked; the token file was
absent, the export directory had zero entries, and all six supervisor processes
were still ready. This verifies the browser's large-file streaming path against
the live disposable API. The native OS picker interaction, Windows behavior,
production restore, broader Spire parity and retirement/rollback rehearsal
remain open.

### 2026-12-23: rate-limit date parsing and session changes

The browser now accepts the three HTTP-date forms defined for `Retry-After`,
uses the response `Date` header to reduce client/server clock-skew effects,
validates calendar fields and weekday names, clamps waits to 250 ms–60 s, and
falls back to the server's one-second guidance for malformed or absent values.
An RFC850 year conversion was accidentally applied twice; the regression test
exposed it, and the duplicate conversion is removed. The export request also
stops if its session token changes during a request, retry delay, error-body
read or successful body read, so a stale 401 cannot clear a replacement login.

The focused API suite passes 32/32 tests; the full web suite passes 599/599,
Svelte reports 0 errors and warnings, the production build succeeds with its
existing large-chunk advisory, and `git diff --check` passes. The existing
isolated database was healthy, but temporary source/runtime directories had
disappeared. The later isolated-runtime recovery section records how the
container, vcpkg dependencies and runtime were restored and rechecked. The
agent-review Qwen wrapper timed out, but a strict-output-cap Qwen4 follow-up
found no additional issue in the RFC850 boundary logic or leap-second
acceptance. I checked the parser against RFC 9110 Section 5.6.7 and its RFC
5322 time semantics. Claude's API host lookup failed with `EAI_AGAIN`.

### 2026-12-23: isolated runtime recovery and name suffix safety

The full disposable container build completed all 701 Ninja steps; its
embedded frontend suite passed 599/599 tests. The follow-up zone-only rebuild
compiled and linked after two fixes to `EntityList::MakeNameUnique`: cap the
prefix at 60 bytes so the three-digit suffix cannot be truncated, and bound
existing numeric suffix indexes to the 300-entry candidate array. The
temporary name is copied before `snprintf` on every platform. GCC's original
truncation warning disappeared after the explicit `%.60s` bound. Qwen4 found
the truncation collision and reviewed the fix; its overflow concern was
resolved by checking `Strings::ToInt`, which catches `std::stoi` overflow and
returns the supplied `-1` fallback before the range check.

I restored the disposable runtime from this checkout and a read-only quest
fixture mount. Setup used the existing project-scoped test database (version
9330/custom 43, already current) and one existing enabled test owner. A
root-owned temporary runtime initially prevented the non-root service from
creating its state and HS Control secret directories; after assigning only
those disposable paths to the service account, the stack recovered. All six
processes are now running and ready, the health API reports `ok: true`, and
the dashboard returns HTTP 200. The runtime configuration contains no Spire
process and no Spire executable. The previous full live browser export
acceptance remains the export-transfer evidence; this recovery pass did not
repeat the 1.05 GB browser download.

Qwen4's review of the RFC850 parser found no additional defect, and I checked
its behavior against [RFC 9110 Section 5.6.7](https://www.rfc-editor.org/rfc/rfc9110.html#section-5.6.7).
Claude's review request failed because its API host could not be resolved
(`EAI_AGAIN`). Overall Spire parity and retirement/rollback rehearsal remain
open.

### 2026-12-23: v6 live-loot edit implementation audit

The exact v6 source confirms the `live-inventory` request supports live NPC
and NPC-corpse `add`, `update`, `remove`, `clear`, and `coin` operations. It
does not include pets in that mutation path. HS currently has an authenticated,
bounded read-only `GET live/inspect` path and audited NPC `heal`, `kill`, and
`depop` actions, but its zone-host wire has no live-loot mutation operation;
the current inspection payload explicitly says `editable: false`. This remains
a confirmed feature gap, not a UI-only gap.

The source audit found the relevant ownership constraints. Live loot is owned
by the zone thread. NPC loot mutators include `AddItem`, `RemoveItem`, and
`ClearLootItems`; NPC corpse mutators include `AddItem` and slot-based removal.
Player corpses must stay excluded. NPC corpse `IsBeingLooted()` can guard the
obvious race, but NPC loot has no matching busy flag. Returned item indexes are
`LootItem::lootslot`, not list positions; edit requests therefore need to
revalidate both the index and expected item ID on the owning zone thread.
Mutation replies also need explicit unknown-outcome handling so an operator
does not blindly retry after a lost response. NPC corpse changes are not saved
as player-corpse rows; these operations are live zone-state edits, with no
separate database persistence transaction in the beta path.

Qwen4 was asked to review this design boundary but the local agent-review
request failed before sending because the inference endpoint returned
`Operation not permitted`. No Qwen finding is counted for this slice. No
implementation or client acceptance is claimed here. Next work is the zone
host mutation protocol, exact payload validation, audited requested/outcome
records, stale-slot and busy refusals, and synthetic C++ tests before a
disposable positive/negative client acceptance. NPC-loot concurrency policy,
augment support, and safe index handling during a corpse loot session must be
resolved before enabling edits in the UI.

A further check of `Corpse::MakeLootRequestPackets` shows it resets and
rewrites each `LootItem::lootslot` for every client-versioned loot session, and
items that do not fit may retain `0xFFFF`. Fresh NPC corpse entries can also
start with duplicate default slot values. Therefore `lootslot` alone is not a
safe edit key even when `IsBeingLooted()` is false. The API needs a snapshot
revision (or equivalent owner-thread compare-and-swap token) plus a deterministic
snapshot index and expected item ID; the zone must reject if the current loot
snapshot no longer matches before applying a destructive edit. This protects
against slot reuse and same-ID ambiguity between inspect and edit.

### 2026-12-23: live loot snapshot compare token foundation

The read-only snapshot now returns a 64-character lowercase SHA-256 revision and
uses each item's sequential position in the returned array as its snapshot
index. The revision encoding is versioned and domain-separated, uses fixed-width
little-endian numeric fields and length-prefixed custom data, and includes the
actor kind, per-object loot generation, coin, ordered item count and all
`LootItem` fields. Snapshot revision data is capped before hashing; oversized
custom-data collections return `too_large`. HS Control validates this new
shape, while still accepting a no-revision response from an older host for
read-only compatibility. The web type exposes the revision as optional for the
same rolling-version boundary.

The generation counter advances through NPC loot-table rebuilds, additions,
removals, clears and coin changes, and through NPC-corpse additions, removals,
coin changes and loot-session slot assignment. Actor ID, kind, token and name
remain separate identity checks; the revision is a stale-state token and is not
authorization. Newly allocated NPC and corpse `LootItem` objects now use value
initialization and set `lootslot` to `0xFFFF` until a client loot session assigns
its versioned slot. This avoids hashing indeterminate scalar fields.

Qwen4's design review recommended a per-operation retry identity, actor
revalidation, active-loot refusal and complete hash coverage. Claude separately
flagged ABA replay and ambiguous index encoding. I replaced the draft FNV
revision with canonical SHA-256 and added the generation counter and
snapshot-order indexes. A source-attached Qwen re-review timed out; its design
review is useful input, but there is no completed Qwen code review of this
revision. A per-operation deduplication key still needs to be designed with the
mutation route; no write endpoint exists yet. No item or coin was edited.

Validation passed: native `zone` and `hs-control` builds; Zone Host cluster
18/18; `player_inspect_api_test`; `live_positions_delta_test`; Svelte check
(0 errors, 0 warnings); and `git diff --check`. The 602-step container-native
Zone and HS Control build also completed. I restarted only the disposable
server container, confirmed its runtime binary hashes match the container build,
then verified HS Control health `ok: true`, dashboard HTTP 200, and the
expected `hs-control`, `hs-node`, `loginserver`, `ucs`, `world`, and two
`zonehost` processes. This is service recovery evidence only: there was no
authenticated client snapshot in this pass, so the new revision and a
non-empty loot payload have not been observed live. The full live-loot edit
path, client acceptance, overall beta parity, and retirement/rollback rehearsal
remain open.

### 2026-12-23: NPC loot mutation safety review

I traced the NPC equipment side before starting the write endpoint.
`NPC::AddLootDrop` does more than append loot: it selects an equipment slot
using upgrade rules, updates the NPC inventory and equipment array, recalculates
weapon flags, and may emit wear changes. `NPC::RemoveItem` only removes the
matching `LootItem`, then refreshes light; it does not clear `equipment[]`,
remove the item from the NPC inventory profile, or send a wear change.
`ClearLootItems` similarly frees the loot entries without clearing those
equipment projections. A live `update` implemented as ordinary remove-plus-add
could leave a stale equipped item or choose a different slot, while mutating a
`LootItem` in place could desynchronize client loot windows. These APIs need a
dedicated exact-slot NPC mutation path and regression cases before they can
back an operator route.

Qwen4's earlier design review supports owner-thread compare-and-swap, actor
revalidation, explicit unknown-outcome handling, and refusal while a corpse is
being looted. A fresh source-attached Qwen request did not return before it was
stopped; Claude's source review also timed out. No findings from those current
requests are counted as verified. This slice adds no mutation endpoint and no
parity claim. Next work is to define safe NPC slot/equipment semantics, then
implement and test the zone-thread path before enabling UI edits.

### 2026-12-23: bounded live-loot editing implementation

The previous assessment above is superseded by a local implementation of the
audited `POST live/loot` route and ZoneMap editor. It supports NPC and NPC-corpse
add, update, remove, clear and coin operations. Both live-action rules remain
default-off. The API requires `live.actions.manage`, records the request before
dispatch, and records a lost or malformed host reply as an unknown outcome.
The zone rechecks actor identity and a SHA-256 snapshot revision on the owning
thread, refuses player corpses, pets, stale/dead/depop actors and active corpse
loot sessions, validates item/augment data, and bounds item count and revision
size. Dedicated NPC mutation methods keep loot entries, inventory, equipment,
weapon state and wear updates synchronized; corpse edits mark the corpse dirty.

Claude's source review identified defects that were addressed in this slice:
default head-wear packet emission for non-equipped adds, multi-slot equipment
replacement bookkeeping, stale item metadata on item replacement, missing
augment validation, NPC resume-guard behavior and pet editability. The audit
schema now supports an `unknown` result. Qwen4's earlier design review informed
owner-thread compare-and-swap, revalidation, active-loot refusal and complete
hash coverage, but two fresh Qwen4 code-review attempts timed out (the latter
also timed out after network permission). No completed Qwen4 code review is
claimed for this implementation.

The full C++ build completed for Zone, HS Control, the zone-host cluster test,
player inspection API test and aggregate test harness. `ZoneHostClusterTest`
passed 18/18, `player_inspect_api_test` passed, and the focused `HsAuditTest`
passed 10/10. The Svelte check passed with 0 errors and 0 warnings, and
`git diff --check` passed. The complete aggregate test run was stopped after
the environment's IPC mutex suite raised unhandled exceptions; the focused
audit suite was run separately and passed. Claude's fresh source review also
timed out without a response, as did Qwen4's. The current-source binaries have
not yet been deployed to the disposable cluster, and no loot mutation has been
performed against a live actor. Equipment behavior, audit persistence,
authenticated client acceptance, overall beta parity and the isolated Spire
retirement/rollback rehearsal remain open. Spire remains installed.

### 2026-12-23: disposable NPC loot runtime acceptance

The current-source Zone and HS Control binaries were built inside the Ubuntu
24.04 disposable server container. An earlier host-native build was briefly
installed for a runtime check; both zone hosts crash-looped because that binary
required `GLIBC_2.43`, which the container does not provide. The previous
container-compatible binaries were restored from a private `/tmp` backup, then
the binaries were rebuilt in-container and installed. HS Control health and the
dashboard returned HTTP 200, both zone hosts registered, and the supervised
services recovered. The host-built binaries were not retained in the runtime.

The additive audit-result enum migration was applied to the disposable
unsplit Player database after its dry run. With a temporary admin token and
both live-action rules temporarily enabled, an unoccupied disposable NPC was
edited through HS Control: add and equip, stale-revision rejection, replace
with another item, remove, add multiple items, set coin, clear items while
retaining coin, and reset coin. An invalid augment item was rejected without
adding loot. Inspection reflected the updated item/equipment state, and the
stale request left the original loot unchanged. Audit rows showed requested
and terminal outcomes for the tested operations, including the denied stale
revision and failed invalid-item request.

No client killed the test NPC, so the resulting path did not produce an NPC
corpse; corpse mutation and client-visible loot behavior remain unverified.
Cleanup stopped the test zone, restored both rules to `false`, restored the
live-host allowlist to its original empty value, revoked the temporary token,
and verified HS Control health and both host links. No player client or
persistent player state was used. The migration's additive enum expansion is
still present in the disposable database. The ZoneMap editor has not yet had a
browser interaction walkthrough. Overall v6.0.0 parity, the isolated Spire
retirement and rollback rehearsal, and removal from the intended server remain
open; Spire remains installed.

### 2026-12-23: independent review fixes and rebuilt disposable runtime

Claude's source-only review found three live-loot defects and one neighboring
NPC-action audit issue. Review against the code confirmed each: live equipment
refresh omitted the two-handed state; the legacy NPC `RemoveItem` and
`ClearLootItems` paths could leave equipment and inventory projections behind;
chest-slot update omitted the arms wear refresh; and lost, failed or malformed
NPC-action replies could be recorded as definite failures. The refresh now
recomputes two-handed state, removal and clear synchronize equipment/inventory
and appearance, and uncertain NPC-action outcomes are audited as `unknown`.
These fixes were built in the disposable Ubuntu 24.04 container. The container
test binary passed `ZoneHostClusterTest` 18/18, `HsAuditTest` 10/10,
`HsControlRoutesTest` 2/2 and `HsControlAuthTest` 27/27; the focused
`player_inspect_api_test` also passed. The earlier full aggregate suite is
still incomplete because of the separate IPC mutex exception noted above.

Qwen4 review attempts of the full implementation and the focused patch both
timed out, including a retry that supplied the patch as a file; no Qwen4
verification is claimed for these fixes. The changed Zone and HS Control
binary hashes matched their container build outputs. Both zone-host processes
were restarted from those binaries. HS Control health and dashboard each
returned HTTP 200. The health endpoint is bound to the configured interface
and enforces a loopback `Host`; a probe without that header correctly returns
403, so that response was not a service failure. This verifies service startup
after the build, not a repeat of the NPC loot mutation or client acceptance.

### 2026-12-23: client-generated NPC corpse loot acceptance

Using the isolated test environment's private credentials and authorized
RoF2 assets, the Hailstone `playprobe` logged into the disposable server,
entered `qcat`, and camped. A second session killed one level-1 sewer rat in
the disposable zone, producing a real NPC corpse. The synthetic character
gained 61 experience and dropped from 39/39 to 34/39 hit points, then camped;
no real player account or state was used. With a temporary owner token and the
two live rules enabled, HS Control inspected the corpse, added item 1001, and
removed that same item using the fresh revision and snapshot index. The corpse
returned from two items to its original one, with a new valid revision. Both
mutations returned HTTP 200 and `status: ok`. The audit chain verified `ok`
with 782 rows checked, and the audit feed showed requested/ok entries for
`npc_corpse.loot.add` and `npc_corpse.loot.remove`.

Cleanup stopped the unoccupied `qcat` zone, restored both live rules to
effective and stored `false`, restored `control.live_position_hosts` to its
original empty list, revoked the temporary token and confirmed it then
received HTTP 401. HS Control health and the dashboard returned HTTP 200 after
restart. The final corpse add/remove proves one real NPC-corpse mutation path
with revision, audit and equipment-safe dispatch; active-looter refusal,
browser editing and broader v6 beta workflows remain unverified. Overall
parity, retirement/rollback rehearsal and Spire removal remain open.


### 2026-12-23: guarded live NPC movement source slice

HS Control now has an explicit `move` action for a selected live ordinary NPC.
The API validates exact finite X/Y/Z fields within ±100000 and uses the existing
`live.actions.manage` permission, host allowlist, rate limit, request audit and
outcome audit. The zone host forwards the coordinates on its owning-zone thread.
The zone checks the current NPC ID, incarnation token and wire name; refuses
movement while the NPC is engaged or running; requires the zone collision map;
uses `Map::FindGround`; rejects a missing floor or a floor more than 20 units
from the requested Z; preserves heading; and calls `GMMove` without saving a
spawn guard point. Successful responses include the snapped landing position,
which the map panel displays and centers on. The operator UI only shows the
control when the live frame marks the NPC as not engaged; server checks remain
authoritative.

The native build passed for `zone`, `hs-control` and `tests`. Focused checks
passed: `ZoneHostClusterTest` 18/18, `live_command_limits_test`,
`player_inspect_api_test`; Svelte check had zero errors/warnings, the live map
unit tests passed 6/6, and the production build completed (with the existing
large-chunk advisory). No live cluster move or browser interaction was run in
this source slice. Qwen4's LAN request was denied by the sandbox (`Operation
not permitted`); its escalated retry and Claude's independent review timed out.
The movement behavior, terrain snap, audit after-position and safe-response
handling therefore still need agent review plus isolated live and browser
acceptance before this counts toward parity.


### 2026-12-24: collision geometry feed and Play terrain preview

The owning zone can now return bounded chunks of triangles from the collision
mesh it already loaded for that zone. The `RaycastMesh` export copies only the
requested triangle range; `Map::CopyCollisionTriangles` caps individual chunks
at 8,192 triangles. The host protocol currently limits the operator API to
3,000 triangles per request. `GET live/map-geometry` uses the existing
`live.positions.read` permission and exact configured host allowlist, validates
offset/count and host replies, rejects non-finite or out-of-range vertices, and
returns a single chunk. The ZoneMap Play lease can load all chunks and display
the collision surface in a local WebGL orbit view.

The incremental host build completed for `zone`, `hs-control`, and the focused
test targets. `raycast_mesh_export_test` passed; `ZoneHostClusterTest` passed
18/18; `live_command_limits_test` and `player_inspect_api_test` passed.
`npm run check` reports zero Svelte errors and warnings; the focused live-map
tests pass 6/6, and the production build completes with the existing large-chunk
advisory. No game assets leave the Hailstone server;
the view renders collision geometry supplied by the authenticated local
operator's active zone. This is a gray collision preview, not the beta's
textured local game-asset viewer, and does not yet support 3D click-to-place.
Live chunk loading and visual browser acceptance remain open. Qwen4 review was
blocked before inference by sandbox networking (`Operation not permitted`);
Claude's independent review had not returned at the latest check. No reviewer
received credentials or client assets.

### 2026-12-24: terrain preview rendering and lifecycle review fixes

Claude's source review of the terrain preview found that the original WebGL
projection placed every vertex outside the OpenGL clip depth and reversed the
camera depth direction. It also identified full-map duplicate browser memory,
continued fetching after unmount, unchanged zone props retaining old geometry,
and a success state after WebGL initialization failed. The depth projection
now uses positive camera-space depth with the OpenGL near/far mapping and an
above-target orbit camera. Triangle chunks upload directly into a sized GPU
buffer while bounds are accumulated, avoiding a second full-map JS number
array. Unmount stops subsequent requests, the parent keys the component by
host/zone/instance, unsupported WebGL refuses loading, and the preview redraws
after canvas resize. Wheel scrolling is not trapped until terrain is loaded;
GPU allocation and upload errors are surfaced. The map-geometry route now
validates the host's `status` type before interpreting its response so a
malformed value cannot throw during string extraction.

The HS Control target rebuilt successfully and `player_inspect_api_test`
passed. `npm run check` reported zero errors/warnings, focused live-map tests
passed 6/6, `npm run build` succeeded with the existing large-chunk advisory,
and `git diff --check` passed. Claude's second review confirmed the primary
fixes and found that WebGL context loss could still leave a false loaded state,
the retry loop could continue during an unmount backoff, and the far plane
could clip broad maps at close zoom. Context-loss/restoration now invalidates
in-flight generations, busy retries stop after unmount, and the far plane uses
the loaded map radius. A height tint adds relief. The last Svelte check reported
zero errors/warnings, all 599 web tests passed in 89 files, the production
build succeeded with the existing large-chunk advisory, and `git diff --check`
passed. Qwen4's focused projection-only review returned no concrete defect; it
did not review the full component. Claude's final static review found no
concrete defect in context restoration or the height and near/far math. The
separate full-file Qwen4 review has not returned. Neither provider ran a browser
test. An isolated Chromium WebGL harness could not start
because the sandbox denied Crashpad socket creation, so rendered acceptance is
not claimed.

### 2026-12-24: collision terrain click-to-move

The terrain canvas now computes a camera ray from the current orbit view and
the clicked canvas point. `POST live/map-pick` checks the live-position read
permission and exact configured host allowlist, bounds both ray endpoints,
rejects extra request fields and zero-length rays, and validates the host's
reply. The request reaches the owning zone thread, which raycasts against the
loaded collision BVH and returns the nearest map hit. The terrain component
confirms the selected actor key has not changed before passing the picked
point to the existing audited NPC move route. The action handler captures the
original NPC ID and live-incarnation token before awaiting the response and
only applies the returned position if that same incarnation remains present.
The owning zone probes one unit above the requested point and rejects ground
more than 20 units away from the requested Z. It places the NPC at the
collision-floor height plus that model's `GetZOffset()`, matching the server's
normal fixed-Z convention, and returns the placed actor position. The terrain
component also refuses a click while another live NPC action is pending and
rechecks that state if an action starts during map picking. The callback is
awaited so terrain picking remains busy for the full confirmed movement.

The frontend type check passed with zero errors and warnings; the full Vitest
suite passed 602 tests in 90 files. Claude's targeted source review found that
NPC movement used the collision-floor Z without the model offset and that a
second terrain click could be dropped while another NPC action was pending.
Both findings were verified against `Mob::GetFixedZ` and the action handler,
then fixed. Claude's focused follow-up found both fixes correct. Qwen4 reviewed
the fixes, confirmed the ground hit and hit Z agree in `Map::FindGround`, and
confirmed awaiting the move callback keeps picking busy through the action. It
then identified three float-returning `Map` accessors that used `return false`
when the collision mesh was absent, which could masquerade as a valid Z.
`FindGround`, `FindClosestZ` and `FindCeiling` now return `BEST_Z_INVALID` for
a missing mesh. The updated `zone` and `hs-control` targets rebuilt
successfully. `raycast_mesh_export_test` passed, `ZoneHostClusterTest` passed
18/18, and `player_inspect_api_test` passed. Browser interaction and isolated
live-cluster move and audit verification remain open. This source work does
not establish parity or authorize Spire retirement.

A separately authorized headless Chromium probe with SwiftShader returned a
WebGL context. This verifies the browser renderer is available under software
rendering; it does not render the Svelte component or verify the operator flow.
The disposable Compose project could not be inspected from this shell because
its config requires private `SERVER_ADDRESS` and `CONTROL_GAME_SUBNET` values
that are unavailable here. No live zone or player state was changed.

### 2026-12-24: NPC corpse live actions

HS Control's existing live action endpoint supported ordinary NPC heal, kill,
depop and move, while Spire also exposes NPC corpse move and removal. The
request validator now accepts only `kind: 3` with `move` or `remove`; ordinary
NPC behavior remains restricted to `kind: 1`. The zone host forwards the
validated actor kind onto the owning zone thread. There, ID, incarnation token
and wire name are checked against the current NPC corpse. Player corpses, stale
corpses and corpses being looted are refused. Removal calls
`DepopNPCCorpse()` and cannot alter player-corpse persistence. Movement uses
collision ground, preserves heading and applies the actor Z offset. Intent and
outcome audits use `npc_corpse.*` action names and a distinct target type.

The ZoneMap exposes confirmed corpse removal and allows terrain click-to-move
for a selected NPC corpse; its other action buttons remain unavailable for
corpses and player corpses. Coordinate entry also works without a Play lease,
and empty number inputs are rejected without throwing. Unsafe ground results
now survive the host response mapping so HS Control can return the intended
409. A corpse marked for depop is refused by subsequent actions and inspection,
closing duplicate remove and last-moment loot-edit windows. The action status
message is rendered once outside the selection panel and names the original
zone and actor, so it remains visible if the actor disappears or another actor
is selected.

`npm run check` passed with zero errors and warnings, the focused live-map
tests passed 6/6, and the full frontend suite passed 602 tests in 90 files.
The fresh `/tmp/hs-spire-parity-build` build passed for `zone`, `hs-control`,
`zone_host_cluster_test`, `player_inspect_api_test` and
`live_command_limits_test`. `ZoneHostClusterTest` passed 18/18, and the player
inspection route and live command limit tests passed. The existing `build`
cache belongs to `/src`. No disposable-cluster action or audit acceptance has
run.

Claude's static review caught the unsafe-position mapping and the missing
coordinate form for corpses; both were fixed and rechecked by Claude. Its
follow-up then caught the depop inspection/loot-edit window and duplicate UI
status message; both are fixed. Qwen4's first review returned several claims
that source checks disproved (token positivity, corpse token initialization,
action filtering and movement mutation). Its compact re-review of the fixes
timed out at the configured local endpoint. The default live-action user flows
remain unverified in a browser and disposable cluster.

Claude also flagged two separate parity items that remain open for follow-up:
editing a loot item whose existing charges are `-1` could draft `0`, and a
timed-out dynamic-zone keep request can still extend retention after the
caller receives a timeout. The loot editor now omits `charges` unless the
operator edits it, and the owning zone preserves the existing signed charge
value when omitted. A focused frontend regression test covers unchanged `-1`,
explicit bounded edits, and invalid values. Dynamic-zone keep now checks the
timeout cancellation flag before extending retention. The host-thread test
queues keep behind a blocked status read, expires both requests, then verifies
the queued keep callback never runs.

The stopped-zone report now also cancels and removes every pending control
request for that zone, including keep/play callbacks that are queued behind a
status read and are not indexed by the single-status-request map. A new host
test injects the terminal report while the owner thread is blocked, checks one
`zone_stopped` reply, releases the callback and confirms retention was never
extended. The test queues an owner-thread marker behind the cancelled keep and
waits for it before asserting that the keep hook did not run. A keep timeout
assertion now expects `outcome_unknown`, matching the operator-facing
uncertainty response. `ZoneControlKeepTest` now also checks that a failed
retention renewal returns `unavailable`. A disconnect/reconnect regression
test confirms a pending stop does not reply on the new link, resolves its
uncertain state after the zone ends, and permits keep on a replacement zone.
The stop execution ID stays tracked across disconnect so an occupied result
can clear uncertainty without leaking a reply. The focused host build passed;
`ZoneHostClusterTest` passed 20/20, `player_inspect_api_test` and
`live_command_limits_test` passed, and `git diff --check` passed. Qwen4 could
not return from a focused review before timeout. Claude's follow-up found no
remaining concrete defects in these fixes after its earlier findings; it read
the supplied excerpts and did not run the build or tests. The disposable
Compose project currently reports MariaDB healthy and its server container
running; HS Control health is `ok: true` but still reports an older ambiguous
dirty build ID, so it does not prove the current workspace is installed.
This remains static/offline verification for the source changes; isolated
client acceptance and the broader beta workflow gates remain open.

The Valorith v6.0.0 beta also permits healing a live pet while refusing other
pet actions. HS Control now exposes a pet-only Heal Pet action, records distinct
`pet.heal.request` / `pet.heal` audit events, and forwards actor kind 2 through
the zone host. The owning zone validates the live NPC pet identity, incarnation
token, wire name and action before restoring health; pet kill, depop, movement
and loot editing remain refused. API failure messages identify a pet on the
pet path, including uncertain outcomes, and validation hints name all
supported actor kinds. A stale negative-case assertion that
treated pet heal as invalid was corrected to test pet kill instead.

The complete C++ build passed for `zone`, `hs-control`,
`zone_host_cluster_test`, `player_inspect_api_test` and
`live_command_limits_test`. The focused zone host suite passed 20/20, and the
player inspection route and live command limit tests passed. Frontend checks
previously passed with zero Svelte diagnostics, 604 Vitest tests and the
production build. `git diff --check` passed. Claude's static review found the
pet/NPC wording mismatch in failure paths; the wording now follows actor kind.
Claude reviewed excerpts only and ran no tests. Qwen4 review attempts timed
out or were rejected by the local LM Studio endpoint (`Operation not
permitted`), so no Qwen finding is claimed. Pet action behavior and wording
remain unverified against the running disposable cluster and browser. Overall
beta parity, client acceptance, retirement rehearsal and removal gates remain
open; Spire remains installed.

### 2026-12-24: pet-heal disposable build and service recovery

The updated Zone, HS Control and web dashboard were built inside the authorized
isolated Ubuntu container. Svelte reported zero diagnostics; Vitest passed all
604 tests; and the production web build completed. Zone and HS Control compiled
successfully, with only the existing `lua_quest_api.cpp` comma-subscript and
`event_bus.cpp` enum-conversion warnings. The CMake build ID was explicitly
set to `dd4b0765bfc6-dirty`; the first restart exposed that the previous cache
had retained a full old commit ID, so the build ID was corrected and the
affected binaries and web manifest were relinked before a second restart.

Before restarting, hs-node reported all six configured services ready and no
active zone process. After restart, all supervised services, including both
zone hosts, were ready; HS Control health returned `ok: true` with the exact
dirty build ID; and the dashboard returned HTTP 200. The running HS Control
and both zone-host executable hashes matched the newly built container files.
The database remained healthy. A temporary owner API token was created only
for acceptance setup and then revoked; no live rules or startup configuration
were changed.

An authorized current-source `playprobe` reached character selection after a
successful login and Hailstone hello. The first creation name had internal
capital letters and was correctly rejected by the server's naming rules; the
probe then tried to enter that nonexistent name, producing the generic
inaccessible message. This was a test-name error, not an ownership or
admission defect. A valid synthetic wizard and a level-1 magician were then
created. The wizard and magician both entered their starting zones; earlier
probe runs camped cleanly.

The magician did not start with a pet spell. For isolated acceptance, its
synthetic character row was advanced to level 2, the level-2
`Elementalkin: Water` spell was added to its spell book, and one Malachite was
placed in a verified empty inventory slot. A pet probe first showed the
missing-reagent refusal, then succeeded after the reagent was added. It
summoned a pet, exercised pet commands, and sent the pet to attack a nearby
low-level NPC. The pet survived. The first live-position poll used the wrong
JSON envelope path; the endpoint returns `rows` at top level. A later check
also established that the authenticated zone-host IDs are `1` and `2`, not the
supervisor process labels `zonehost-1` and `zonehost-2`.

With the disposable-only allowlist temporarily set to hosts `1` and `2` and
the two zone live-action rules temporarily enabled, HS Control found the live
pet and accepted one `Heal Pet` action with HTTP 200 and message `Live pet
healed.` The health read was valid at 80/80 before and after, so this confirmed
the action path but did not measure a health increase from a damaged state.
The audit table contains one `pet.heal.request` and one `pet.heal` event. All
eight short-lived owner tokens created under the pet acceptance labels were
explicitly revoked and verified in the token table. The host allowlist was
restored to `[]`, both rules were restored to `false`, and HS Control plus both
zone hosts were restarted. All six supervised services are ready, the database
is healthy, the health endpoint reports `dd4b0765bfc6-dirty`, and no zone
process is active. The final probe was expelled during the deliberate cleanup
restart; the earlier pet probe completed its camp successfully.

The client/API acceptance did not include a browser walkthrough. Qwen4's local
endpoint returned `Operation not permitted`; Claude's latest review request
could not reach its API (`EAI_AGAIN`), so no independent provider review is
claimed. Broader beta workflows and the retirement rehearsal remain open.

### 2026-12-24: live rule reload propagation attempt

The isolated Qcat base zone was confirmed to use ruleset 1, and both zone hosts
reported it inactive before the probe. HS Control started it and the control
stop path later stopped it; no player occupied the zone. The probe's attempt to
change `Hailstorm:UnitMode` did not reach a matching `server.reload.requested`
audit entry, and no UnitMode-after-reload marker was captured. It therefore
does not verify runtime rule propagation. The stored UnitMode is still `0`,
both live-action rules are still `false`, and `control.live_position_hosts`
remains empty. All six supervised processes are ready, HS Control health is
`ok: true`, and no zone process is active. Temporary owner tokens created for
this check were revoked and verified.

Source review confirms the reload route returns after World reports that it
dispatched the reload; this response alone does not acknowledge completion in
each zone. The attempted runtime log check is inconclusive, so per-zone rule
reload acknowledgement remains an open parity item. A follow-up no-value-change
request returned HTTP 200 with `World dispatched the reload. Verify the result
in game.`; it confirms the route contract, not zone completion. The isolated
runtime attempt did not yield a per-zone marker.

Qwen4's source review identified a separate failure-reporting bug in
`WorldServer::ProcessReload`: a failed `rules_loaded` result did not update the
outer `reload_succeeded` flag, so the generic tail could log the same Rules
reload as successful. The code now copies that result before the failure
branch. The Zone target compiled successfully inside the disposable Ubuntu
container. This corrects the success/error log outcome; it does not add a
per-zone acknowledgement to the HTTP reload request. Claude's separate source
review timed out, so no Claude finding is claimed for this check.

The v6.0.0 source inventory still reports 96 router entries, 92 components,
zero Verified, 87 Partial and five Excluded. The inventory is source-only and
does not certify runtime parity.

### 2026-12-24: compiled string rules in HS Control

The active and inactive rules editors now include compiled string rules. The
World link reports string identifiers without exposing string values; active
edits require exact advertised-name support from World, preserving safe
mixed-version behavior. Stored overrides remain protected by the existing
`rules.read` permission and stale-value transaction. The editor enforces the
database TEXT byte cap and rejects NUL and unsupported control characters.
Operator docs state that string runtime values are not returned and cannot be
verified through this view.

The isolated Ubuntu build completed the `world` and `hs-control` targets.
Web validation passed Svelte diagnostics (0 errors/warnings), 606 tests in 91
files, and the production build; Vite reported its existing large-chunk
advisory. The `definitions_db_test` target compiled in the host build; it was
not run because the required fresh empty MariaDB fixture is not available.
`git diff --check` passed. Browser/client acceptance has not run for this
change. Qwen4's focused review found no confirmed defect in the active
string-rule protocol/name gate. Its ordering precondition was checked against
`RuleManager::ListRules` and the compiled int/real/bool/string table; the compiled
string predicate was checked against the exact catalog lookup. The wider
Qwen4 review timed out, and Claude's independent request timed out after 180
seconds. This advances one editor workflow but does not establish
ServerRules parity, operational parity or retirement readiness.

The follow-up review tightened two catalog boundaries. `TypedValue` now
rejects an unknown compiled type instead of falling through to real-number
parsing. The stored catalog also handles nullable legacy `rule_value` rows
without constructing JSON from a null pointer; a regression fixture covers a
null `World:Rules` value. The `definitions_db_test` target compiled with these
changes, but the DB suite remains unrun because it requires a fresh empty
disposable MariaDB fixture.

### 2026-12-24: reload-generation attribution groundwork

Claude's independent check confirmed that `Tracker::Floor()` is a coverage
watermark, not proof that a zone ran or successfully applied a reload. Qwen4
found the related attribution trap: a run can complete a later generation
while an earlier one holds the floor, then a different reload run can advance
the floor across both. Using a floor range would assign that later generation
to the wrong run.

`Tracker::Processed(kind)` and its zone wrapper now return the exact pending
generation IDs whose queued kind that call covered, independent of subsequent
floor advancement. The new out-of-order and coalesced-generation cases pass in
`ReloadGenerationTest` (27/27). The full C++ test runner and the focused
`definitions_db_test` target compile; the C++ runner emitted existing enum and
comma-subscript warnings. No per-zone result receipt or aggregation endpoint
is implemented yet, so reload completion and success remain unconfirmed and
ServerRules parity stays Partial. The current implementation still needs a
result tied to a zone-server connection and a successful `RuleManager` load,
then a mixed-version and disposable-runtime acceptance path.

The follow-up design review found two constraints that must be resolved before
adding receipts. `WorldServer::ProcessReload` calls the tracker before its
unloaded-zone early return and before `Zone::ReloadRules` reports success; the
tracker currently marks covered generations complete without an outcome. Also,
`QueueReload` coalesces requests by reload type, so a receipt must preserve every
exact generation covered by that run. A credible status path needs World to
snapshot recipients, distinguish success/failure from timeout or disconnect,
and treat older Servertalk peers as unconfirmed. HSCL has a compatible JSON
envelope on each direct zone-server link, but no `zone.reload.result` handler,
World aggregation, or HS Control status query exists yet. Claude verified these
constraints against source. Qwen4's current focused review invocation was
blocked by the local sandbox (`Operation not permitted`), so no Qwen4 result is
claimed for this design slice. No code changes for receipts were made.

The tracker now accepts the reload outcome. `ProcessReload` settles exact
generation IDs only after its reload body finishes; a failed run reports those
IDs but leaves them pending, so a later successful run can settle them. The
focused tracker suite passes 27/27 and the Zone target builds. The zone log
records covered IDs and success/failure.

The first wire receipt now uses the direct zone-server HSCL connection. Each
zone sends its current World epoch, World-assigned zone-server ID, reload type,
exact covered generation IDs, and final success flag. World rejects mismatched
epochs, source IDs, malformed types, duplicate or unordered generations, and
logs accepted receipts. Parser tests were added for stale epoch, wrong source,
duplicate IDs, and missing outcome. The `tests`, `world`, and `zone` targets
build successfully. `HsClusterProtocolTest` passes 17/17 and
`ReloadGenerationTest` passes 27/27; the runner emitted its existing import
configuration warning and skipped the database-live suites. `git diff --check`
passes. The first build attempt used a stale Zone PCH and failed with duplicate
header declarations; regenerating the PCH and rebuilding the targets resolved
that build-only issue. World does not yet retain or aggregate receipts, and HS
Control has no status query or result UI, so end-to-end reload completion parity
remains unverified. Claude review failed with an API DNS error (`EAI_AGAIN`);
Qwen4's sandboxed review was denied and its escalated attempt timed out. No
external provider verification is claimed for this slice.

### 2026-12-24: Rules reload status aggregation

World now records the World-side `RuleManager::LoadRules` outcome and snapshots
zone recipients when it dispatches a numbered Rules reload. Servertalk-capable
peers begin pending; legacy peers begin unknown. Exact zone receipts are checked
against the current World epoch, source zone-server ID, reload type and
generation. World marks disconnected recipients unknown, and status reads turn
overdue receipts unknown using a timeout that includes the existing ten-zones
per-second stagger. A bounded in-memory book keeps the newest 128 generations;
restart or eviction makes a result unavailable. A late receipt can still
resolve a timed-out status if the same zone connection remains valid.

HS Control now returns the Rules generation, exposes a `cluster.read` status
route, and the Cluster reload panel polls and lists World and per-zone outcomes.
Other reload types still show dispatch only.

Claude's independent review caught a request-shape defect before runtime
acceptance: World receives the operation field with the generation, so the
status handler must accept two fields. The guard now checks that shape. The
same review noted the documented late-receipt policy disagreed with a tracker
comment; the comment now says a timed-out result can resolve while retained.
The API test also exposed that `DescribeRules` could leak string values if a
World payload placed one in the ordinary `values` object. HS Control now
projects string-rule names and metadata separately and drops their values.
The full `definitions_api_test` passes after these fixes. Qwen4's narrowed
review request timed out; Claude is the only returned external review for this
slice.

Host C++ validation passes: `HsClusterProtocolTest` 18/18,
`ReloadGenerationTest` 27/27, and the full `definitions_api_test`. The runner
emits its existing missing server-path configuration warning and skips the
database-live suites. Browser validation passes 606/606 tests in 91 files;
Svelte checks report 0 errors and warnings; the production build succeeds with
the existing large-chunk advisory. The container build completed all 258
steps, including the embedded 606-test web suite. `git diff --check` passes.

The isolated Compose config was validated and its MariaDB plus server
containers were running. After backing up the disposable runtime binaries, the
server container was rebuilt and restarted without running setup or database
migrations. All six hs-node processes returned ready, MariaDB remained healthy,
and the dashboard health build ID matched this dirty checkout. Two status reads
before a zone was registered correctly contained no zone recipients. After
starting synthetic `qcat` on host 1 and confirming it appeared in the cluster,
Rules generation 77 returned HTTP 200 with World and zone-server ID 1 both
`succeeded`. The zone was stopped through its token-bound control path and
verified inactive. Temporary API tokens were revoked. The test did not change
rule data or player state.

This closes reload-status API, UI build and one active-zone receipt acceptance;
it does not prove parity across all Spire workflows. The full browser
interaction path remains open. Claude also raised separate possible state and
edge-case issues in other in-flight edits. Source review confirmed three
defects: barter can partially insert buyer items before currency is taken and
has no durable cross-party rollback receipt; item operator actions mishandled
stackability, unlimited charges and lore conflicts; and inspection's normal
`stale`, `busy`, and `too_large` zone statuses were mapped to malformed-payload
502 errors. The inspection status and item charge fixes are recorded below.
Lore-conflict validation is now implemented with exact-slot exclusion and
candidate pair checks; its focused inventory regressions are being compiled.
None of these workflows is accepted as parity until runtime checks pass.

The inspection status mapping is now corrected in World and HS Control: valid
failure envelopes map to 409 stale selection, 429 busy, or 413 response too
large, while unknown or malformed statuses still fail closed. The focused
`player_inspect_api_test` passes and `git diff --check` passes. The target
build completed successfully. This status-only correction has not yet been
rebuilt or exercised in the disposable container, so live acceptance remains
open.

### 2026-12-24: operator item charge policy correction

Source review confirmed that item operator set/update validation was using
`StackSize > 0` as the stackability test and could not create an item with
`MaxCharges == -1` in its unlimited state. Zone now keys stack validation on
the item's `Stackable` flag, bounds stackable charges by `StackSize`, limits
finite nonstackable charges by `MaxCharges`, and accepts the `-1` sentinel only
for unlimited nonstackable items. An omitted charge value now defaults
unlimited items to `-1`, stackable items to one, and finite charged items to
their declared maximum. Focused helper assertions cover these policies and
invalid metadata. The host `world`, `zone`, and `hs-control` targets rebuilt;
`live_command_limits_test` and `player_inspect_api_test` pass, and
`git diff --check` passes. Runtime item acceptance and relog persistence are
still required before counting this as parity. Qwen4's first request failed
with sandbox `Operation not permitted`; its escalated focused review is
timed out. Claude could not reach its API (`EAI_AGAIN`). The lore-conflict check
is addressed in the next source change below; durable barter transactions
remain an unresolved state-safety blocker.

### 2026-12-24: operator inventory lore checks

Inventory lookup now accepts an optional excluded slot, including roots,
general/bank/trade bag children, and the visible cursor item/child. Existing
callers retain their original all-slot behavior. `Client::CheckLoreConflict`
uses that exclusion while keeping the established shared-bank exception.
Operator item set checks the replacement base and augments against the rest of
the inventory; item update checks replacement augments against the rest while
allowing metadata edits to an unchanged base. Both paths check candidate base
and augment items against each other with the existing `ItemData` lore rule.
The focused `inventory_lore_test` covers exact root and child exclusion,
remaining conflicts elsewhere, cursor-front exclusion, augment conflicts, and
standard and grouped candidate lore rules. It passes along with
`live_command_limits_test` and `player_inspect_api_test`; `git diff --check`
passes. The container-native World, Zone and HS Control build completed all
232 steps. I preserved and hash-verified the exact running binaries, restarted
only the disposable server container, and left its separate MariaDB container
running. All six HS Node processes and both zone hosts reported ready; the
restarted process hashes match the newly built binaries; HS Control health
returned `ok: true`; and the dashboard returned HTTP 200. No database setup or
migration ran. A disposable authenticated item edit, relog persistence check,
and failed-save recovery check are still required before acceptance.

Spire remains installed. Full parity and the isolated Spire retirement and
rollback rehearsal remain outstanding.

### 2026-12-24: barter ordering review follow-up

Qwen4 reviewed the buyer and seller handlers plus the seller-side validation
code through an authenticated local request. The source confirms that
`Barter_SellItem` inserts the buyer's items and deducts the buyer's currency
before `Barter_BuyerTransactionComplete` runs `DoBarterSellerChecks`, removes
the seller's item and credits the seller. Failures after buyer mutation enter
manual reconciliation because there is no exact durable mutation receipt.
The internal packet has no transaction identifier or duplicate guard. A
duplicate delivery could therefore repeat a mutation, but the reviewed source
does not establish that the current transport retries packets; treat replay as
a protocol risk, not an observed runtime failure. Offline participants have
no durable notification path in the reviewed router; connected counterparts
are routed to their current zone where available.

This review confirms the durable cross-zone journal remains a parity blocker.
The journal must preserve owning-zone write authority, atomically record each
side's state transition with its player mutation, bind exact item and currency
receipts, and recover or reject repeated requests without guessing. No barter
code or schema changed in this follow-up. The focused `BarterProtocolTest`
source regression passed 3/3; this suite checks routing and failure-path source
shape, not transactional runtime behavior. Qwen4's first design draft
incorrectly claimed the handlers had no `HS_ACTION_UNIT`; the source explicitly
opens one per world message. Its later escrow-first sketches still left
unverified item reservation, exact compensation and post-commit reply details,
and one recovery answer introduced storage and quorum mechanisms absent from
Hailstone. None was integrated. Claude's independent request failed before
returning a review because its API hostname did not resolve (`EAI_AGAIN`); no
Claude finding is counted.

One bounded `playprobe` attempt was also made with the authorized local client
assets and synthetic test-account settings. The configured server address
matched the disposable cluster's published UDP login gateway, but `playprobe`
exited with status 1 without a zone-entry or camp marker. The private output
was deleted after extracting those flags, so the failure stage is unknown; the
test-account settings were not independently matched against the isolated
database. This does not verify client login, item persistence or live actions.


### 2026-12-24: reject invalid default item charges

The `set_item` path now validates the selected charge count against the item's
stackability, stack size and MaxCharges metadata before narrowing it to the
`int16` used by `CreateItem`. This closes the omitted-charges path where the
default helper returned one for invalid nonstackable MaxCharges values and
would otherwise allow malformed metadata through. Regression assertions cover
invalid MaxCharges values -2 and 32767.

Qwen4 independently reviewed the HsCluster transaction ordering and confirmed
that its current dispatch path returns before the normal world-message action
unit opens; no commit-ordering fix was warranted. Qwen4's first code draft for
this item change invented unrelated paths and APIs and was rejected. It later
identified the value-narrowing concern; the implementation validates the
`int32` value before conversion. Claude reviewed the described logic and found
no issue, while noting it did not inspect source or run tests.

The existing build cache points to another checkout and was left untouched. A
fresh build configured with ccache and vcpkg binary caching disabled. The
`live_command_limits_test` passed, and the full `zone` target completed,
including compilation of `zone/worldserver.cpp`. `git diff --check` passed.
The build emitted unrelated warnings in legacy packet and quest code. Runtime
item acceptance, relog persistence and failed-save recovery remain open. This
change alone does not close item editor parity.


### 2026-12-24: database export category fixture

The synthetic backup export test now records the fake `world database:dump`
arguments in its artifact and verifies that content, player, bot, state, system
and login flags are all passed independently. It also verifies `--all` and
`--compress` are absent when not requested. The existing all-tables artifact
check and owner-cancellation path still pass. The `backup_export_test` target
compiled and its fixture passed. Claude reviewed the test source and found no
concrete defect, while noting that process launch and cancellation behavior
were not included in that review. Qwen4's test-file review timed out; its code
draft invented an unrelated test framework and APIs and was rejected. This is
synthetic command construction evidence, not authenticated API acceptance or a
real database backup.

### 2026-12-24: disposable backup export credential path

The authenticated all-category backup failed because `world` runs from a
read-only server root and the dump service tried to create `login.my.cnf` in
its working directory. The service now creates the credentials file in the
dump directory, which the API creates as a private workspace; exclusive,
no-follow creation and mode `0600` remain in place, and all database client
calls use the computed path. Qwen4 generated a focused patch for this fix; the
integrated change was checked against the current service code and built by the
host `world` target. A direct run as the service UID passed for player, content,
state, system and login categories. A player dump also passed with a private
path containing spaces and an apostrophe; the credentials file was removed.
The initial bot-category attempt found no `bot_` tables because the disposable
cluster had `Bots:Enabled=false` and `bots_version=0`. With the server stopped,
the official bot-table bootstrap was applied and the supported bot migration
track advanced to 9057; 21 bot tables were present afterward and the synthetic
character count stayed at four. The authenticated compressed all-category
export then passed, downloading all 34,157,919 bytes and validating the gzip.
The temporary token and export workspace were removed. The disposable cluster
currently has the bot schema and `Bots:Enabled=true` for continued testing.
Claude's independent review timed out; the narrower attempt failed on provider
DNS, and Qwen4's follow-up review timed out. The patch was verified through
source inspection, host builds and authenticated disposable API acceptance.
This does not close the browser file-picker or restore comparison.

### 2026-12-24: full map archive transfer

The isolated map export completed its authenticated 1,006-chunk transfer of
1,054,293,813 bytes. The transfer encountered the session request limit; the
acceptance script honored `Retry-After` and continued. `gzip -t` and `tar -tzf`
passed, with 2,038 archive entries. The temporary owner token, downloaded
archive and server export workspace were removed, and HS Control health
returned `ok`. This verifies the full API transfer; browser file-picker
interaction and Windows support remain open.


### 2026-12-24: synthetic backup selection UI walkthrough

A local headless Chromium session exercised the real HS Control Status page
against synthetic API responses and a stubbed File System Access writer. The
walkthrough deselected All tables, selected only Player, kept compression on,
and verified the POST request carried `all_tables=false`, `player=true`, and
all other category flags false. The UI received a 17-byte synthetic archive
chunk, wrote it to the stub, closed the writer and showed its download
completion message. This covers the page's selection, job polling, chunk
client and writer lifecycle against fixtures; it does not verify a native OS
file picker, a live API transfer or archive integrity.

The restricted shell could not access Docker or localhost, so its earlier
empty-container and closed-port observations were not valid. Read-only checks
confirmed the isolated Hailstone project running with all six managed processes
ready, health `ok`, and dashboard HTTP 200. The server's `/src` mount is this
workspace and its `/server` runtime matches the isolated environment file. That
private file pointed at a stale source checkout, so `CONTROL_SOURCE_DIR` was
corrected to this workspace and the file mode set to `0600`. A later live UI
acceptance passed as recorded below. No player rows or server processes were
changed; a short-lived owner token was revoked and its export workspace was
removed. The token and export audit records remain in the disposable database.
The native browser picker, Windows support, backup/restore comparison, and
retirement/rollback remain open. The first Qwen4 code-generation call timed out;
a later Qwen patch was independently reviewed by Claude, which identified
unsafe-integer parsing and invalid-value display gaps. Qwen4's follow-up patch
added safe-integer checking and invalid-value handling; its final refinement to
preserve the existing `0 / 0` display is pending. No patch has been applied yet.


### 2026-12-24: live backup browser acceptance

The isolated HS Control project was already running; the main Spire-backed
server was not touched. The test database had four character rows and 21 bot
tables. Two temporary 15-minute owner API tokens were created during the probe. The
first was revoked after a setup check exposed the actual `auth/me` response
shape before any browser activity; the second was used only by the headless
Chromium session and then revoked. Both tokens were verified revoked. The real Status page was opened against the live API. With
All tables disabled and Player selected, it sent the expected category flags,
polled export job 2, transferred all 12,793 compressed bytes through the real
authenticated chunk endpoint into a stubbed File System Access writer, and
closed the writer. Chromium's gzip decompressor accepted the archive and
reported 112,640 decompressed bytes. The export workspace was removed; no
archive was written to disk. HS Control health remained `ok`, and all six
managed processes remained ready afterward. This verifies the browser's live
selection, job, authenticated chunk and writer flow with the existing
disposable data. The native OS file picker and actual restore comparison remain
untested.


### 2026-12-24: crash release stack summary validation

The crash release table now formats resolved/unique stack counts through a pure
helper. It accepts only canonical nonnegative decimal strings within the safe
integer range, rejects resolved counts above total, uses exact BigInt floor
arithmetic for percentages, preserves `0 / 0`, and displays an em dash for
missing or malformed pairs. Qwen4 generated the focused implementation and
regression cases. Claude's independent source review found no production defect
and identified that the tests did not distinguish floor from rounded or
precision-losing arithmetic; those boundary cases were added. The focused
`crashes.test.ts` suite passed 7/7 and the full web suite passed 608/608.
`svelte-check` reported zero errors and warnings, and a production Vite build
succeeded. The build retains the existing
large JavaScript chunk advisory. The changed UI is not installed in the live
disposable runtime, and native browser interaction remains open; this does not
close crash triage parity.

The updated crash summary bundle was staged into the isolated runtime after
its production bundle and matching manifest were checked. The prior bundle is
retained at `bin/hs-control-web.rollback-parity-20261224-a`. Only `hs-control`
was restarted; the dashboard returned HTTP 200 and all six managed processes
were ready afterward. Headless Chromium then opened the deployed Crash page
with a temporary owner token and synthetic release rows. It rendered `3 / 5 (60%)`, preserved `0 / 0`, and showed em dashes for malformed, out-of-range and
precision-unsafe values; the token was revoked. This checks the deployed UI
against synthetic crash API rows, not live crash records. The CMake web target
was unavailable in the existing build tree because its GUI option was off, and
reconfiguration stopped at vcpkg compiler detection. A direct production Vite
build and manifest generation succeeded and produced the bundle used for this
isolated acceptance.

### 2026-12-24: current-beta crash ID and triage selection

The v6.0.0 `Release.vue` review confirmed ID-based crash selection, per-crash
resolve/reopen and selected-crash restoration after reload. HS Control now has
a strict read-only `GET crashes?id=` path under the existing
`logs.read` + `cluster.read` permissions. It returns at most one latest event,
rejects an ID combined with other query modes, and keeps events with no
decision row through the `LEFT JOIN`. The UI refreshes a selected event by ID
when it is absent from the current page, preserves its detail after resolve or
reopen under All, and closes it when a state filter no longer matches. The
legacy PID-based expected path was removed from the detail panel because
supervised launch reports use a distinct event-matched launch ID. The panel
still links to Logs and loads the authorized report separately.

Qwen4 generated the focused correction to remove the misleading log path and
the initial selection-retention change. Its larger follow-up task to generate
the ID API path timed out; that implementation was written after Claude's
review and then checked independently by Claude. Claude caught a `LEFT JOIN`
condition that would have hidden events with no decision, inaccurate lookup
failure messages, and a stale-page transition edge. Those were corrected.
The review also raised a possible late stack callback; source inspection of
`StackDecision.svelte` shows it checks `destroyed` before calling the parent,
so that callback does not run after unmount.

The container-native `hs-control` target compiled successfully. The host build
tree still fails during vcpkg compiler detection. The final repository
`hs_control_web` target passed Svelte diagnostics with zero errors/warnings and
all 607 tests across 91 files, then produced the manifest-matched bundle. The
existing large-chunk advisory remains. The new binary and bundle were installed
only in the disposable cluster; exact previous copies remain under
`bin/hs-control.rollback-parity-20261224-crash-id` and
`bin/hs-control-web.rollback-parity-20261224-final-crash`. Only `hs-control`
was restarted, and the mapped health endpoint and dashboard returned HTTP 200.

The live Chromium walk found 36 crash events, one release group and 36 rows in
the exact-release drilldown. A synthetic event with no prior action returned
as one open row by ID; combining `id` with `offset` returned 400, and a missing
ID returned an empty list. The real crash page resolved and reopened that
event, kept its detail selected through both transitions, and showed two
decision history rows. The original open state was restored; the two
acceptance history entries remain in the disposable database. The temporary
owner token was revoked. The selected event had no retained local report, so
the UI correctly showed the unavailable state without exposing report text.

This does not close crash-triage parity. The disposable database has fewer
than 50 crash rows and no recognized stack keys, so the UI's selected-ID
fallback for an event outside the current page and the stack-group interaction
were not exercised live. A positive in-page rendering of a retained report
remains open; the earlier 230-byte report acceptance was API-level only.
Spire's per-record actions and release-version browsing for imported crash
archive rows were a source-confirmed gap before this implementation. Spire
stays installed pending the other beta workflows, complete browser acceptance,
and the isolated retirement and rollback rehearsal.

### 2026-12-24: beta crash webhook consumer correction

Direct inspection of the v6.0.0 beta source corrected the earlier ledger claim
that its webhook had no delivery consumer. `CrashLogWatcher` reads
`web-admin.discord.crash_log_webhook`, watches `logs/crashes`, responds to
new-file creation, reads the full file after one second, strips `[Crash]`
prefixes and calls the Discord sender with cleaned content plus server and
filename metadata. The configuration view saves the destination through the
server configuration API. HS's current helper watches complete local `.rec`
records produced by zone processes and can preview or optionally deliver only
a bounded timestamp, signal and thread category. It uses a private local
receipt database and fixed Discord HTTPS validation; it does not include
server names, paths, raw reports or process IDs in the outgoing content.

This leaves material parity gaps in the HS dashboard's destination controls,
coverage of Spire's `logs/crashes` files and v6.0.0 configuration and delivery
acceptance. A full-report webhook would cross a sensitive data
boundary, so acceptance must use a local synthetic receiver and sanitized
fixtures. No Discord destination was contacted. The existing loopback HTTPS
helper tests establish only HS helper behavior, not beta-equivalent operation.
Spire remains installed.

### 2026-12-24: imported crash archive release and record actions

HS Control's imported crash archive now accepts exact, case-sensitive
`server_version` filtering, with optional offset paging. Fingerprint lookup
remains a separate all-release operation. Individual stored rows can be
resolved or reopened after confirmation. The API locks by archive ID, compares
the complete six-field snapshot, rejects stale and no-op decisions, guards the
revision in the update predicate and audits the single ID in the same database
transaction. The UI refreshes the active page or fingerprint group after a
successful row action. Operator guidance now distinguishes single-record and
group decisions.

Regression cases were added for exact-release selection and paging, rejected
combined filters, unsafe release values, per-record resolve/reopen, stale
retry and proving a neighboring record remains unchanged. The isolated
container build recompiled the API and completed Svelte diagnostics with zero
errors or warnings and all 607 browser unit tests across 91 files. The
production build retained its existing large-chunk advisory. The focused
`definitions_db_test` fixture now has a crash-archive-only mode, and its
disposable MariaDB fixture matches the current `TEXT` rule-value schema. The
full fixture still stops in the pre-existing RuleCatalog test because its
response contains a `private_` marker. The isolated archive-only MariaDB
fixture passed all 259 checks, including exact-release paging, stale and
no-op rejection, per-record resolve/reopen, unchanged neighboring rows,
group decisions, audit failure rollback, and the 1,000-row bound. No archive
rows were created or changed in the live cluster. A focused headless Chromium
walk also passed the release filter, applied-filter paging, single-record
snapshot write and refresh, separate cross-release group write, post-write
state rendering, and stale-row clearing after a failed refresh against a
synthetic API. The full browser walk still fails before crash pages at its
existing account moderation fixture.
Qwen4 identified that the strict rollback helper is ineffective after failed
COMMIT because DBcore clears its transaction-active flag before returning.
Claude identified the applied-versus-edited release filter, stale display
after failed refresh, and conflict classification for unreadable rows. These
findings were corrected and checked against the implementation. All four
crash decision paths now send one best-effort, non-retrying SQL ROLLBACK after
failed COMMIT. A lost connection can still leave the commit outcome
indeterminate, so COMMIT is never retried. The rollback failure path has not
been fault-injected. Qwen4's focused follow-up code-generation request timed
out; the final UI refinements were integrated from the reviewed findings and
verified by the focused browser walk. The compiled binary and bundle were activated in the
disposable runtime by restarting only HS Control. Its running process now
matches the built binary, the health endpoint reports `ok`, and all six
managed processes are ready. The prior running executable and bundle are
preserved as `bin/hs-control.rollback-parity-20261224-archive-actions` and
`bin/hs-control-web.rollback-parity-20261224-archive-actions`. No authenticated
archive request was made against the live disposable DB. Authenticated
disposable-cluster acceptance remains open. Spire remains installed.

### 2026-12-24: latest beta and crash-alert revalidation

A read-only GitHub releases API check returned v6.0.0 as the newest published
prerelease, published December 21, 2026 at commit
`5161f5c66c86df90258bb403f4d299a17a4735ae`; v5.11.0 is the preceding beta.
A public tag query returned the exact v5.11.0 and v6.0.0 commit IDs, and the
local v6 source checkout is detached at the current release commit. The v6
Linux asset downloaded earlier was only 4,191,525 bytes and failed ZIP
validation. A fresh release download at
`/tmp/spire-v6.0.0-linux-amd64.verified.zip` is 177,677,471 bytes; SHA-256
`01233db289d2e2c433040276ee30a157d01496cd9325692610e8e511f23e04f0` matches
the GitHub asset digest, and `unzip -t` passed. Runtime results follow below.

The existing crash-alert helper revalidation passed `test_crash_alerts.py`
(5/5). `test_crash_delivery.py` was run via unittest discovery with loopback
socket access and passed 1/1 against its temporary synthetic HTTPS receiver;
no real Discord request was made. The existing Hailstone disposable stack is
running. The v6 release has no authentication, so any side-by-side UI check
must stay bound to loopback and use a separate disposable database. The initial
checks had not started a beta process; the later isolated startup and API probe
are recorded below. No Hailstone server or player state was changed.

Qwen4 code-generation attempts for adding opt-in `logs/crashes` report handling
timed out twice, including a focused retry with only the helper and tests; no
patch files were returned. Claude's standalone public-release research request
also timed out. The current dashboard destination controls, full beta-style
server crash report delivery, beta process runtime comparison, remaining
partial workflows, and retirement/rollback rehearsal remain open.

Later on December 24, Qwen4 returned a focused watcher spawn-retry test patch.
Claude's review identified timing and PID-file races in that draft. The test
was revised to inject exactly one `posix_spawnp` failure with the Linux linker
wrapper, poll for a complete PID, check the supervised child is still live,
and unwind the watcher on assertion failure. The focused target rebuilt and
`crash_alert_watcher_test` passed. This verifies supervisor retry and child
reaping in a local synthetic fixture; it does not verify delivery to an
operator destination or crash recovery in the disposable cluster.

The current configuration page also passes `npm run check` with zero
diagnostics, and `crashWebhook.test.ts` plus `configuration.test.ts` pass 5/5.
These cover frontend URL validation and redacted status projection. They do
not independently reverify authenticated mutation. Earlier isolated database
acceptance already covered authenticated set, replacement, status and clear,
including one-way audit fingerprints with no URL substring and refusal of an
unsafe file mode (see [configuration parity evidence](#evidence-and-limits)).
Read-only container discovery reconfirmed that the disposable Hailstone and
v6 beta containers are running. The configured destination path's file remains
absent in the Hailstone container, so delivery is not active; no live webhook
traffic was attempted. The poller is still a direct child of `hs-control`, and
the loopback-only `GET /api/v1/health` returned `{"build":"dd4b0765bfc6-dirty","ok":true}`.

Comparing v6's `strings.Split(contents, "\n")` cleanup with HS's report
formatter found that Python `splitlines()` also separated U+2028 and U+0085.
HS now splits only on LF, matching the beta while retaining the existing
`[Crash]` prefix cleanup. A regression test covers both Unicode separators;
Qwen4 generated the minimal code and test patch, which was checked against the
v6 source and integrated. The helper and loopback TLS delivery suites pass
27/27. Claude's independent review request timed out after 180 seconds. This
is payload-format parity evidence, not live disposable crash delivery.

After that initial check, the verified v6 binary was extracted into a private
temporary directory and started as `spire-v6-parity` on the existing disposable
Compose network. Its copied runtime config selects the separately cloned
synthetic schema `hsp_spire_proof`; the host port is bound only to
`127.0.0.1:13010`, Basic Auth is enabled, and Sentry is unset. The first launch
attempt showed that beta startup checks for a separate `EQEmuTools/eq-asset-preview`
release and downloaded a partial `/tmp/build.zip` before its HTTP listener
opened. Source review found `SKIP_ASSET_CHECK` guards that download path. That
first container was stopped and removed; its partial download was thereby
discarded. The container was recreated with `SKIP_ASSET_CHECK=1`, preserving
the disposable schema and loopback-only binding. One authenticated GET to
`/api/v1/routes` then returned HTTP 200 with 115,227 response bytes. Parsing
that runtime response found 2,009 unique registered method/path pairs across
1,478 registered paths; two Echo not-found entries added two placeholder
paths to the 1,480 paths in the raw response.
An authenticated GET of `/` returned HTTP 200 and the embedded SPA shell
(1,488 bytes). These endpoint and shell checks establish service reachability;
they do not show that HS Control implements the same API operations or that
the beta's browser workflows work against the cloned schema. The component
inventory remains 0 Verified, 87 Partial, 0 Gap, 0 Review and 5 Excluded;
`spire_inventory.py --require-verified` exits 1 with “Workflow verification is
incomplete. Keep Spire available.”
The runtime beta route response contains 2,009 distinct method/path pairs,
compared with 212 from the existing `build/bin/hs-control routes:dump` binary.
That binary's exact source revision was not established in this check. API
counts are not a parity ratio: Spire generates broad per-resource CRUD routes
while HS Control uses purpose-built endpoints. The counts are retained as a
baseline for mapping API-backed workflows, not as feature coverage evidence.
The beta process is now running; this verifies API startup and route-list
availability, not browser parity or operational behavior. The Hailstone stack
and player state were not modified. Qwen's generated local-only readiness
probe timed out, and Claude's independent source review also timed out; neither
returned a patch or findings. Provider-backed code generation and review need
to be retried when those endpoints respond.

Qwen4 then generated the runtime JSON route counter and focused tests. Its
first integrated diff had invalid hunk counts and returned before the
`--require-verified` gate; that diff was rejected. Qwen's correction request
timed out, so the generated counter and CLI integration were applied with the
gate preserved: combining `--runtime-routes-json` with `--require-verified`
continues the workflow audit and still fails while any in-scope workflow is
unverified. `test_spire_inventory.py` passed 27/27. Against the captured v6
response, the CLI reports 2,009 unique method/path pairs across 1,478 paths,
with method counts DELETE 268, GET 882, PATCH 269, POST 314 and PUT 276. The
combined route-count and required-verification command exits 1 with the
expected “Workflow verification is incomplete. Keep Spire available.” gate.
Claude review attempts timed out or failed DNS (`EAI_AGAIN`); Codex checked the
integration and test results locally. No beta or Hailstone server state was
changed by this tooling update.

Crash triage baseline revalidation passed `test_crash_alerts.py` (5/5) and
`test_crash_delivery.py` (1/1) against the loopback synthetic HTTPS receiver.
The beta's full-report watcher is started by `Launcher.Start` only in CLI
application mode; the `http:serve` test container has launcher startup disabled.
A synthetic local webhook URL was briefly loaded into its private disposable
config, but the watcher was not started and no request was sent. Starting that
launcher could also start game services on the shared disposable network, so
the full-report runtime check was stopped. The synthetic webhook was cleared
and the empty test directories were removed. Full-report runtime acceptance
and HS Control report delivery remain open.

On December 24, three Qwen code-generation requests for the HS full-report
helper timed out after the initial documentation-heavy request returned HTTP
400; no crash-report patch was produced. The beta source check shows
`CrashLogWatcher.Process` starts from `Launcher.Start` only in CLI application
mode. The disposable `http:serve` instance has launcher startup disabled.
Enabling the launcher for this test could start World or zone processes on the
shared disposable network, so the local receiver was stopped before any report
was created and no webhook request was sent. The temporary webhook setting was
cleared, the empty test directories were removed, and the running beta was
rechecked at zero restarts on loopback. HS full-report delivery remains a real
parity gap.

Correction to the preceding runtime note: a later isolated CLI-only beta test
started the v6 crash watcher from a copied lab config. The lab had no
`bin/world`, disabled optional services, used a loopback World address, and
pointed its webhook at a one-request synthetic HTTP receiver on the disposable
container network. One synthetic crash report with a sentinel was delivered in
a POST; the receiver recorded 182 bytes, valid JSON and the sentinel. This
verifies Spire's full-report webhook path only; it does not verify HS Control
delivery and no Discord endpoint was contacted. The exact launcher process was
then confirmed absent, no World or zone process was present, and only the
temporary lab directory was removed. The v6 HTTP service remained running with
zero restarts and loopback-only host binding. Qwen4 code generation was retried
with the focused helper and test files; the sandbox denied the LAN request with
`Operation not permitted`, and its host-level retry did not return a patch.
Claude has not supplied an independent review of this crash-report
implementation. HS full-report delivery and its focused tests remain open.

On December 24, HS Control's crash-report delivery now has an opt-in
`--include-reports` path for completed supervised reports in `logs/crashes`.
The crash writer appends a completion marker on its normal and handled-error
exit paths; the helper ignores older reports, rejects links and non-regular
entries, caps content at 1 MiB, resumes chunk delivery across polls, and keeps
network calls outside SQLite transactions. A private poll lock prevents
concurrent scheduled runs. Operator docs describe the privacy boundary and
truncation behavior. The helper suite passes 16/16; loopback synthetic HTTPS
delivery passes 2/2, including full-report chunk delivery and receipt
suppression. The changed `common/crash.cpp` translation unit compiles using the
existing compile command. No Discord endpoint was contacted. This does not yet
verify that a live disposable Hailstone crash writes and then delivers the
completed report end to end, so crash triage remains Partial and the removal
gate remains closed.

Qwen4 returned a code-generation draft, but it assumed the `.rec` rows had a
report-ID field; source inspection showed they do not, so that draft was
rejected. A corrected Qwen request was denied inside the sandbox, and its
host-authorized retry timed out. Claude's independent reviews identified the
report-layout mismatch, historical backfill, completion/race, chunk retry,
SQLite lock, non-regular-file and 1 MiB boundary issues. The implementation
was revised to address those findings. The final targeted Claude pass reported
no concrete findings and confirmed the completion marker is last on orderly
POSIX crash-handler exits; Windows report completion is outside this local
Linux helper's scope. No provider received credentials or private server data.

### 2026-12-24: crash report webhook payload parity

Source comparison with Spire v6.0.0 found that its webhook adds the configured
server label and report basename, removes each line's prefix through the first
`[Crash]` tag, numbers chunks, and formats them as escaped bash code blocks.
HS now matches that content behavior while keeping every formatted Discord
message within 1,800 UTF-8 bytes. The label is an explicit `--server-name`
option (default `Hailstone`) and rejects line breaks and bracket/markdown
control punctuation. Receipt digests cover the rendered payload, so a changed
label or formatting invalidates prior chunk receipts and safely retries the
current report. Unit coverage checks cleanup, metadata, code fences, backtick
escaping, Unicode byte bounds and rejection of an unsafe label. The helper and TLS
delivery suites passed 21/21 using a synthetic loopback receiver; no Discord
endpoint was contacted. Qwen4's focused code-generation request timed out,
and Claude's 180-second review request timed out before returning findings.
The isolated live-crash-to-Discord flow remains unverified; crash triage is
Partial and the removal gate remains closed.

### 2026-12-24: continuous crash alert polling

The local helper now has `--watch` mode for a supervised process. It rereads
the private destination every cycle, delivers redacted alerts and optionally
completed full reports, holds the existing inter-process poll lock only for
one batch, retries generic delivery/configuration failures, and stops on
SIGTERM or SIGINT. The interval is bounded to 0.1–60 seconds and defaults to
one second. Tests cover destination refresh, failure redaction, bounded
retries, signal-handler restoration, UTF-8 chunk boundaries, and worst-case
backtick expansion through four-digit chunk numbers. The synthetic TLS suite
also ran `--watch` through a complete multi-chunk report delivery and confirmed
receipt suppression on the next poll. The helper suite and synthetic TLS
delivery tests pass 25/25; no real webhook was contacted.
Qwen4's implementation request, Claude's independent review and a Gemini
backup review all timed out before returning results. HS Control now has a
Linux child supervisor wired into its own lifetime when the private destination
setting is configured. The helper is installed with HS Control, starts with a
fresh receipt cutoff if its private receipt file does not exist, and is stopped
and reaped during orderly HS Control shutdown. The source, focused lifecycle
test, and HS Control target build pass; a test child confirmed the argument set,
absence of an inherited sentinel variable, and shutdown reaping. This does not
establish startup under the disposable service manager, recovery after an
HS Control crash, or actual Discord delivery. Crash alert delivery remains
Partial; live disposable service acceptance and the isolated retirement/rollback
gate remain open.

### 2026-12-24: legacy crash report filenames

Source inspection found that Hailstone's unsupervised Linux processes still
write `crash_<zone-or-process>_<pid>.log` alongside supervised UUID reports.
HS report discovery now accepts those bounded native filenames, rejects links
and non-regular entries, and includes device, inode, size and mtime in each
legacy receipt identity so a later crash after PID reuse is not suppressed by
an earlier receipt. The synthetic test delivered, suppressed a repeat, then
delivered changed content at the same filename after simulated PID reuse. The
focused suite passes 25/25 with synthetic TLS delivery. The isolated
`crash_report_test` now forks a child, raises SIGABRT with GDB unavailable,
and verifies that the native handler writes a legacy PID-named report and
completion marker; `crash_report_test` builds and passes. This does not
exercise helper delivery against that generated file, a running disposable
cluster, or process-manager startup. Those acceptance gates remain open; no
real Discord endpoint was contacted.

On December 24, descriptor coverage was extended for three v6-only content
models. `base_data` uses its existing content-feed domain and composite
`level:class` journal key. `blocked_spells` is marked for zone-boot visibility
because zones cache its rows at startup. `books` is on-demand because
`SharedDatabase::GetBook` queries the content database on lookup. The registry
obtains columns and primary keys from `information_schema`; no schema or live
database was changed. Descriptor assertions and operator lifecycle notes were
added. This is source coverage only: focused tests and isolated publishing,
restart, and lookup checks have not been run. It does not establish parity for
the remaining Spire-only content models or close the removal gate. Qwen4's
focused source-grounded patch independently matched these descriptor and
assertion changes after its file attachments proved unavailable; its first
attachment-free draft described a different registry and was discarded.
Claude's source review failed to reach its API server (`EAI_AGAIN`), so no
independent Claude findings are available for this slice.

The next content pass added read-only catalog entries for `grid` and
`grid_entries`, plus an editable `graveyard` descriptor. Claude review caught
that Spire's waypoint schemas use zone-scoped composite keys and the generic
single-column `Reference` cannot safely express `grid_entries(zoneid,gridid)`
to `grid(zoneid,id)`. Those waypoint tables therefore remain read-only until
composite reference checks can guard writes and parent deletion. Graveyard
rows are editable with the read-only `zone.graveyard_id` reference declared so
the publish orphan check blocks deleting a configured graveyard. All three
models are zone-boot cached; operator notes require affected zone restart.
Focused runtime and disposable publish/restart checks have not been run. The
Qwen4 request for this group timed out. The changed `common/content_tables.cpp`
and an isolated translation unit including `tests/content_changes_test.h`
compiled successfully with the existing compile commands. `npm run check` in
`hs-control/web` passed with zero errors and warnings, and `git diff --check`
passed. The full C++ test build remains blocked: the `build` cache points to
`/src`, while `build-spire-parity-charge` reconfiguration fails during vcpkg
compiler detection. This catalog work does not close the parity gate.

The same source pass added `fishing` and `forage` descriptors as on-demand
tables, with required item references, optional fishing NPC references, and
zone references that treat zone ID 0 as the documented global row. Qwen's
draft incorrectly marked 0 as a required zone reference; source review caught
that the loaders select `zoneid = <current zone> OR zoneid = 0`, and the
descriptor and assertions keep zero as “no specific zone.” Claude review also
prompted reference assertions and a `blocked_spells` check: its nullable or
zero spell ID is a wildcard, while its `zoneid` is an exact zone lookup. The
descriptor now validates those references. Focused runtime publication and
live action checks remain open; this change does not close parity.

After the first descriptor additions, the v6 inventory reported 57 Hailstone
SQL descriptors versus 68 Spire content tables, with 43 shared names and 25
Spire-only model names. A later `skill_caps` descriptor brings the inventory
to 58 Hailstone descriptors, 44 shared names and 24 Spire-only model names.
This is a name comparison, not field, editability, or workflow parity.

The `skill_caps` descriptor uses feed domain 4 grouped by `class_id:skill_id`.
Journal key extraction now reads the before and after row images, so an update
that moves a row between groups owns both keys. The source check requires
`class_ == class_id` and a 16-bit cap. Skill-cap feed construction rejects
duplicate `(class_id, skill_id, level)` cells; HS Control also validates the
final table inside the publish transaction before commit. The two synthetic
disposable schemas each had 58,359 rows, no duplicate cells, and no class
mirror mismatches in an aggregate-only read. Runtime publication was not
performed. Qwen4 timed out on two grouped-journal code-generation requests;
Claude's review exposed the missing old/new key handling, ambiguous duplicate
cells and class mirror issue, which were addressed in source and descriptor
tests. C++ source and isolated test-header compilation passed; `npm run check`
and `git diff --check` passed. The full test runner remains unrun because its
CMake build is blocked by the stale cache and vcpkg compiler detection.

The strict inventory still reports 0 Verified, 87 Partial, 0 Gap, 0 Review,
and 5 Excluded and exits 1 with “Workflow verification is incomplete. Keep
Spire available.” Spire remains installed and available.

The v6 content inventory now includes an editable `damageshieldtypes`
descriptor, bringing the counts to 59 Hailstone descriptors, 45 shared names,
and 23 Spire-only content models. It journals server-only domain 17 by
`spellid`, requires that spell to exist in the next state, and follows the
registry's world-adopt path; clients do not receive the domain. Descriptor
and required-reference assertions were added, along with an operator lifecycle
row. Qwen4's first draft assumed a different registry API and invented
neighboring descriptors; it was discarded. A narrower request with exact local
context returned the matching code block, which was checked and integrated.
Claude's independent review timed out. The changed `common/content_tables.cpp`
and an isolated translation unit including `tests/content_changes_test.h`
compiled successfully. A broader compile of `tests/main.cpp` was interrupted
after unusually long compile time, so this header compile does not mean the
test suite ran. A runtime change-set publish and isolated adoption check remain
open. The strict inventory still reports 0 Verified, 87 Partial,
0 Gap, 0 Review, and 5 Excluded, so this descriptor does not close the removal
gate.

The `horses` table is now visible for inspection but remains read-only. The
zone code caches each resolved horse type per zone thread with no invalidation
path; the descriptor uses the zone-restart lifecycle and states that limit in
the UI. The exact local descriptor API was supplied to Qwen4 after its first
draft used an unrelated API; the corrected code block was adapted only for the
actual source path and helper. Claude's independent review timed out.
Inventory-name
coverage is now 60 Hailstone descriptors, 46 shared table names, and 22
Spire-only models, while edit and workflow parity remain incomplete.

`start_zones` is also visible for inspection and remains read-only. World
queries it during character creation, so a published edit would affect new
characters immediately; HS Control currently lacks zone-floor and
character-combination validation for these coordinates. Its `zone_id` and
optional `bind_id` references are declared. The Hailstone server source confirms
the exact query and spawn behavior. Inventory-name coverage is now 61 Hailstone
descriptors, 47 shared table names, and 21 Spire-only models, while edit and
workflow parity remain incomplete.

The descriptor source and an isolated translation unit including
`tests/content_changes_test.h` compiled successfully. A subsequent disposable
build compiled the current HS Control, web, World and Zone targets. Svelte
reported zero diagnostics and Vitest passed 607 tests in 91 files. The stack
restarted with all six supervised services ready, both zone hosts host-ready,
zero restarts and health `ok: true`; the build ID remains a generic dirty ID.

An authenticated API read confirmed the new editable/read-only descriptor
states. A reversible change-set acceptance inserted a type-0 damage-shield row
for a spell with no prior row, passed validation, published, received World's
`live_state=live` acknowledgement, reverted, received another live
acknowledgement and verified the row absent afterward. The feed advanced from
version 1 to 3 across the two publishes. No game client was connected, so this
proves the server-only journal/adopt path and rollback, not a live
damage-shield spell effect or character-creation acceptance. `git diff
--check` passed. The strict v6 inventory still exits 1 with 0 Verified, 87
Partial, 0 Gap, 0 Review and 5 Excluded: “Workflow verification is incomplete.
Keep Spire available.”

Crash triage was then exercised against the same disposable cluster. With no
game client connected, one zone host received an intentional `SIGABRT`; the
crash handler wrote a `.rec` record and a completed full report, and hs-node
restarted the host to ready. The helper parsed the actual `.rec` into its
redacted alert shape. Its full-report reader accepted the actual report; a
mocked in-process delivery sink verified chunk completion, resume behavior and
duplicate-receipt suppression. No webhook or external endpoint was contacted.
The zone host is currently ready. Destination management now passes authenticated
set, replacement, status and clear acceptance with persisted fingerprinted audit
rows in the disposable cluster. Full Spire-equivalent delivery of crash reports,
external Discord delivery and the update-failure cases remain open, so the Spire
crash workflow remains Partial.

The v6 global-loot model and controller expose row list, lookup, create,
update, delete and bulk routes with a relationship to the `loottable`. HS
Control now has an editable `global_loot` descriptor, the nonzero
`loottable_id` reference, validation for booleans, zero-disabled level bounds,
and distinct canonical pipe-separated race/class/bodytype/zone IDs, plus a
regression test. Hailstone's loader applies expansion/content-flag predicates
in SQL and snapshots matching rows when a zone boots, so operator docs call
for restarting affected zones after publication. The disposable container
rebuilt `hs-control` from the current mount, its supervisor restarted only
that process, and the localhost health endpoint returned HTTP 200 with
`ok: true`. An authenticated content-table API read reported `global_loot`
loaded, editable and `zone_boot`, with its `loottable_id` reference. The
short-lived read-only check and cleanup tokens were revoked, and a count query
confirmed no active temporary parity tokens remain. A disabled test row
referencing an existing loot table passed change-set validation and publish.
Its first revert was refused because the shared loot-restoration guard did not
recognize `global_loot`. The guard now validates the row and checks and locks
its `loottable_id` parent during publish. After rebuilding and restarting HS
Control, the existing revert draft validated and published; database checks
confirmed both change sets reached `live`, the test row was absent, and no
temporary parity token remained active. Because the test row had `enabled=0`,
it could not alter NPC loot; no zone restart or live drop-effect acceptance
was performed.

`common/content_tables.cpp`, an isolated translation unit including
`tests/content_changes_test.h`, and `tests/definitions_db_test.cpp` compiled.
The disposable loot fixture now tests global-loot restoration with an existing
parent, refusal for a missing parent, and a full delete/revert round trip. The
full `tests` target still cannot configure in the host build because vcpkg
compiler detection failed; the new integration test compiled but was not run.
Compiling `tests/main.cpp` directly also stops on missing generated
`hs_perl_lua.h`. `git diff --check` passed. The strict v6 inventory reports 62
HS SQL descriptors and 48 shared Spire table names, but still exits 1 with 0
Verified, 87 Partial, 0 Gap, 0 Review and 5 Excluded. Qwen's drafts used
nonexistent schema fields or helper APIs and were adapted against the actual
source; Claude's review timed out after 180 seconds. Independent provider
review remains open.

The crash-alert helper and delivery tests were rerun from `utils/control`.
All 16 helper cases and both loopback synthetic HTTPS delivery cases passed
(18/18); the first sandboxed attempt could not bind its local receiver, so the
same tests were rerun with loopback socket access. No Discord request was
made. A focused Qwen4 destination-management implementation request was
blocked by the sandbox with `Operation not permitted` before processing. A
Claude review attempt was stopped without a result. The dashboard destination workflow now preserves the private 0600 file,
keeps URLs out of responses and audit rows, and records one-way fingerprints;
its authenticated set/replace/clear path passed against the disposable database.
The overall Spire crash workflow remains Partial because full-report delivery
parity, external Discord delivery and failure-path acceptance are still open.
Spire remains installed.

### 2026-12-24: starting-item content workflow

Spire v6 exposes CRUD for `starting_items`; Hailstone's
`SharedDatabase::SetStartingItems` reads its rows during character creation.
HS Control now exposes the table as editable and on-demand. Its validator
checks positive item IDs, byte-sized charges, known playable class and race
IDs, canonical and distinct numeric deity/zone filters, ordered expansion
bounds, and the `0`-alone wildcard. Item, augment and zone references are
included. The reference model now represents a delimited
list, validates every token, and uses token-aware counts when checking
references and target deletions. The API reports the separator; the generic
row form leaves a list reference unlinked because its link model is scalar.
Operator docs describe the creation-time effect and validation.

The disposable container build of `hs-control` and `hs_control_web` passed.
The Svelte check had zero errors or warnings and all 607 web tests passed.
Four changed C++ translation units compiled with the existing host compile
commands, and an isolated translation unit including
`tests/content_changes_test.h` passed syntax checking. In the disposable
cluster, an authenticated content-table read showed the new editable,
on-demand descriptor and its pipe-list zone reference. An invalid playable
class was refused at put time, and a missing zone ID was refused at validation.
A synthetic row referencing an existing item and zone validated, published,
appeared in the content API, and was removed by a published revert. A follow-up
database count found no test rows or active temporary parity tokens. No client
was connected, so application to a newly created character was not tested.

Follow-up source review found the reference display endpoint used the
list-aware count but fetched rows with scalar equality. It now shares one
reference predicate for counting and fetching; focused assertions cover both
scalar escaping and pipe-delimited membership. The disposable HS Control build
passed after this fix, HS Control restarted, the health endpoint returned OK,
and the node process table showed all six configured services running and
ready. The references display itself has not yet had a live synthetic-list
acceptance, so this fix is source/build verified but not runtime verified.
The disposable MariaDB predicate check returned `1, 0, 0` for membership of
`7` in `7|8`, membership of `70` in `7|8`, and membership of `7` in `70|8`.
This verifies the database's exact-token behavior; it does not exercise the
authenticated HS Control references endpoint.

The disposable C++ test target was enabled and built using the existing
container dependencies. `ContentChangesTest` passes all 46 cases, including
the predicate SQL assertions. Its first run exposed two invalid pre-existing
global-loot test expectations: a max level equal to the baseline was valid,
and zone filter `0` was accepted by the validator. The test now uses a truly
inverted level range and records `0` as accepted. The full unrelated live DB
suite was not run.

Gemini independently reviewed the shared predicate excerpt and found no
concrete defect. It confirmed that count and row fetch use the same predicate
and that `FIND_IN_SET` does not prefix-match numeric IDs. Its comma-in-token
caveat does not apply to this numeric zone-ID list. Qwen4 generated an
additional test for all six optional augment references; Codex refined it to
use distinct IDs because duplicate reference checks are deduplicated. The
updated C++ test binary passes all 46 `ContentChangesTest` cases, including
the six distinct augment-reference checks.

The strict inventory parser's 27 regression tests passed. Earlier broad Qwen4
generation requests timed out, and Claude's first focused requests failed or
timed out. A compact Claude review later found no concrete defect. All provider
output was checked against local source and tests. The current v6 inventory reports
63 Hailstone SQL descriptors, 49 shared table names and 19 Spire-only content
models. The workflow inventory remains 0 Verified, 87 Partial and 5 Excluded;
the strict gate still says to keep Spire available. Spire remains installed.

### 2026-12-24: HS Control supervised crash poller

When the private `crash_alert_destination_file` setting is nonempty on Linux,
HS Control now starts and owns the crash poller for its runtime. CMake installs
the helper under `utils/control`; the poller runs with a small environment and
no inherited database or webhook variables. It is stopped on orderly HS Control
shutdown, and the supervisor waits for or terminates and reaps the child. Watch
mode creates a mode-0600 receipt database in the already-private destination
directory on first valid configuration, with no backfill before activation.
Operator docs describe the path, receipt location and platform limit.

The focused build passed for `hs-control`, `crash_alert_watcher_test`, and
`crash_report_test`. The lifecycle fixture checked arguments, environment
sanitization, recovery after an unexpected helper exit, and reaping of both the
old and replacement child. `crash_report_test` generated and validated a
legacy report with GDB unavailable. Python bytecode compilation,
`git diff --check`, and all 26 Python helper and synthetic TLS tests passed;
the loopback tests required local socket access. The disposable container build
passed for HS Control. An independent source review found no demonstrated
Linux lifecycle issue and flagged the glibc-only close-from call; it now uses
the same version guard as the existing quest source launcher. Startup logs say
supervision is active rather than claiming delivery before the child connects.
After a graceful restart, the API health check returned
HTTP 200, all six managed server processes were present, and exactly one
`crash_alerts.py --watch` child was directly supervised by HS Control with the
restricted environment. The configured destination file was absent in the
container, so this accepted startup only; no endpoint could receive a report.
Qwen4's retry timed out, and Claude's API lookup failed with DNS `EAI_AGAIN`.
No real Discord endpoint was contacted. A forced HS Control crash-recovery
check, destination-delivery acceptance, and retirement/rollback rehearsal have
not been performed. Crash alert workflow remains Partial and Spire must stay
available.

### 2026-12-24: calculator source revalidation against v6.0.0

The calculator comparison passed against the extracted v6.0.0 source. It checks
all 136 mask entries, the three equipment pairs, 57 ability IDs and all 53
beta parameter positions. The comparison now asserts the known Hailstone
parameter-count deltas for IDs 4 and 11, the beta labels for IDs 37, 41 and 51,
and Hailstone's editor labels. This exposed why the beta's 53 fields are not an exact
match for Hailstone's named editor fields: Hailstone adds or reorders fields
for server semantics, and the beta's ID 37/41 controls do not map directly to
the Hailstone level-only behavior. The extra Type 31 stays outside the beta's
Types 1–30 preset.

`bitmasks.test.ts` and `abilityTools.test.ts` passed 10/10; the complete Svelte
check reported zero errors or warnings. Existing packaged Chromium evidence is
still in the comparison section, but current browser interactions were not
rerun because this checkout has no resolvable Playwright Core module. The
calculator workflow remains Partial until the special-ability UI differences
are fully accepted and current browser acceptance is available.

### 2026-12-24: webhook inventory metadata

Compared with Spire v6.0.0 `DiscordWebhooks`, the HS Control inventory now
includes each stored webhook's name and a SHA-256 fingerprint of its configured
URL. The API and Configuration view continue to omit the URL itself. Existing
log-category and player-event references, including orphaned IDs, remain
visible. A synthetic C++ fixture covers names, configured and deleted status,
URL and token redaction, fingerprints, orphan references, empty destinations
and the 4096-row capacity bound. Frontend types and the Configuration table now
show names while keeping destination status redacted.

The `definitions_db_test` target compiled successfully, but its database-backed
fixture was not run: the available disposable MariaDB instance is not an empty
test schema, and an attempted credential-free connection was denied. Frontend
`npm run check` passed with zero diagnostics and
`npx vitest run src/lib/configuration.test.ts` passed 3/3. Gemini reviewed the
SQL projection and row mapping and found no concrete defect. Qwen4 code-generation
requests and Claude review timed out, so they did not provide usable results.

Webhook creation, editing, deletion, dependent-route handling, operator restart
guidance, quest dependencies and delivery verification remain open. This is a
read-model increment only; `ServerConfig, DiscordWebhooks` stays Partial and
Spire must remain available.

### 2026-12-24: webhook CRUD API slice

HS Control now has admin-only create, update and delete routes for webhook
records. Create and update accept bounded Discord HTTPS destinations, never
return the URL, and expose only names, status, deletion state and a one-way
fingerprint. Updates compare the current name, fingerprint and deletion state;
omitting `url` preserves the existing destination and an explicit empty string
clears it. Mutations use strict transactions and write one sanitized audit row on the same
connection, so the audit and database change commit or roll back together. Delete
locks and checks category and player-event references,
then returns 409 while any reference remains. The URL is absent from audit fields
and bound SQL query logs use sensitive prepared statements.

Qwen4 generated the UTF-8 validation helper and corrected its initial missing
three-byte overlong-encoding check. Codex integrated the corrected logic into
the webhook API. Gemini reviewed the implementation and identified concrete
follow-up requirements: use `admins.manage` alone for writes, make the audit
commit outcome accurate, validate all involved storage engines and lock
reference rows, distinguish deletion state in CAS, keep URL-preservation
semantics explicit, reject unknown fields and no-op updates, and correct test
fixtures. Source inspection confirmed `SqlAuthStore` shares the worker database
connection, so each webhook change and its one audit row now commit atomically.
The other findings were applied and are covered by rebuilt synthetic cases.
Claude's review timed out after 180
seconds. Qwen4's broader CRUD generation also timed out; its narrower helper
request succeeded.

A later privacy review found that a rename-only update still rebound the current
URL. The handler now updates only the name in that case; explicit replacement
uses a sensitive prepared statement, and create also uses a sensitive prepared
statement. This keeps URL values out of SQL query text and avoids retransmitting
the secret for a name-only change. Additional fixture cases cover same-value
updates, empty clears, replacement, soft-deleted records, exact audit count and
URL redaction. Gemini's source review found no remaining HTTP, audit, query-log
or hash compatibility leak before the rename-only correction; that correction
is source-checked and built, but has not had another independent review.

`definitions_api_test` built and passed, including authentication denial for
log-only callers and acceptance of an admin-only route permission before body
validation. `definitions_db_test` built with synthetic cases for create, stale
and no-op update, unknown fields, URL preservation, replacement and clearing,
reference-aware delete, soft-deleted state and audit redaction. It has not run
because the local MariaDB is not the empty isolated fixture required by the test
instructions. The Configuration page now
exposes add, rename, replace, clear and unreferenced-delete controls, but browser
interaction acceptance has not run. Log reload, quest-script dependencies, and
delivery verification remain open. Webhook parity stays Partial; Spire
must remain available.

### 2026-12-24: calculator active-state review follow-up

The ability editor's active counts now follow the stored-level checks in the
Hailstone server. Source inspection confirmed `Mob::GetSpecialAbility` returns
the stored level unchanged. Claude's independent audit of the supplied
`GetSpecialAbility` callsites found boolean checks for every ID except Summon
(1) and Flee Percentage (37): all other abilities treat any nonzero signed
level as enabled. Summon is enabled only for levels 1 or 2 in the summon path;
Flee Percentage uses its level as a threshold, so zero uses the configured
default and a negative threshold does not cause fleeing. The editor helper
applies these rules and counts the Triple Attack flag set by positive
Quadruple Attack at load time. A later Triple Attack row can clear that flag;
the runtime can still make triple rounds while Quadruple Attack itself is
nonzero.

Vitest covers negative nonzero levels across the boolean abilities, Summon and
flee-threshold edge cases, invalid numeric input, and Triple/Quadruple ordering.
`npm run check` reported zero Svelte diagnostics and
`npx vitest run src/lib/abilityTools.test.ts` passed 9/9. The v6 calculator
comparison passed, reporting only parameter-count deltas for IDs 4 and 11 and
asserting the beta's editor labels for 37, 41 and 51. `npm run build` passed
with the existing large-chunk advisory. Qwen4's focused code-generation call
returned a minimal valid-output sync guard, which was integrated into the
component. A loopback Chromium component acceptance
passed for the revised counts: a later Triple Attack override, negative
nonzero ability levels, Quadruple Attack's implicit Triple Attack, and level
zero disabling. A follow-up run also confirmed an invalid Quadruple Attack
level does not activate Triple Attack, invalid field input preserves the last
valid code in sync mode and after turning sync off, and the error stays
visible. Claude's post-fix static review found no remaining defect in these
cases. The custom harness was removed after the run. These checks do not cover
the complete NPC editor workflow or the disposable cluster. Calculators stay
Partial and Spire remains installed.

### 2026-12-24: webhook Configuration browser acceptance

The Configuration page's webhook inventory was exercised in headless Chromium
against a loopback Vite server with synthetic session permissions and a mocked
API. Create returned to the table, cleared the password input, and kept the
submitted destination out of the rendered page. Rename saved and refreshed the
row. A webhook with a category reference kept Delete disabled; an unreferenced
new row could be deleted and disappeared after refresh. The harness and Vite
process were removed after the run. This verifies browser interactions and UI
redaction only; the mock did not contact Discord, a server cluster or a live
database. Running-process log reload, quest dependency behavior and synthetic
delivery acceptance remain open, so webhook parity stays Partial and Spire
remains installed.

### 2026-12-24: crash-alert transport regression rerun

`python3 -m unittest discover -s utils/control -p 'test_crash*.py' -v`
passed all 27 tests, including loopback TLS delivery, 503 retry, receipt
suppression, report chunking, resume behavior, and full-report payload limits.
The TLS receiver and all destinations were synthetic and bound to loopback;
no Discord service or external endpoint was contacted. This confirms helper
transport behavior, not delivery from an isolated running Hailstone cluster.
Crash alert parity and the Spire retirement gate remain Partial.

### 2026-12-24: isolated parity stack readiness recheck

Read-only checks of the already-running `hailstorm-control-parity` project
showed the MariaDB container healthy and the dashboard health endpoint passing.
`hs-node status` reported login, world, UCS, HS Control and both zone hosts
running and ready. No container was restarted and no database or player state
was changed. This establishes a usable disposable stack for the next acceptance
pass; it does not verify game-client login, zoning, webhook reload, or crash
delivery from that stack.

### 2026-12-24: isolated webhook CRUD acceptance

The first authenticated CRUD attempt found the running container binary was
older than the mounted source and exposed only the webhook inventory route. I
built `hs-control` inside the disposable server container from the mounted
checkout and restarted only HS Control. Route inspection then showed GET, POST,
PUT and DELETE; the rest of the stack remained running.

The initial create also exposed two pre-existing category references to
webhook ID 1 even though the webhook table was empty. HS Control correctly
refused deletion while those references existed. I removed only that test's
synthetic row, left the orphan references untouched, set the temporary auto
increment to an unused ID above the references, and reran the authenticated
flow. Inventory read, creation, URL redaction, rename, stale-write refusal,
destination replacement and clearing, unreferenced deletion, final absence,
and temporary token revocation all passed. The disposable webhook table was
empty afterward and its original next ID was restored. No webhook delivery or
external Discord request occurred.

This verifies HTTP and disposable database CRUD against the current HS Control
binary. It does not verify configuration reload in running server processes,
quest-script dependencies, Discord delivery, or the full Configuration page
against this live service. `ServerConfig, DiscordWebhooks` remains Partial,
and the Spire removal gate remains closed.

### 2026-12-24: isolated DB fixture and webhook audit rollback

The full `definitions_db_test --disposable-fixture` suite was rebuilt from the
mounted checkout and run against a fresh, passwordless-root MariaDB container
bound to host loopback. All 1,866 checks passed. This includes the Rule Catalog
case that suppresses the `private_string_note` marker and the webhook CRUD
cases for exact audit writes, URL redaction, and refusal of deletes while
category or player-event references exist.

The webhook fixture also installs a temporary audit-rejection trigger and
confirms that rename, delete and create return unavailable without changing
the row. After removing the trigger, positive-control requests succeed and all
temporary webhook rows are removed. Qwen4 generated the initial failure-path
test idea. Claude's review identified a vacuous audit-count assertion and the
missing success controls; the reviewed fixture was corrected and then passed.
The one-shot database container was removed. A final readiness check showed
login, world, UCS, HS Control and both zone hosts running and ready, with the
dashboard health endpoint reporting `ok: true`.

These results validate fixture behavior and the already-running isolated
stack's readiness. They do not exercise running-process log reload, quest
dependencies or real delivery; webhook parity remains Partial and Spire remains
installed.

### 2026-12-25: log-category Discord route acceptance

The full `definitions_db_test --disposable-fixture` suite passed 1,881 checks.
The disposable web build passed Svelte checks and all 616 Vitest tests. The
loopback log-browser comparator passed synthetic route assignment, automatic
reload request, restricted reload permissions, stale edits, legacy levels and
read-only access.

An authenticated smoke against the disposable Hailstone service created a
synthetic webhook using an ID above every existing category and player-event
reference. It assigned that destination to a Discord-disabled category,
confirmed URL-redacted settings, refused deletion while referenced, dispatched
a Logs reload, cleared the assignment, deleted the unreferenced synthetic
webhook and revoked its token. No Discord request was made. World accepted the
reload and reported dispatch; this reload type does not provide per-zone
receipts, so application inside each process is unverified (superseded, see
the 2026-12-25 'Logs reload receipt on an active zone' entry below). The webhook table
was restored empty, its original auto-increment restored, and the pre-existing
orphan category reference was left unchanged. The first test attempt reused an
orphaned ID and was refused as designed; the synthetic row and temporary token
were then removed before the safe-ID rerun.

Qwen4's first browser-test code-generation call timed out after the local
agent-review client was allowed to connect. A smaller follow-up generated a
Vitest case for disabling and clearing deleted or missing destinations while
rejecting a clear that leaves Discord enabled. The patch was inspected and
applied to `logSettings.test.ts`; the focused suite passed 5/5. Claude's
independent review found no concrete defects in the client-side validation or
test cases; Claude did not run the tests. The route feature remains Partial:
remote file access, per-zone streams, process-level reload confirmation, quest
dependencies, live Discord delivery and a full operator workflow remain open.
Spire stays installed.

### 2026-12-25: Logs reload receipt on an active zone

The rebuilt disposable Hailstone runtime accepted an authenticated Logs reload
with one active synthetic `qeynos2` zone peer. Generation 81 returned World and
zone-server ID 1 as succeeded, settled, with
`verification: handler_returned`. The zone log confirms that it queued and
completed the Logs handler for generation 81. This proves the receipt path and
handler completion; the legacy loader still cannot prove its DB reads
succeeded. The synthetic zone was confirmed empty and non-static, then stopped
through `POST zones/control/stop` using its current per-boot token; status
reported inactive. The short-lived cleanup token was revoked, and HS Control
health remained HTTP 200. No player or game-database content was changed.
Qwen4 review could not connect to the local endpoint under the current sandbox
network policy; Claude's focused independent source review was requested and
is pending. Remote log access, per-zone streams, older World/zone acceptance
and live Discord delivery remain open; log parity is Partial and Spire remains
installed.

### 2026-12-25: live browser crash report and stack-group acceptance

A one-shot acceptance created two random synthetic crash events sharing a
synthetic stack key and separate release IDs, plus one private mode-0600 report
file in the disposable Hailstone runtime. The authenticated HS Control
`GET crashes?report=<event-id>` response was `available: true`, returned the
exact synthetic text, and reported `truncated: false`. Chromium opened the
real HS Control Crashes page, selected the matching event, rendered that
report, then opened the shared stack group and displayed both events. The
browser also opened the v6-equivalent Releases summary, verified the synthetic
release totals (one total, one open, zero resolved), and used View crashes to
show only the matching exact-release event. The helper deleted only its two
events and report and revoked its short-lived owner token; independent database
and filesystem checks found zero active matching tokens, zero synthetic events
and zero recent matching report files. No supervised process was signalled.
This verifies local event rendering and exact-release drilldown with synthetic
data, not real crash capture or live browser review/resolve/reopen. The
Releases/Release crash workflow remains Partial and Spire remains installed.

The separate synthetic browser comparator
[`compare_crash_triage_browser.mjs`](../../utils/control/smoke/compare_crash_triage_browser.mjs)
then exercised group review and decision controls across two release IDs. It
verified the initial 1-open/1-resolved summary, resolved the open event,
reopened both events, and reloaded the group to verify 2-open/0-resolved. The
fixture applies the same submitted reason and state transitions in its in-memory
API. The browser also checked the rendered state of each release's member row
before and after both decisions. This is Chromium-backed UI evidence only: it
does not verify the live API,
database transaction or audit trail, concurrent edits, or captured crash data.
Live stack decision acceptance was open at this checkpoint; the subsequent
runtime result is recorded below.

The current disposable runtime then passed a direct authenticated API acceptance
with fresh random synthetic data. The installed `hs-control` and
`definitions_db_test` binaries matched the mounted checkout's build artifacts.
A temporary owner token was minted for the sole test-prefixed enabled owner,
and immediately revoked after the run. Two synthetic crash events with separate
release IDs were inserted into the configured Logs schema. The real API read
both members, recorded a single-event baseline to create a mixed group, resolved
the remaining open member with `resolve_stack`, verified the already-resolved
member's complete row was unchanged, reopened both members, and confirmed the
per-event revisions and reasons. `GET audit/verify` returned `ok: true` after
the crash decisions. The helper removed both synthetic process-event rows and
their triage rows; the audit entries remain as the test record. No game process,
character, or game-content row was changed. This verifies the live route,
transaction, and audit path on synthetic events, but not concurrent live edits
or captured crash data. A real Chromium acceptance against the same live API
now covers operator review, resolve and reopen below. The broader
Releases/Release crash workflow remains Partial and Spire remains installed.
The loopback health endpoint remained `ok: true` after cleanup. A fresh
temporary MariaDB fixture also passed all 1,881 checks in the installed
`definitions_db_test`; both that runner and HS Control matched their mounted
checkout build artifacts. The one-off database fixture was removed.
Qwen4's request to generate the live API harness timed out, so no Qwen patch
was integrated. Gemini's first review flagged that the helper should use the
server's configured database names and assert complete per-event state. The
helper now uses the configured Player and Logs schemas and checks the initial
revision, baseline actor and revision, untouched-member equality, both exact
release drilldowns, and actor/revision/release preservation after stack resolve
and reopen. The live acceptance passed again after those changes. Gemini's
follow-up review found that the database token-revocation assertion was
silently skipped and that cleanup-only failures reported the wrong stage. The
temporary helper now checks `hs_admin_tokens.revoked_at` in the configured
Player schema, reports cleanup failures as cleanup, and recognizes its current
event/action cleanup error. The acceptance passed again, including the database
revocation assertion and synthetic row cleanup. Gemini's other audit, state,
revision, cleanup and masking findings were closed.

A one-shot CDP helper in `/tmp` then used the real authenticated HS Control UI
and API on fresh synthetic two-release events. It reviewed the mixed state and
per-release counts, clicked Resolve for the one open member, reopened the group
to verify both resolved rows, then clicked Reopen and verified both open rows.
The API follow-up confirmed revisions and reasons for both transitions, exact
release drilldowns, the four expected audit entries, and a valid audit chain.
Both event rows and action rows were removed, the token's revoked timestamp was
confirmed in the configured Player schema, and service health remained `ok`.
No game process or player data was touched. This closes the live browser
stack-decision acceptance gap for synthetic events. Concurrent edits, natural
crash capture and report handling for a real incident remain unverified.
The crash acceptance helper's Qwen4 code-generation and focused-test requests
timed out, so no Qwen patch was integrated into that helper. Claude's focused
review timed out after 180 seconds; Gemini's follow-up reviewed the API helper,
not the browser helper. A later Claude review of the final browser helper also
timed out without findings. These provider reviews do not cover the full HS
Control product surface.

The operator guide now gives a read-only recovery path when a crash event is
missing: inspect the local `.rec` record and `logs/crashes/` report names,
correlate with supervisor history, and preserve the files as private
diagnostics. The path and record fields were checked against `hs-node` and
logger source. Local files are clearly distinguished from database events and
audit decisions.

### 2026-12-25: dashboard browser comparator and live read permissions

The documented `compare_dashboard_browser.mjs` comparator passed with the
extracted v6 source, packaged HS Control dashboard and system Chromium. Its
loopback fixture verified the four zone filters and searches, paged roster,
shared hosts, host utilization and logical-CPU details, stale and replacement
telemetry across world reports, plus world-lock cancellation, conflicts, lost
reply, disconnect and unlock. The status-only account could not request
players, process telemetry or world-lock writes. The comparator used only
synthetic records.

A separate authenticated check against the disposable live service verified
that a temporary GM token received HTTP 200 from `processes` and `players`,
while a read-only token received HTTP 403 from both and HTTP 200 from `status`.
The helper inspected response codes and permission names only; it did not
print or retain player or host payloads. Both temporary tokens were revoked
and an independent DB count found no active token with the fixture prefix.
This does not verify the live dashboard's refresh cadence or beta's finer
permission separation. Maintenance and restart acceptance remain open, so
Dashboard/ZoneServers parity is Partial and Spire remains installed.

### 2026-12-25: navigation search palette

The v6 beta provides global navigation search with Ctrl+K. HS Control now has a
single search button and palette in the authenticated header, backed only by
the existing permission-filtered navigation entries. It supports Ctrl/Command+K,
text-entry target protection, label/path filtering, arrow selection, Enter
navigation, Escape and backdrop dismissal. Role-filtered pages do not enter the
palette results. The component started from a Qwen4-generated patch and was
reviewed and adjusted in-tree; the agent-review Qwen invocation was blocked by
the sandbox's local endpoint permission error. Claude's independent review
request did not return before timeout.

Svelte check passed with zero errors or warnings, all 634 Vitest tests passed
in 93 files, and the production build succeeded with Vite's existing large
chunk advisory. A Chromium smoke against a fresh synthetic loopback API mock
verified role-filtered entries, focus, query filtering, Enter navigation,
Ctrl+K, Escape and the editable-target guard. This verifies local mocked UI
behavior, not live service behavior or overall Spire parity. Spire remains
installed.

### 2026-12-25: one-time restart timezone acceptance

The v6 `RestartSchedules.vue` comparison found that beta one-time entries use
a wall-clock date/time plus IANA zone and reject nonexistent spring-forward
times. HS Control previously forced UTC and discarded the editor's zone. The
web helper and editor now resolve local wall time to an absolute instant,
preserve the zone for display and snapshots, and keep an unchanged imported
fall-back instant even when it is the later repeated occurrence. New repeated
times select the first occurrence, matching the beta. The scheduler/backend
schema is unchanged.

The restart and snapshot helper suites passed 12/12; Svelte check passed with
zero errors or warnings; and the isolated web build succeeded. A focused
Chromium walk against the repository's loopback mock passed the one-time
Chicago schedule, spring-forward refusal before POST, saved-zone/edit
round-trip and beta snapshot copy into a paused targetless draft. The fresh full
Chromium walk against a new synthetic API mock passed 1,484 assertions with no
failed assertions, including the restart, snapshot, crash, log, configuration
and permission views. The walk does not exercise real cluster scheduling or
process changes. No live schedule or process was changed. Older-node
compatibility and actual scheduled restart completion remain open, so
RestartSchedules remains Partial and Spire remains installed.

### 2026-12-25: full synthetic HS Control walk

The complete built dashboard walk passed 1,484 assertions against a fresh
loopback `walk/mock.mjs` process under system Chromium. This included the
scheduled restart local-time editor and snapshot transfer, crash report and
triage views, exact-release read filters, webhook inventory, and read-only
cluster controls. The walk used synthetic fixture data only and made no live
cluster or database writes. The acceptance harness was corrected to reflect
current supported read-only filters, editable but blank secret inputs, and
the inventory's actual columns. This verifies mocked browser behavior, not
the corresponding live service routes or operational acceptance. Spire remains
installed.

### 2026-12-25: restart target safety coverage and live preflight

Claude's independent source review found no defect in `RestartTargets`, but
identified missing regression cases for link readiness and exact membership.
The `restart_api_test` now covers mismatched node/process/PID, disconnected,
non-accepting and non-ready links; disconnected nodes; stopped or unready
zone-host processes; and a two-host installation where a duplicate link cannot
stand in for the second host. The focused test built and passed in the
disposable container. Its supervisor children were private `/bin/sleep`
fixtures, and its scratch directory was removed.

The disposable parity container's installed HS Control and hs-node hashes
match their local `build/bin` artifacts. Its health endpoint returned `ok: true`,
and the supervisor reported all six configured services ready. Both zone hosts
were ready, but an authenticated player and zone count could not be obtained.
The host smoke account was rejected, and the standard `probe_owner` account is not
present in this stack. No account or token was created, no schedule was
changed, and no process was restarted. Repeat the live scheduled restart only
after the existing synthetic owner is identified and the target is confirmed
empty. RestartSchedules remains Partial and Spire remains installed.

The Dec 25 follow-up requested Qwen4 code generation for a bounded review of
restart-target handling. The first LAN call was denied by the sandbox with
`Operation not permitted`; a retry through the elevated path did not return a
patch and was stopped. Claude's follow-up review also did not return before
being interrupted. No generated code was integrated. The focused regression
test remains the previously reviewed change. The rendered public release page
still shows older v5.7.3 data, but the Dec 25 direct GitHub release API query
lists v6.0.0 first as a published prerelease; sorted `ls-remote` tags match the
exact v6.0.0 commit recorded above. Recheck these authoritative sources again
before retirement.

The v6 `ZoneServers.vue` source was inspected for its default one-second
refresh and its 5/10/30-second backoff above 100/500/1,000 zone rows. HS
Control's Cluster page now uses those thresholds while visible, pauses page
polling while hidden, coalesces concurrent fetches and refreshes on return.
The operator guide distinguishes page freshness from hs-node's ten-second
source sampling. Gemini found that a pending WebSocket debounce could outlive
tab hiding and that an action refresh could reuse an older in-flight snapshot.
The debounce is now cancelled on hide/unmount and checks visibility before
loading; overlapping requests are serialized with one follow-up load, skipped
if the tab is hidden. Gemini's follow-up review found no remaining concrete
defects in the queue, visibility, or resumption paths. `cluster.test.ts` passed
6/6 and the full Vitest suite passed 620/620; Svelte check reported zero errors
or warnings, and the production build succeeded. The bundle still emits Vite's
existing-size warning about a chunk above 500 kB. The Chromium CDP smoke
[`compare_cluster_polling_browser.mjs`](../../utils/control/smoke/compare_cluster_polling_browser.mjs)
passed against the built UI and synthetic walk API: it observed small-cluster
polling, no requests during 1.5 seconds hidden, and an immediate fetch on
return. The synthetic browser check does not cover large-cluster live timing or
live service behavior. This does not close Dashboard/ZoneServers parity.

For this polling change, Qwen4 reviewed the existing threshold test and said
additional lifecycle coverage would require extracting a scheduler into a
testable helper. Its follow-up code-generation calls timed out, so no Qwen
patch was integrated. Claude's code review could not reach its API (`EAI_AGAIN`);
Gemini independently reviewed the change, found the debounce and load-queue
issues recorded above, and then confirmed no remaining concrete defects after
the fixes.

### 2026-12-25: supervised crash report API acceptance

Against the dedicated disposable Compose server, a guarded one-shot acceptance
confirmed all six services ready and zero connected players, then sent SIGSEGV
only to the exact ready `zonehost-1` PID. HS Node recorded one matching signal-11
crash event, restarted the host with a new PID, and restored `host_ready`. A
second run repeated the empty-player and process-identity checks immediately
before signaling and produced another matching event and recovery. That
stricter harness stopped on an incorrect assertion that `last_exit.signal`
should be 11; its temporary token was still revoked. Source inspection showed
the crash handler writes the signal record and exits with a process exit code,
so the supervisor's OS signal field is zero and is distinct from the event's
signal 11.

A read-only follow-up matched the latest event's prior PID and signal 11 to the
supervisor's previous-exit PID and canonical crash ID, verified that ID names a
completed private report, and confirmed the authenticated event-bound HS Control
response exactly matches that file. Health remained `ok`, all six managed
services were ready, and the online-player count was zero. Each short-lived
synthetic owner token was revoked and verified unusable. The raw reports and
tokens were not printed. The events and reports remain as local test evidence.
This verifies combined supervised capture, recovery, and event-matched report
API behavior. It does not verify the supervised poller's webhook delivery,
external Discord delivery, crash-loop exhaustion, or retirement/rollback;
Spire remains installed.

Qwen4's direct local code generation contributed empty-response handling and
stricter event matching for the one-shot harness. One follow-up Qwen suggestion
to require `last_exit.signal == 11` was rejected after source inspection of
`common/crash.cpp` and `hs-node/supervisor.cpp`: the crash handler writes the
signal-11 breadcrumb then calls `std::exit(1)`, so the supervisor's OS signal
field is zero. The harness was corrected to bind the previous-exit PID and
report content instead. Claude's independent review request failed with API
DNS `EAI_AGAIN`, so no Claude finding is claimed.

### 2026-12-25: isolated one-time scheduled restart acceptance

Against the disposable parity Compose project, a guarded one-time UTC schedule
restarted only `zonehost-2`. The harness required the exact project and service
labels, all six services ready, healthy HS Control, zero online clients and
zero players in every reported zone. It monitored those player counts and the
target process identity throughout a one-minute warning countdown. The
scheduler history reported `succeeded`; `zonehost-2` returned with a new PID
and ready state, all six services were ready, health was `ok`, and the player
count remained zero. The synthetic schedule was deleted and the temporary
owner token was verified revoked. No player rows or game data were changed.

This closes live one-time schedule completion and service recovery for a zone
host in the disposable cluster. It does not verify restart behavior on an
older node, a single-node game-server restart, or retirement and rollback of
Spire. RestartSchedules and overall parity remain Partial; Spire remains
installed. The guarded harness lives under `/tmp` and is not part of the
repository. Its recovery path retains an unprinted bearer only in a mode-0600
temporary file if schedule cleanup or token revocation cannot be confirmed.
Qwen4's current independent harness review timed out and Claude's review
request failed DNS (`EAI_AGAIN`); the in-repo independent review checked the
API shape and prompted the cleanup guards.

### 2026-12-25: isolated whole-installation scheduled restart acceptance

The same disposable stack exposed exactly one `@installation` target with
`login`, `world`, `ucs`, `zonehost-1` and `zonehost-2` as members; HS Control
was not a member. With all six services ready, no active restart and zero
online players or zone players, a guarded one-time schedule ran with a
one-minute warning. The harness pinned all five member identities, confirmed
they did not change before dispatch, and confirmed HS Control's PID remained
unchanged. Scheduler history reported success; all five members returned with
new process identities and ready state, all six services were ready, health
was `ok`, and the player count remained zero. The synthetic schedule was
deleted and its temporary owner token was verified revoked. No player rows or
game data were changed.

This verifies the one-node whole-installation stop/restart wave and recovery
against the disposable Hailstone build. It does not verify older-node
compatibility, multi-node rolling restarts, or Spire retirement and rollback.
RestartSchedules and overall parity remain Partial; Spire remains installed.

### 2026-12-25: supervised crash poller loopback delivery acceptance

The disposable stack began with no configured crash destination or receipt
database. A synthetic Discord-shaped destination was set through the
authenticated API after routing `discord.com` only to a loopback TLS receiver
inside the disposable container and trusting a temporary test CA there. The
receiver bound only to loopback; hostname resolution and certificate
verification were checked before the poller was enabled. Synthetic `.rec` and
completed-report files were created after the fresh no-backfill checkpoint;
they contained no account or player data.

The HS Control-supervised poller delivered the redacted crash alert and all
nine full-report chunks. The receiver returned one 503 then one 204 for each
distinct body. Receipt rows appeared for the alert, report and every chunk,
each content body stayed within 1,800 UTF-8 bytes with mentions disabled, and
two later poll intervals generated no duplicate requests. The temporary
destination was cleared before the receiver stopped. Synthetic files and
receipt rows, the fake destination, owner token, test CA, hostname mapping and
receiver were removed. Independent checks found no sink process or listener;
the three older crash reports remained untouched. All six services and health
were ready afterward.

This verifies supervised alert and full-report delivery, retry and receipt
suppression using a local TLS sink. It does not verify successful delivery to
Discord itself or its external service behavior. The local acceptance scripts
and synthetic payloads remain under `/tmp`; no production webhook URL or
credential was used.
The Qwen4 hardening/code-generation request for this acceptance timed out;
Claude could not reach its API (`EAI_AGAIN`). The in-repo independent review
checked the loopback and cleanup guards; no external provider patch was used.

### 2026-12-25: ServerUpdate source status API acceptance

The disposable runtime initially had no `control.source_dir`, so its read-only
status route correctly reported the source as unconfigured. For acceptance, a
guarded helper backed up the exact disposable `hailstorm.json` bytes, set only
`control.source_dir` to the mounted `/src` checkout, and restarted only
`hs-control`. The authenticated `GET source/status` response matched an
independent Git check for configured/available, branch, commit, detached and
dirty state. The checkout was dirty; no build or deployment was started.

The helper restored the original configuration bytes and restarted HS Control
again. Both restarts left the other five service PIDs unchanged, all six
services and health returned ready, the player count stayed zero, the backup
was removed, and the temporary owner token was revoked. Safe branch selection
is built in the source, with live acceptance open; parallel source builds,
clean-cache controls, and the actual source-build job remain open. ServerUpdate and overall parity remain Partial; Spire remains
installed.

### 2026-12-25: projected v6 crash archive format clarification

An in-repo source review found stale v5.11.0 wording on the crash archive
importer and noted that Spire's raw v6 API crash row has fields beyond the
importer's strict five-field format. HS Control's operator guide already
provides a SQL projection of `id`, `server_version`, `fingerprint`, `resolved`
and `created_at`; that projection remains the supported import input. The UI
and parser comments now name the projected format without pinning the old
beta, and the operator guide explicitly says raw API rows are rejected. The
parser regression test labels the existing extra-field rejection as the
unprojected Spire API case. Focused Vitest result: 40/40 `crashArchive.test.ts`
tests passed. Qwen4 code generation was requested but the LAN review client
stalled and was interrupted; no Qwen patch is claimed. The source review did
not establish any broader raw-API compatibility. Crash archive migration and
overall parity remain Partial; Spire remains installed.

### 2026-12-25: bag and cursor moves, branch selection fixes, grid editing

Live move/swap now covers the cursor and general-bag child slots. Review found
that the server enforced few of the client's equipment rules, including for the
earlier 0-32 moves. The zone now checks hands, dual wield, augments, deity,
level and container type, refuses traders, limits which swaps are allowed, and
rolls back and disconnects when a swap cannot finish. Bag and cursor moves and
the cursor resync packets have not been accepted with a live client.

Source build requests now name the commit to build. Branch selection refuses
unfinished git operations and unreferenced detached commits, keeps ignored
files, and audits refusals. `grid` and `grid_entries` are editable with
composite reference checks; live zone loading of published grids is untested.

Offline: full build; 1,787 unit tests; standalone test binaries;
`definitions_db_test` on a disposable MariaDB (1,856 unsplit and 1,865 split
checks); 635 dashboard tests and Svelte checks. Spire remains installed.


### 2026-12-25: fit with zone hosts, rolls and write ownership

A review of the parity work against Hailstone's own architecture led to these changes:

- Live `player.action` writes and the live NPC kill now run in a write unit, so `Hailstorm:UnitMode` 1 and higher
  fence them like other character writes. A failed unit reports failure and disconnects the player.
- A zone frozen for a move (paused, held or a shadow) refuses control keep and stop, live actions and loot edits.
- A zone moved or taken over to another host gets a new boot token, so it can still be kept or stopped.
- Zone start, stop, restart and keep are refused during a deploy or host roll. In-game `#hotpatch` now respects an
  active scheduled restart.
- A rolled host (`<base>-<sha7>`) keeps its base name's `control.live_position_hosts` access.
- Database export runs the `world` beside hs-control, which is the current release in a release layout.
- A crash event without a local report names the node that recorded it.
- Queued currency edits read the Content definition before locking the character.
- Title set grants and revocations refuse a character that world holds in a zone, or whose online lease is live, with 409 and an audit row. They are refused with 503 when world cannot answer.
- Live inventory and loot edits refuse to hand out a retired item or augment.
- Rules reload receipts need servertalk 4 like Logs receipts, so a mixed-version cluster does not wait on zones that
  never send one. A refused opcodes or AA data reload no longer stays pending for good.

Still open:

- Offline maintenance cannot see running zones when `UnitMode` and `LeaseMode` are 0. Stopping every zone is still
  the operator's precondition.
- Backup archives, crash reports, crash alerts and release builds work only on hs-control's own machine. Releases do
  not package `utils/control/crash_alerts.py`.
- The world login lock does not survive a world failover.
- A published task change that a zone refuses (a player has incompatible progress) is only logged in that zone.
- Database export follows the stock `world database:dump` lists. It is not a server backup: the player category
  omits newer `hs_` tables, and with Content in its own schema the export of all tables has no Content rows. The
  dashboard says so.
- Several hs-control transactions span Player, Content, Runtime and Logs on one connection. That works with all
  four on one server and has to be split before any role moves to its own server (databases.md). Mercenary and spell
  reference reads also go through the Player connection's compatibility views instead of the Content connection.
- None of these fixes has been tried with a live client or a second zone host.

A run with the headless client then found that two actions reported `Applied` without taking effect, and changed them:

- Kill sent only `OP_GMKill`, which leaves the character alive on the server. It now runs the ordinary death path, as
  `#kill` does, and reports a refusal. This replaces the earlier `Client::GMKill()` behavior described above.
- Teleport and summon used `GMMove`, and the character stayed where it was. They now use `MovePC`, as `#goto` does.
