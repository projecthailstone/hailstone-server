# The content feed

Game data that a server admin edits reaches players from the server, while they play. Nobody logs out or patches. The data lives in the content database; the client keeps a cache per server and pulls only what changed.

This document is the contract between the server (`common/content_feed.*`, world, zone) and the Hailstone client (`src/net/content_feed*`). Both sides are built from it.

**Status (end of phase two step 4, wave 10):** built, server and client. Domains 1-5 since the first content feed;
6 and 7 (hailstone-native.md N7a, N8a, client C1 and C2), the server-only domains 16-24 (content-registry.md,
quest-data.md, hailstone-native.md) and the AA table reset, kind 5 (content-registry.md R5b), in step 4. The server
is branch `phase2/step4-content-db`; the client half is on hailstone-client branch `content-feed`, for the owner's
review and not merged. The client keeps its own copy of the wire rules in `docs/protocol/content-feed.md`.

## What it carries

| Domain | Number | Source | Row key | Payload |
|---|---|---|---|---|
| Strings | 1 | `db_str` | `<type>:<id>` | the text |
| Spells | 2 | `spells_new` | `<id>` | the spell's `spells_us.txt` line, without the line end |
| Base data | 3 | `base_data` | `<level>:<class>` | the row's `BaseData.txt` line, without the line end |
| Skill caps | 4 | `skill_caps` | `<class>:<skill>` | `u16 count`, then `count` × `u16 cap`, for levels 0 to `count - 1` (`count` is 1 to 101) |
| Zones | 5 | `zone` (version 0 rows) | `<zone id>` | `short_name^long_name^expansion` |
| Client policy | 6 | `hs_client_policy` (custom migration 15) | `1` (one row) | the policy in `hailstone.cfg`'s form, without the server keys (below) |
| Kit categories | 7 | `hs_fellowship_kit_categories` (custom migration 14) | `<id>`, 1 to 31 | the Fellowship window's label |

Keys are ASCII digits and `:`, at most 64 bytes; the server refuses an apply with a fed key that is not. Text is the bytes the database connection gives (UTF-8). Numbers on the wire are little-endian.

The client policy (hailstone-native.md section 1) is every row of `hs_client_policy` rendered by
`hs::policy::RenderForClient` (`common/hailstone/client_policy.h`): known sections in `hailstone.cfg.example`'s
order, then unknown ones by name; keys by name; `name = value` lines with `\n` line ends, a blank line between
sections, no comments. The server keys (`[client] min_build`) are left out; they are domain 24. A policy with no
client keys gives no row, so the row is deleted (a tombstone) when the table is emptied. The whole rendered text is at
most 16,384 bytes.

A kit category is the campsite category whose id is the kit request's mask bit (hailstone-native.md section 5); its
label is 1 to 64 bytes with no NUL and no line end.

A spell or base data line is built from the row's column values in column order, joined by `^`, with a NULL column as an empty field. `client_files/export` builds its lines the same way, so a fed line and an exported line are the same bytes.

For skill caps, a level the table has no row for has cap 0. Rows for a level above 100 are left out, as the client leaves them out of `SkillCaps.txt`; a class and skill with no row at level 100 or below is not fed. A duplicate `(class_id, skill_id, level)` cell is invalid because it would make the cap ambiguous, so the feed rejects it. A domain number a reader does not know is skipped, so domains can be added later.

A client applies domains in ascending number order, so strings are in place before the spells that refer to them.

Numbers 8 to 15 are free for later fed domains.

### The server's own domains

Domains 16 to 31 are the server's own (`hs::content::ServerOnly`, `common/content_feed.h`): the journal versions them
like the rest, so a change to one moves the content version, but they are never in a transfer body, never counted in
its size and never marked `resend`; a version that changed only those gives clients an empty delta (`Feed::DeltaBase`
ignores their versions, so clients on either side of such a version share one delta). The full list is in
[databases.md](databases.md); [step4-plan.md](step4-plan.md) section 1 is the list of record.

| Domain | Number | Source | Row key | Journal hash | Owner |
|---|---|---|---|---|---|
| Items | 16 | `items` | `<id>` | hashed in SQL | content-registry.md |
| Spell server data | 17 | `damageshieldtypes` | `<spellid>` | hashed in SQL | content-registry.md |
| AA abilities | 18 | `aa_ability` | `<id>` | hashed in SQL | content-registry.md |
| AA ranks | 19 | `aa_ranks` | `<id>` | hashed in SQL | content-registry.md |
| AA rank effects | 20 | `aa_rank_effects` | `<rank_id>` (all of a rank's rows) | hashed in SQL | content-registry.md |
| AA rank prerequisites | 21 | `aa_rank_prereqs` | `<rank_id>` (all of a rank's rows) | hashed in SQL | content-registry.md |
| Quest data | 22 | `hs_quest` and its five child tables | the quest's name | FNV-1a of its canonical JSON | quest-data.md |
| Kits | 23 | `hs_fellowship_kits` | `<kit_id>`, canonical decimal | FNV-1a of the payload (seven fields) | hailstone-native.md |
| Server policy | 24 | `hs_client_policy`, server keys | `1` (one row) | FNV-1a of the payload (`client.min_build = ...`, `camping.client_fast_camp = ...` lines) | hailstone-native.md |

"Hashed in SQL" rows (`Row.hashed`, content-registry.md 5.2) carry no payload: the database gives the first 64 bits
of an MD5 over the row's columns (for 20 and 21, over the MD5s of a rank's rows in order), and the registry builds the
server's records from the tables. A server-only key may be any text of 1 to 64 bytes.

Quest data (domain 22, [quest-data.md](quest-data.md) section 5) is one hashed row per quest; an invalid quest refuses
the whole apply like any invalid row, and `#content status` also reports quest data drift (`hs_quest_published` rows
missing, tombstoned, of another JSON hash, or of no quest), which the next apply repairs with a new version; an apply
also finds and repairs bodies, flags and hooks edited by hand. A repair has no journal row: an adopt (or a catch-up)
gets bit 22 in its mask from the table itself (the `moved` hook, quest-data.md 11.4).

## Versions

- The **content set id** is a random 64-bit number stored in the content database (`hs_content_meta.set_id`). It names this database's content. A restored or replaced database gets a new one, and every client cache for the old one is discarded.
- The **content version** is a 32-bit counter (`hs_content_meta.version`), starting at 1. It goes up by one each time a change is applied.
- Every journaled row carries the version at which it last changed (`hs_content_feed.version`). A deleted row stays as a tombstone with the version at which it went.

So "what changed since version N" is every row whose version is greater than N. A delta can be applied to any client whose version is between the delta's `from` and `to`: upserts and deletes are idempotent.

### Applying a change

Edits to the source tables do nothing by themselves. They take effect when a change is **applied**:

1. World reads the source tables and builds every row's payload (for a hashed server-only row, only its hash), and
   each registered domain handler (`common/content_domains.h`) reads its own domain.
2. It validates them (below). If any check fails, nothing is applied and the reason is reported.
3. It compares each row's hash with `hs_content_feed`. Changed and new rows get the next version; missing rows become tombstones. If nothing differs, the version stays.
4. It writes, in one transaction: the journal and the new version, one `hs_content_versions` row, the history of the
   changed keys (`hs_content_history`, below), what a domain handler writes with them (quest data's
   `hs_quest_published`), the registry's segment note (`hs_content_meta.registry_version`, `build_hash`) and, for an
   apply, boot, undo or rollback, the audit row (`hs_audit_log`, management.md; hs-control audits its own publish, an
   adopt writes none). Items, spells and AAs that changed get new registry segments (files written
   before the commit, their manifest after it; content-registry.md section 7).
5. It reloads its own skill caps, zone names and server policy if they changed, and tells every zone the new version,
   which domains changed and which registry segments it plays by (`ServerOP_HailstoneContentVersion`). Each zone
   prepares the segments, swaps at its next tick boundary, reloads its own copy of the other changed domains, sends a
   notice to its feed clients and acknowledges (`ServerOP_HailstoneContentTaken`). World sends the version again to a
   zone that has not taken it every `Content:ZoneAckSeconds` (15).

A fed row's hash is 64-bit FNV-1a over its payload bytes. The journal keeps hashes, not payloads: world builds the fed
payloads again from the source tables at every apply and keeps them in memory.

World does an apply on its apply worker (`hs::content::Applier`, `common/content_apply.h`, content-registry.md slice 3a): one thread with its own connection to the content database reads, hashes and compresses (a second or two with the stock tables: about 88,000 fed rows, 35 MB, 3.8 MB compressed), and world's main loop takes the result (`Feed::Adopt`) while it goes on answering logins. The apply at boot runs the same code inline. One apply runs at a time, under the publish lock `GET_LOCK('hs_content_publish', ...)`: a GM's apply while another apply runs, or while another process publishes, is refused at once.

A change is applied:

- at world boot (so edits made while the server was down are picked up; the boot waits up to 60 s for the publish
  lock, and adopts the journal instead when a publish holds it);
- by the GM command `#content apply [note]` (status 255; world answers the GM in a message); there is no world console
  verb;
- by hs-control (management.md): `content.apply` over the world link, or a change set's publish, which hs-control
  journals itself (`RunApply` kind `publish`, in its own transaction) and world then adopts (kind `adopt`, on
  `content.published`); the zones are told as for any apply;
- by the writers that take the publish lock and leave the apply to the admin: `quest-data:put`, `policy:import` and
  `content:import` (world's CLI).

`#content apply only <domain>:<key>[,...]` applies only the rows named (`<domain>:*` for a whole domain); other
edits stay in the tables, unapplied. `#content check [all|only ...]` validates without writing. `#content status`
shows the set id, the version, the row counts, each domain handler's line (policy, kits, quest data drift) and the
zones that have not taken the version.

`hs_content_versions.kind` records who made each version: 1 apply, 2 boot, 3 undo, 4 rollback, 5 import, 6 hs-control
publish.

If an apply fails, world logs the reason and keeps serving what it served. If the apply at boot fails, world serves the last applied version as far as it can: the tombstones, and every row whose payload still has the journal's hash. A row edited since then is left out of transfers until an apply succeeds; a client that already has it keeps it. If nothing was ever applied, the feed is off. World refuses to start only when the tables hold edits that fail validation and no registry segments of the journal's version exist for this build (content-registry.md 7.4); with history (below) it builds those rows from history instead.

A client that syncs from such a state holds the version without the rows left out. So before world serves it, it marks those rows in the journal (`hs_content_feed.resend`). A marked row gets the next version at the next apply that succeeds, even if it is back at the content the journal knows, and so reaches those clients. If the marks cannot be written, world serves nothing and the feed is off. A server-only row is withheld the same way but never marked.

The first apply creates the set id and version 1. To start a new set by hand, delete the row of `hs_content_meta`: the next apply drops the journal and starts again at version 1 with a new id.

### History, undo and rollback

Every version that is written also writes the history of the keys it changed (`hs_content_history`: domain, key,
version, op, and `COMPRESS()` of the source row as JSON; the first such version also writes the baseline of every
other key). `Content:HistoryDays` (30, 0 keeps everything) bounds it; `hs_content_meta.history_from` is the oldest
version it can rebuild. `#content undo [note]` puts the content back as it was before the last version and
`#content rollback <version> [note]` as it was at that version: both write the rows back from history and apply them
in one transaction, as a new version, so clients simply get a newer delta. Undo and rollback are refused while the tables hold
unapplied edits. `#content history <domain> <key>` lists the versions at which a row changed. Each domain restores
through its handler's `restore` (policy and kits included); a domain without one refuses a rollback.
content-registry.md section 11 has the rules.

After each apply and adopt world also exports the changed rows to `content.export_dir` (`Content:AutoExport`, on), a
git repository of its own, never the quests repository (content-registry.md section 12, `content:export` and
`content:import`).

Validation (the feed's own checks of domains 1-5, `hs::content::Validate`):
- a spell id is between 1 and 45000 (the client's limit), its line has the RoF2 field count (237) and starts with its id. A text column holding `^` changes the field count, so it fails here;
- a base data row has a level from 1 to 100 and a class from 1 to 16, and its line has 10 fields;
- a skill cap row has a class from 1 to 16 and a skill the client knows (0 to 77). Its level is not negative and its cap is from 0 to 65535;
- a zone has an id of 1 or more and a short name, and no name holds `^`;
- no spell line, base data line or zone name holds a line end. A string may hold any text;
- no row is there twice (two version-0 `zone` rows with one zone id, for example);
- no payload is larger than 60,000 bytes, and the whole content fits one transfer (128 MiB before compression);
- `spells_new` is not empty.

Every other domain is judged by its handler or the registry, and any error refuses the whole apply (warnings are
reported and do not):

- client policy (6) and server policy (24): `hs::policy::Validate` (a bad value of a known key is an error, an unknown
  well-formed key a warning, `[client] deny` an error, the client form at most 16 KiB; hailstone-native.md section 1);
- kit categories (7) and kits (23): `hailstone::fellowship` (category ids 1 to 31 and labels as above; a kit's id,
  name and fields, unique ids, and a category the table holds; hailstone-native.md section 5);
- items, spell server data and AAs (16-21), and the spells' server-side rules: content-registry.md section 6;
  `#content check all` also lists unchanged rows that break a strict rule, as warnings;
- quest data (22): the quest compiler (quest-data.md section 6).

## Turning it on

The feed is used only when both sides say they can:

- `HAILSTONE_CAP_CONTENT_FEED` is bit 0 of the capability masks in the handshake (`common/hailstone_protocol.h`). The client sets it in its hello. World sets it in its reply when the rule `World:ContentFeed` is true (the default) and there is an applied version to serve.
- A stock EQEmu world never sends the handshake, so a client there never enters feed mode and reads its files as before. This is the only gate: the settings packet is not one, because the `hailstone.lua` script answers it on stock servers.
- The client decides once per connection, at the first handshake, and keeps that decision through zone changes. A
  later handshake without the bit (a world restarted with the feed off) turns the feed off for the rest of the
  session; what was applied stays, and nothing more is asked for.

Two more capability bits ride on the feed. The client sets all three in its hello; each is on only when world's reply
sets it too:

| Bit | Name | World sets it | What it adds |
|---|---|---|---|
| 0 | `HAILSTONE_CAP_CONTENT_FEED` | `World:ContentFeed` on and an applied version to serve | this document |
| 1 | `HAILSTONE_CAP_POLICY` | exactly with bit 0 (the policy travels in the feed) | the client plays by domain 6 instead of the `hailstone.cfg` among the server's files, and gets its account status and settings pushed as `OP_HailstoneSession` (0x1442) instead of asking with 0x1432 (hailstone-native.md section 4) |
| 2 | `HAILSTONE_CAP_LIVE_TABLES` | always, on every Hailstone Server world (`HAILSTONE_SERVER_CAPS`) | kind 5, reset (below): the AA window's table cleared and sent again |

World's reply (`HailstoneServerHello`) grows from 12 to 28 bytes. Old readers ignore the tail:

| Offset | Field |
|---|---|
| 12 | `u32 content_version` |
| 16 | `u32 reserved` (0) |
| 20 | `u64 content_set_id` |

`content_version` and `content_set_id` are 0 when world does not set bit 0.

The client's hello already has `content_version`: it sends the version its cache holds for this server, or 0. World only logs it.

World passes each client's protocol and capability bits to the zone in `ServerZoneIncomingClient_Struct`, cut to the bits world sent in that connection's handshake and still has, so a zone sends feed packets only to clients that asked for them and were offered them (`Client::HasHailstoneCap`). A request from any other client is ignored, on world and in a zone. A client decides at its first handshake of a world login and keeps that decision while it zones; the server offers the bit again at each zoning login, and a client that decided "no feed" ignores the notices that may follow.

With `World:EnableChecksumVerification` on, world does not check a feed client's `SkillCaps.txt` and `BaseData.txt` checksums: that client plays by the fed tables.

## Packets

Two opcodes, on the world stream and the zone stream alike:

- `OP_HailstoneContentRequest` = `0x1440`, client to server.
- `OP_HailstoneContent` = `0x1441`, server to client.

### Request (36 bytes)

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x51435348` (`HSCQ` on the wire) |
| 4 | `u16 format` | 1 |
| 6 | `u16 flags` | 0 |
| 8 | `u64 have_set` | the set id of the client's cache, 0 if none |
| 16 | `u32 have_version` | the version the client holds; 0 if none or the set differs |
| 20 | `u32 want_version` | 0 on the first request of a transfer; after that, the `to` of the transfer being fetched |
| 24 | `u32 first_piece` | |
| 28 | `u32 piece_count` | 1 to 16 |
| 32 | `u32 reserved` | 0 |

### Content (40-byte header, then bytes)

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x46435348` (`HSCF`) |
| 4 | `u16 format` | 1 |
| 6 | `u16 kind` | 1 piece, 2 notice, 3 restart, 4 current, 5 reset (content-registry.md section 10: only to a client with capability bit 2, `HAILSTONE_CAP_LIVE_TABLES`; the header, then `u32 tables`, bit 0 the AA table) |
| 8 | `u64 set` | the server's content set id |
| 16 | `u32 from` | the version this transfer starts from |
| 20 | `u32 to` | the version it reaches |
| 24 | `u32 piece` | this piece's index |
| 28 | `u32 pieces` | pieces in the transfer |
| 32 | `u32 total_size` | bytes of the compressed transfer |
| 36 | `u32 raw_size` | bytes after inflating |
| 40 | bytes | the piece (kind 1 only); `u32 tables` (kind 5 only) |

A piece holds 32,768 bytes, except the last. `raw_size` is at most 128 MiB; a client refuses more.

Kinds:
- **1, piece.** Part of a transfer.
- **2, notice.** No body. "The content is now `set` at version `to`." A zone sends it when a client finishes zoning in and whenever a change is applied.
- **3, restart.** No body. The transfer asked for is no longer kept, or `have_set` is not the server's set. The client starts again with `want_version` 0 (and `have_version` 0 if the set differs).
- **4, current.** No body. The client is already at `to`.
- **5, reset.** Only to a client with bit 2, on the zone stream: the header (`set` and `to` the server's, the other
  fields 0), then `u32 tables` (bit 0, `HAILSTONE_CONTENT_RESET_AA`: the AA table). The client clears those tables (for
  AAs the table of abilities, not the ones it owns) and takes the packets that follow, which send them again in full.
  A zone sends it after a swap with a change that could leave a row the client holds that a resend cannot replace
  (`AaNeedsTableReset`: an enabled ability removed or disabled, its first rank moved, a rank left its chain, or a
  change that may hide it from someone who saw it: a bit taken from classes, races, deities or drakkin_heritage,
  status raised, category changed, or a rank's expansion changed), and at zone-in when the client was between zones
  during such a swap (content-registry.md section 10, slice R5b). A bit this client does not
  know is ignored.

### A transfer

1. The client learns the server's set and version, from the handshake or from a notice. If its cache has the same set and version, it does nothing.
2. Otherwise it sends a request with `want_version` 0, `first_piece` 0 and a `piece_count` of its choice.
3. The server answers with pieces of the delta from `have_version` (or 0) to its current version. The headers give `to` and `pieces`.
4. The client asks for the remaining pieces, at most 16 per request and at most 32 outstanding, with `want_version` set to that `to`.
5. When it has every piece it joins them, inflates them (zlib), checks `raw_size`, and applies the result.

If the server's version moved during a transfer, later requests still get the transfer named by `want_version` while the server keeps it. It keeps the full transfer to the current version and the eight most recently used others. Otherwise it answers restart. Transfers of another set, or of a state replaced at the same version, are not kept.

A delta's `from` can be lower than the client's `have_version`: it is the last version at or below `have_version` at which a fed row the server still holds changed (the server-only domains do not count). Nothing changed in between, so clients at different versions share one delta.

The server does not trust the client to keep to its limits:

- Each connection is metered, on world and in a zone (before the zone forwards). A request costs the pieces it asks for. A connection can spend 32 pieces at once and earns 64 back each second. A request it cannot pay for yet waits, in order, and is answered when it can; with 32 requests waiting, further ones are dropped. A client that keeps at most 32 pieces outstanding is slowed to about 2 MiB a second and loses nothing.
- World builds at most 16 deltas in a burst for requests, then 4 a second, all connections together. A request that would need one more gets the full transfer (from 0) instead, so a client always makes progress. Kept transfers and the full transfer cost nothing.

How the server reads a request:

- A request that is not 36 bytes, has the wrong magic or format, or asks for 0 pieces gets no answer. A `piece_count` above 16 is read as 16.
- `have_set` matters only when `have_version` is not 0. A client that holds nothing is never told to restart for its set.
- `want_version` 0 means the current version. A `want_version` above the current version gets restart.
- When `have_version` equals the transfer's `to`, the answer is current.
- When `have_version` is above the transfer's `to` (the content database was put back under the same set id), the server sends the transfer from 0. Its body has `from` 0, which fits any client.
- A `first_piece` at or past `pieces` gets restart.
- A restart carries the server's set and, in `to`, its current version.
- A request for an older `want_version` gets the kept transfer to it with the greatest `from` at or below `have_version`.

A full transfer (`from` 0) has no deletes: the client starts it from an empty cache.

A zone does not hold the data. It forwards a client's request to world and returns world's answer (`ServerOP_HailstoneContentRequest`, `ServerOP_HailstoneContentReply`), one servertalk packet per content packet. The zone names the asking connection by character id and a number of its own, so an answer that arrives after the client left is dropped.

### The transfer body

After inflating:

```
u32 magic      0x42435348 ("HSCB")
u16 format     1
u16 reserved   0
u64 set
u32 from
u32 to
u32 count
count × record
```

A record:

```
u8  domain
u8  op          1 upsert, 2 delete
u16 key_len
    key
u32 payload_len (0 for a delete)
    payload
```

Records are sorted by domain. A client checks the whole body before it changes anything, then applies it in one step. If the body is malformed, or `set`, `from` and `to` don't fit what the client holds (`from <= have_version <= to` and the same set, or `from` 0), it applies nothing and starts again from version 0.

## The client

- **Files stay the base.** The client still loads its text files. Fed rows lie over them. On a stock server there are no fed rows.
- **Cache.** `servers/<profile>/content/feed.bin` (a saved server profile only) holds the set id, the version and every fed row, written atomically: rows of every fed domain, 6 and 7 included, and rows of a domain this build does not know, which are carried and skipped. At login the client reads only the cache's header (its version goes in the hello); it reads the rows at the first handshake of a connection in feed mode, if the set matches, applies them, then asks for the delta. A stock world never makes it read the rows.
- **When it syncs.** At a login (not a zone change), on the world stream, before it enters the world. In a zone, whenever a notice names a version it does not have. A zone sends a notice at each zone-in, so anything missed during a zone change is picked up there.
- **Applying.** On the main thread, inside packet handling. Spells are staged and swapped in as one table; strings, base data, skill caps, zone names and kit categories change in place. Whatever was fed is applied again after the client reloads its files.
- **Deletes.** A deleted row falls back to the file's row, or to the client's default when the file has none.
- **A failed sync** keeps what the cache and the files give, and the game goes on.

What each domain falls back to:

| Domain | With fed rows | Without |
|---|---|---|
| 1-5 | the fed row of each key | the game folder's and `client_files/` row of each key |
| 6, policy | with bit 1: the rules are made from the fed text (the `hailstone.cfg` among the server's files is not read for rules; its file list still names the server's own scripts and plugins), again live whenever the fed text changes; `[client] deny` is not applied from it (world's `min_build` is the gate) | without bit 1 (a stock world, the feed off): the server's `hailstone.cfg`, and the row, if cached, is carried unused. With bit 1 and no row: no policy once this login's server confirmed the store's version (a transfer applied, or "current"); before that (the first transfer failed, with or without a cache) the server's files, with a warning |
| 7, kit categories | the Fellowship window lists the fed categories only (a row outside the server's rule is skipped and the label it had kept; control characters shown as spaces) | `Resources/campsitecategories.txt`, as RoF2 |

The AA table is not in the cache: with bit 2 a reset clears it and the zone sends it again; a refill cut short (the
client left the zone) is asked for whole at the next zone-in.

## The server

- `common/content_feed.{h,cpp}`: the domain table, the row builders, validation, the journal (`hs_content_feed`, `hs_content_meta`, `hs_content_versions`, `hs_content_history`), the transfer builder and its packet structs. `tests/content_feed_test.h` covers the builders, the body format, the delta rule and the server-only rules.
- `common/content_domains.{h,cpp}`: the `DomainHandler` hooks (`read`, `validate`, `write`, `status`, `history`, `restore`, `payload`, `group`, quest data's `drift` and `moved`) through which every domain but 1-5 and the registry's takes part. Handlers: 6 and 24 in `common/hailstone/client_policy_store.cpp`, 7 and 23 in `common/fellowship_kit_domains.cpp`, 22 in `common/quest_data_domain.cpp`. Items, spell server data and AAs (16-21) are the registry's (`common/content_validate.*`, `content_aa.*`, `content_publish.*`).
- `common/content_apply.{h,cpp}`: `RunApply` (kinds apply, check, check all, boot, undo, rollback, publish, adopt; import-apply stays refused), the `Applier` worker and the publish lock.
- World owns the feed (`world/world_content_feed.cpp`). It applies changes, keeps the rows in memory, builds transfers (the full one and recent deltas are kept), and answers requests from its own clients and from zones. It adopts versions hs-control journaled (`content.published`, management.md M4a) and tells hs-control each new version.
- World tells a zone server the set, the version and the registry's segments when the zone connects, and every zone after an apply that changed something (`ServerOP_HailstoneContentVersion`, which also names the changed domains, the registry set and version and the build hash). It also tells every zone, with nothing to reload, when a failed `#content apply` switched the feed on at the last applied version. A zone passes `#content` to world in `ServerOP_HailstoneContentApply` (action, rollback target, history key, note, a selective apply's keys) and answers each version with `ServerOP_HailstoneContentTaken` (0x47A6). hs-control's changes to NPCs and spawn groups, which are not journaled, reach the zones as `ServerOP_HsContentInvalidate` (0x47B3, management.md).
- Zone (`zone/zone_content_feed.cpp`, `zone/zone_content_registry.cpp`): forwards requests, sends notices, and on a new version (`ZoneContentRegistry::Offer`) prepares the registry's segments, then swaps at the next tick boundary (`SwapIfPrepared`). At the swap, in order: the prepare/swap pairs (quest data) and the registry swap; the running buffs' spell records (first, before any hook can recalculate bonuses); the feed's reloads and the domain hooks, the version hooks and the notices to feed clients (`ZoneContentFeed::Take`); the items in play; the AAs; and the acknowledgement to world. The reloads:
  - spells, items and spell server data: the new segments (content-registry.md section 8); a running buff keeps the spell data it was cast with while it stays in the zone (slice R7);
  - AAs: the zone's AA maps, built when the version was offered;
  - base data and skill caps: their existing reloads;
  - zones: the zone store's reload (the zone list only; a running zone keeps its header);
  - policy (6, 24): the zone's `[management] min_status` and the server keys, with `OP_HailstoneSession` pushed again when they moved;
  - kits (23, with 7): read again, taken only when they match the journal's hashes;
  - quest data (22): the NPC packages' data, prepared before the swap;
  - strings: nothing; the server does not keep them.
- A version whose segments do not prepare leaves the zone on its old version; world hears why and the zone tries again every `Content:ZoneRetrySeconds` (10). A zone that sees the version move without being told what changed (world restarted and applied while the zone kept running) reloads every domain (`kEveryDomain`).
- The journal tables are in the content database, made by world when missing:
  - `hs_content_meta`: one row (`id` 1) with `set_id`, `version`, `applied_at`, `applied_by`, `registry_version`, `build_hash` and `history_from`.
  - `hs_content_feed`: `domain`, `row_key`, `version`, `hash`, `deleted`, `resend`; one row per journaled row (server-only ones too), tombstones included.
  - `hs_content_versions`: one row per version (who, kind, note, counts, domains, warnings, rollback target).
  - `hs_content_history`: above.
- `db_str` is a content table: the feed, `client_files/export`, `client_files/import` and the bot spell description command read it through the content database.

## Not in it

- Anything already sent in RoF2's own packets: items and AAs. The server keeps them live through the registry
  (content-registry.md), and the client takes them by packet (an item's packet replaces it in place; AAs with the
  reset above).
- The `client_files/` download (0x1434/0x1435: zones, models, the server's own scripts and plugins), group and pet
  vitals (0x143c/0x143d) and add-on files: still `hailstone.lua`'s, until "Patching at login" and interest levels
  (step 5 and later).
- The server-only domains, by design.

Known limits:

- World and the zone servers must be the same build and restart together: `ServerZoneIncomingClient_Struct` grew (a zone refuses the other size), and so did `ServerHailstoneContentApply_Struct` and `ServerHailstoneContentVersion_Struct`. hs-control is deployed with world.
- Zones learn that the feed is on or off from world's version message, not from the rule. After `World:ContentFeed` is switched at runtime, zones follow at the next apply that changes something or when they reconnect; until then a client's request through a zone may go unanswered, and the client carries on with what it holds.
- A client at character select hears of a new version at its next zone-in, not at once.
- A running buff keeps its cast-time spell data only while it stays in the zone; carrying it across zones and seamless moves is step 5.
