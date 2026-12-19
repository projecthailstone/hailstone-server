# Hailstone parity: phase one

What the Hailstone client speaks that this server (`hailstorm` branch) does not, and what is being done about it.

Audited 2026-12-09 against hailstone-client `1819c82b2`. Method: every RoF2 wire value the client uses, from `src/net/opcodes_rof2.inc` plus the `kOp*` constants in its `src/net/` and `src/game/` files (901 distinct values), checked against `utils/patches/patch_RoF2.conf` and against server code that sends or handles each name. Opcodes are compared by wire value, because the two sides sometimes name the same message differently.

## Result

- **617** values are mapped and used by server code. No value mismatches: fellowship, petition, real estate and marketplace all agree by value and meaning.
- **4** are mapped but nothing uses them: `CancelInvite`, `ItemAdvancedLoreText`, `GMEmoteWorld`, `NPCMoveUpdate`.
- **280** have no mapping on the server. They break down as follows (a few values appear in two groups):

| Class | Count | Meaning |
|---|---|---|
| NONE | ~165 | No work. Either the server already sends the same information another way, or the opcode is a live-only service or a client-side notice. |
| Deferred | 14 | The Hailstone extension opcodes (0x1430–0x143d), today answered by the client repo's `server/quests` Lua script. These go to the later Hailstone-only integration project. |
| CONF | 4 | One conf line. Done. |
| SMALL | ~35 | A handler or sender using systems the server already has. |
| FEATURE | ~60 opcodes in ~15 systems | A whole server system is missing. |
| UNCLEAR | 8 | Not even the RoF2 decompilation says what they mean. Left alone until it does. |

## Done

- [x] `OP_OpenContainer=0x06c8`: the existing no-op handler stops logging it as unknown.
- [x] `OP_WorldLogout=0x2414`: quitting at character select frees the login.
- [x] `OP_LogoutReply=0x03a4`: a camp ends cleanly. The client ignores it while zoning, which is when `Handle_OP_DeleteSpawn` sends it.
- [x] `OP_LFGAppearance=0x4759`: other players see LFG status. The 8-byte layout matches the client.
- [x] World rejection reasons: `OP_WorldLoginFailed=0x7fd2` (no account, or banned) and `OP_CharInacessable=0x099e` (character missing or on another account), sent just before world closes the link.
- [x] Mercenary death `0x038f`: `Merc::Death` tells the owner it died, with the revive time, not only that it was suspended.
- [x] Mercenary auto-assist `0x0b72` and call for assist `0x7e6f`: with auto-assist off, the mercenary waits to be called. `MercUnk04` now reports the setting.
- [x] Mercenary rename `0x36db`, `0x63d7`, `0x4cd9`: gated like pet rename, by rule `Mercs:AlwaysAllowMercRename` or a grant through `GrantMercNameChange()` (Lua and Perl).
- [x] /uptime `0x344f`: world's uptime comes back through the new `ServerOP_WorldUptime`. Checked live.
- [x] /decaycorpse `0x7d50`: decays the player's own corpse, and only when it is empty.
- [x] Ability reuse `0x728a`: sent on every "Ability recovery time not yet met" refusal (13 skill handlers plus combat abilities).
- [x] Sense traps `0x04d6`: RoF2 clients get the trap's position and turn to it themselves.
- [x] Berserk `0x551d` / `0x6dbc`: sent when it starts and ends.
- [x] Race change `0x754e`, `0x4f2b`, `0x2105`, `0x19e9`, `0x6995` (zone/race_change.cpp): granted like a name change (bucket `race_change_allowed` via `GrantRaceChange()` / `ClearRaceChange()` / `IsRaceChangeAllowed()` in Lua and Perl, or rule `Character:AlwaysAllowRaceChange`); the choice table is `char_create_combinations` for the player's class; confirm is validated against it, persists race, deity and home city, moves bind 0 to PoK (rule `Character:RaceChangeBindsToPoK`, as the RoF2 client does), sends an illusion to the zone and consumes the grant. Open: stats, racial skills and languages are not adjusted; the reminder is sent at login, not on every zone.

Small items (group small-a, `zone/client_hailstone_notices.cpp`):

- [x] Expedition find entrance `0x4fd0`: path (OP_FindPersonReply) to the zone's first door with the player's DZ switch id, as the compass picks it; an empty reply when none.
- [x] Chat block `0x150e` / `0x1f65`: sent from `Client::SetRevoked` (covers `#revoke` here and through world) and at zone-in while revoked.
- [x] Point purchase notice `0x3899`: {cost, 1, item name} after an alternate-currency purchase.
- [x] No-rent expiry notice `0x7485`: from `RemoveNoRent` when anything was deleted (login after the no-rent timeout, or the quest call).
- [x] Petition reminder `0x0dd4`: the character's open petition text at zone-in.
- [x] Guild creation result `0x6f22`: sent (created = 0, eqstr 1397) when `CreateGuild` fails in `Handle_OP_GuildCreate`, which now also checks the 64-byte size.
- [x] PvP prompt `0x3588`: `OP_BecomePVPPrompt` mapped; `SendBecomePVPPrompt()` (Lua, Perl); the reply sets PvP only within 30 s of a prompt sent to that client, once.
- [x] Group rename `0x5c24`: `ChangeFirstName` renames the member in the group (memory and `group_id`) and tells in-zone group members.
- [x] Server windows `0x18d3` / `0x5bd2`: `OpenServerWindow(name)`, `OpenServerWindowByType(n)`, `ShowServerWindow`, `HideServerWindow`, `ToggleServerWindow(name)` (Lua, Perl).

Open questions (small-a):

- The client does not dispatch `0x5c24` yet: `group_rules.cpp` handles it, but `game_connection_group.cpp` has no case that routes the opcode there.
- Group members in other zones do not get the rename: there is no world relay for it.
- The guild creation result is not sent on success: the client prints 1396 only when the leader is another character, and no server path creates a guild for someone else through this handler.
- The client's chat block stops all chat commands (say, group, guild and the rest), while a server revoke only blocks auction, OOC and tells.
- The unknown fields of `0x18d3` (last 4 bytes), `0x5bd2` (first u32) and `0x6f22` (bytes 0..67 and 132..195) are sent as zero.
- [x] Mercenary ownership transfer `0x5df8` / `0x4333` (zone/merc_transfer.cpp): offer to a group member, accept or refuse, the record moves to the recipient (suspended, in a free slot) and both lists refresh. RoF2's result codes 0-8; rules `Mercs:AllowOwnershipTransfer`, `Mercs:OwnershipTransferRange`.
- [x] Mercenary shroud upgrade prompt `0x69ca` / `0x6e9f` (plumbing): `SendMercUpgradePrompt(coins, alt, alt_currency_id, from, to[, text])` (Lua, Perl, C++); Upgrade charges and relevels, Dismiss dismisses. Nothing calls it yet: the shroud code should, when a shroud is removed.
- [x] Fellowship vitality `0x2cc6` (zone/fellowship_vitality.cpp): table `character_fellowship_vitality` (custom migration 5), sent at zone-in and on change; rules `Fellowship:VitalityEnabled` (off), `VitalityCap`, `VitalityAACap`; set by scripts (`Get/Set/AddFellowshipVitality`, `GetFellowshipAAVitality`).
- [x] Leadership delegation `0x0eb4`: `Handle_OP_DelegateAbility` requires the group leader and a group member; for RoF2 (1 Mark NPC, 2 Main Assist) it checks the group's leadership rank, toggles off the current delegate, and refuses with reason 0/1 (already delegated) or 6 (a bot or mercenary).
- [x] Leadership NPC report `0x4786`: inspect buffs on an NPC target sends level, class, body type, buffs and charm/lull/mez/slow/stun immunities.
- [x] SetBodyType `0x2115`: body-type changes that need no respawn reach RoF2 clients for body types 1–34 and 64, the CharacterPropertySets.txt sets whose only member is their own id.
- [x] Fling seen by others `0x7fff`: `Client::Fling` also sends the arc, with the spawn id, to the other clients in the zone.
- [x] Gravity `0x7900` / `0x5688`: sent when an SPA 424 buff lands or fades; RoF2 clients no longer get the server's MovePC gravity steps.
- [x] Owned estates `0x2aa7` / `0x76c6`: the character's own plot ids at zone-in, and a toggle on buy or sell.

Open questions (small-b):

- /shieldgroup `0x5a79` is not done: what SPA 366 does on the server is not established.
- Delegation: EQEmu still tells clients the group Main Assist with ability 0, and RoF2 reads 2. The RoF2 cost table has no Delegate Main Assist, so the RoF2 client never asks for it.
- NPC report: the RoF2 client asks for inspect buffs only on a group member, so nothing triggers the NPC report yet. The resistance grade and mask are sent as 0.
- Gravity: the "effect" field carries the buff slot (any stable id works for Hailstone). The spawn packet's physics list is still empty, so clients that zone in or come into range later do not see effects already running. NPCs are still moved by the server as well as by the client.
- Owned estates: guild plots are left out of list A. Transfers send no toggle. (The `owner_type` bug is fixed; see below.)
- [x] Trophy tribute, personal and guild (all 13 opcodes; `zone/trophy_tribute.cpp`, `world/trophy_tribute.cpp`, custom migration 4). Off unless rule `TrophyTribute:TrophyTributeEnabled`; benefits are the tributes listed in the empty `trophy_tribute_benefits` table. Personal slots are given with `#trophytribute grant` or `GrantTrophyTribute()` (Lua, Perl).
  - Open: the catalog packet's first DWORD (sent 0); the guild member list's trophy flag (still 0; the opt-in/out replies carry it); no personal catalog packet is known, so a slot the player empties needs granting again.
- [x] Housing anchors `0x7bb1`: spell effects 437 / 438 (base value = the anchor item) offer the caster's placed anchor (own plot, else the guild's) to each target; a yes moves them there. Failures send eqstr 5330, 5348, 5448, 5450, 5451, 5453.
- [x] Housing NPC items `0x21ea`: an item listed in the new `house_npc_item` table spawns its npc_types row where it is placed (NpcItem byte and no-collision in `0x1045`, `0x21ea` binds the spawn, spawn id in the `0x21ec` menu); stored or taken back, it despawns. The table ships empty.
- [x] Guild neighborhoods `0x1d3c`: clicking a writ listed in the new `house_neighborhood_writ` table copies the template neighborhood's plots into a permanent global instance owned by the guild and tells every online member (through world). Only members may buy (5317) or receive (5318) its plots. The table ships empty.
- [x] Guild war and peace `0x1ffb` / `0x67e3` with results `0x6718` / `0x2f3e`: a leader's request goes through world (`ServerOP_HousingGuildRelay`) to the other guild's leader; the answer (0 / -2) comes back to the requester, -5 when nobody can answer or it is invalid. Wars go into `guild_relations` with `expires_at` (1-14 days); peace deletes the row. No consider or PvP hook reads guild relations, so the relation is not applied anywhere yet.

Open questions (housing and guild):

- `0x7bb1`: the meaning of the first four u32 fields is not established (sent as RoF2 initialises them: 0, -1, -1, -1). RoF2 reads the destination with `SerializeBuffer_ReadCXStr` (u32 length), the Hailstone client as a C string; the C string is sent.
- Whose anchor a spell uses, and whether 437 differs from 438 (both send the offer here), are inferred from the RoF2 strings, not established.
- Which items are housing NPCs and which npc_types they spawn, and which writ makes which neighborhood, are not in any client data: populate `house_npc_item` and `house_neighborhood_writ` by hand.
- The existing plot transfer (`0x507f` / `0x5a63`) required `owner_type` 1 while purchases write 4. Fixed; see below.
- [x] Find window locations (find-misc, `zone/find_locations.cpp`): `0x2a92` → `0x2956` catalog from the new `find_locations` table (empty: fill per zone with `zone`, `version`, `id` 1..65535, `name`, `description`, `x`, `y`, `z`); `0x6d6e` → `0x6a68` the zone's zone points (kind 7) and zone-line doors (kind 6); `OP_FindPersonRequest` kinds 2, 6 and 7 path there. Rule `FindLocation:FindWindowEnabled`.
- [x] Zone Guide `0x4ad2` (find-misc): sent at zone entry, the zone table's zones 1..767 and their exits from `zone_points` and `doors`, filtered by expansion and content flags. Rule `FindLocation:ZoneGuideEnabled`.
- [x] Task points `0x11b4` (find-misc): changes to the alternate currency named by `TaskSystem:TaskPointsAltCurrencyID` (0 = off, the default).
- [x] Power sources `0x4c89` / `0x1a9e` (find-misc, `zone/item_notices.cpp`): the serializer sends `items.powersourcecapacity` as Power (new `ItemData::PowerSourceCapacity`: rerun shared_memory); current power in the instance's custom data `power`; drain by `Items:PowerSourceDrainPerSecond` (0 = off) and `Items:PowerSourceDrainInCombatOnly`. Quest `GetItemPower(slot)` / `SetItemPower(slot, power)`.
- [x] Crafter names `0x4223` (find-misc): a combine's non-stacking products keep the crafter in custom data `crafter`, sent with the item and at zone-in. Rule `Items:RecordCrafterName`.
- [x] First-use hints `0x42c4` / `0x05a8` (find-misc, `zone/first_use.cpp`): catalog from the new `first_use_alerts` table (empty = nothing sent), shown by quest `SendFirstUseHint(id)`. Rule `Character:FirstUseHintsEnabled`.
- [x] GM chat copy `0x1ba8` / `0x5a94` / `0x225b` (find-misc, `zone/chat_copy.cpp`): `#chatcopy [name] [off]` (GMAdmin, lower-status RoF2 players in the same zone); copied lines go to the GM in any zone while the GM keeps his status.

Open questions (find-misc):

- Zone Guide label tables (classifications, zone types, transfer categories), each zone's level range and bit words, and exits' expansion masks: no source in EQEmu's data, sent empty / -1 / 0.
- Find location catalog content: no source data; the table starts empty.
- How live drained and recharged power sources, and what an empty one does: not established; drain is a rule (off), recharge only by quest.
- Which game events showed which first-use hint: not established; quests decide.
- The client keeps one crafter per item id (not per instance), so two copies by different crafters show the last one sent.
- `OP_FindPersonRequest` kinds 3, 4 (housing) and 5 (map point) still fall back to the spawn lookup.

- [x] Spirit Shrouds `0x2ec3`, `0x2b37`/`0x6c04`, `0x1cd0`, `0x79da`, `0x3acc`/`0x006e`, `0x4b25`/`0x2507`, `0x541d`, `0x6562`, `0x67e8` (zone/shroud.cpp): shroudkeepers open the selection through the quest API `OpenShroudSelection(npc)`; stats, ability and item details; the form swap persists the original character first (custom migration 8) and travels through zoning and relogs. Off by rule `Shrouds:ShroudsEnabled`; the `shroud_*` tables are empty.
- [x] Shroud Bank `0x7b71`, `0x1115`, `0x0728`: what a form carried when removed, withdrawn at a banker or a shroudkeeper. Rule `Shrouds:ShroudBankEnabled`.
- [x] Monster Missions `0x3c54`, `0x3d20`, `0x34f4`, `0x5f08`, `0x4eea`, `0x2e8d`, `0x5a67`, `0x28bc`: roles per shared task (`shroud_task_templates`), selection checked in one transaction, assignment and lock relayed by world (`ServerOP_SharedTaskMonsterRelay`), the transform through the shroud path (quest `StartMonsterMission`). Rule `Shrouds:MonsterMissionsEnabled`.
  - Open: `0x3823` (ShroudProgress2) is mapped but never sent; the full `0x541d` is resent instead. The BRANCH progress field and the catalog's unnamed dwords are sent as 0 (no source says what they hold). The meaning of the Shroud Bank retention seconds is unknown (rule, default 0). A form's max HP, mana and endurance are computed by the server from class and level; the template's values are shown only.

Bugs found along the way:

- [x] `CUSTOM_BINARY_DATABASE_VERSION` was 2, so custom migration 3 (`house_plot.opt_out`) never ran, and every zone-in into a neighborhood logged a MySQL error. Now 8, covering migrations 3–8.
- [x] The zone's `ServerOP_Uptime` case had no `break` and fell through into `ServerOP_Petition`.
- [x] Plot transfer, transfer accept, opt-out and swap checked `owner_type == 1`, but purchases write 4 (character). Now 4. No owned plots existed, so no data fix was needed.
- [x] `SendGravityEffectPacket` went to every client; now only to RoF2 clients for themselves, matching the MovePC change.

## Integration

All eight groups merged into `hailstorm` (2026-12-09), custom migrations 4–8 applied, shared memory regenerated, server restarted. A live Hailstone probe logged in, zoned in, got the `/uptime` reply and camped cleanly; no SQL errors in the fresh logs.

Most new systems are off by rule or need data the client cannot supply (see each group's open questions): trophy tribute, shrouds, Shroud Bank, Monster Missions, fellowship vitality, Zone Guide, find locations, first-use hints, power-source drain, task points, housing NPCs and neighborhood writs.

Client-side gaps found (all fixed in hailstone-client `7317c9528`, 2026-12-10):

- `0x5c24` group rename: handled in `group_rules.cpp`, but never routed from `game_connection_group.cpp`.
- `0x4333` merc transfer result strings are in a different order from RoF2's codes.
- `0x6995` race change reply: the client reads byte 12 as the city; RoF2 has drakkin heritage there.

## Small items and missing systems

All done (see above) except /shieldgroup `0x5a79`, which waits on SPA 366 being established.

Open questions from the mercenary and fellowship items:

- Hailstone's 0x4333 strings (`game_connection_merc.cpp:176`) are in a different order from RoF2's (jump table at 0x565718: 2 group, 3 maximum, 5 requirements, 6 membership, 7 fast regeneration). The server sends RoF2's codes; codes 2, 3, 5, 6 and 7 read wrong in Hailstone until its table is reordered.
- Transfer and upgrade costs (the offer's coins and alternate currency): their rules are not established. Transfers are free; the upgrade cost is whatever the caller passes.
- How vitality is earned and spent (XP sharing) is not established by the client or the decompilation; only scripts change it. The profile's vitality seed bytes (after AA experience) are still written as zero; the 0x2cc6 at zone-in overrides them.
- RoF2 sends `0x7786` instead of `0x6e9f` with a dialog flag bit 1; not handled.

## Unclear (left alone)

`/reveal` 0x15e7; mercenary event 7 0x20b9 and merc zone-in 0x4820; owned-estate lists B and C (0x3e00, 0x66df, 0x0c13); plot search mode≠0 0x2b35 and plot select 0x796c.

## Do not map

- `OP_MultiLineMsg` to 0x3d29: EQEmu's packet is raw text, and the client's 0x3d29 is {u32, string id, args}.

## Deferred: the Hailstone-only integration project

Today the client repo's `server/quests` Lua script answers these by wire value, through `EVENT_UNHANDLED_OPCODE`. They will be built into the server when it becomes Hailstone-only:

- client files 0x1434/0x1435
- quest NPCs 0x1436/0x1437
- zone links 0x1438/0x1439
- Server Management 0x143a/0x143b
- settings 0x1432/0x1433
- cross-zone guild invites 0x1430/0x1431
- group vitals 0x143c/0x143d
- declined group invites, through `OP_CancelInvite` 0x2a50
