# Audit: zonecore (hailstorm @ d89f58d1f vs 8fd083b95)

### zonecore-1: OP_MoveMultipleItems "swap" branch moves items between client-chosen slots, skipping every SwapItem check
- Severity: high
- Category: economy
- Where: zone/client_packet.cpp:11810-11871 (Handle_OP_MoveMultipleItems, the `else` swap branch)   [upstream logic; the fork rewrote this block (strict transaction, cleanup), so it now owns it]
- Confidence: confirmed
- Trigger: RoF2 maps OP_MoveMultipleItems=0x5623 with no decoder, so the server reads the client's InventorySlot_Struct values as they arrive. Send count=1 and any from_slot that is not the cursor, so `left_click` is false and the swap branch runs. For example: from {Type 0, Slot 23, SubIndex 0} (a NO DROP item in a general bag), to {Type 2 (shared bank), Slot 0, SubIndex 0} (a bag in the shared bank). The branch calls `m_inv.PopItem(from_slot)`, `SaveInventory(NULL, from_slot)`, then `PutItemInInventory(to_slot, item)`. PutItemInInventory (zone/inventory.cpp:1093) is only `m_inv.PutItem` plus a save. None of SwapItem's guards run: the banker-range check (inventory.cpp:1785), the shared-bank checks and NoDrop hack detection (inventory.cpp:1868-1944), lore, bag-in-bag or bag-size checks. Results:
  - (a) NO DROP or attuned items go into the account-wide shared bank and can be taken out on another character;
  - (b) the bank and shared bank work from anywhere in the world, with no banker;
  - (c) an item placed on an occupied slot overwrites the item already there, and a SubIndex beyond the bag's real size hides the item.
- Fix: Turn each pair into a MoveItem_Struct and send it through SwapItem, as the left-click branch already does. At minimum, require both ends to be bag sub-slots of the same kinds of container, require empty destinations, and apply the banker-range and NoDrop/shared-bank checks.

### zonecore-2: Fork migrations take upstream's database version numbers (9331-9335, bots 9056-9057)
- Severity: medium
- Category: config
- Where: common/database/database_update_manifest.h (fork entries 9331 achievement_content, 9332 achievement_state, 9333 account_soulmarks, 9334 neighborhood_polls, 9335 guild_banners); common/version.h:41-42
- Confidence: confirmed
- Trigger: `DatabaseUpdate::UpdateManifest` only considers entries with `version > db_version.version` (database_update.cpp:231). The fork's databases are already at 9335. When upstream ships its own 9329-9335 (origin/master is at 9328) and that work is merged, upstream's migrations are filtered out on every fork database and never run. The two numbering schemes also collide in the source manifest. Feature tables belong in the custom track: `CUSTOM_BINARY_DATABASE_VERSION` is 8 and already has reserved slots 9-11.
- Fix: Move the fork-only migrations (9331-9335, and the fork bots entries if they are not upstream's) into database_update_manifest_custom.h under new custom versions with idempotent checks. Put CURRENT_BINARY_DATABASE_VERSION back to the upstream value, or to whatever upstream PR 9329/9330 came from.

### zonecore-3: A GM's petition checkouts are released on every zone-in, not only after a crash
- Severity: low
- Category: correctness
- Where: zone/client_packet.cpp:660-668 (Client::CompleteConnect) → zone/petitions.cpp:316 (PetitionList::ReleaseCheckouts)
- Confidence: confirmed
- Trigger: A guide checks out a petition (OP_PetitionCheckout), then zones or /gotos the petitioner. CompleteConnect runs in the new zone and calls `ReleaseCheckouts(GetName())`, which sets `ischeckedout = 0`. The guide's later check-in, resolve, delete or log is then silently ignored: those handlers require `pet->CheckedOut()` and the guide as LastGM (client_packet.cpp, HandlePetitionLog / CheckIn / Delete). The comment says the release is only for checkouts "left behind by a previous crashed session", but zoning goes through CompleteConnect too.
- Fix: Release checkouts only on a fresh login, not when the client arrives from a zone change (for example, check the zoning state or `m_pp.zone_change_count`, or have world tell the zone about a new login). OP_Logout and camp already release them.

### zonecore-4: Custom migrations check one object, not the last one, so a partly failed migration is never finished
- Severity: low
- Category: config
- Where: common/database/database_update_manifest_custom.h: v1 (check `house_plot`, the 4th of 9 tables), v2 (`market_item`, 4th of 5), v6 (`find_locations`, 1st of 2), v7 (the `guild_relations.expires_at` ALTER, which runs before 2 CREATEs), v8 (`character_shroud_state`, 7th of ~14 tables)
- Confidence: confirmed
- Trigger: QueryDatabaseMulti runs the statements in order. If one after the checked object fails (disk, permissions, a bad statement), the updater stops and doesn't bump `custom_version`. On the next boot the check sees the object exists and skips the whole entry, so the remaining tables are never created (database_update.cpp:244-283). For example, v8 stops after `character_shroud_state` and `character_shroud_bank` and the `shared_task_monster_*` tables are never created. All the SQL is `CREATE TABLE IF NOT EXISTS` / `ADD COLUMN`, so the entries can safely run again. No destructive SQL was found, and the versions 1-8 match CUSTOM_BINARY_DATABASE_VERSION = 8.
- Fix: Point each `.check` at the last object the entry creates, or split the entries one object each.

### zonecore-5: ClientPatch::SendFullBuffRefresh dereferences GetOwner() without a null check (reachable from OP_TargetMouse)  (cross-check)
- Severity: low
- Category: dos
- Where: zone/client_version.cpp:103 (`sender->IsPet() && sender->GetOwner()->IsClient()`); called from Handle_OP_TargetMouse (client_packet.cpp, the fork replaced the old buff gating with `ClientPatch::SendFullBuffRefresh(nt)`), CompleteConnect and SuspendMinion
- Confidence: likely
- Trigger: `IsPet()` only needs a mob to exist at `ownerid` (mob.h:1091). `GetOwner()` returns nullptr when that mob's PetID isn't this NPC and the NPC isn't a swarm pet (mob.cpp:4534-4547): a reused entity id, or an NPC given an owner by a script while the owner has another pet. A player who targets that NPC crashes the zone. I didn't build a reliable in-game repro.
- Fix: `if (sender->IsPet()) if (Mob* owner = sender->GetOwner(); owner && owner->IsClient())` (the inner block already does this; the outer test defeats it).

### zonecore-6: OP_GuildNameRequest grows a per-client set without bound and answers every packet
- Severity: low
- Category: dos
- Where: zone/client_packet.cpp:9121-9136 (Handle_OP_GuildNameRequest, `std::set<uint32> m_guild_names_sent`, client.h:2303)
- Confidence: confirmed
- Trigger: A ToB client (RoF2 doesn't map the opcode) floods 4-byte packets with distinct guild_ids. Each one is inserted into `m_guild_names_sent` and answered with an OP_GuildRenameGuild, even for guild ids that don't exist. Memory grows with the number of packets for the life of the session.
- Fix: Reply only for ids `guild_mgr` knows (`GuildExists`), and cap the set, or don't track ids that don't exist.

## Protocol check of client.cpp senders against hailstone-client (no mismatches beyond notes)
- OP_AbilityReuseTimer 0x728a {u32 skill, u32 seconds}: matches `decode_skill_reuse_update` (ability_packets.cpp:211, exactly 8 bytes, seconds ≤ INT32_MAX/1000; the server caps it at 2,000,000).
- OP_MercenaryDied 0x038f {u32 suspended_until}: matches `merc_handle_died` (game/mercenary.cpp:296).
- OP_TaskPointsDelta 0x11b4 {i32}: matches `decode_task_points_delta` (task_packets.cpp:449).
- OP_SpawnArc 0x7fff (fling_struct 28 bytes + u32 spawn id): matches `decode_spawn_arc` (directed_motion_packets.cpp:21, 32 bytes).
- OP_LeadershipDelegationDenied 0x0eb4 (8 bytes, reason at +4) and OP_LeadershipInspectNpc 0x4786 (412 bytes): match group_packets.cpp:35 and :53.
- OP_SenseTrapDirection 0x04d6 {f32 y, f32 x}: matches `decode_trap_direction`. OP_OfflineModeRefused 0x5369 (empty): matches.
- OP_RecipeDetails: the trailing big-endian trivial the fork adds is ignored by the client (door_packets.cpp:509), and the buffer has room for it (at most 728 of 775 bytes).
- Soulmark/feedback layouts (456-byte record, 12 records): match soulmark_packets.cpp.
- Note (pre-existing, below the reporting threshold): Client::SetStats/IncStats send the 141-byte IncreaseStat_Struct raw to RoF2 (RoF2 has no ENCODE), but the client's IncreaseStats decoder needs 12 bytes {spawn_id, index, i32 value} (ability_packets.cpp:121). Stat changes from #setstat or quest incstat never update the Hailstone display. The fork's `unknown13 = GetID()` change only helps ToB.
- OP_GroupRename 0x5c24 not being routed in the client is already listed in docs/hailstone-parity.md, so it isn't reported here.

## Cross-cutting pass: fork-added ConnectedOpcodes handlers and size checks
Every fork-added handler checks the size (or reads through a bounds-checked helper) before it reads the body, or it ignores the body:
- Achievements (Compare/Link/Request/Reward/RewardSelection), BuffDefinition, GuildNameRequest, GuildOpenGuildWindow and the GuildBanner* handlers (the `Get<T>` helper checks bounds; HandleKitRequest needs ≥141 bytes and reads at most offset 133).
- Marketplace RequestItems/Ready (no body) and Purchase (≥0x50); Hello/RequestFunding/OpenLink/Ping go to Handle_OP_Ignore.
- Feedback (==1024), PetitionFeedback/PetitionGuide/PetitionBug (==sizeof Petition_Struct), Soulmark Inquiry/Add/Update (exact sizes, every string checked with memchr).
- FellowshipAction (==0x434; the MOTD read is within bounds), FellowshipKitRequest (==8), OfflineMode (no body), MercenaryAssistMode (≥1), MercenaryCallForAssist (no body), ChangeMercName (==), Uptime (no body), DecayCorpse (≥4), BecomePVPPrompt (no body), ExpeditionFindEntrance (==4).
- RaceChangeQuery (no body), RaceChangeConfirm (==16), and the TrophyTribute*/GuildTrophy*/EndGuildTributeMaster handlers (exact sizes; slot index under kPersonalSlots).
- MercenaryTransfer/TransferResult/UpgradeReply (exact sizes), FindLocationInit/FindConnectionsInit (no body), ChatCopyLine (min/max range).
- GuildPeace/GuildWar/GuildPeaceResult/GuildWarResult (len ≥ kBodySize).
- The Shroud*, AltStorage and MonsterMission* handlers (`ReadU32` bounds-checked, plus a minimum size per action).
- The 20 RealEstate* handlers: each Housing:: function checks `len` first; HandleStowPlaced and HandleLeaveRealEstate don't read the body. NeighborhoodPollVote (len ≥13 and == 13+4n, n ≤ kMaxChoices).
- Changed upstream handlers: ItemPreviewRequest reads +0x4c..0x4e of an 80-byte struct that VERIFY_PACKET_LENGTH checks; FindPersonRequest only reads the Kind struct when the size is exactly its size; Camp (ToB) reads only when size ≥4; GuildCreate now requires ≥64.
- No cross-check findings on size validation.

## Checked and clean
- client_packet.cpp handlers:
  - AAAction ToB buy loop (PurchaseAlternateAdvancementRank calls CanPurchase itself);
  - AdventureMerchantSell price fix, AltCurrencySell pro-rata, AugmentItem swap;
  - DuelDecline / RequestDuel accept path, RespawnWindow repeat guard, SenseTraps RoF2 branch;
  - Hide, the Ability-reuse senders, ShopRequest/SendPointsMerchantWindow (ToB), Surname ToB reply, TraderShop null-trader reply, Trader case 20;
  - GuildTributeSaveActiveTributes trophy guard, Logout ToB fast camp;
  - MoveItem / MoveMultipleItems left-click strict-transaction handling, Disarm transaction;
  - every petition handler (QuestTroupe gate, owner check, optimistic UpdatePetition), Soulmark validation and revision-guarded UPDATE (escaped);
  - Feedback (rate limit, text validation).
- client.cpp:
  - Save/SaveAA achievement hooks, SetSkill, ChangeFirstName group rename (escaped SQL);
  - Merc rename helpers, alt-currency persistence plumbing and SendTaskPointsDelta, Fling arc broadcast;
  - MessageString/FilteredMessage rewrite (ShouldGetPacket keeps upstream semantics), CZ MessageString arg splitting (strnlen-bounded).
- inventory.cpp: the persistence-result plumbing in SwapItem, PutItemInInventory, MoveItemToInventory and SetBandolier (strict transaction closed on every path), SummonItem crafter, RemoveNoRent notice.
- entity.cpp: ReKeyClient, GetMob stale-key skip, MobProcess erasure re-seek, SendPetitionToAdmins (strn0cpy), RemovePetitionFromAdmins, ReloadAchievements.
- worldserver.cpp: WorldUptime (size checked, name terminated, break present), ServerOP_Petition (size checked), the achievement wake (size checked), FellowshipUpdate (size checked), deferred UpdateWho, achievement reload messaging.
- tradeskills.cpp (trivial trailer, the crafter name is cleared after SummonItem), bonuses.cpp (spell_id type changes only).
- lua_general.cpp and embparser_api.cpp: only uint16/uint32 → int32 spell_id signature changes. IsValidSpell rejects negative values.
- shareddb.cpp: SaveCursor, SaveInventory and the Delete* slot functions now fail the strict transaction or return false correctly. Placeable and PowerSourceCapacity are loaded from existing upstream `items` columns.
- item_data.h: two fields added to ItemData. The shared memory items file has no size or version header (upstream design), so `shared_memory` must be rerun after every ItemData change. The parity doc says it was regenerated.
- ruletypes.h: all 67 new rules are read with the macro that matches their type (RuleB/I/R/S), and every rule is used. The defaults turn Marketplace (currency 19), Housing, Fellowship and Achievements on; TrophyTribute and Shrouds are off.
- database_update_manifest_custom.h: no DROP, DELETE, TRUNCATE or UPDATE; ALTERs only add columns; versions 1-8 match CUSTOM_BINARY_DATABASE_VERSION.
