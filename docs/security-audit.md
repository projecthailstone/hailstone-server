# Hailstone Server audit (pre-modernization)

Audit of the `hailstorm` branch at `d89f58d1f` (2026-12-09), done before phase two (modernization) starts. It covered security holes, bugs, and the protocol against the Hailstone client (`hailstone-client` at `24567ea28`).

## Resolution (2026-12-10)

All 57 findings are fixed on `hailstorm` (branches `fix/netsafe`, `fix/zone`, `fix/housing`, `fix/shroud` and `fix/achieve-mig`, merged at `6c8ad511e`), with one partial (below). They are deployed on 192.0.2.10 and live-tested with Hailstone: login, zone-in, `/uptime`, and chat containing `%n%s`, which was echoed literally with no crash. The fixes were traced in code, not exercised one by one in game.

**Found and fixed beyond the audit:**

- Group, say, tell and raid chat used player text as a printf format (upstream; as serious as `misc-1`). `ChannelMessageSend`, `EntityList::ChannelMessage` and `WorldServer::SendChannelMessage` now copy text as-is (`8f4f28f1a`).
- More RoF2 decoder holes:
  - raw Barter actions 4, 5 and 7 reached a zone deserializer;
  - the Barter, Trader, TraderShop and BazaarSearch payloads are now zero-padded to the struct their handler reads;
  - client names are always terminated.
- The world checksum packets and the custom-files key read are now bounded.
- A refused character create could delete another account's character, through a stale stored name.
- The database updater only counted migrations that ran, so a database whose last entries were already applied never reached the binary's version. It also took a full backup on every boot when the database was ahead of the binary.
- Six more unchecked `IsPet() && GetOwner()->` dereferences (`24f8b7330`).
- `Handle_OP_FellowshipAction` logged every packet at info level.

**Partial:** `shroud-7`. Buffs and memorised spells are cleared on both transitions, and vitals are restored. Stashing the spellbook and disciplines needs new tables; until then, memorising a spell still checks class and level.

**Deploy changes made:**

- **Database:**
  - `db_version.version` 9335 → 9330. The fork's migrations moved to custom 9–13; custom is now 13.
  - `World:SupportedClients` = `RoF2`. Only RoF2 streams are registered, and zone rejects others.
  - `Housing:OptOutSuspendsUpkeep` = `false`.
- **`test-server`:**
  - Spire is no longer published on the LAN.
  - `.git` is mounted read-only in the container.
  - SYS_PTRACE is dropped.
  - The container gets an explicit environment without `DB_ROOT_PASSWORD`.
  - `auto_create_accounts` is off. Create accounts with `bin/loginserver login-user:create`.
  - Configs and `.env` are mode 600.
  - The scripts no longer interpolate arguments into the shell or SQL.
- **Still for the operator:** rotate the Spire admin password (it was copied from hts).

**New rules:**

- `Housing:GuildEscrowLeaderOnly`, `Housing:StarterEscrowLocked`, `Housing:TravelFromZones`, `Housing:TravelCooldownSeconds`
- `Guild:BannerPlantConsumesKit`, `Guild:BannerPlantCooldownSeconds`, `Guild:BannerBlockedZones`
- `Shrouds:ShroudReturnFormCoin`

Forms now also require `Shrouds:ShroudBankEnabled`.

## Scope and method

- **Code covered:**
  - all code the fork adds over upstream EQEmu (`8fd083b95..hailstorm`, about 84k lines, 160 commits), phase-one parity included;
  - the client-facing upstream paths those features touch;
  - the RoF2 patch layer;
  - world, login and UCS;
  - the `test-server` Docker deployment.
- **Areas:** shrouds, housing, achievements, misc (mercs, fellowship, phase one), patch layer, zone core, infra, and a client↔server bump.
- **Detailed findings** for each area, with triggers, file:line and "checked and clean" lists, are in [`docs/audit/`](audit/). IDs below (for example `patch-1`) refer to those files.
- **Method:**
  - Every finding was traced through the code by its auditor.
  - The critical and the fork's high findings were also checked by hand during consolidation (marked ✔).
  - Nothing was run against the live server.
- **Threat model:** a hostile game client. Every byte is untrusted, and so are the ids, sizes, the order of packets and the connection state.

## Summary

| Severity | Count | Note |
|---|---|---|
| Critical | 5 | All upstream EQEmu code: remote crashes and memory corruption from one packet. Two need no login. |
| High | 7 | 3 upstream or inherited; 4 in fork code (3 of those only once shrouds are switched on). |
| Medium | 12 | |
| Low | 33 | |

**What the audit found:**

- **Upstream packet parsing is the main risk.** The worst problems are old EQEmu decoders and world handlers that read client packets without size checks. A hostile client can crash zone or world, and in one case overflow a stack buffer.
- **The fork's code is mostly memory-safe.** Every handler it added checks the packet size, and its SQL is escaped or built from numbers. Its problems are game logic and economy: plot theft, shroud farming, escrow abuse.
- **The protocol matches.** The fork's packets match the Hailstone client byte for byte in every area, apart from the few mismatches listed below. There are no new opcode wire-value conflicts.

## Fix order

### Tier 0: remote crashes and memory corruption (fix before anything else)

| ID | ✔ | Where | Problem | Fix |
|---|---|---|---|---|
| C1 (`patch-1`, `bump-1`) | ✔ | `common/patches/rof2.cpp` `DECODE(OP_ChannelMessage)` (also rof, uf, tob; titanium/sod/sof have no size check) | Client sender and target names are `strcpy`'d into 64-byte stack buffers; an empty packet dereferences null. **A stack overflow, reachable before zone auth.** | Bounds-checked parsing (strnlen over the remaining bytes, strn0cpy), and invalidate bad packets. Grep every `VARSTRUCT_DECODE_STRING` in the `DECODE`s. |
| C2 (`patch-2`, `bump-4`) | | `rof2.cpp` `DECODE(OP_Emote)` (all patches) | No size check: an empty packet crashes the zone; an unterminated one broadcasts up to 512 bytes of zone heap to nearby players. Reachable before auth. | `size >= 5` and `strnlen(buf+4, size-4)`; TOB's decoder already does this. |
| C3 (`patch-3`, `bump-2`, `bump-4`) | | `rof2.cpp` `DECODE(OP_BuyerItems)`, `OP_Barter`, `OP_Trader`, `OP_TraderShop`, `OP_BazaarSearch` | A client count goes straight into `reserve()` (abort), the decoder reads past the buffer, strcpy goes into stack fields, and the action field is read from empty buffers. | Port TOB's bounds-checked BuyerItems decoder, cap the counts, and add `size >= 4` (plus exact sizes per action) to the others. |
| C4 (`infra-1`) | ✔ | `world/client.cpp:573, 806, 1085` (ApproveName, EnterWorld, DeleteCharacter) | No size checks: an empty packet means a null `pBuffer` and **world crashes** (the whole server). Any account can do it, and login auto-creates accounts. | Exact size checks; copy the delete name into a bounded, terminated buffer. |
| C5 (`bump-3`) | ✔ | `world/client.cpp:690-692` (random name) | Writes 64 bytes into the client's packet buffer, whatever its size: a heap overflow in world. | `size == sizeof(NameGeneration_Struct)`; reply with a new packet. |
| M (`bump-4`) | | `rof2.cpp` `DECODE(OP_RaidInvite)` | MOTD and note `strlen` runs past a minimum-size packet. | Bound by the bytes remaining. |
| M (`bump-5`) | | `zone/client_packet.cpp` `Handle_OP_Surname` | An unterminated surname: the case loop writes past the buffer. | Terminate `lastname` before the loop. |
| M (`patch-5`) | | `common/patches/patches.cpp`, rule `World:SupportedClients` | All seven client patches (TOB included) are live on world and zone ports, and zone never checks the version, so an attacker picks the weakest decoders. | Register only RoF2, set SupportedClients=RoF2, and have zone reject other versions. **This one change shrinks C1–C3 to one patch.** |

### Tier 1: high

| ID | ✔ | Where | Problem | Fix |
|---|---|---|---|---|
| `patch-4` | ✔ | `zone/client_packet.cpp:1420-1427` | A failed zone auth with a victim's name saves and **kicks the real player**. It needs no account, and the attacker's stream stays open. | On auth failure, close the attacker's stream and don't touch other clients. |
| `misc-1` | ✔ | `zone/chat_copy.cpp:155` → `zone/worldserver.cpp:539` | Chat copy across zones passes player text as a printf format string. A `%` crashes or corrupts the GM's zone. | Use `Message(type, "%s", msg)` in that branch (that fixes every relay), or double the `%`s. |
| `zonecore-1` | ✔ | `zone/client_packet.cpp:11832-11871` (MoveMultipleItems swap branch) | Moves between slots the client chooses, skipping SwapItem: **NO DROP into the shared bank, banking with no banker, and overwriting an occupied slot destroys its item.** | Route each move through SwapItem, as the left-click branch does. |
| `housing-1` | ✔ | `zone/housing.cpp:1831, 1854-1890` | A transfer offer stores only plot→recipient, never expires, and survives a sale. The accept takes the plot from **its current owner**: plot theft. (Exploitable since the owner_type fix in phase one.) | Store the offerer and an expiry, require `owner_id = offerer`, and clear offers on sale or transfer. Only the recipient should be able to decline. |
| `shroud-1` | | `zone/shroud.cpp:1006` + corpse rez | A form's death leaves a corpse whose rez exp goes to the real character after removal (an exp farm). | Zero the rez exp on a form's corpse. |
| `shroud-2` | | `zone/shroud.cpp:155, 741-766, 917-933`; `inventory.cpp:2121` | Starting items escape the "destroy on removal" rule: a stack split drops the tag, and bank, shared bank, trade and corpses aren't covered. A new set comes with every form. | Make the tagged items no-drop, no-bank and no-sell; copy the tag on split; purge them everywhere on removal. |
| `shroud-3` | | `zone/shroud.cpp:904-982` | Sell the starting items, then the form's coin is added to the real character: coin generation. | Don't return form coin, or make the starting items unsellable. |

The shroud findings are only reachable with the `Shrouds:*` rules on and shroud content loaded; both are off and empty on the live DB. Fix them before switching shrouds on.

### Tier 2: medium

| ID | Where | Problem |
|---|---|---|
| `infra-2` | `test-server/docker-compose.yml` | Spire (full admin) is published to the LAN on :3000 with an admin login copied from the old hts stack. The container can write the host's eqemu `.git/hooks` (same uid), so a container compromise becomes host code execution. Bind Spire to 127.0.0.1, rotate the password, mount `.git` read-only, drop SYS_PTRACE. |
| `zonecore-2` | `common/database/database_update_manifest.h` | Fork migrations use **upstream** version numbers 9331–9335 (and bots 9056–9057). Once upstream ships its own migrations with those numbers and they're merged, they are silently skipped. Move them to the custom track before merging from upstream. **Matters for phase two.** |
| `housing-2` | `zone/housing.cpp:1821-1849` | The client answers Yes to a transfer only if it holds the plot record. The server doesn't send it, so accepts arrive as declines. Send the record before the offer. |
| `housing-3` | `zone/housing.cpp:743, 1754, 2118` | Any member whose guild rank can sell guild plots can take a guild plot's whole escrow as personal coin. |
| `housing-4` | `common/ruletypes.h:1227`, `housing.cpp` | Opt Out switches upkeep off for good at no cost (rule on by default); the starter escrow can be withdrawn right after buying. |
| `housing-5` | `zone/housing.cpp:1455-1496` | A plot owner can send any named player to bind whenever they come within 150 units of the lot. |
| `misc-2` | `zone/chat_copy.cpp:141` | Chat copy labels lines the player *received* as sent by the player, which makes a tell look like it came from them. |
| `shroud-4` | `zone/shroud.cpp:1791-1809` | Monster Mission forms and role rows outlive the shared task (only quests remove them). |
| `achieve-1` | `zone/reward_selection.cpp:430-466` | Reward claims aren't rate-limited; a claim that keeps failing costs about 15 DB queries per packet. |

### Tier 3: low (33)

Listed briefly; details are in the area files.

- **Infra:**
  - `infra-3`: auto-created accounts.
  - `infra-4`: the CharInacessable refusal shows as "lost connection" in Hailstone.
  - `infra-5`: `.env` secrets are in the container environment, and the runtime configs are 0644.
  - `infra-6`: test-server scripts interpolate args into the shell and SQL; operator-only.
- **Patch:**
  - `patch-6`: OP_Shroud is passed unencoded to SoD and UF; gone once patch-5 is done.
  - `patch-7`: the failed petition checkout reply is never sent.
- **Bump:**
  - `bump-6`: bandolier "hold" (12 bytes) is rejected.
  - `bump-7`: client opcodes 0x5968 (idle status) and 0x0e44 (bazaar Find) are unmapped.
- **Zone core:**
  - `zonecore-3`: petition checkouts are released on every zone-in.
  - `zonecore-4`: custom migration checks don't test the last object created.
  - `zonecore-5`: possible null `GetOwner()` in the buff refresh.
  - `zonecore-6`: the ToB guild-name set is unbounded.
- **Shrouds:**
  - `shroud-5`: the Shroud Bank can trap items.
  - `shroud-6`: the transaction begin result isn't checked.
  - `shroud-7`: buffs, spellbook and vitals leak between the character and the form.
  - `shroud-8`: item pointers inside packets could dangle if a packet is deferred.
  - `shroud-9`: mission select can be flooded.
  - `shroud-10`: shroud rows aren't deleted with the character.
- **Housing:**
  - `housing-6`: a manager can add Owner's Club rows that bypass the access check.
  - `housing-7`: the object menu spawns NPCs from other zones' plots.
  - `housing-8`: place confirm doesn't recheck that the bag is empty, so its contents are deleted.
  - `housing-9`: swap houses skips the capacity check and keeps the old coordinates.
  - `housing-10`: pack crate doesn't tell clients and misplaces items on unpack.
  - `housing-11`: travel and purchase work from anywhere.
  - `housing-12`: the take-back NO DROP check ignores augments.
  - `housing-13`: a transfer ignores the recipient's plot cap.
  - `housing-14`: the transfer prompt shows a blank offerer name.
  - `housing-15`: guild banner kits are never used up, and plants aren't throttled.
- **Misc:**
  - `misc-3`: a demoted GM keeps getting chat copies across zones.
  - `misc-4`: fellowship, trophy opt-out and uptime handlers aren't throttled.
  - `misc-5`: merc call-for-assist has no distance check.
- **Achievements:**
  - `achieve-2`: an "own item" reconcile runs on every inventory change.
  - `achieve-3`: the claimable-reward list has no cap, and the client drops it above 256 tabs.

Also noted, below the reporting threshold: `SetStats`/`IncStats` send RoF2 a 141-byte packet where the client expects 12, so `#setstat` and quest stat changes don't reach Hailstone's display (upstream).

## Checked and clean (highlights)

- **Reward claims and economy:**
  - Achievement and task rewards: no double claim and no unearned option; crash recovery is safe.
  - Shroud Bank withdraws: no dupe and no access to other characters' items. Mission selection is safe under concurrent requests.
  - Merc transfer, race change, trophy tribute, fellowship membership, the PvP prompt reply and decaycorpse are clean.
  - Marketplace, petitions, neighborhood polls, the guild war relay and housing item placement: no dupe or memory-safety issues.
- **Input handling:**
  - Every `ConnectedOpcodes` handler the fork added checks the packet size.
  - Every new ServerOP is size-checked and its strings are null-terminated.
  - The quest APIs the fork added that take strings never reach SQL or the shell.
- **Secrets and exposure:**
  - No secrets are committed in any eqemu ref; each actual `.env` value was checked with `git log -S`.
  - The DB, world servertalk, telnet and the login web API are not published.
- **Protocol:**
  - The fork's RoF2 encoders and decoders match the client byte for byte.
  - 284 opcodes were checked clean in the bump.
  - No struct size change broke an existing size check.

## Related

- Client-side fixes: [`hailstone-client-fixes.md`](hailstone-client-fixes.md).
- Phase-one status and open questions: [`hailstone-parity.md`](hailstone-parity.md).
