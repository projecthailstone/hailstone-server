# Audit: shroud (zone/shroud.cpp, rof2 shroud encoders, shared task relay, AA gate, custom migration 8, quest APIs)

Server at d89f58d1f. All findings are reachable only once `Shrouds:*` rules are on and `shroud_*` content exists (rules off, tables empty on the live DB today). Severity assumes the feature is enabled with ordinary content.

### shroud-1: A form's death exp loss is paid back to the real character through rez (exp farm)
- Severity: high
- Category: economy
- Where: zone/shroud.cpp:1006-1013 (RemoveShroud restores the stashed exp); zone/attack.cpp:1987, 2035-2043, 2067 (Client::Death, `new Corpse(this, exploss, ...)`); zone/corpse.cpp:2336, 2386 (CastRezz sends rez exp to the owner by name); zone/client_process.cpp:1167-1170 (OPRezzAnswer adds PendingRezzXP to GetEXP())
- Confidence: confirmed
- Trigger: take a high-level form (for example level 70, exp = GetEXPForLevel(70)). Die. With the default rules (UseDeathExpLossMult=false, DeathKeepLevel=false, DeathExpLossMaxLevel=255) the corpse stores rez exp = 70*70/18*12000, about 3.27M. The form's own loss costs nothing, because RemoveShroud writes the stashed original exp back. After respawning, call RemoveShroud (quest/shroudkeeper), then get the form's corpse rezzed. The rez goes to the same character name and adds up to 3.27M exp (96% rez) to the real character, whatever its level. You can repeat this every time you take a form.
- Fix: when a form dies, zero the corpse's rez exp (and gm exp), or record the shroud state on the corpse and refuse the exp return once the owner's shroud state differs. Better still, don't let a form leave an exp-bearing corpse at all.

### shroud-2: A form's starting items leave the form, so every new form hands out a fresh copy (item generation)
- Severity: high
- Category: economy
- Where: zone/shroud.cpp:741-766 (starting items granted on every ApplyShroud, tagged only by `custom_data`); zone/shroud.cpp:155-163 (PossessionsClause: worn, general, cursor and their bags only); zone/shroud.cpp:917-933 (destroy filter `custom_data NOT LIKE '%shroud_template^%'`); zone/inventory.cpp:2118-2123 (stack split: `database.CreateItem(src_inst->GetItem(), n)` makes a new instance with no custom_data)
- Confidence: confirmed
- Trigger: with Shrouds:ShroudDestroyStartingItems=true (the default), any of these keeps the starting items:
  - (a) Split a stackable starting stack (potions, arrows) onto an empty slot. The new stack has no `shroud_template^` tag, so at removal it goes to the Shroud Bank and the real character withdraws it.
  - (b) Put starting items in the bank or shared bank. RemoveShroud moves only possessions, so the inventory rows stay on the real character (shared bank: any character on the account).
  - (c) Trade or drop non-NO-DROP starting items to another character.
  - (d) Die as the form. The corpse holds the tagged items (and the form's coin); after RemoveShroud the real character loots its own corpse.
  
  Then empty the Shroud Bank and take the form again: you get a new set. Nothing limits how often.
- Fix: check every exit, or make starting items unable to leave. Mark them instance-NO-DROP and no-sell (and refuse bank/shared-bank/trade moves for tagged items), copy custom_data when splitting stacks, purge tagged items from the bank, shared bank and corpses at removal, and delete tagged items by tag on removal rather than by possessions range.

### shroud-3: Starting items sold to a merchant turn into coin that removal adds to the real character (coin generation)
- Severity: high
- Category: economy
- Where: zone/shroud.cpp:904-914 (form_coin from m_pp added to the stashed coin), 976-982 (written to character_currency), 1035-1043; zone/shroud.cpp:741-766 (fresh starting items on every apply)
- Confidence: confirmed
- Trigger: take a form whose template has items with a merchant price (NO DROP items still sell). Sell them all, RemoveShroud, and the coin is added to the real character's purse (restored_coin = stash + form coin). The Shroud Bank is empty (the items were sold), so you can take the form again at once. Each cycle pays the starting items' sell value. The form's corpse coin (shroud-2 d) works the same way.
- Fix: don't return form-earned coin, or return only coin above what starting-item sales produced. Simplest: make tagged starting items unsellable (Price/merchant check on the `shroud_template^` tag) and decide whether form coin should come back at all.

### shroud-4: Monster Mission forms and role rows outlive the shared task
- Severity: medium
- Category: correctness
- Where: zone/shroud.cpp:1791-1809 (StartMonsterMission/EndMonsterMission are quest-only); no shroud code in zone/task_client_state.cpp, zone/shared_task_zone_messaging.cpp, world/shared_task_manager.cpp (grep for RemoveShroud/shared_task_monster: only shroud.cpp)
- Confidence: confirmed
- Trigger: get transformed by StartMonsterMission, then /taskquit, get removed, or let the task expire or fail. Nothing calls RemoveShroud, so the character keeps the mission role (race, class, level, AAs, items) in every zone until some quest calls EndMonsterMission. This works as an over-levelled character outside the mission, and its loot goes to the Shroud Bank and then to the real character. The `shared_task_monster_assignments` and `shared_task_monster_locks` rows are never deleted.
- Fix: on shared task removal, quit, end or fail, and at zone-in when `m_shroud_type == 2` and the stored `shared_task_id` is no longer the client's active shared task, call RemoveShroud. Delete the task's assignment and lock rows when the shared task is purged.

### shroud-5: The Shroud Bank can trap items and block shrouding for good
- Severity: low
- Category: correctness
- Where: zone/shroud.cpp:620-623 (apply refused while the bank has rows), 924-930 (removal always writes the bank), 1263, 1398 (bank gated by Shrouds:ShroudBankEnabled), 1363-1366 (lore conflict refuses the withdraw); action 4 (Remove) is not handled at 1452
- Confidence: confirmed
- Trigger: Shrouds:ShroudsEnabled=1 with ShroudBankEnabled=0 (the default). The first removal that carries any non-starting item locks the character out of shrouds for ever, and the items can't be reached. Also, a banked LORE item the character already owns can never be withdrawn and there is no discard, so shrouding is blocked permanently.
- Fix: refuse ApplyShroud (or skip the bank) when the bank is disabled. Add a discard path (AltRemove) or allow the lore item to be destroyed.

### shroud-6: Transaction begin result ignored, so a failed START TRANSACTION lets swaps half-apply
- Severity: low
- Category: economy
- Where: zone/shroud.cpp:645, 870, 1374, 1703; common/dbcore.cpp:214-226 (when START TRANSACTION fails, `m_strict_transaction_active` stays false, StrictOk only checks Success, and TransactionRollbackStrict is a no-op)
- Confidence: likely (needs a DB error on exactly the BEGIN)
- Trigger: if BEGIN fails but the next statements succeed (for example after an auto-reconnect), ApplyShroud runs autocommit. A later failure (say the DELETE of inventory) leaves the state row and stash written while the inventory is unchanged. The next RemoveShroud then banks the inventory and also restores the stash copy, duplicating every item.
- Fix: check the TransactionBeginStrict() result, and abort without changing anything if it fails or if a transaction was already active.

### shroud-7: State the swap doesn't stash leaks between the character and the form
- Severity: low
- Category: correctness
- Where: zone/shroud.cpp:645-785 and 924-985 (only race/class/gender/level/exp/AA/base stats/coin, skills, AAs and possessions are swapped); 839-844 (full HP/mana/endurance on every transition); 886-899 (stored cur_hp/mana/endurance read but never used)
- Confidence: confirmed
- Trigger: buffs (including level-restricted ones that only a high-level form can receive), the spellbook (spells scribed as the form stay in the original's book), memorised spells, disciplines and the pet state carry across both ways. Every transition is also a full heal and mana refill.
- Fix: stash and restore buffs (or strip them on both transitions), spellbook and memorised spells, and restore the stored vitals on removal.

### shroud-8: Item pointers carried inside packets dangle if QueuePacket defers them
- Severity: low
- Category: memory
- Where: zone/shroud.cpp:1158-1170 (ShroudItemReply_Struct::inst points at a stack-owned unique_ptr), 577-599 (InternalSerializedItem_Struct points into m_inv); zone/client.cpp:1189-1198 (QueuePacket copies the packet to the deferred list when client_state != CLIENT_CONNECTED); common/patches/rof2.cpp:5445-5450, 5482-5487 (the encoders dereference `inst`)
- Confidence: likely (latent: the client handlers are in ConnectedOpcodes, so it is reachable only if a quest calls ApplyShroud/RemoveShroud before CompleteConnect sets CLIENT_CONNECTED)
- Trigger: a deferred copy is encoded later by SendAllPackets after the ItemInstance was freed, which is a use-after-free in SerializeItem.
- Fix: serialize items into the packet at the send site, or refuse to send when `client_state != CLIENT_CONNECTED`.

### shroud-9: Monster Mission select can be flooded into DB writes and member broadcasts
- Severity: low
- Category: dos
- Where: zone/shroud.cpp:1675-1760
- Confidence: confirmed
- Trigger: a member of an unlocked mission alternates OP_MonsterMissionSelect between two roles. Each packet runs a locking transaction with a REPLACE, sends a world relay, and puts an OP_MonsterMissionAssignment on every member's client. There is no rate limit.
- Fix: rate-limit selection per client, or ignore a select while a recent one is pending.

### shroud-10: Shroud rows are not cleaned up when a character is deleted
- Severity: low
- Category: correctness
- Where: custom migration 8 tables (common/database/database_update_manifest_custom.h:421-603); no references outside zone/shroud.cpp
- Confidence: confirmed
- Trigger: deleting a character while shrouded, or one with Shroud Bank rows, leaves `character_shroud_state`, the stash tables, the bank, unlocks and assignments orphaned. This is not exploitable, because character ids are not reused.
- Fix: add the tables to the character delete path.

## Checked and clean
- Concurrency of the Monster Mission select: REPEATABLE-READ (live DB), `SELECT ... FOR UPDATE` on PK prefix `shared_task_id` takes next-key locks, so concurrent inserts block or deadlock-and-roll-back. Capacity can't be oversubscribed.
- Shroud Bank withdraw: the key is scoped by `character_id` in both the SELECT and the DELETE, and `RowsAffected()==1` is required inside a strict transaction, so there is no dupe or cross-character access. A free slot is required (cursor excluded), plus a lore check, range, `m_shroud_bank_open`, `!IsShrouded`, and ShroudTransitionAllowed. Inspect is likewise scoped by character.
- AltStorage Open: requires a Banker-class NPC or the offering shroudkeeper, within range; entity id is bounds-checked.
- Every client handler checks size before reading (ShroudRequestStats/Ability/Item/Select, AltStorage per action, MonsterMission Catalog/Stats/Ability/Item/Select). Selection requires an open offer, the keeper in range, a branch template, and the unlock. Detail replies require the item or rank to belong to the template.
- ApplyShroud/RemoveShroud: refused while dead, zoning, trading, casting, using a tradeskill container, trading as a trader/buyer, or AI-controlled. Both are single strict transactions, the state row has a PK, and the stash tables have PKs (a leftover row fails the transaction safely). The cursor queue lives in the cursor bag range, so it is covered by PossessionsClause. The stash and bank column types match `inventory` / `character_alternate_abilities` / `character_skills` (live schema, STRICT_TRANS_TABLES).
- SQL: every query is built from integers or constant strings; no player text reaches SQL.
- SerializeSpawnEntry refactor: the function body is byte-identical to the upstream ENCODE(OP_ZoneSpawns) loop body (diff -w); only the wrapper changed.
- Protocol against Hailstone (src/net/shroud_packets.cpp, task_packets.cpp:442): OP_ShroudSelectionWindow (normal and status=1), ShroudRespondStats (both forms), ShroudProgress (no terminator, count matches), ShroudRespondAbility, ShroudRespondItem / MonsterMissionItem (item id equals item.id), OP_Shroud (u16 offset = 6 + spawn size; 0x4ff8 profile offsets for vitals, stats, AA (300x12), skills, innates, disciplines, recast, spellbook (720), gems, 42 buffs x 0x58, coin, hunger/thirst, AA points, 20 bandoliers x 0x140, 5 potion slots, endurance at 0x4ff4; CharInventory count patched), OP_ShroudRemove (empty), AltStorageList, AltStorage Open/Withdraw ack/Currency, MonsterMission Catalog/Stats/Ability/Result/Assignment, SharedTaskTemplateLock. The client→server sizes (4, 8, 8, 0, 8/16/24, 8, 16+4096, 16, 16, 12) match the server's checks.
- World/zone relay ServerOP_SharedTaskMonsterRelay: size-checked on both sides. It originates only in zone code after server-side checks, world resolves the members itself, and the zone checks the destination's shared task id.
- AA gate (zone/aa.cpp:1577-1582): shroud categories usable only while IsShrouded. Rows bought while shrouded are discarded on removal (stash restore).
- Lua/Perl APIs: null mobs are handled by the C++ callee's checks; the quest ApplyShroud passes fixed type 1 / task 0.
