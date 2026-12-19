# Hailstone features made native (phase two, step 4)

Today a Lua script from the client repo, `hailstone.lua` (hailstone-client `server/quests/global/encounters/`),
answers Hailstone's extension packets, and the client policy is a file, `client_files/hailstone.cfg`. This slice
moves what step 4 owns into the server: the policy, zone links, quest NPCs, the settings answer, fellowship kits
and categories, declined group invites and guild invites across zones. It builds on the content feed
([content-feed.md](content-feed.md)) instead of adding a second delivery path.

Out of scope here: file distribution (0x1434/0x1435, "Patching at login"), group and pet vitals (0x143c/0x143d,
interest levels) and Server Management (0x143a/0x143b, the management API). The script keeps doing those until
their own steps.

Line references are to branch `phase2/step4-content-db` (server) and `content-feed` (client, `src/`), and to
`hailstone.lua` at hailstone-client 4883cf211.

**Status: built** (phase two step 4, wave 10). Every slice is built: N1 to N8c on the server (branch
`phase2/step4-content-db`); N0 (the playprobe verbs), N7c (C2, categories from domain 7) and the client half of N8c
(C1: bit 1, the policy from domain 6 with the file as fallback, `OP_HailstoneSession`) on hailstone-client branch
`content-feed`, for the owner's review and not merged; N9 is this documentation. With the owner's answer 6 the
Server Management window (0x143a/0x143b) is answered natively and the client's path is unchanged. Each slice's
"Status" paragraph below says what was built and how it differs. The live tests were run by the integrator at each
wave's merge. **Not run yet (by hand):** `utils/hailstone_native/smoke/management.sh` (each save is made by hand in
the in-game window: no playprobe verb drives it), and the C1 client's file fallback and downgrade (a client with bit
1 whose world has the feed off plays by the `hailstone.cfg` among the server's files; a world restarted without bit 1
during a session sends the client back to those files). **Left for later:** file distribution (0x1434/0x1435,
"Patching at login") and group and pet vitals (0x143c/0x143d, interest levels) stay with `hailstone.lua`; the zone Lua
sandbox is step 5 (owner's answer 34).

## Summary

| Item | Today | Native | Client change |
|---|---|---|---|
| Client policy | `hailstone.cfg` in `client_files/`, sent with the files at zone-in | `hs_client_policy` in the content DB, fed domain 6, live by feed notice | yes (C1) |
| Server policy keys | `[client] deny = on` (client-side) | `[client] min_build` checked by world at character select; `[camping] client_fast_camp` enforced by the zone at logout; server-only domain 24 | no |
| Zone links | script builds per zone process (0x1438/0x1439) | zone builds from content DB and its own flags and rules; rebuilt and pushed on change | no |
| Quest NPCs | script greps quest files on disk (0x1436/0x1437) | zone reads `quest_scripts` index plus a new `handlers` column | no |
| Settings | script answers 0x1432 with 0x1433 | zone answers 0x1432; bit-1 clients get OP_HailstoneSession 0x1442 instead | yes (C1) |
| Fellowship kits | 54 kits hardcoded in `zone/fellowship.cpp` | `hs_fellowship_kits` (server-only domain 23) | no |
| Kit categories | client reads its own `campsitecategories.txt` | `hs_fellowship_kit_categories`, fed domain 7 | yes (C2) |
| Declined group invites | script forwards OP_CancelInvite, 5 per 10 s | zone handler checks a recorded invite; invites rate-limited | no |
| Guild invites | script via data buckets and signals (0x1430/0x1431); same-zone accept unchecked | world carries stock OP_GuildInvite to the invitee's zone; every accept checked against the recorded invite and rank | no |

Every client change is gated on the Hailstone handshake. A stock EQEmu world sends no handshake, so the client
there behaves exactly as today. Client changes need the project owner's approval before they are made (C1, C2 and
the probe verbs of slice 0).

## Shared pieces

### Numbers shared with the other step 4 designs

content-registry.md, quest-data.md and management.md are designed in parallel and use the same journal, ServerOP
range and migration list. The agreed numbers and the merged landing order are in [step4-plan.md](step4-plan.md),
which wins over this section if they ever differ. Slice N1 (below) writes the domain table into code and into
`docs/server/databases.md`; the other slices keep it current.

**Domains.** One table in `common/content_feed.h` (the form of quest-data.md section 5.1, extended with 6, 7, 23 and
24), with `hs::content::kFirstServerDomain = 16` and `constexpr bool ServerOnly(uint8 d) { return d >= 16; }`.
The fed numbers 6 and 7 are also added to `common/hailstone_protocol.h` beside 1-5
(`HAILSTONE_CONTENT_DOMAIN_POLICY`, `HAILSTONE_CONTENT_DOMAIN_KIT_CATEGORIES`). `BuildBody`
(`common/content_feed.cpp:520`) and `BodySize` skip `ServerOnly` domains. All of this is slice N1.

| Number | Name | Fed | Owner |
|---|---|---|---|
| 1-5 | strings, spells, basedata, skillcaps, zones | yes | content-feed.md (built) |
| 6 | `policy` (`hs_client_policy`, client form) | yes | this doc |
| 7 | `kitcategories` (`hs_fellowship_kit_categories`) | yes | this doc |
| 8-15 | free for fed domains | | |
| 16-21 | items, spell server data, AA abilities, AA ranks, AA rank effects, AA rank prerequisites | no | content-registry.md |
| 22 | `quests` (quest data) | no | quest-data.md (it says 16 today, which collides with items; it must move) |
| 23 | `kits` (`hs_fellowship_kits`) | no | this doc |
| 24 | `policyserver` (`hs_client_policy`, server keys) | no | this doc |
| 25-31 | free for server-only domains | | |

Server-only rows of domains 23 and 24 keep their payload (`Row.hashed = false` in the registry's terms). They are
small (55 rows), and `Restore` (`common/content_feed.cpp:426`) can then serve them after a failed boot apply as it
serves fed rows: a row whose table content still has the journaled hash is served, a changed one is withheld.

`Restore` and `MarkResend` rule for every server-only domain (16-31), agreed by all four designs and built in N1:
`Restore` serves a server-only row whose source hash equals the journal's and withholds one that differs, exactly
as for fed rows; `MarkResend` never marks a server-only row (the `resend` mark exists to reach clients, which never
get these rows). The next successful apply versions a withheld server-only row anyway, because its hash differs.

**Domain handlers.** N1 also adds `common/content_domains.{h,cpp}` with the `DomainHandler` interface of
quest-data.md section 5.2 (`read`, `validate`, `write`, `restore`, `status`; any may be null). `ReadSource` and the
apply's validation step call the registered handlers, so domains 6, 7, 23 and 24 (this doc), 22 (quest-data.md) and,
if it chooses, 16-21 (content-registry.md) are added by registering a handler, not by editing `ReadSource`. N1 also
adds the zone side: `hs::content::zone::OnDomainChanged(uint8 domain, std::function<void()>)`, run by
`ZoneContentFeed::Reload` today and, from content-registry.md slice 3c (R3c), at the registry's swap point instead.

Decision: no zone-links domain. The zone rebuilds links from its own state (section 2); a journaled copy would bump
every client's content version on each flag change and add nothing.

**ServerOPs.** 0x47A1-0x47A5 are in `common/servertalk.h:295-300`; content-registry.md takes 0x47A6
(`ServerOP_HailstoneContentTaken`); management.md takes 0x47B0-0x47B3. This doc takes **0x47A7**
`ServerOP_HailstoneGuildInvite`.

**Custom migrations** (`common/database/database_update_manifest_custom.h`, last is 13 at line 961). The runner
applies entries above the stored `custom_version` in order (`common/database/database_update.cpp:87`), so a
number must not be taken by a later-landing slice before an earlier one: numbers are assigned at merge, in landing
order. The step 4 rule (step4-plan.md): **content tables seeded with game data are custom migrations**; tables and
columns owned by an engine component are made by that component when missing (as `hs_content_feed` and
`quest_scripts` are today). So step 4 has two migrations, both this doc's: 14 the kit tables (N7a) and 15
`hs_client_policy` (N8a), in that order if they merge in that order. `quest_scripts.handlers` is not a migration: it
is added by `ScriptStore::EnsureTable` (`common/database/script_store.cpp:340`), which owns that table. Each
migration is its own entry; a released entry is never extended.

**Command.** `#content apply [note]` as content-registry.md section 4 defines it. This doc adds no arguments.

Decision: no domain-scoped apply. Every apply reads and validates all domains, so nothing here needs a partial
apply, and there is one apply path for the registry's worker (content-registry.md section 4: one apply at a time,
on a worker thread). Domains 6, 7, 23 and 24 are read through their registered `DomainHandler` from `ReadSource`
(`common/content_feed.cpp:972`) whichever apply runs: today's `Feed::Apply` on world's main thread, the registry's
`Applier` once R3a lands, or hs-control's publish (management.md, which runs the same `RunApply` pipeline). Nothing
here triggers an apply on its own, so nothing can race the worker or be refused as "an apply is running". The
registry's selective apply (if the owner approves it) selects keys, not domains, and needs nothing from this doc.

**History and undo.** From content-registry.md slice 6 (R6) every journaled domain needs a `restore` hook. Domain 7
and 23 history rows are the source row as JSON (one per key); `restore` writes it back (`REPLACE`, or `DELETE` when
the key did not exist). Domains 6 and 24 both come from all of `hs_client_policy`, so the history row of either is
the whole table as a JSON array. Domain 6's `restore` takes the newest history entry at or below the target version
across both domains and rewrites the table; domain 24's `restore` does nothing. This lands with R6 (or with N7a/N8a
if they land after it).

Built with R6: hooks `history`, `restore` and `payload` for 6, 7, 23 and 24. Deviation: both 6 and 24 carry the same
`restore` (rewrite the table from the newest entry of either domain, `DomainHandler::group` pairing them), so a
rollback that touches only one of them still restores the table; the history row is keyed `1` for both.

### Capability bit 1: policy

`common/hailstone_protocol.h:42-44` has bit 0 for the feed. Add:

```c++
constexpr uint32 HAILSTONE_CAP_POLICY        = 1u << 1; // policy from the feed (domain 6), OP_HailstoneSession
constexpr uint32 HAILSTONE_CLIENT_CAPS_KNOWN = HAILSTONE_CAP_CONTENT_FEED | HAILSTONE_CAP_POLICY;
```

World sets bit 1 in `Client::HailstoneServerCaps` (`world/client.cpp:2424`) exactly when it sets bit 0.

Bit 1 is this doc's. content-registry.md's AA table reset uses bit 2 (`HAILSTONE_CAP_LIVE_TABLES`); see
step4-plan.md for the full list.

Decision: no separate rule for bit 1. The policy travels in the feed, so it can only be offered with it.

With bit 1 negotiated, the client takes its policy from feed domain 6 (falling back to a listed `hailstone.cfg`
when it has no fed policy, C1) and takes OP_HailstoneSession instead of polling 0x1432. Without bit 1 (feed off,
older build, stock server) it does what it does today.

### Zones

Domain 23 (kits, section 5) and domain 24 (server policy, section 1) register zone hooks with N1's
`hs::content::zone::OnDomainChanged`; `zone/zone_content_feed.cpp` itself is not edited by this doc. Before R3c the
hooks run in `ZoneContentFeed::Reload` (`zone/zone_content_feed.cpp:62`); from R3c they run at the registry's swap
point, so kits change in the same tick as the spells they name. Domains 6 and 7 need nothing on a zone.

**Zones read tables, checked against the journal.** A zone hook re-reads its table, builds the payloads with the
same pure code world uses, and takes them only when each payload's FNV-1a hash equals the journal's hash for that key
at the version it was told (`hs_content_feed`, one indexed read). A mismatch (an edit made after world's apply)
keeps what the zone had for the whole domain and logs it; the next apply brings it. So a zone never plays an
unvalidated edit, and needs no copy of world's served rows.

## 1. Client policy

### Today

- The policy is `client_files/hailstone.cfg`; the script lists and serves it with the other files
  (`hailstone.lua:557-1311`), and the client parses it at zone-in (`net/game_connection.cpp:1929`,
  `update_server_rules`; `plugin/policy.h:289` `Rules`, `:334` `parse_server_cfg`).
- The in-game editor writes the file under a lock folder with a history folder (`hailstone.lua:1614-2360`); the
  schema is at `hailstone.lua:1632-1651`.
- `[client] deny = on` makes the client refuse itself (`game_connection.cpp:1944`).
- Changes reach players at their next login.

### Table

Content DB, its own custom migration (slice 8a; number per "Numbers shared"), `content_schema_update = true`:

```sql
CREATE TABLE hs_client_policy (
  section    VARCHAR(32)  NOT NULL,           -- lower case, e.g. 'qol'
  name       VARCHAR(48)  NOT NULL,           -- lower case, e.g. 'npc_level'
  value      TEXT         NOT NULL,           -- at most 8192 bytes, no line end
  note       VARCHAR(255) NOT NULL DEFAULT '',-- for admins; not sent, not hashed
  updated_at TIMESTAMP    NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  updated_by VARCHAR(64)  NOT NULL DEFAULT '',
  PRIMARY KEY (section, name)
);
```

Decision: one row per key, not one row holding the whole file. The management API edits and audits per key, and
the server reads `min_build` without a text parser.

### Validation and rendering

New `common/hailstone/client_policy.{h,cpp}` (in the `common` library, so the test binary links it):

```c++
namespace hs::policy {
struct Entry { std::string section, name, value; };
struct Report { std::vector<std::string> errors, warnings; };
bool Validate(const std::vector<Entry>& entries, Report& report);       // false when errors is not empty
std::string RenderForClient(const std::vector<Entry>& entries);         // domain 6 payload
std::string RenderServer(const std::vector<Entry>& entries);            // domain 24 payload: the server keys only
std::string RenderAll(const std::vector<Entry>& entries);               // policy:export
bool ParseCfg(std::string_view text, std::vector<Entry>& out, std::string& error); // policy:import
struct ServerPolicy { std::optional<Version> min_build; bool client_fast_camp = true; };
ServerPolicy ParseServer(std::string_view server_payload);
bool ParseBuild(std::string_view build, Version& out); // "0.9.0-beta (f6a07d7)" -> 0.9.0-beta
}
```

- Known sections and keys: the schema at `hailstone.lua:1632-1651`, value checks ported from the functions that
  follow it (booleans, caps lists, `mode`, `press_commands`, command and TLO lists, `min_status` 1 to 32767).
- A bad value of a known key is an error. An unknown but well-formed key (`name` matches `[a-z0-9_]{1,48}`) in a
  known section is a **warning**: it is applied and rendered, and `#content apply` prints the warning. An unknown
  section is accepted and rendered (the client keeps those for scripts, `Rules::script_sections`).
- `[client] deny` is an error: "use [client] min_build". `[client] min_build` must parse as a version.
- No value holds a line end. The rendered client payload is at most 16,384 bytes (the in-game editor's limit,
  `hailstone.lua:1620`).

Decision: unknown keys warn instead of fail, so a key a newer client understands can be set before the server
learns it; the warning still catches typos.

The authoritative parser is the client's `parse_server_cfg` (`plugin/policy.h:334`). To keep the two from
drifting, the server keeps test vectors in `tests/fixtures/policy/`: one `.cfg` per case and a `.expect` file
(`ok`, or `error <section>.<name>`, or `warn <section>.<name>`, then the expected client rendering). C1 copies the
same folder into the client repo's tests and checks that `parse_server_cfg` reads each rendering to the same
values; a new key is added to both folders in the same change.

Rendering: sections in the order of `hailstone.cfg.example` (`client scripts plugins assets socials abilities
camping map movement qol management commands tlos addons`), then unknown sections by name; keys by name; each line
`name = value`, `\n` line ends, one blank line between sections, no comments. Server keys (`client.min_build`) are
left out of the client form; a section left empty is not written. The same rows always give the same bytes, so the
hash moves only on a real change.

`RenderServer`: the lines `client.min_build = <v>` and `camping.client_fast_camp = <on|off>`, in that order, only
those present. `[camping] client_fast_camp` is in both forms: the client plays by it, and the zone enforces it.

### Delivery

- Domain 6, one row, key `1`, payload `RenderForClient(rows)`. No rows: a tombstone, which the client reads as "no
  policy" (`Rules::configured = false`), the same as a server without `hailstone.cfg` today.
- Domain 24, one row, key `1`, payload `RenderServer(rows)`; no server keys: a tombstone.
- At login: the feed syncs on the world stream before the client enters the world
  (`net/game_connection_content.cpp:89`, `begin_content_feed`), so the policy is in place at the first zone-in.
- Live: `#content apply` moves the version, zones send the notice, the client fetches the delta and applies it.
- Git: `content:export` / `content:import` (content-registry.md section 12) include `hs_client_policy` as
  `hs_client_policy/<section>/<name>.txt`, and the kit tables (section 5). Until the registry's export lands,
  `policy:export` below is the way to put the policy in git.

### Server enforcement

World and zones derive `ServerPolicy` from the **served** domain-24 row, not from the table: world after every
apply and after `Restore` (it holds the payload), a zone in its domain-24 hook (it re-reads `hs_client_policy`,
runs `RenderServer` and takes the result only when its hash equals the journal's, see "Zones" above). Decision: not
through `ServerOP_HailstoneContentRequest`, which carries client transfers and never holds server-only domains. A
withheld or missing row means no server keys (logged).

**Minimum build.** New `Client::IsHailstoneBuildAdmitted() const` in `world/client.cpp`, next to
`IsHailstoneAdmitted` (`:2395`): true when `min_build` is unset, or when the client sent a Hailstone build and
`ParseBuild(m_hailstone_build) >= min_build`. It is called in two places only:

- the `!is_player_zoning` branch at `world/client.cpp:533`: refused with `SendUnsupportedClientPacket("Update
  Hailstone to play here")` (`:542`);
- `OP_EnterWorld` (`world/client.cpp:1188`), only when `!is_player_zoning`, so a client that skips the select
  screen is refused too.

The zoning check at `world/client.cpp:466` and the other `IsHailstoneAdmitted` uses (`:1165`, `:1182`, `:1190`)
stay as they are, so raising `min_build` never disconnects a player who is zoning.

Decision: raising `min_build` does not kick players already in; it applies at their next login. Kicking mid-play
loses progress for a version bump. A GM can `#kick`.

Decision: an unparsable build string is refused when `min_build` is set. The build is self-reported, so this is
update hygiene, not a security boundary.

**Camping.** Today a client escapes a fight by sending OP_Logout at once: Hailstone's fast camp does exactly that
(client `net/game_connection.cpp:699-710`), `Handle_OP_Logout` (`zone/client_packet.cpp:10758`) calls
`Disconnect()`, which sets `DISCONNECTED` (`zone/client.h:692`), and the character is removed at once
(`zone/client_process.cpp:570-575` only logs a "MQInstantCamp" event). It never goes linkdead.

New `Client::LogoutAllowed() const` (`zone/client.cpp`), true when any of:

- the camp finished: `instalog` (set by `CompleteCamp`, `zone/client_process.cpp:871`, after the 29 s
  `camp_timer` started by OP_Camp, `zone/client_packet.cpp:4661`);
- the client is a GM (`GetGM()`), as the GM fast camp at `client_packet.cpp:4649-4658`;
- `ServerPolicy::client_fast_camp` is on, OP_Camp was received (`camp_timer.Enabled()`) and the character is out
  of combat (`GetAggroCount() == 0`, `zone/client.cpp:5464`, and no auto attack).

`Handle_OP_Logout`: when `LogoutAllowed()`, as today. Otherwise the zone does not set `DISCONNECTED`: it closes the
stream only (`eqs->Close()`), so the next `Client::Process` takes the linkdead branch
(`zone/client_process.cpp:585-606`) and the character stays in the world for `Zone:ClientLinkdeadMS`. A
POSSIBLE_HACK event is logged as today.

Decision: an early logout becomes a link loss, not a refusal. A refused logout would leave a client that already
left half-connected; linkdead is the state the server already handles for dropped clients.

Stock RoF2 clients camp for 30 s, longer than the server's 29 s, so they are unchanged.

**Fairness items.** The policy stays advisory on the client. What the server checks:

| Policy item | Server side |
|---|---|
| `[client] min_build` | world at character select (slice 8b) |
| `[camping] client_fast_camp` | zone at OP_Logout (slice 8b): an early logout in combat goes linkdead |
| GM status for `#` commands | already server-side (`command_settings`); the policy cannot lower it |
| `[commands] gm` for client-only commands (`/nav`, `/follow`) | cannot be checked; advisory |
| `[abilities] autoskill`, `[socials]`, `[scripts]` / `[plugins] player` | later: server-enforced cast, recast, ability and click timers and per-opcode rate limits (plan, "Exploit prevention" 3) |
| `[map] vanilla`, `[qol]` NPC level, class, map marks | later: visibility filtering (plan, "Exploit prevention" 4); advisory now |
| `[movement]` collision and ladders | later: movement validation (plan, "Exploit prevention" 1); advisory now |
| `[tlos]`, `[addons]` | client-only; advisory |
| `[management] min_status` | the management API, on every call (later) |
| group and guild invites | slices 2 and 3: accepts and declines checked against recorded invites; invites rate-limited per inviter |

### Editing

- SQL on `hs_client_policy`, then `#content apply`.
- `world policy:import FILE.cfg`: parses an existing `hailstone.cfg`, validates, replaces every row in one
  transaction, does not apply. It takes the publish lock (`GET_LOCK('hs_content_publish', 10)`, management.md
  "Publishing") like `quest-data:put`, and once `common/hs_audit` exists (management.md slice M2) writes one
  `policy.import` audit row with the old and new tables in the same transaction. `world policy:export FILE.cfg
  [--client]`: writes `RenderAll`, or with `--client` the client form. Both in `world/world_server_cli.cpp` next to
  `quests:import` (line 44).
- The management GUI: management.md has `GET policy?changeset=` (its endpoint table), policy rows edited as
  generic change set rows on `hs_client_policy`, and a Policy page (its "Client policy" section, slice M6b),
  validated by `hs::policy::Validate`. Publishing a change set is an apply, so domain 6 and 24 follow.

Migration for a running server: `policy:import client_files/hailstone.cfg`, `#content apply`. Keep
`client_files/hailstone.cfg`, refreshed with `policy:export --client client_files/hailstone.cfg` after policy
changes: it is the fallback of C1 and the policy of clients without bit 1.

**Status: built (slice N8a, branch `phase2/s4-n8a`).** Custom migration 15 (`CUSTOM_BINARY_DATABASE_VERSION` 15;
14 is N7a's and must merge first), `utf8mb4_bin`; `common/hailstone/client_policy.{h,cpp}` (`Validate`,
`RenderForClient`, `RenderAll`, `ParseCfg`, `ParseVersion`/`CompareVersions`, `ToJson`, the schema and its checks
ported from `hailstone.lua`'s `schema` and `valid_value`); `common/hailstone/client_policy_store.{h,cpp}` (the table,
domain 6's handler, `Import`); `world policy:import FILE.cfg [--check]` and `policy:export FILE.cfg [--client]`
(`world/cli/cli_policy.cpp`, FILE `-` is stdout); handler registered in `world/main.cpp` before the boot apply;
`tests/client_policy_test.h` with `tests/fixtures/policy/` (26 cases, format in its README.md, and the client's
`hailstone.cfg.example`); live `utils/hailstone_native/smoke/policy.sh` (four SQL + quest steps) and
`policy_cli.sh`. As built, where the text above left it open or differs:

- Domain 6 has no row (a tombstone) when the **client form** is empty, not only when the table is: a table holding
  only `[client] min_build` must not turn into an empty `hailstone.cfg`, which the client reads as "configured,
  defaults" (player scripts off) rather than "no policy".
- The handler judges the table in `read` and reports it in `validate` (errors refuse the apply, prefixed `client
  policy: `); `Feed::Apply` now appends every handler's warnings to the GM's answer (`... Warnings: client policy:
  qol.npc_lvl: ...`), as the design asks; before, they were only logged.
- Messages name the key as `section.name: ...` (`policy: ...` for the size limit), which the fixtures match.
- Extra checks, from the in-game editor and the client parser: a value with a control character, `;` or `#` is an
  error (the client cuts it there as a comment), except a quoted `[commands] blocked_message`, which keeps its
  quotes (as the editor writes it); a value with blanks at either end is an error; section and key names must be
  `[a-z0-9_]`, 1-32 / 1-48. `ParseCfg` refuses a line that is neither a section nor `name = value`, a key before
  the first section and a key set twice (the client would take the last one silently).
- `[web] allow` is a known key (in the script's schema and the client parser, not in `hailstone.cfg.example`); `web`
  renders after `addons`.
- Step 5 (W5-8, world-ha.md section 9): `[login] addresses` is a known key of the known section `login`, which renders
  after `web`. The client's `hailstone.lua` schema does not have it yet (C-W1); until then the client keeps the
  section as a server section.
- `policy:import` writes only what changed (added, changed, removed; an unchanged key keeps its `note` and
  `updated_at`), `updated_by = 'policy:import (<user>)'`, under `GET_LOCK('hs_content_publish', 10)` with the
  `IS_USED_LOCK` check, in one transaction. **Audit:** the import writes one `policy.import` row to `hs_audit_log`
  (`common/hs_audit`; source `cli-local`, target `hs_client_policy`, the whole table before and after as `ToJson`)
  inside its transaction; a row that cannot be written refuses the import. The CLI makes the table before the
  transaction. (Until management.md slice M3 the record went to an interim `<logs>/hs_policy_audit.log`; M3 moved
  it.) `by` comes from `$USER` and is not proof of identity.
- `policy:export -` writes to the standard output; argh reads a bare `-` as an option, so the CLI looks for it in
  argv itself. Its warnings (a table holding errors) then go to the standard error, not into the policy.
- `CUSTOM_BINARY_DATABASE_VERSION` 15 skips 14 on this branch alone. The migration runner now stops the custom track
  below the first version with no manifest entry (`DatabaseUpdate::FirstMissingVersion`, logged as an error), so a
  build without N7a's 14 runs up to 13 and never stamps 15 past it.
- Not built here: `restore` (R6, the whole table from history), `RenderServer`/`ParseServer`/`ParseBuild` and
  domain 24 (N8b, built since: see below). `ParseVersion` takes a plain SemVer; the build string form (`0.9.0-beta (f6a07d7)`) is N8b's
  `ParseBuild`.

**Status: built (slice N8b, branch `phase2/s4-n8b`).** `hs::policy::RenderServer`, `ServerPolicy`, `ParseServer`
(lenient, and a strict overload for the domain check), `ParseBuild`, `BuildAdmitted`, `LogoutAllowed` (pure, in
`common/hailstone/client_policy.{h,cpp}`); domain 24's handler, `ServerRows`, `ServerPolicyOf(State)` and the zone's
`ResolveZoneServerPolicy`/`LoadZoneServerPolicy` in `client_policy_store.{h,cpp}`; `WorldContentFeed::ServerPolicy()`
and `Client::IsHailstoneBuildAdmitted()` (world); `zone/hailstone_server_policy.{h,cpp}` and
`Client::LogoutAllowed()` (zone); tests in `tests/client_policy_test.h` (`RenderServerTest`, `ParseBuildTest`,
`LogoutTest`, `ZoneServerPolicyTest`) and `tests/content_feed_test.h` (`PolicyServerDomainTest`); live
`utils/hailstone_native/smoke/min_build.sh` and `camp_forge.sh` with their SQL and quests. As built:

- `hs::policy::RegisterDomains` registers domains 6 and 24 together (world's one call is unchanged).
- Domain 24's `validate` parses its row strictly (`ParseServer(payload, out, error)`: only RenderServer's two
  lines, in order, `on`/`off`, a SemVer) and refuses any key but `1`, so a row edited between domain 6's read and
  domain 24's cannot carry a bad value; the values themselves are judged by domain 6. `RenderServer` writes a boolean
  as `on`/`off` and any other value as it is (for that check to refuse). `status` adds "Server policy: min_build
  X, client_fast_camp on." (or "(no server keys served)").
- World computes the policy from the feed's served state at each check (one map lookup and a short parse, at
  character select and OP_EnterWorld only) instead of caching it at each apply; it logs the policy when it changes.
- A client that sent no Hailstone hello has no build, so it is refused while `min_build` is set (only possible with
  `World:RequireHailstoneClient` off; a Hailstone build older than the hello looks the same, and `min_build` is
  meant to cover it). Such a client is told "Hailstone client required", as the `RequireHailstoneClient` refusal
  says; a client with a hello below `min_build` gets "Update Hailstone to play here". An OP_EnterWorld below `min_build` is ignored (the client stays at the
  select screen), as the existing `IsHailstoneAdmitted` checks there do.
- The zone's read (`zone/hailstone_server_policy.cpp`) follows the kits' pattern: a match is taken and clean; a
  mismatch before any clean read gives the defaults (what world's `Restore` serves then), after one keeps what the
  zone had; while not clean it reads again at every version notice (`OnVersion`). A journal row above the version
  world told is a mismatch until the notice comes.
- `Handle_OP_Logout` when `LogoutAllowed()` is false: no logout packets, `eqs->Close()` only, an info log line and
  a POSSIBLE_HACK event ("Early logout without a finished camp: linkdead"). `Timer::Enabled()` is now `const`.
- A camp within `hs::policy::kCampFinishGraceMs` (4 s) of its 29 s end counts as finished (`LogoutFacts::
  camp_remaining_ms`), in combat and with fast camp off too, and `Handle_OP_Logout` then runs `CompleteCamp()`
  first: the client logs out 30 s after sending OP_Camp while the zone's timer starts when the packet arrives, so a
  late OP_Camp or a slow zone loop must not turn an honest full camp (stock RoF2 clients included) into a link loss.
- Live: `camp_forge.sh`'s A is an account of status 50 to 100 with the GM flag off, not 255: the zone removes a
  character of an account above `GMAdmin` (100) at once when its link drops (`zone/client_process.cpp`, the
  `!eqs->CheckState(ESTABLISHED)` branch), so it never goes linkdead and the test would prove nothing. A can `#zone`,
  `#goto` and `#spawn` but not `#attack` (150), so B (255) sets a level 1 NPC on A while A waits, then A camps and
  sends OP_Logout at once in combat (fast camp on: linkdead). The other steps: N0's `logout_now.quest` when given
  (no camp, out of combat: linkdead), camp and logout at once out of combat (gone), fast camp off and a full camp
  (gone), camp and logout at once with fast camp off (linkdead), the policy put back. B starts its checks once A's
  `logout-now` step began; B kicks a linkdead A. All in qeynos2.

### Client change C1 (policy part, slice 8c)

- `net/handshake_packets.h`: `kCapPolicy = 1u << 1`, added to `kClientCaps`.
- `net/content_feed_packets.h:61`: `ContentDomain::Policy = 6`.
- `GameConnection::apply_content_row` (`game_connection_content.cpp:294`): case `Policy` keeps the text (erase on
  delete) and marks the rules dirty; after a body is applied, `update_server_rules()` runs.
- `update_server_rules` (`game_connection.cpp:1929`), with bit 1 negotiated:
  - the content store holds a domain-6 row (fresh or cached): parse it with `parse_server_cfg`, take
    `server_files` from the file listing as before, ignore a listed `hailstone.cfg`, never refuse on `deny_client`;
  - the store holds a domain-6 tombstone: no policy, as a server without `hailstone.cfg`;
  - the store holds neither (the first sync failed, `game_connection_content.cpp:194-196`, and there is no cache):
    use the listed `hailstone.cfg` as today, and log "no fed policy; using the server's files".
  `++server_rules_serial_` makes `sync_policy` (`app/automation.cpp:189`) re-apply it live.
- Stock servers: no handshake, no bit 1, today's path.

Decision: fall back to the file rather than hold entry. A broken feed should not keep players out (the feed's own
rule, `game_connection_content.cpp:194`), and the file is the policy older clients use anyway.

## 2. Zone links for the map

### Today

`hailstone.lua:1461-1610`: on the first 0x1438 in a zone process, one query of `content_flags` and one join of
`zone_points` with `zone` twice, filtered by `Expansion:CurrentExpansion` and the flags (`content_allows`,
`:1485`), kept until `#reloadquest`; two answers a minute per character.

### Native

New `common/hailstone/zone_links.{h,cpp}` (pure, in `common`):

```c++
namespace hs::zonelinks {
struct PointRow { uint32 from_zone, to_zone; ContentFlags filter; };  // a zone_points row's target and its content columns
struct ZoneRow  { uint32 id; ContentFlags filter; };                  // a zone row's content columns
struct Links { int16 expansion = -1; std::vector<std::pair<uint16,uint16>> links; std::vector<uint16> zones; };
Links Filter(const std::vector<PointRow>& points, const std::vector<ZoneRow>& zones, WorldContentService& ctx);
std::string Encode(const Links& l);   // the 0x1439 bytes, as hailstone.lua:1592-1608 writes them
}
```

`ContentFlags` is the struct at `common/content/world_content_service.h:30`. `Filter` keeps a point when the point,
its zone and its target pass `ctx.DoesPassContentFiltering` (`world_content_service.h:180`); drops self links, zone
0 and ids above 65535; deduplicates pairs; sorts both lists; caps at 32,768 links (the client's `kZoneLinksMax`).

`zone/hailstone_zone_links.{h,cpp}` reads the rows with the script's two queries (`hailstone.lua:1515-1519`,
`:1553-1554`) on `content_db`, and builds `ctx` as a local `WorldContentService` with
`SetCurrentExpansion(RuleI(Expansion, CurrentExpansion))` and `SetContentFlags` copied from the zone's own
`WorldContentService::Instance()`. So the zone's links follow the zone's flags, including flags its event
scheduler set only in memory (`zone/zone_event_scheduler.cpp:144`), and the global content service is not touched.

**When it is rebuilt.** The cache holds the encoded bytes and is marked stale by:

- `WorldServer::ProcessReload` (`zone/worldserver.cpp:4622`) for `ContentFlags` (`:4683`), `Rules` (`:4729`),
  `ZonePoints` (`:4800`) and `ZoneData`. These run when the staggered reload is due (`world/zonelist.cpp:1008`,
  queued at `zone/worldserver.cpp:4606-4618`, processed at `:103`), so the zone reads the new flags and rules, not
  the old;
- the event scheduler, after each change: `zone/zone_event_scheduler.cpp:63` (rules reset), `:74` (flags reset),
  `:123` (`SetRule`) and `:144` (`SetContentFlags`). A hook `HsZoneLinks::MarkStale()` after each;
- a hook on domain 5 (`OnDomainChanged`, N1), and on any version moved without names (the zone table is fed as
  domain 5).

When marked stale and at least one Hailstone client in the zone is signed up for pushes
(`Client::m_hs_zone_links_pushes`, see "Status" below), the zone rebuilds and, if the bytes differ, sends the new
0x1439 to those clients. With nobody signed up, the next request rebuilds.

Decision: `zone_points` edits go live with `#reload zone_points` (or a management publish whose `reloads` holds
`ZonePoints`, management.md "Operations"), the same reload that makes the zone use them for zoning. The map then never shows
a link the zone does not honour.

Note: the zone event scheduler changes flags and rules only in its own zone, so world never sees them; that is why
each zone rebuilds from its own state rather than world building one copy.

**Handler.** `Client::Handle_OP_HsZoneLinksRequest` (0x1438; `ConnectingOpcodes` and `ConnectedOpcodes`): size at
least 6, magic `0x4c5a5348`, two per character a minute (as the script). Rule `Zone:HailstoneZoneLinks` (default
true). Off: no answer, as the script's `zone_links = 0`.

Wire (unchanged), 0x1439: `u32 magic 'HSZL'; u16 version 1; u16 flags 0; u32 count; count x {u16 from, u16 to};
i16 expansion; u32 zone count; count x u16 zone id`. The client accepts an unsolicited one
(`game_connection.cpp:2445`).

Opcodes: `OP_HsZoneLinksRequest=0x1438`, `OP_HsZoneLinks=0x1439` in `utils/patches/patch_RoF2.conf` and
`common/emu_oplist.h`. Once mapped, the script's `event_unhandled_opcode` never sees them
(`zone/client_packet.cpp:584-615`).

Client: no change. Stock servers: unchanged (the script answers or nothing does).

**Status: built (slice N6).** `common/hailstone/zone_links.{h,cpp}` (`Passes`, `Filter`, `Encode`, the request check,
the two-a-minute window, the `Cache` that says whether a rebuild changed the bytes), `zone/hailstone_zone_links.{h,cpp}`
(the two queries, the local `WorldContentService`, `MarkStale`, `Process` from the zone's main loop, the push),
`Client::Handle_OP_HsZoneLinksRequest` in both opcode maps, the rule; `tests/zone_links_test.h`; live
`utils/hailstone_native/smoke/zone_links.sh` with `zone_links.quest`, `zone_links_restore.quest` and the SQL beside
them. As built:

- **Flags match the zone's own zone point filter, not `DoesPassContentFiltering`.** The zone loads its zone points
  with `ContentFilterCriteria::apply` (`zone/zone.cpp`, `LoadStaticZonePoints`), which keeps a row when **one** of its
  `content_flags` is enabled (and one of its `content_flags_disabled` disabled); `DoesPassContentFiltering` needs
  **all** of them. `hs::zonelinks::Passes` does what the SQL and the script did, so the map never hides a link the
  zone honours. It takes the flags and expansion from the `WorldContentService` it is given, as designed. The
  expansion range is the SQL's too (-1 all counts as 99).
- A zone passes when any of its version-0 rows does; a point whose zone or target has no version-0 row is dropped
  (the script's join). The zone list is capped at 32,768 as the links are (the client's bound for both).
- Rebuilds are deferred to `HsZoneLinks::Process()` (after the event scheduler in the zone's main loop) rather than
  run inside each hook, so a reload or scheduler pass that marks it stale several times rebuilds once. Marked stale
  by `ProcessReload` for content flags, rules, zone points and zone data (after the reload ran), the event
  scheduler's four changes, `Zone::ReloadStaticData` (it reads the flags again), the domain 5 hook (registered at
  zone boot, so also every version moved without names), and `Process` itself when `Expansion:CurrentExpansion`
  differs from the one the cache was built with (a `#rules` change in memory with no reload).
- The window is per `Client`, as N4's (a zone-in starts a new one). With the rule off nothing is answered or pushed.
- **Who gets pushes.** Hailstone asks for the links once a login (`GameConnection::request_zone_links` and its
  `zone_links_asked_`), but asks for the settings at every zone-in. So a client is signed up for pushes in each zone
  when the zone answers its settings request (N4's handler calls `HsZoneLinks::SignUp`) as well as when it answers a
  links request; "asked in this zone" would lose a player's pushes at the first zone change. A stock RoF2 client
  sends neither and never gets 0x1439. Each zone builds its first answer soon after boot without pushing it, so the
  first change after a zone-in is compared with something; a stale answer with nobody signed up is looked at once a
  second, not every tick.
- **A failed query is not an answer.** When either query fails the last good bytes and the stale mark are kept,
  nothing is pushed, a warning is logged and the build is tried again after 30 s (`hs::zonelinks::kRetryMs`). A
  request before any good build gets no answer (rather than an empty map) and the signed-up clients get the first
  good build pushed.
- **Flag names are compared without case**, as the SQL's `REGEXP` does on the content tables' case-insensitive
  columns. The SQL also puts the names into its pattern unescaped; flag names are plain identifiers and are compared
  here as names.

## 3. Quest NPCs for the Find window

### Today

`hailstone.lua:1313-1459`: lists the zone's NPC types (spawn tables plus live NPCs), finds each NPC's quest file on
disk the way EQEmu does (by id, name, `name_id`; versioned, zone, global; no defaults), and greps it for
`EVENT_ITEM` / `event_trade` (flag 1) and `EVENT_SAY` / `event_say` (flag 2). Built once per zone process.

### Native

**Handler mask in the store.** `quest_scripts` gains `handlers TINYINT UNSIGNED NULL` (added by
`ScriptStore::EnsureTable` with `ADD COLUMN IF NOT EXISTS`, slice N5; not a migration, see "Numbers shared"), filled
in the same pass that fills `attach` (`common/database/script_store.cpp:357-360` for the column, `:488-530` for the
pass, `:683` for import). The mask is computed from the body whose checksum is `attach_sum`.

`LoadAttach` (`script_store.cpp:488`) selects `handlers` too and treats a row as stale when
`attach_sum != checksum` **or** `handlers IS NULL`. After `EnsureTable` adds the column every row has `handlers` NULL, so the
first load fills them all once; the `UPDATE` at `:524-528` sets `handlers` with `attach` and `attach_sum`.

```c++
// script_store.h
static uint8 Handlers(const std::string& body); // 1 trade, 2 say
uint8 HandlersOf(const std::string& key) const; // after Resolve(); 0 when unknown
```

`Handlers` matches `function event_trade`, `event_trade =`, `trade =` inside a `quest.npc(...)` table (the quest
format in [quests.md](quests.md)), and the same for `say`.

Decision: a static scan, kept per checksum, instead of loading each NPC's Lua. It costs nothing at request time and
does not compile scripts for NPCs that are not up.

**Data quests** (quest-data.md section 10). A converted NPC's script may be a stub,
`quest.data("NAME")`, which `Handlers` scores 0. The hook, defined here: `ScriptStore` also records NAME in
`quest_scripts.data_name` (built by quest-data.md slice Q6, in the same pass as `handlers`), and
`QuestNpcs::Build()` computes `flags = HandlersOf(key) | DataFlags(data_name)`, where `DataFlags` reads `has_trade`
(1) and `has_say` (2) of `hs_quest_published` for NAME (built by quest-data.md slice Q10). NPCs are dropped only
when the combined flags are 0. (Built in Q10, quest-data.md 11.6.)

**The list.** `zone/hailstone_quest_npcs.{h,cpp}`, `QuestNpcs::Build()`:

1. NPC type ids: the script's query (`hailstone.lua:1400-1403`) on `content_db`, plus `entity_list` NPCs alive now.
2. For each id, walk the first nine candidates of `QuestParserCollection::GetQIByNPCQuest`
   (`zone/quest_parser_collection.cpp:1118-1126`; the three `default` entries are skipped), `.lua` only, with
   `ScriptStore::Exists` and `Resolve`, so a quest that attaches by header (`quest.npc(1234, ...)`) is found.
3. Flags as above; NPCs with 0 are left out; entries with the same name are merged (OR); at most 4,000.

The merge and cap are a pure function, `hs::questnpcs::Merge(std::vector<std::pair<std::string,uint8>>)` in
`common/hailstone/quest_npcs.{h,cpp}`, with `Encode` for 0x1437, so the tests link them.

Cache: per zone process, dropped when the store reloads (`zone/quest_parser_collection.cpp:85`) and on any content
version change. After a rebuild the zone sends the new 0x1437 to clients that asked (the client replaces its list
on any 0x1437, `game_connection.cpp:2430`).

Handler `Client::Handle_OP_HsQuestNpcsRequest` (0x1436): magic `0x4e515348`, size at least 6, three per character in
10 s. Rule `Zone:HailstoneQuestNpcs` (default true).

Wire (unchanged), 0x1437: `u32 magic 'HSQN'; u16 version 1; u16 count; count x {u8 flags; u8 length; name}`.

Client: no change. Stock servers: unchanged.

**Status: built (slice N5).** `ScriptStore::Handlers`, `IsStale`, `HandlersOf` and the `handlers` column
(`common/database/script_store.{h,cpp}`, also written by `quests:import`); `common/hailstone/quest_npcs.{h,cpp}`
(`ValidRequest`, `Merge`, `Encode`, `CandidateStems`, the three-in-10-s window); `zone/hailstone_quest_npcs.{h,cpp}`;
`Client::Handle_OP_HsQuestNpcsRequest` in both opcode maps; rule `Zone:HailstoneQuestNpcs`; tests in
`tests/script_store_test.h` and `tests/quest_npcs_test.h`; live `utils/hailstone_native/smoke/quest_npcs.sh` with
`quest_npcs.quest`. As built:

- `Handlers` also counts Perl's `sub EVENT_ITEM` / `sub EVENT_SAY` and `event_say = function` assignments (as the
  script's grep did), and `==` never counts. `say` / `trade` count only as top-level keys (`say =`, `["say"] =`) of
  the handler table, the second argument of a line starting `quest.npc(`: a small Lua skipper passes over strings,
  comments, brackets and `function`/`if`/`do`/`repeat` blocks, so a `local say` inside a handler is not a handler.
  Module keys (`lua_modules/`, `plugins/`, `mods/`) are not scanned and keep `handlers` NULL. Since quest-data.md Q6
  the same pass fills `data_name`, and adding that column NULLs every `handlers` once.
- The walk is `hs::questnpcs::ScriptFlags`: per quest folder the nine own-script stems, then the folder's three
  defaults; a default found first gives 0 (the engine runs it, so an own script in a later quest folder is not
  run). NPCs alive now are named by their `npc_types` name (`LoadNPCTypesData`, as `GetQIByNPCQuest`), not by a
  copy of their type a quest renamed.
- Many zones booting on rows still to fill (after the deploy adds the column, or a large import) take turns with
  `GET_LOCK('hs_quest_scripts_fill', 60)`: the first fills, the others read again after it and find them filled.
  Without the lock a zone fills on its own; a failed fill `UPDATE` is logged and the rows are read again next load.
- The `UPDATE` that stores a recomputed row also matches its checksum, so a body edited while the zone read it is
  not marked current.
- With quests loading from disk (`quests.source` `files`, or a path outside the store's folders) the zone reads the
  file and scans it, once per build, as the script did.
- `Merge` sorts by name before the cap (the script kept discovery order), so a rebuild that finds the same NPCs gives
  the same bytes and is not pushed.
- The list is kept per zone, instance and version (a static zone process boots other zones). `MarkStale` comes from
  `ReloadQuests` and from a hook on every known content domain; when a client has asked, `Zone::Process` rebuilds on
  its next pass and pushes the list only if its bytes changed. With nobody asking, the next request rebuilds.
- The window is per `Client` (as N4). The script's `hailstone:quest_npcs` bucket is not read: the rule replaces it
  (`hailstone:enabled` 0 still stops the settings answer, so the client does not ask).
- `DataFlags` joined in Q10 (quest-data.md 11.6): the build finds each NPC's script (`FindScript`: handlers and
  `data_name`), takes the named quests' `has_trade`/`has_say` as the zone holds them (`ZoneQuests::Running`), or
  from `hs_quest_published` for names no loaded script has read yet, and ORs them;
  `ZoneQuests::SetOnSwap` also marks the list stale.

## 4. Settings

### Today

`hailstone.lua:2434-2511`: 0x1432 `{u32 'NMSP'; u16 1}` is answered with 0x1433 `{u32 magic; u16 1; u32 flags;
u16 account status}`. Bit 1: Server Management offered; bit 2: status present; bit 3: group vitals. The client sends
it at every zone-in and every 30 s while `[commands] gm` rules need the status (`game_connection.cpp:2143`,
`:2168-2175`; a status older than 60 s is dropped there, which denies GM rules), and only after an answer does it
ask for quest NPCs and zone links (`hailstone_script_`, `game_connection.cpp:2458`).

### Native

**0x1432 handler** (for clients without bit 1). `Client::Handle_OP_HailstoneSettingsRequest`, in both opcode maps
(the client may send it while connecting): five per character in 10 s, magic check, reply 0x1433, 12 bytes:

| Offset | Field |
|---|---|
| 0 | `u32 magic` `0x50534d4e` |
| 4 | `u16 version` 1 |
| 6 | `u32 flags`: bit 2 always; bit 3 when `World:HailstoneGroupVitals` |
| 10 | `u16 account status`, `Admin()` clamped to 0 to 32767 |

The pre-0.7.1 opcodes (0x0e lower, `hailstone.lua:83-96`) are not answered; `min_build` covers those clients.

**OP_HailstoneSession** `0x1442`, server to client, for bit-1 clients, 16 bytes:

| Offset | Field |
|---|---|
| 0 | `u32 magic` `0x53535348` (`HSSS` on the wire) |
| 4 | `u16 format` 1 |
| 6 | `u16 reserved` 0 |
| 8 | `u32 flags`: the 0x1433 bits (bit 1 management, never in step 4; bit 2 status present, always; bit 3 vitals) |
| 12 | `u16 account status` |
| 14 | `u16 reserved` 0 |

Sent by world right after `OP_HailstoneHandshake` (`world/client.cpp:531`), by the zone at zone-in next to the feed
notice (`zone/client_packet.cpp:1149`), after `Client::UpdateAdmin` (`zone/client.cpp:2230`, reached from
`ServerOP_FlagUpdate` at `zone/worldserver.cpp:856`), and to every bit-1 client after a rules reload. A reader
ignores bytes past what it knows, so fields are appended later.

Decision: group vitals stay with the script until interest levels; the vitals bit follows a new rule
`World:HailstoneGroupVitals` (default false), which an admin sets to match the script's `group_vitals`.

**Status: 0x1432 built (slice N4).** `common/hailstone/settings.{h,cpp}` (request check, flags, status clamp, the
12-byte reply, the five-in-10-s window), `HailstoneSettingsReply` and the `HAILSTONE_SETTINGS_*` constants in
`common/hailstone_protocol.h`, `Client::Handle_OP_HailstoneSettingsRequest` in both opcode maps, the rule;
`tests/hailstone_settings_test.h`; live `utils/hailstone_native/smoke/settings.quest` with `script_off.sql` /
`script_on.sql`. As built: the window is per `Client` (a zone-in starts a new one; the script's was per character
in the zone process). Until N8c the handler keeps two of the script's switches, read from its data buckets
(`hailstone:<name>`, at most every 10 s per zone process, as the script): with `hailstone:enabled` 0 there is no
answer at all (as `send_settings`), so the client does not start asking for quest NPCs and zone links; and bit 1
(Server Management) is set where the script would set it, `hailstone:server_management` 1, `hailstone:client_files`
not 0 and status at least 1, so the in-game window keeps working while the script answers 0x143a/0x143b (owner's
answer 6). The one test not ported is the policy file's `min_status` (default 200): the script still checks it on
every 0x143a, so an account under it sees "access denied" in the window instead of no window. N8c replaces the
bucket reads with the native policy check. 0x1442 is N8c.

**Status: built (slice N8c, server half).** `HAILSTONE_CAP_POLICY` (bit 1) in `common/hailstone_protocol.h`, offered by
world exactly with the feed's bit; `HailstoneSession` and `hs::settings::EncodeSession` (16 bytes as above). World
sends 0x1442 right after the handshake (`Client::SendHailstoneSession`, Server Management's bit from the **served**
domain-6 form's `min_status`); the zone (`zone/hailstone_session.{h,cpp}`) at zone-in next to the feed notice, after
`UpdateAdmin` when the status changed, to every bit-1 client after a rules reload and when domain 6 changes. Of the
data bucket switches of N4, `hailstone:server_management` and `hailstone:client_files` are gone: bit 1 is
`OffersManagement(status, min_status)`, status at least 1 and at least the policy's `[management] min_status`
(default 200), which the zone reads from `hs_client_policy` at boot, at each domain-6 change, and again at the first
version notice from world (world's boot apply may commit after the zone's boot read; also after a failed read),
pushing 0x1442 again when it moved (advisory: hs-control checks every request again). `hailstone:enabled` 0 is kept
(review fix): it still stops the 0x1433 answer, and also the 0x1442 world and the zone would send, so the client
does not start asking for quest NPCs and zone links (`hs::settings::Answers`, read at most every 10 s per zone
process; world reads it once per character select). The 0x1432 answer stays for clients without
bit 1 (and for a bit-1 client that asks). Bit 1 (management) is set in step 4 after all, by the owner's answer 6.
Tests: `tests/hailstone_settings_test.h` (`ManagementOfferTest`, `SessionTest`). Live:
`utils/hailstone_native/smoke/policy_c1.sh` (`policy_c1.quest`: `expect-rule` after an apply without zoning,
`expect-account-status 255` after 90 s idle and after a zone).

Opcodes: `OP_HailstoneSettingsRequest=0x1432`, `OP_HailstoneSettings=0x1433`, `OP_HailstoneSession=0x1442`.

### Client change C1 (settings part, slice 8c)

- New `net/session_packets.{h,cpp}`: decode 0x1442.
- With bit 1 negotiated: handle 0x1442 as 0x1433 is handled now (`game_connection.cpp:2455-2470`, including
  `hailstone_script_ = true`), and do not send 0x1432 at zone-in or in `update_command_account_status`.
- With bit 1, the account status from 0x1442 does not expire: it holds for the session and is replaced by the next
  0x1442. `update_command_account_status` (`game_connection.cpp:2168-2175`) skips its 60 s reset when bit 1 is
  negotiated. Without this, GMs would lose GM-gated commands 60 s after zone-in, because the server pushes 0x1442
  only when the status changes.
- Stock servers: no bit 1, today's 0x1432 path.

## 5. Fellowship kits and campsite categories

### Today

- `zone/fellowship.cpp:73-131`: 54 kits (1 general, 19 buff, 34 illusion), live's 2019 consolidated campfires on PEQ
  spell ids, the kit id equal to the spell id. Categories are `FELLOWSHIP_CAT_GENERAL 1`, `ILLUSION 6`, `BUFF 7`
  (`zone/fellowship.h:51-56`).
- Every use of `kFellowshipKits`: `KitSpell` (`fellowship.cpp:139-141`), which also serves a campfire restored at
  zone boot (`:400`); `:432`; the catalog 0x074d (`SendKitCatalog`, `:1206-1248`, loop at `:1218`), which filters by
  the request's mask, `1 << category`; `:1283`; and `StripStaleKitBuffs` (`:1562`), which removes campfire buffs
  the character no longer earns.
- The client labels categories from the player's own `Resources/campsitecategories.txt`
  (`app/lua_ui_fellowship.cpp:243-245`, `game/fellowship_categories.h`) and asks with `1 << id`.

### The mismatch

There are two category files in the wild:

- RoF2's (an NMS install): `1 General, 2 Spell Focus, 3 Melee Focus, 4 Statistics, 5 Resistances, 6 Illusions,
  7 Buffs`, the 2013 kit types.
- Live's (a current EverQuest install): `1 General, 2 Illusions`, after live merged the kits in 2019.

The server's kit list is live's 2019 list, but commit 76dd7a2ce tagged it with RoF2's ids 1/6/7. So:

- With RoF2's file, categories 2 to 5 are offered and always empty (no 2019 kit is a spell focus, melee focus,
  statistics or resistance kit).
- With live's file (the "1/2" file), "Illusions" sends `1 << 2`, which matches no kit (the illusions are 6), and
  there is no Buffs entry, so the 19 buff kits show only under "All categories".

The cause is that the labels live in the client and the ids in the server. The fix is to send both from the
server.

### Tables

Content DB, its own custom migration (slice 7):

```sql
CREATE TABLE hs_fellowship_kit_categories (
  id    TINYINT UNSIGNED NOT NULL PRIMARY KEY,  -- 1 to 31: the request mask bit; the list is shown by id
  label VARCHAR(64)      NOT NULL
);
INSERT INTO hs_fellowship_kit_categories VALUES (1,'Type: General'),(6,'Type: Illusions'),(7,'Type: Buffs');

CREATE TABLE hs_fellowship_kits (
  kit_id           INT UNSIGNED     NOT NULL PRIMARY KEY, -- the camp type the client sends back
  category_id      TINYINT UNSIGNED NOT NULL,
  spell_id         INT UNSIGNED     NOT NULL DEFAULT 0,   -- the campfire's buff; 0 none
  dbstr_id         INT UNSIGNED     NOT NULL DEFAULT 0,   -- type-0 db_str description; 0 none
  name             VARCHAR(64)      NOT NULL,
  material_item_id INT UNSIGNED     NULL,                 -- NULL: Fellowship:CampsiteMaterialItemID for a kit with a spell
  enabled          TINYINT(1)       NOT NULL DEFAULT 1,   -- 0: not offered or buildable; existing camps keep working
  sort             SMALLINT         NOT NULL DEFAULT 0    -- catalog order (server side only)
);
-- seeded with the 54 rows of zone/fellowship.cpp:77-130, material_item_id NULL
```

Decision: categories are shown by id and have no sort column. The order never needed changing, and a column the
client does not receive would only mislead.

Decision: keep RoF2's ids 1, 6 and 7. A client that does not read the fed labels (older build, feed off) with RoF2's
file still works for the three real categories; only the fed list fixes the empty ones and the live file.

Decision: kits are retired with `enabled = 0`, not deleted. Disabled kits stay in the zone's list: `KitSpell`
(`:139`), the campfire restore (`:400`) and `StripStaleKitBuffs` (`:1562`) still resolve them, so existing camps keep
their buff and their buff is still recognised; only the catalog (`:1218`) and building a camp skip them. A deleted
kit's existing camps lose their buff at the next zone restart (logged).

### Feed

- Domain 7 (fed): key `<id>`, payload the label. Validation: id 1 to 31, label 1 to 64 bytes, no line end.
- Domain 23 (server-only): key `<kit_id>`, payload `category^spell^dbstr^material^enabled^sort^name` (`material`
  empty for NULL). Validation: kit id at least 1; the category is a domain-7 row; a non-zero spell is a domain-2
  row; a non-zero `dbstr_id` is a domain-1 row `0:<id>`; name 1 to 63 bytes with no `^`, NUL or line end; at most
  1,000 kits (the catalog packet).

The row format, parser and per-row checks are pure, in `common/hailstone/fellowship_kits.{h,cpp}`:
`struct Kit`, `std::string Encode(const Kit&)`, `bool Decode(std::string_view, Kit&, std::string&)`,
`bool ValidateKits(const std::vector<Kit>&, const std::set<uint8>& categories, std::string&)`,
`std::vector<const Kit*> InCategories(const std::vector<Kit>&, uint32 mask)`. World's apply and the zone use the
same functions.

### Zone

`zone/fellowship.cpp`: `kFellowshipKits` becomes a vector loaded from `hs_fellowship_kits` at boot and again in
its domain-23 hook (N1's `OnDomainChanged`). All five uses go through `Fellowships::Kits()`. `RequiredItemForKit`
(`:134`) reads `material_item_id` first. The zone runs `ValidateKits` on what it reads, checks each row's hash
against the journal ("Zones" above), and keeps the old list if either fails (logged).

Kit rows name spells (`spell_id`) and items (`material_item_id`), so content-registry.md section 6.5 lists
`hs_fellowship_kits` among the tables that block deleting (retiring) a spell or item they name.

### Client change C2 (slice 7c)

- `net/content_feed_packets.h`: `ContentDomain::KitCategories = 7`; `apply_content_row` keeps the rows and bumps
  `GameConnection::kit_categories_serial_` on every domain-7 change (applied, deleted, or a whole transfer).
- `app/lua_ui_fellowship.cpp`: `sync` (`:222-225`) reloads when `!categories_loaded_`, the game folder changed, or
  `host.conn->kit_categories_serial()` differs from the one it loaded with. `load_categories` (`:243-245`) builds
  `categories_` from the fed rows (by id) when the connection holds any, else reads the file as today.
- No capability bit: the rows exist only on a Hailstone Server feed. Stock servers: file, as today.

## 6. Group declines and guild invites

### What step 2 did

Nothing here. Step 2 (fb6057312, merged in edab02d03) brought the event bus, formulas, the zone object start and
server add-ons with `OP_HailstoneAddonMessage` 0x143e and `ServerOP_HailstoneAddon` 0x47A1. The guild invite
handlers (`zone/client_packet.cpp:8653`, `:8785`) and the group cancel handler (`:7648`) are upstream's.

### Pure parts

So the tests link them, the bookkeeping is in `common/hailstone/`:

- `invite_book.{h,cpp}`: `class InviteBook` (pending group invites held by an invitee: four slots
  `{inviter lower-case name, expires}`, 5 minutes; `Record`, `Take(name, now)`, `Has(name, now)`) and
  `class RateCounter` (distinct targets or sends per window).
- `guild_invite_table.{h,cpp}`: `class GuildInviteTable`, world's pending guild invites by invitee character id,
  each `{inviter id, inviter name, guild id, rank, expires}`; `Offer`, `Answer`, `Sweep(now)`; all with an explicit
  `now`.

### Declined group invites

**Today.** RoF2 sends OP_CancelInvite (0x2a50, 152 bytes: `char inviter[64]; char invitee[64]; u8[20]; u32
reason`). `patch_RoF2.conf:566` maps `OP_GroupCancelInvite=0x0000` and `:569` names 0x2a50 `OP_CancelInvite`, which
no handler uses, so the script gets it (`hailstone.lua:506-555`). It cannot tell whether the invite existed, so it
forwards any name, five per 10 s.

The server-side handler that would take it (`client_packet.cpp:7648-7678`) has two faults: it checks nothing, and
it ends with `Group::RemoveFromGroup(this)`, which takes the decliner out of their own group. RoF2 sends reason 2
("already in another group") on its own for a grouped player who gets an invite, so that line would ungroup them.

Also: `Handle_OP_GroupFollow2` (`client_packet.cpp:7879`) and `Client::GroupFollow` (`zone/client.cpp:5130`) do not
check that the inviter invited anyone, so a client can join any player's group or raid by naming its leader.

**Native.**

- `patch_RoF2.conf`: `OP_GroupCancelInvite=0x2a50`; remove the `OP_CancelInvite` line. The RoF2 translator already
  has `DECODE`/`ENCODE(OP_GroupCancelInvite)` (`common/patches/rof2.cpp:6386`, `:1641`).
- One helper delivers every invite: `Client::DeliverGroupInvite(const GroupInvite_Struct&)` records the inviter in
  the invitee's `InviteBook` (`Client::m_group_invites`) and queues OP_GroupInvite. It replaces the three sends:
  `client_packet.cpp:7955-7963` (from OP_GroupInvite2), `:7965` (same opcode) and `zone/worldserver.cpp:1135`
  (from another zone).
- Rate limit: in `Handle_OP_GroupInvite2` (`client_packet.cpp:7928`), at most `Group:InvitesPerMinute` (new rule,
  default 10) invites per inviter a minute, counted with `RateCounter` on the inviter; past it the invite is
  dropped with "You are sending invites too quickly." Counted before the cross-zone send at `:8007`, so it covers
  both paths.
- `Handle_OP_GroupCancelInvite`: reason 1 to 5; `name1` must match a recorded invite, else dropped (debug log);
  the record is cleared; `name2` is set to `GetName()`; then forwarded as today (same zone, or
  `ServerOP_GroupCancelInvite`). The `RemoveFromGroup` line is deleted. `zone/worldserver.cpp:1307` gains the size
  check it lacks.
- `Handle_OP_GroupFollow2`: the named inviter must match a recorded invite; the record is cleared on accept.

Decision: up to four pending invites per invitee, not one. RoF2 auto-declines a second invite while the first is
open (reason 1), and both declines must pass.

Decision: invites sent by a quest as a raw packet (the Lua Packet API exposes `OP_GroupInvite`,
`zone/lua_packet.cpp:482`) are not recorded, so their accept is refused. That is unsupported; a quest that needs it
gets a `Client:InviteToGroup` binding that calls `DeliverGroupInvite`.

The inviter's client prints the decline from the 0x2a50 packet (or from `ServerOP_GroupCancelInvite` in another
zone), as with the script. Client: no change.

**Built (N2).** `common/hailstone/invite_book.{h,cpp}` (`InviteBook`, `RateCounter`, `SteadyMs`),
`tests/group_invite_test.h`, `Client::DeliverGroupInvite` and `Client::GroupInviteRateAllows` (`zone/client.cpp`),
the handlers above, rule `Group:InvitesPerMinute` (a new `Group` category; 0 turns the limit off), and the live test
`utils/hailstone_native/smoke/group_decline.sh` with `group_decline_{a,b,c}.quest`. Differences from the text above:

- `Handle_OP_GroupInvite2` overwrites the packet's `inviter_name` with the sender's name before delivering, so the
  recorded inviter is always the real one (the packet's name was trusted). `Handle_OP_GroupFollow2` likewise sets
  `name2` to the accepter's name before the cross-zone `ServerOP_GroupFollow` (world's join used the packet's name).
- The rate limit counts invites that are sent: to a client in the zone that can take one, and every cross-zone send.
  Invites to bots and refused ones (target already grouped or in a raid) are not counted.
- `ServerOP_GroupInvite` in the zone gained a size check too.
- `RateCounter::AllowTarget` (distinct targets) is here for N3's guild invite limit.
- The live test needs a third account (C, who groups with B) and four verbs beyond the N0 table:
  `expect-no-chat TEXT`, `expect-no-group-member NAME`, `group-leave`, `group-forge-invite NAME`.
- The book and the rate counter live on the zone's `Client`, so a zone change starts both afresh. Accepted: an open
  invite lapses on a zone change in the client too (RoF2 and Hailstone clear it), so no accept or decline of it can
  follow; and an inviter who zones gets at most another `Group:InvitesPerMinute` per zone change, which bounds spam
  well enough. The planned seamless A/B zone-host moves must carry `m_group_invites` and
  `m_group_invite_rate` with the rest of the client's state, or a moved invitee's answer is dropped.
- No `Client:InviteToGroup` Lua binding: nothing needs it yet.

### Guild invites: the accept

**Today's hole (same zone).** `Handle_OP_GuildInviteAccept` (`zone/client_packet.cpp:8785-8850`) ignores the
result of `guild_mgr.VerifyAndClearInvite` (`zone/guild_mgr.cpp:280`), looks the invitee up by the name in the
packet, and calls `MemberAdd(guild_id from the packet, rank = gj->response)`. So a client can join any guild, or
set its own rank (for example 1, leader), by naming any guild member in its zone; it can even add another player.
The accept check `IsInAGuild() && GuildID() != c_invitor->GuildID()` also lets a member of the guild re-add itself
at a new rank. And the invite itself records `gc->officer` unchecked (`client_packet.cpp:8764`), so an officer can
offer a rank above their own.

**Fix (slice 3, before the cross-zone work):**

- `ZoneGuildManager::TakeInvite(uint32 char_id, uint32 guild_id, uint8& rank)` (new, `zone/guild_mgr.cpp`): finds
  and erases the record; returns false when there is none or the guild differs; gives the **recorded** rank.
- `Handle_OP_GuildInviteAccept`: `new_member` must be `GetName()` (else dropped). A decline
  (`response >= GUILD_INVITE_DECLINE`) clears the record and tells the inviter, as today. An accept needs
  `TakeInvite` to succeed; then, when this character is in a guild, only a rank change in that same guild (the
  promotion path at `:8715-8735`) is allowed; when it is in no guild, a join. `MemberAdd` gets the recorded rank,
  never `gj->response`.
- `Handle_OP_GuildInvite`: a new-member invite's rank must be 2 (`GUILD_LEADER + 1`) to 8 (`GUILD_RECRUIT`) and not above the
  inviter's own (`rank > GuildRank()` numerically, or the inviter is the leader); else "Invalid rank." The
  promotion branch keeps its permission checks and gets the same rank bound.

Decision: an invite cannot offer rank 1. Leadership moves by `OP_GuildLeader` (`client_packet.cpp:8848`), which
has its own checks.

### Guild invites across zones

**Today.** `hailstone.lua:167-504`: Hailstone sends its own 0x1430 when the target is not in its zone and the zone
answered the hello (`net/game_connection_social.cpp:1957`); the script stores the invite in a data bucket, signals
the invitee's zone and answers with 0x1431. The stock path says "must be in zone" (`client_packet.cpp:8678`) and
the accept wants both players in one zone (`:8805-8813`).

**Native.** The stock packets, carried by world. The client's stock path already takes an OP_GuildInvite whose
inviter is elsewhere (`game_connection_social.cpp:3155-3180` checks no spawn).

- 0x1430 gets a native handler: action 0 (hello) is answered with 0x1431 value 0, so the client keeps to the stock
  packets (`game_connection_social.cpp:2383`); actions 1 and 2 are dropped. Mapping it keeps the script from
  answering value 1.
- `Handle_OP_GuildInvite`, invitee not in the zone, rule `Guild:InviteAcrossZones` (default true): after the
  existing guild and permission checks and the rank bound above, at most `Guild:InviteTargetsPerMinute` (default 5)
  different targets a minute (`RateCounter`, ported from `hailstone.lua:237-285`), then
  `ServerOP_HailstoneGuildInvite` action 1 to world. Promotions across zones are not offered (same as today).
- World, new `world/world_guild_invites.{h,cpp}` around `GuildInviteTable`, 30 s per invite. On action 1: the
  invitee must be online (`ClientList`), not in a guild (world's view), and have no pending invite; else action 4
  with a result to the inviter's zone. Else it records the invite and sends action 2 to the invitee's zone.
- Invitee's zone, action 2: `guild_mgr.RecordInvite`, `SetPendingGuildInvitation(true)`, and a stock OP_GuildInvite
  (`GuildCommand_Struct`: `othername` the invitee, `myname` the inviter, `guildeqid`, `officer` the rank), as the
  same-zone path sends it (`client_packet.cpp:8773-8775`).
- `Handle_OP_GuildInviteAccept`, inviter not in the zone: the same `new_member == GetName()` check, then action 3 to
  world with the response. World checks the pending invite: invitee, guild, inviter name, and for an accept that
  `response` equals the recorded rank. Any mismatch is refused (action 4 "declined" is not sent; logged). Then it
  clears it and: on a decline, action 4 "declined" to the inviter; on an accept, action 5 to the invitee's current
  zone with the **recorded** rank.
- Invitee's zone, action 5: refuses when the invitee is now in a guild (logged, action 4 "in a guild" back), else
  `MemberAdd(guild, char, ..., recorded rank, ...)`, then sends the new member's ranks, rank names and roster itself
  (`Client::SendGuildRanks`, `SendGuildRankNames`, `SendGuildMembersList`, `zone/client.h:1070-1083`), because world
  forwards `ServerOP_GuildMemberAdd` only to zones that already hold a member (`world/wguild_mgr.cpp:275-284`).
- World sweeps expired invites once a second and on logout; an expired one sends action 4 "expired" to the inviter.

Decision: world holds the pending invite, not the invitee's zone, so an invitee who zones with the prompt open can
still answer.

Decision: 30 s per invite. RoF2's prompt lapses after about 10 s (`hailstone.lua:178`); the rest is slack for a zone
change.

`ServerOP_HailstoneGuildInvite` `0x47A7`:

```c++
struct ServerHailstoneGuildInvite_Struct {
	uint8  action;          // 1 invite (zone->world), 2 deliver (world->zone), 3 answer (zone->world),
	                        // 4 result for the inviter (world->zone), 5 join (world->zone)
	uint8  result;          // action 4: 1 not online, 2 in a guild, 3 already considering, 4 declined, 5 joined, 6 expired
	uint16 reserved;
	uint32 guild_id;
	uint32 rank;            // actions 1, 2, 5: the recorded rank; action 3: the client's response (>= 9 declines)
	uint32 inviter_char_id;
	uint32 invitee_char_id;
	char   inviter[64];
	char   invitee[64];
};
```

The inviter's messages keep the stock and script wording ("Prospective guild member %s is not online.", "Player
is in a guild.", "That person is already considering a guild invitation.", "The player declined the guild
invite.").

Client: no change. Stock servers: the client still sends 0x1430 where the script answers it.

**Status: built (slice N3, branch `phase2/s4-n3`).** `common/hailstone/guild_invite_table.{h,cpp}` (with
`tests/guild_invite_test.h`), `zone/hailstone_guild_invites.{h,cpp}` (0x1430 hello, actions 2/4/5, the inviter's
send), `world/world_guild_invites.{h,cpp}`, `ZoneGuildManager::TakeInvite`, the two handlers in
`zone/client_packet.cpp`, rules `Guild:InviteAcrossZones` and `Guild:InviteTargetsPerMinute`, opcodes
`OP_HailstoneGuild` / `OP_HailstoneGuildReply`. Live test: `utils/hailstone_native/smoke/guild_invites.sh` (needs N0's
verbs). Differences from the text above:

- The distinct-target limit is `hailstone::GuildInviteTargets` in `guild_invite_table.h`, not N2's `RateCounter`
  (built in parallel; fold them together when both have merged).
- The zone's invitation record notes whether world carried it. An accept or decline goes to world (action 3) when the
  record came from world **or when there is no record in this zone** (the invitee zoned, or the inviter is here now):
  world holds the record and refuses an answer it does not match, so a forged accept is refused either way. With
  `Guild:InviteAcrossZones` off there is no world path and a missing record is refused in the zone.
- Action 3 with a nonzero `result` (1 not online, 2 in a guild, 3 already considering) is the invitee's zone saying
  it could not show the invitation (the invitee left, joined a guild, or has a same-zone prompt open); world clears
  the record and tells the inviter. After a join the invitee's zone sends action 4 result 5 through world, and the
  inviter reads "NAME has joined the guild."; an expiry reads "Your guild invitation to NAME has expired."; an
  invitee who logs out with an invitation pending gives the inviter "not online".
- World sends action 5 to the zone the answer came from (where the invitee is now).
- The zone's invitation record (`hailstone::ZoneGuildInvite`) also holds the inviter's character id, whether it is a
  new-member invite or a promotion, and an expiry (`kGuildInviteLifetimeMs`, 30 s, as world's). The accept decision
  is the pure `hailstone::RouteGuildAccept` (unit tested): an expired record or one for another guild counts as none;
  a promotion record is taken only by a member still in that guild (a removed member never rejoins through it); a
  record world delivered is answered only by world, never joined in the zone. A demotion clears any pending promotion
  offer, and lapsed records are pruned whenever a new one is recorded.
- A join world sent (action 5) that the invitee's zone cannot complete (rank outside 2-8, the guild deleted or not
  loadable) tells the invitee and sends action 4 result 7 (failed) to the inviter: "NAME accepted your guild
  invitation, but could not be added to the guild."
- The same-zone handler also overwrites `myname` with the inviter's own name and `guildeqid` with the inviter's guild
  before forwarding OP_GuildInvite (invite and promotion), so the prompt cannot name someone else or another guild; a same-zone promotion accept changes the rank with `SetGuildRank` and
  `MemberRankUpdate` (as `Handle_OP_GuildPromote`) instead of re-adding the member.
- The same-zone accept takes the recorded rank whatever `response` says (as designed); only world compares
  `response` with the recorded rank.

## 7. Character-select messages (step 5, slice W5-4n)

Added in phase two step 5, wave 7 (owner answer 2026-12-14). The numbers are registered in
[step5-plan.md](step5-plan.md) section 1 (1.1 bit 4, 1.2 opcode 0x1446, 1.4 magic HSSM) and are fixed.

### Today

At character select a stock RoF2 client shows only its own fixed strings. When world refuses an `OP_EnterWorld`
(W5-4b: the character's online lease is still held by another session, world-ha.md 5.10) it sends `OP_ZoneUnavail`:
the player stays at character select and sees the client's generic "zone unavailable" popup. The real reason is in
world's log only.

### Native

A Hailstone client that advertises **capability bit 4**, `HAILSTONE_CAP_SELECT_MESSAGE` (`1u << 4`,
`common/hailstone_protocol.h`), and is offered it back (every Hailstone Server world offers it: it is in
`HAILSTONE_SERVER_CAPS`, and so in `release.json`'s `caps`/`server_caps` and hs-control's `release.caps` mask) gets
**`OP_HailstoneSelectMessage` (0x1446)**, world to client, on the world stream, just before the `OP_ZoneUnavail` of
the refusal. A client without the bit (stock RoF2, a Hailstone build before W5-4nc) is never sent 0x1446 and keeps
only `OP_ZoneUnavail`, as today.

Wire, little-endian, 12 bytes of header and then the text:

| Offset | Field | Value |
|---|---|---|
| 0 | `u32 magic` | `0x4D535348` ("HSSM" on the wire) |
| 4 | `u16 format` | 1 |
| 6 | `u16 reason` | `HAILSTONE_SELECT_REASON_*`: 0 other (show the text), 1 still logged in elsewhere (W5-4b's lease refusal). New reasons are appended; a client shows the text for a reason it does not know |
| 8 | `u16 flags` | bit 0 `HAILSTONE_SELECT_MESSAGE_REPLACES_NEXT`: an `OP_ZoneUnavail` follows on the same stream for the same refusal; show this message **in place of** its generic popup. Other bits 0 (a reader ignores bits it does not know) |
| 10 | `u16 text_length` | bytes of text that follow, at most `HAILSTONE_SELECT_MESSAGE_MAX_TEXT` (480) |
| 12 | `text` | UTF-8, not NUL-terminated, never cut inside a character |

The text for reason 1 is "This character is still logged in elsewhere. Try again in a few seconds."
(`hs::warm::kRefusalText`). Reading rules for the client: drop a packet shorter than 12 bytes, with another magic,
with format 0, or whose `text_length` runs past the packet; a later format keeps this header and appends after the
text, so read the 12 bytes and the text and ignore the rest. An empty text means "use your own wording for this
reason" (the server never sends one today). The message is shown as a popup at character select; the player stays
there and may try again.

Built in `common/hailstone/select_message.{h,cpp}` (`hs::select_message::Encode`, `Decode`, `Sends`), world's
`Client::SendHailstoneSelectMessage` (`world/client.cpp`), called by the lease refusal in `Client::ProcessLeaseWait`.
Other character-select refusals can use the same packet later with a new reason code.

Bit 4 is a **character-select-only bit** (`HAILSTONE_CAPS_SELECT_ONLY`): world negotiates it like any bit
(`common/hailstone/caps.h`: `Offered`, `Negotiated`, shared by `Client::GetHailstoneCaps` and
`SendHailstoneHandshake`), but leaves it out of the caps it keeps for hs-control's `caps.held` (`hs::caps::Held`), and
the deploy plan ignores it, so a hot patch back to a release without bit 4 is never refused for it
(hot-patch-ops.md 4.1 rule 6). `OP_HailstoneSelectMessage` is appended at the end of `emu_oplist.h`
(`[append-only]`, hot-patch-ops.md 4.2.2) so no existing `EmuOpcode` number moves.

### Client change (slice W5-4nc, approved 2026-12-14, branch `zone-resume`)

- Advertise bit 4 in the hello (`src/net/handshake_packets.h`: `kCapSelectMessage = 1u << 4`, added to
  `kClientCaps`).
- Read 0x1446 on the world stream through a constant (`kOpHailstoneSelectMessage` in
  `src/net/select_message_packets.h`), as the client does for 0x1443 and 0x1445, not through `opcodes_rof2.inc`, and
  decode it as above (unit cases: the server's encode of reason 1, an empty text, a short packet, a wrong magic, a
  `text_length` past the end, a longer format 2 packet).
- Only with bit 4 negotiated (the server's hello granted it): show the text at character select. With
  `REPLACES_NEXT` set, the text is kept and the next `OP_ZoneUnavail` on that stream shows it instead of the generic
  popup. There is no timer: the kept text is used once, and a new entry, a new world login or a zone entry clears it.
  Without the flag, the message is shown on its own.
- A flagged message that arrives when the client is already back at character select is shown at once and kept for
  the next `OP_ZoneUnavail` there, so the generic line does not cover it (`select_message_serial()` puts a new
  message on screen over an older line). Today's world only sends it while the client is entering the world; the
  unit test covers the other order (client `docs/protocol/rof2-packets.md`).
- Stock check on the stock host: the stock server never grants bit 4, sends no 0x1446, and nothing changes.

## Server Management (0x143a/0x143b), later

Not designed here. management.md section "The in-game Server Management window, later" owns it: the zone answers 0x143a natively and forwards the request through **world** to hs-control as
`ServerOP_HsControlRequest` (0x47B0); hs-control authorizes by the linked admin account and role, edits
`hs_client_policy` through the same policy endpoints as the GUI, publishes (an apply, so domains 6 and 24 follow),
writes the audit log, and the reply comes back through world to the zone as 0x143b. The session message sets bit 1
for accounts allowed to use it.

What step 4 does with 0x143a is the owner's choice (see the last section). The problem it must solve: once C1 is
live, bit-1 clients ignore the `hailstone.cfg` that the script's in-game editor writes.

- **Proposed:** slice 8c maps 0x143a and drops it, and session bit 1 is never set, so the client hides the window.
  The GUI Policy page (management.md slices M6b and M8) is the editor; 8c ships after M6b (step4-plan.md orders
  it so), with `policy:import` and SQL as the editors until the GUI page (M8) is up.
- Alternative: leave 0x143a to the script until step 6, and accept that its edits reach only clients without bit 1
  (until an admin runs `policy:import`).

**Status: built (slice N8c, server half, branch `phase2/s4-n8c`), with the owner's answer 6: keep the window.** The
client is unchanged on this path (stock EQEmu servers keep `hailstone.lua`'s answer). On Hailstorm:

- The zone maps 0x143a (`OP_HailstoneManagementRequest`) and 0x143b (`OP_HailstoneManagement`), so the script no
  longer sees them. `zone/hailstone_management.{h,cpp}` counts requests (twelve in 10 s, as the script's limiter),
  decodes them with the script's rules (`common/hailstone/server_management.{h,cpp}`: a wrong magic, version, id 0
  or an unknown action is dropped; a malformed open or save is answered Invalid), answers Denied below status 1 and
  Unavailable without world, and sends the rest to world as **`ServerOP_HailstoneManagement` 0x47A8**
  (`ServerHailstoneManagement_Struct` + JSON). World forwards it to hs-control as a request the other way on the
  hs-control link, op **`ingame.policy`** (`ServerOP_HsControlRequest` world→hs-control, answered with
  `ServerOP_HsControlReply`; world keeps the routing, answers Unavailable itself when hs-control is not connected,
  when the link drops, or when hs-control does not know the op), and passes the answer to the zone the character is
  in then.
- hs-control (`hs-control/ingame.{h,cpp}`, pure parts `ingame_rules.{h,cpp}`) answers on a worker: the GM status the
  zone holds must be at least 1 and at least the table's `[management] min_status` (default 200; an unreadable value
  admits no one), and the game account must be linked to an enabled admin account
  (`hs_admin_accounts.game_account_id`, set with the new **`hs-control admin:link NAME GAME_ACCOUNT|#ID|--none`**,
  audited `admin.link`). Open needs `content.read` and answers `RenderAll` of `hs_client_policy` (server keys
  included) with a revision (FNV-1a 32 of that text, never 0). Save needs `changes.edit` and `changes.submit`: a
  revision that differs is Conflict; the edits are read as the script read them (lower-cased names, known keys only,
  no key twice, values trimmed, `[commands] blocked_message` stored in quotes) and judged one by one and as the
  whole policy after them (`hs::policy::Judge`, 16 KiB); then a change set of `hs_client_policy` rows ("In game:
  <keys>") is made and published with hs-control's own `Create`/`PutRow`/`Publish`: an owner or admin publishes
  (Ok with the new policy, delivery kicked, so domains 6 and 24 follow), a content developer's is submitted for
  review (owner's answer 33). Every step writes the change set audit rows with source `ingame`, and each save and
  each denied request one `ingame.policy.<open|save>` row (the admin, the game account and character, the result).
  A save that fails after its change set was made abandons that set. Each row is drafted on the row the revision
  was checked against (review fix): an existing key with that row's hash as `base_hash`, a new key as an insert, and
  a key whose row moved since the check is Conflict; so a publish that lands between the check and the draft is a
  conflict (at the put or at publish), never drafted over. The change set actor's `approve` is the linked role's
  `changes.approve`, as the GUI's actor. The zone refuses a section, name or value that is not well-formed UTF-8
  (Invalid, "Invalid or duplicate setting: [section]", as the script) before the request becomes JSON, and
  `PrepareEdits` checks it again.
- World answers a request hs-control does not answer in 30 s with Unavailable (the window has given up by then; the
  answer is for the log). An hs-control built before N8c drops `ingame.policy` without a word: after one such
  timeout on a connection that never answered one, world logs it once and answers Unavailable at once ("hs-control
  does not answer it (is it older than world?)") until hs-control answers or reconnects. Deploy hs-control with
  world.
- Deviation: a content developer's save is answered **Conflict** with "Submitted for review as change set #N ...
  Reload to see the live policy." The wire has no "submitted" status; Ok would make the window say "Policy saved",
  and Conflict makes it reload (showing the live policy, unchanged until approved) so the draft is not sent twice.
- Deviation: an edit is limited to the keys the policy knows (as the script's schema); `[client] deny` is refused
  (use `min_build`), `[client] min_build` can be edited. An unlinked GM sees the window (bit 1 follows only the
  status) and is told "no admin account is linked to this game account".
- Live: `utils/hailstone_native/smoke/management.sh` links accounts and checks what each hand-made save left in
  `hs_change_sets` and `hs_audit_log` (no playprobe verb drives the window yet).

## What `hailstone.lua` still does after this

File lists and pieces (0x1434/0x1435), group vitals (0x143c/0x143d), and (if the owner keeps it) the 0x143a editor.
Every other opcode it handles is mapped by the server, so its handlers stop being called without editing it.

## Slices

Each slice builds, passes the unit tests (`tests/`, run by the existing test binary) and its live test on its own,
and leaves the server working with today's client. New pure files under `common/hailstone/` are added to
`common/CMakeLists.txt`; new test headers to `tests_headers` in `tests/CMakeLists.txt`. Nothing in `zone/` or
`world/` is added to `tests_sources`: the tested logic is in `common`.

Slice ids are prefixed `N` in [step4-plan.md](step4-plan.md), which merges them with the other three designs'
slices into waves. "Needs" below lists only dependencies; the slice 0 verbs are needed for the live tests, not to
build.

| # | Slice | Needs | Client |
|---|---|---|---|
| N0 | Probe verbs for **all four step 4 designs** (table below, plus content-registry.md's, management.md's and, if approved, quest-data.md's money verb) on one client tools branch, after the owner's approval. Tools only, no game code (**built**, client branch `content-feed`) | - | tools |
| N1 | Shared foundation: the domain table in `common/content_feed.h` (and 6, 7 in `hailstone_protocol.h`), `ServerOnly()`, `BuildBody`/`BodySize` skip, the `Restore`/`MarkResend` rule for server-only rows, `common/content_domains` (`DomainHandler`, quest-data.md 5.2) called from `ReadSource` and validation, zone `OnDomainChanged` hooks (and `kEveryDomain` covering every known domain), the domain table in databases.md (**built**) | - | - |
| N2 | Group: `InviteBook`, `DeliverGroupInvite`, rate limit, OP_GroupCancelInvite, GroupFollow check (**built**) | - | - |
| N3 | Guild: same-zone accept fix and rank bound; then `GuildInviteTable`, world relay 0x47A7, 0x1430 hello answered 0 (**built**) | - | - |
| N4 | Native 0x1432 settings; rule `World:HailstoneGroupVitals` (**built**) | - | - |
| N5 | Quest NPCs: `quest_scripts.handlers` (`EnsureTable`), stale-on-NULL, 0x1436/0x1437 (**built**) | N4 | - |
| N6 | Zone links: `Filter`, zone builder, rebuild hooks, 0x1438/0x1439 (**built**) | N4 | - |
| N7a | Kits: kit tables (migration 14), domain handlers 7 and 23, zone hook loads kits (**built**) | N1 | - |
| N7c | C2: categories from domain 7, live (**built**, client branch `content-feed`) | N7a | C2 |
| N8a | Policy table (migration 15), validator and fixtures, domain handler 6, `policy:import/export` (old clients ignore domain 6) (**built**) | N1 | - |
| N8b | Server keys: domain handler 24, `ServerPolicy`, `IsHailstoneBuildAdmitted`, `LogoutAllowed` (**built**) | N8a | - |
| N8c | Bit 1, 0x1442, 0x143a per the owner's choice, C1 (server half **built**, branch `phase2/s4-n8c`; 0x143a answered natively; client half **built**, client branch `content-feed`) | N4, N8a; M6b if 0x143a is dropped | C1 |
| N9 | Docs: content-feed.md domains, this file's status, hailstone-client `server/README.md` note (**built**; the README's "Hailstone Servers" section was written with the client halves on branch `content-feed`) | all | docs |

N2 to N6 can be built in parallel but are **deployed together** (see Risks, "Rollout order").

**Status.** N1 is built (branch `phase2/s4-n1`): the table and `ServerOnly`/`KnownDomain`/`kEveryDomain`/`kFedDomains`
in `common/content_feed.h`, 6 and 7 in `hailstone_protocol.h`, `common/content_domains.{h,cpp}`, the zone's
`hs::content::zone::OnDomainChanged` (`zone/zone_content_feed.h`), tests in `tests/content_feed_test.h`. Details
that the design left open, as built:

- Hooks are function pointers that default to null. `RegisterDomainHandler` refuses a domain not in the table and a
  `read` for 1-5 (the feed reads those itself); a second registration for a domain replaces the first.
- `ReadSource` appends each handler's `read` after the built-in five; a row of another domain is an error.
  `CheckApply` (Plan, then every `validate`) is the apply's check; `Feed::Apply` calls it, and the errors (50 lines and
  3,000 bytes at most in the GM's answer, every one in the world log) refuse the apply, which then takes the usual
  failure path. `write` runs inside `WriteJournal`'s transaction,
  only when the journal is written (a forced bump is R3a's `Plan(force_bump)`). `status` adds to `#content status`.
  `RestoreRow` dispatches `restore` for R6.
- The shared `Validate` holds every fed key (domains 1-15) to the wire's grammar, ASCII digits and `:`; a
  server-only key (16-31) may be any text of 1 to 64 bytes.
- Server-only rows: left out of `BuildBody`, `BodySize` and the whole-content size check; `Feed::DeltaBase` ignores
  their versions, so clients either side of a version that changed only server-only rows share one delta.
  `ResendKeys` is the pure rule for what `Feed::Apply` marks; `MarkResend` also skips server-only keys itself.
- Zone hooks run in `ZoneContentFeed::Reload` after the built-in reloads, before the feed notices.
- `DomainName(22)` is `quest` (singular, as `string` and `spell` are), not `quests`.

**Status.** N7a is built (branch `phase2/s4-n7a`): custom migration 14 (`CUSTOM_BINARY_DATABASE_VERSION` 14, content
database), `common/hailstone/fellowship_kits.{h,cpp}` (pure: row format, checks, catalog filter, seed, journal match),
`common/fellowship_kit_domains.{h,cpp}` (handlers 7 and 23, registered in `world/main.cpp` before the boot apply;
`LoadZoneKits`), `zone/fellowship.cpp` playing the loaded list (`Fellowships::Kits()`, `LoadKits` from zone
`main.cpp` after the spells), tests in `tests/fellowship_kits_test.h` and `tests/content_feed_test.h`
(`KitDomainsTest`), live files `utils/hailstone_native/smoke/kits*.{quest,sql}`. As built:

- The migration's SQL is `hailstone::fellowship::kSeedSql`; the manifest entry points at it, so the tests and the
  zone read the same text without including the manifest header (it defines a global). Seed `sort` is 10 to 540 in
  the old array's order; names are `''`-quoted.
- The zone hook needs the version it was told: `ZoneContentFeed::Version()` was added to `zone/zone_content_feed.h`
  (an accessor), and `hs::content::zone::OnVersion` (a hook run after every version notice, the first one too,
  after the domain hooks), so a zone whose list does not match the journal reads again.
- The zone's checks: kit rows must match the journal (`MatchJournal`: hash equal, live, version at or below the
  told one; a journaled row gone from the table is a mismatch), and `ValidateKits` with the categories the journal
  holds live for domain 7. The rules are pure and unit-tested (`ResolveZoneKits`; `LoadZoneKits` only reads).
  After an apply the read is all or nothing (keep the old list). At boot there is no old list: rows edited since
  the last apply are left out (as world's `Restore` withholds them), and when the journal holds no kit rows at all
  (never applied, or unreadable) the zone plays the seed, which equals the old built-in array. A journal of
  tombstones only is applied content: an empty list.
- A list that is not clean (seed, partial, or an older list kept after a refused read) is read again at the next
  version notice of any kind, not only one naming domain 23: a zone that read before world's boot apply committed
  gets the missing rows with world's first notice. A seed or partial list reads in boot mode again (matching rows
  taken); a list that was clean once only takes a clean read.
- Campfire buffs are permanent, so the zone strips every kit spell it has ever known (the seed's and every list it
  loaded, a set that only grows), not only the current list's: a kit deleted or moved to another spell still has
  its old buff faded on leaving the fellowship and at zone-in away from the camp. A spell of a non-seed kit that was
  retired before the zone process started is not known to it (the journal holds hashes, not old payloads); retire
  kits with `enabled = 0` rather than deleting them or changing their spell.
- Domain 23 keys are canonical decimal (`07` is refused). The material item is not checked against `items` (items
  are journaled from R3b/R3c). Handlers have `read`, `validate` and (23) `status`; no `write` (no table of their
  own) and no `restore` yet (lands with R6).
- Live: `kits_check.sql` first (every seeded kit's spell and type-0 `db_str` must exist, or every apply is refused).

Decision: settings (4) before quest NPCs and zone links, because the client asks for those only after a settings
answer, so the native ones can be tested with the script removed.

Every live test needs slice 0. Without it, slices 2 to 8b can still be checked with their unit tests and by hand
with today's client, but not by script.

### Unit tests (server)

- `tests/content_feed_test.h` (extend): domains 23 and 24 are absent from full and delta bodies but move the
  version; `Restore` serves an unchanged domain-24 row and withholds a changed one; domain 6, 7, 23, 24 validators
  accept the seeds and reject each bad case listed above.
- `tests/client_policy_test.h`: every fixture in `tests/fixtures/policy/` gives its `.expect`; `ParseCfg` of
  `hailstone.cfg.example` round-trips through `RenderAll`; `RenderForClient` is byte-stable, drops `min_build`,
  orders sections as the example; `RenderServer` holds `min_build` and `client_fast_camp` only; `deny` is an error;
  an unknown well-formed key warns and is rendered; an unknown section is kept; 16 KiB limit; `ParseBuild` on
  `0.9.0-beta (f6a07d7)`, `0.9.0`, garbage; pre-release below release.
- `tests/zone_links_test.h`: `Filter` on fixed rows with a local `WorldContentService` (expansion range, flag
  enabled, flag disabled, self link, duplicate pair, id 70000, cap); `Encode` equals a recorded byte string from the
  script for the same rows.
- `tests/script_store_test.h` (extend): `Handlers` on `function event_say`, `event_trade = function`, a quest-format
  table with `say =` and `trade =`, a comment mentioning `event_say` (counted, as the script did), none. The stale
  test (a pure `IsStale(checksum, attach_sum, handlers_is_null)`): a row with a current `attach_sum` and NULL
  `handlers` is stale; one with both current is not.
- `tests/quest_npcs_test.h`: `Merge` ORs flags by name, drops 0, caps at 4,000; `Encode` layout.
- `tests/fellowship_kits_test.h`: the seed rows in the migration's SQL text (the manifest header is in `common`)
  decode to 54 kits, 1/34/19 in categories 1/6/7, equal to the old array's ids and spells; `InCategories` with
  masks; `material` empty and 0; a disabled kit is kept by the loader and skipped by the catalog filter; bad rows.
- `tests/group_invite_test.h`: `InviteBook` (four slots, expiry, case-insensitive names, take clears);
  `RateCounter` (10 in a minute pass, the 11th fails, the window slides).
- `tests/guild_invite_test.h`: `GuildInviteTable`: offer, duplicate, expiry by `Sweep`, answer by a different
  inviter name refused, answer with no offer refused, accept with `response` 1 when the offer was 8 refused, accept
  after the invitee zoned (answer from a different zone id) accepted.

### Unit tests (client, with C1/C2)

`tests/content_feed_test.cpp` (extend): domains 6 and 7 applied, deleted and re-applied after a whole transfer;
`update_server_rules` uses the fed text with bit 1, the file without bit 1, and the file with bit 1 when the store
has no domain-6 row (sync failed, no cache); a tombstone gives no policy; a live policy row bumps
`server_rules_serial`; a domain-7 change bumps `kit_categories_serial`. The server's `tests/fixtures/policy/`
renderings parse with `parse_server_cfg` to the expected values. New `tests/session_packets_test.cpp`: 0x1442
decode, short packet, trailing bytes; with bit 1 the account status still holds 61 s after the last 0x1442 (test
clock), without bit 1 it expires as today. Fellowship categories from fed rows, and from the file without them.

### Live tests

On the Hailstone Server test server with the step 4 build; quest scripts played by playprobe `--quest`
(`tools/quest_probe.h`), with a GM of status 255 unless noted. New files in `utils/hailstone_native/smoke/`.

**Slice 0, probe verbs** (client repo `tools/quest_probe.h` / `quest_probe_features.inc`; owner approval needed;
existing verbs such as `say`, `expect-chat`, `camp`, `melee`, `fs-kits` are reused):

| Verb | Checks | Used by slice |
|---|---|---|
| `group-invite NAME`, `group-wait-invite`, `group-answer yes|no`, `expect-group-member NAME`, `expect-no-group-member NAME`, `group-leave`, `expect-no-chat TEXT` | the group window's calls (`group-wait-invite` waits up to 90 s for an invite and leaves it open; `expect-no-chat` checks, and clears, the same chat lines as `expect-chat`) | 2 |
| `group-forge-decline NAME REASON`, `group-forge-follow NAME`, `group-forge-invite NAME` | send a raw 0x2a50 / OP_GroupFollow2 with no invite; a raw OP_GroupInvite for NAME even while an invite is open (the client's /invite would accept it) | 2 |
| `guild-invite NAME`, `guild-wait-invite`, `guild-answer yes|no`, `expect-guild ID|none`, `expect-guild-rank N` | the guild window's calls | 3 |
| `guild-forge-accept GUILDID INVITER RESPONSE` | a raw OP_GuildInviteAccept naming this character | 3 |
| `expect-account-status N` | from 0x1442 or 0x1433 | 4, 8c |
| `quest-npcs`, `expect-quest-npc NAME FLAGS`, `expect-no-quest-npc NAME` | asks 0x1436; the client's merged list | 5 |
| `zone-links`, `expect-zone-link FROM TO`, `expect-no-zone-link FROM TO` | asks 0x1438 now; waits up to 60 s for the pair (a push counts) | 6 |
| `fs-kit-categories`, `expect-kit-category ID LABEL`, `fs-kits-in ID N` | the Fellowship window's categories; N kits listed for category ID | 7a (by mask), 7c (labels) |
| `expect-policy LINE` / `expect-no-policy LINE`, `expect-rule NAME VALUE` | the fed policy text; the rule the client plays by | 8a, 8c |
| `logout-now` | sends OP_Logout without OP_Camp, then drops | 8b |
| `expect-spawn NAME`, `expect-no-spawn NAME` | NAME is (not) in the spawn list, within 10 s | 8b |
| playprobe `--build TEXT` | sends TEXT as the hello's build | 8b |

Scripts:

- Slice 2: `group_decline.sh` plays `group_decline_{a,b,c}.quest` on three accounts at once: B forges a decline
  naming A and a follow naming C without invites, A sees nothing and B is not grouped; A invites B, B holds it open,
  invites C (`group-forge-invite`) and C accepts; B, now grouped, declines A's invite: A sees "rejects your offer"
  and B stays in its group; B's forged reason 2 decline naming A after that is dropped (A sees nothing); A invites
  the grouped B and gets the server's own "already in another group"; A sends 11 invites in a minute, the 11th gets
  "too quickly". Run with a mercenary in A's group too.
- Slice 3: `guild_accept_forge.quest` (no GM): `guild-forge-accept <a guild> <a member in zone> 8` with no invite:
  `expect-guild none`; then a real invite at rank 8 and `guild-forge-accept <guild> <inviter> 1`:
  `expect-guild-rank 8` (or none if refused), never 1. `guild_invite_a.quest` / `guild_invite_b.quest`, two zones:
  A invites B, B accepts, `expect-guild` on B, A sees the join; again with a decline; again with B offline ("not
  online"); again with B zoning between invite and accept.
- Slice 4: `settings.quest` with the script removed: `expect-account-status 255`, and quest NPCs and zone links are
  requested afterwards (checked in 5 and 6).
- Slice 5 (built as `quest_npcs.sh`, which picks the two NPCs and writes the rows): `quest_npcs.quest` with probe rows written into `quest_scripts` (as `utils/quests/smoke/probe.py` does):
  a header-attached `say` quest and a `trade` quest on two NPCs of the zone; `expect-quest-npc` 2 and 1; edit one,
  `say #rq`, the pushed list follows. Before it, `UPDATE quest_scripts SET handlers = NULL` and a zone restart: the
  list is still complete.
- Slice 6: `zone_links.quest` with `zone_links_edit.sql` (one `zone_points` row to a test target, needing a content
  flag that is off): `zone-links`, `expect-no-zone-link`; `say #reload zone_points`; still absent; enable the flag
  (there is no `#contentflags` command: `zone_links.sh` sets it in the database when the quest reaches that point)
  and `say #reload content_flags`: `expect-zone-link` arrives as a push, after the staggered reload, without
  asking again. Disable it: the link goes. `zone_links_restore.sql` and the restore quest follow.
- Slice 7a: `kits.quest`: `fs-kits-in 6 34`, `fs-kits-in 7 19` (by mask); after `kits_edit.sql` (one kit
  `enabled = 0`) and `#content apply`, `fs-kits-in 6 33`, and a camp built earlier with that kit keeps its buff.
  7c: `fs-kit-categories` shows 1, 6, 7 with their labels; a category relabelled and applied shows live, window
  open.
- Slice 8a: `policy_edit.sql`, `policy.quest`: `[map] vanilla = on`, `[qol] npc_level = off` not applied are not
  seen; after `say #content apply` they are in the fed text (`expect-policy`). A bad row (`[qol] npc_level = maybe`)
  makes `#content apply` fail (`expect-chat not applied`) and the policy stays; an unknown key (`[qol] npc_lvl`)
  applies with a warning in chat. `policy_restore.sql` and `policy_restore.quest` follow it back.
- Slice 8b: `min_build.sql` sets `[client] min_build = 99.0.0`; after apply, `playprobe` without `--quest` gets the
  one character "Update Hailstone to play here"; a player already in zones twice and stays in. Restore and log in
  again. `camp_forge_a.quest` / `camp_forge_b.quest` (A not a GM, `client_fast_camp = on`): A `melee`s an NPC,
  `logout-now`; B `expect-spawn A` for 10 s. A out of combat: `camp`, `logout-now` at once; B `expect-no-spawn A`.
  A `camp` and waits 30 s: logs out normally.
- Slice 8c: `policy.quest` again with C1: `expect-rule map.vanilla on` without zoning after the apply;
  `expect-account-status 255` still true after 90 s idle; with `World:ContentFeed` off and the file in
  `client_files`, the file's rules apply.
- The existing `utils/content_feed/smoke/*.quest`, `utils/quests/smoke/*.quest` and `utils/addons/smoke/*.quest`
  still pass after each slice.

Stock compatibility: the client with C1 and C2 runs the client repo's live smoke against the stock test server
(hts-server, 192.0.2.11): settings via 0x1432, `hailstone.cfg` from the files, categories from the file,
guild invites via 0x1430, fast camp as before, all as before.

## Risks

- **Zones read tables after world validated them.** For kits and the server policy a zone re-reads
  `hs_fellowship_kits` / `hs_client_policy` itself. An edit made between world's apply and the zone's read is
  caught by the journal hash check ("Zones" in "Shared pieces"): the zone keeps what it had and logs it until the
  next apply.
- **Behaviour change in group and guild handling.** Dropping `RemoveFromGroup`, requiring a recorded invite for
  GroupFollow and for guild accepts, and the rank bound fix exploits but may break a path that relied on them
  (mercenaries, bots, raid invites, quests sending raw invites). The two-client tests cover groups with a
  mercenary.
- **Logout change.** A client that loses its link the instant after a legitimate fast camp goes linkdead for
  `Zone:ClientLinkdeadMS` instead of vanishing. Only in combat or without OP_Camp; logged.
- **Opcode 0x1442.** Chosen from the free run after 0x1441; check it against the client's RoF2 dispatch table
  before shipping.
- **Rollout order.** Mapping 0x1430, 0x1432, 0x1436, 0x1438 and 0x2a50 takes them from the script at once. Deploy
  slices 2 to 6 together with the script still loaded for files and vitals.
- **Shared numbers.** Agreed in step4-plan.md (quests are 22, not 16; capability bit 1 is the policy, bit 2 the
  registry's AA reset). Migration numbers still depend on landing order and are assigned at merge.
- **Policy needs the feed.** With `World:ContentFeed` off, bit-1 clients do not exist and older clients use the
  files' `hailstone.cfg`. World logs a warning at boot when `hs_client_policy` has rows and the feed is off.
- **Zone thread queries.** The quest NPC and zone link builders run one query each on the zone thread, once per
  change. They move to the database pool with the threading work.
- **`content_flags` lives in the player role** (`WorldContentService::ReloadContentFlags` reads it through the main
  connection, `world_content_service.cpp:189`; `db_roles.cpp` does not list it). The plan treats it as content.

## Review notes

Changes after review: guild accept tied to the recorded invite and rank (section 6); numbers shared with the
parallel designs, no domain-scoped apply and no new `#content apply` arguments; zone links rebuilt by each zone
from its own state, no domain 25; `IsHailstoneBuildAdmitted` instead of changing `IsHailstoneAdmitted`; logout
enforced; C1 keeps the 0x1442 status and falls back to the file; `handlers IS NULL` is stale; slice 0 and pure
units for tests; 0x143a an owner's choice with world-relayed forwarding; separate migrations; server keys journaled
as domain 24; policy and kit tables in `content:export`; shared policy fixtures and unknown keys warn; quest-data's
hook; corrected section order and kit use sites; group invite rate limit and the `DeliverGroupInvite` helper; C2
categories serial and no `sort`; slice 8 split.

One point of the review was partly wrong: management.md does design policy editing in step 4 (`GET policy`,
management.md:277; policy rows as change set rows with a Policy page, :32 and :825, its slice 6b). What it does not
have is the in-game window, which stays in step 6.

## Needs the project owner's choice

1. Approve the client changes C1 (bit 1, domain 6, OP_HailstoneSession, policy from the feed with file fallback,
   non-expiring status) and C2 (categories from domain 7), and the slice 0 probe verbs, on a client branch.
2. 0x143a in step 4: drop it with C1 and rely on the GUI Policy page and `policy:import` (proposed), or leave the
   script's editor running until step 6.
3. Confirm the shared numbers table in step4-plan.md (quests 22; policy bit 1, registry AA reset bit 2;
   0x47A6/0x47A7; migrations only for the seeded kit and policy tables).
4. Category ids: keep RoF2's 1/6/7 (proposed), or renumber to live's 1/2 and add a Buffs id.
5. `min_build` at next login only (proposed), or also disconnect players below it.
6. The group and guild fixes (no `RemoveFromGroup` on a decline; GroupFollow and guild accepts need a recorded
   invite; invites cannot offer rank 1 or above the inviter's rank): confirm they go in step 4.
7. Early logout becomes linkdead unless the camp finished, GM, or fast camp out of combat (proposed).
8. Quest NPC and zone link switches as rules (proposed) or as policy keys.
9. Group vitals: a rule matching the script until interest levels (proposed), or port the 60-line handler now.
10. Whether `content_flags` moves to the content role now.
