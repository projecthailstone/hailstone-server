# Audit: achieve (achievements and Select Reward)

Server `hailstorm` @ d89f58d1f. Client: hailstone-client `src/net/reward_packets.cpp`, `src/net/achievement_packets.cpp`, `src/net/game_connection_rewards.cpp`, `src/net/player_packets.cpp`.

No critical or high findings. The claim path is well defended: ownership checks, option-in-set checks, a durable selection lock and a per-entry delivery ledger. I found no way to claim twice, claim an option that wasn't offered, or get a grant for an achievement or task the player hasn't completed. All raw SQL in scope is numeric-only. The only string interpolations are constant `last_error` literals, plus one `database.Escape` call.

### achieve-1: Reward claim (action 3) has no rate limit; a claim that can never succeed costs about 15 DB queries per packet
- Severity: medium
- Category: dos
- Where: zone/reward_selection.cpp:430-466 (ClientRewardSelection::HandlePacket; only actions 4/5/6 and 1 are rate-limited), zone/client_packet.cpp:2321-2365 (HandleRewardSelectionPacket, after-claim restores), zone/client_achievements.cpp:2859-3005 (ClaimReward), zone/task_client_state.cpp ClaimRewardSelection
- Confidence: confirmed
- Trigger: complete any achievement (or METHODSELECT task) whose selectable option contains a LORE item, and keep one copy of that item. `SummonItem` returns false on the lore conflict (zone/inventory.cpp:236-246). `GrantReward` reports RetryableFailure, the selection goes to status 2, and the after-claim `RestorePendingRewardSelection` reopens the same tab right away. `claim_in_flight` clears synchronously, so the client can resend `{3, pending, set, wire_option, 0}` (20 bytes) as fast as it likes. Each packet costs:
  - the claim itself: INSERT IGNORE, SELECT and UPDATE on the selection row;
  - per reward entry: INSERT IGNORE, SELECT, UPDATE, then the status-2 UPDATE;
  - the finalizing UPDATE;
  - the task restore: 2 UPDATEs and a SELECT;
  - the achievement restore: 2 UPDATEs and a SELECT;
  - a red chat message.
  The 500 ms gate on action 6 (Pending) shows these restores were meant to be throttled. The claim path skips that gate.
- Fix: put claims behind a per-channel rate limit too, or reuse `request_rate_limit`. Also consider not reopening a tab in the same tick after a RetryableFailure.

### achieve-2: Every inventory change re-reads all inventory, shared bank and keyring rows from the DB, even when no OwnItem achievement is left to earn
- Severity: low
- Category: dos
- Where: zone/client_achievements.cpp:3295-3316 (Client::FlushAchievementInventoryUpdate) -> 1459-1467 (ProcessEvent, OwnItem branch) -> 184-395 (GetOwnedItemCounts); the flag is set by about 20 hooks in zone/inventory.cpp (e.g. 850, 1035, 2034, 2743, 2862)
- Confidence: confirmed
- Trigger: once content has any OwnItem criterion, each tick after any item move or summon runs 3 SELECTs: `inventory` across all possession, bag and bank ranges, `sharedbank`, and `keyring`. It then calls `database.GetItem` once per row. Moves are coalesced per Client::Process tick, so a client spamming OP_MoveItem gets one full reconciliation per tick.
  - The periodic path checks `NeedsOwnershipReconciliation()` (client_achievements.cpp:3136) and turns itself off once every OwnItem achievement is complete.
  - The foreground flush has no such check, so it keeps reconciling forever for characters that have finished them all.
- Fix: in FlushAchievementInventoryUpdate, or at the top of the OwnItem branch, skip `GetOwnedItemCounts` when `!NeedsOwnershipReconciliation()`. A minimum interval between foreground reconciliations would also help.

### achieve-3: The claimable-reward bulk packet has no tab cap; the client rejects the whole packet past 256 tabs or 4096 options
- Severity: low
- Category: protocol
- Where: server zone/client_achievements.cpp:2777-2856 (RestorePendingRewardSelection builds a tab for every completed, unclaimed achievement reward set, uncapped), zone/task_client_state.cpp RestorePendingRewardSelection (`LIMIT 100` tasks), zone/reward_selection.cpp:279-321 (Open merges both lists), common/achievements.cpp:618-635 (SerializeRewardDisplays). Client src/net/reward_packets.cpp:132-137 and src/net/reward_packets.h:80 (`kMaxRewardTabs = 256`, `kMaxRewardOptions = 4096` summed over all tabs)
- Confidence: confirmed (both sides read; the trigger depends on content)
- Trigger: a character can reach more than 256 unclaimed tabs: up to 100 task occurrences (a repeatable METHODSELECT task completed repeatedly without claiming) plus 157 or more completed achievements with selectable sets. The same happens with enough options summed across tabs. The client throws `invalid reward tab count` or `reward collection exceeds its bounds` and drops the whole action-7 packet. From then on, the player can never see or claim any pending reward until enough are removed by other means.
- Fix: cap the combined claimable list on the server, for example at 256 tabs and 4096 total options, in Open or SendSessions. Show the rest after earlier tabs are claimed.

## Checked and clean
- Reward claim authorization:
  - `ResolveClaim` requires the session, `pending_reward_id`, `reward_set_id` and a non-common `wire_option_id` taken from the server-side snapshot.
  - The achievement `ClaimReward` re-resolves the option from the live manager set and requires `HasCompleted`.
  - The task `ClaimRewardSelection` requires a `character_task_reward_selections` row owned by the character (by `pending_reward_id` and `character_id`) with a matching task, occurrence and set. It also re-checks that the live rewards match the snapshot, entry by entry.
- Double claim, replay and race:
  - The selection lock is a conditional UPDATE (`selected_option_id=0 AND status=0` or the same option with status=2).
  - Status 1 short-circuits with no grant.
  - The per-entry ledgers (`character_achievement_rewards`, `character_task_rewards`) skip delivered entries and quarantine in-flight ones as ambiguous.
  - Interrupted recovery on action 6 and on login is ledger-safe.
  - Claims are synchronous on the zone thread.
  - Changing a content reward set can't open a second claim: Restore and SendRewardDisplay refuse when a persisted row has a different set.
- Task occurrence tokens: REPLACE on accept, EnsureTaskRewardInstance at completion, deletion on RemoveTask. A METHODSELECT shared task fails closed (`has_reward_selection` is false, so RewardTask returns false). Non-RoF2 clients can neither be offered nor accept METHODSELECT tasks.
- GrantReward overflow guards for coin, AA, alternate currency, item charges and XP.
- Item inspect (action 1):
  - The item must match an entry in the session.
  - `InternalSerializedItem_Struct` holds a raw pointer, but `FastQueuePacket` with the default `CLIENT_CONNECTINGALL` encodes synchronously, so the pointer is still valid.
  - The RoF2 encoder validates the item.
- Client→server packet sizes:
  - Select Reward: actions 4 and 5 are 8 bytes, 6 is 4, 1 and 3 are 20, and lane gating matches the client encoders.
  - OP_AchievementCompareRequest is 8 bytes.
  - OP_AchievementRequest is 0 or 1 byte (0x30).
  - OP_AchievementLinkRequest has an exact size computed from the definition.
- Server→client layouts, compared field by field with the client decoders:
  - reward set, option and entry records for wire types 0/1/2/3/5/11, the action 0/7 headers and the claim reply;
  - the definitions catalog (zlib, root parent 0xFFFFFFFF, association PK prevents duplicates);
  - dense and incremental state, progress (20-byte records), snapshot, comparison and the earned link string.
- `SerializeReward*` can throw, but `ValidateSession` and `AssignWireOptionIds` guarantee the throw conditions never occur.
- Achievement reload: a failed state load resets `m_achievement_state`, so `m_states` never indexes a stale snapshot. `SendRewardDisplay` and the comparison paths bounds-check indexes.
- Cross-zone state updates:
  - world/achievement_state_update_manager.cpp: numeric SQL only; the retry queue is capped at 1024 and the scan batch at 256.
  - zone/achievement_state_updates.cpp validates definitions and components before sending.
  - The zone drain claims rows with a lease and an attempt-count token, and escapes `last_error`.
- Quest APIs (lua_client.cpp and perl_client.cpp Achievement* calls): null-safe, component type at most 2, shared-task id taken from the client's own task.
- `#achievement` requires GMLeadAdmin and uses numeric parsing.
- Hand-written content repositories (achievement_*, reward_*): BaseSelect loads only.
- Kill and loot hooks: loot counts only NPC corpses (corpse.cpp:1713); kill credit uses `GetRaidOrGroupOrSelf`, the same as upstream merit.
- No committed secrets found in this area.
