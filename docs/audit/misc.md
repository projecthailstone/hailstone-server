# Audit: misc (hailstorm @ d89f58d1f)

### misc-1: Chat copy relays player text cross-zone as a printf format string, so a '%' crashes the GM's zone
- Severity: high
- Category: memory
- Where: zone/chat_copy.cpp:155 (Client::Handle_OP_ChatCopyLine) -> zone/worldserver.cpp:540 (ServerOP_EmoteMessage handler, `client->Message(sem->type, (char*)sem->message)`)
- Confidence: confirmed
- Trigger: a GM runs `#chatcopy Player`, the player accepts, and the GM is in a different zone from the player. The player types any chat line containing a conversion, e.g. `100% sure` (`% s` is a valid `%s` with the space flag) or `%s%s%s%n`. Hailstone copies the raw text (it calls `decode_chat_percents` first, so the '%' is kept as is: hailstone-client src/net/game_connection_social.cpp:718). The originating zone formats it once, safely, with `"%s"` into the ServerEmoteMessage. The GM's zone then calls `Client::Message(type, message)`, which runs `vsnprintf(buffer, 4096, message, argptr)` (zone/client.cpp:1796) with no arguments. That reads wild pointers off the stack and segfaults the GM's zone process. `%n` writes memory unless FORTIFY aborts. The copied player can do this at will, and innocent players will trigger it too. The same-zone path (line 149) uses `"%s"` and is safe. Fellowship code already doubles '%' for this exact reason (zone/fellowship.cpp:634-635 and 1191-1199); chat copy doesn't.
- Fix: double every '%' in `line` before calling SendEmoteMessage, as TellCampsiteToMembers does. Better, make the named-recipient branch of the ServerOP_EmoteMessage handler call `client->Message(sem->type, "%s", msg)`.

### misc-2: Chat copy shows lines the player received as if the player sent them
- Severity: medium
- Category: protocol
- Where: zone/chat_copy.cpp:141-144 (Client::Handle_OP_ChatCopyLine)
- Confidence: confirmed
- Trigger: Hailstone sends 0x225b for the player's outgoing lines (game_connection_social.cpp:717-718, send_channel) and also for every channel message the player receives (game_connection_social.cpp:1195, after the incoming line is processed, with `m.sender` = the other speaker). The server throws away the sender field ("The sender is this client, whatever the line says") and formats every line as `[Chat copy] <copied player> -> <target> (Tell): text`. A tell that Bob sends to the player reaches the GM as if the player had said it. This misleads the GM about who said what, which is the whole point of the feature. The header comment at chat_copy.cpp:8-10 ("one of the player's own outgoing lines") doesn't match the client.
- Fix: read the sender field at +128. When it isn't this client's name, label the line as received (e.g. `<sender> -> <player>`), or check it against the player's name and drop lines the server can't attribute. Don't print a client-asserted sender as fact without saying so.

### misc-3: Chat copy's "only while the GM keeps his status" check isn't enforced across zones
- Severity: low
- Category: authz
- Where: zone/chat_copy.cpp:154-155; world/zonelist.cpp:576-589 (ZSList::SendEmoteMessageRaw); zone/worldserver.cpp:535-545
- Confidence: confirmed
- Trigger: when the GM is in another zone, the line goes out as ServerOP_EmoteMessage with `to` = the GM's name and `minstatus` = the status the GM had when he asked. World's `FindByName(to)` looks up zone short names, not characters, so the packet goes to every zone with GMs. The receiving zone matches `to` against a client name and calls `Message` without ever comparing `sem->minstatus` with that client's Admin(). A GM who is demoted, or loses status, keeps receiving the player's chat (including private tells) cross-zone until the player zones. The comment at line 154 claims the opposite. The copy also outlives the GM's session; nothing clears it when the GM logs off.
- Fix: in the named-client branch, drop the message when `client->Admin() < sem->minstatus`. Better, route chat copy through its own ServerOP that checks status at delivery.

### misc-4: Fellowship, trophy opt-out and uptime handlers do DB writes and fan-out broadcasts per packet, with no throttle
- Severity: low
- Category: dos
- Where: zone/fellowship.cpp:1149-1178 (ToggleXPShare, any member), 1118-1144 (SetMotd, leader); zone/trophy_tribute.cpp:857-900 (Handle_OP_GuildTrophyOptInOut, any guild member for himself); zone/client_packet.cpp:15541 (Handle_OP_Uptime)
- Confidence: confirmed
- Trigger: any fellowship member can spam action 12 (0x434 bytes) naming himself. Each packet does several SELECTs and an UPDATE, sends the 2564-byte roster to every member in the zone, and sends ServerOP_FellowshipUpdate, which makes every other zone reload and resend the roster. Spamming 0x02bc with one's own name does an INSERT ... ON DUPLICATE KEY, a world relay to every zone with guild members, and an OP_GuildOptInOut broadcast to the whole guild per packet. /uptime makes a world round-trip per packet.
- Fix: add a per-client cooldown (e.g. 1 s) on these actions, or skip the write and broadcast when the value doesn't change.

### misc-5: Mercenary "call for assist" sends the merc after the owner's target anywhere in the zone
- Severity: low
- Category: correctness
- Where: zone/client_packet.cpp:15505-15514 (Client::Handle_OP_MercenaryCallForAssist)
- Confidence: confirmed
- Trigger: the owner targets an NPC across the zone (no range check on the target) and sends 0x7e6f. `merc->AddToHateList(target, 1)` runs with no distance check. Auto-assist in Merc::CheckHateList (zone/merc.cpp:2081-2083) limits this to `Mercs:AggroRadius`. The player can use the merc as a remote puller, sending it across the zone to engage mobs far from the group.
- Fix: apply the same AggroRadius / AggroRadiusPuller distance check (and group / owner-target checks) as CheckHateList before adding hate.

## Checked and clean

- **Merc transfer (zone/merc_transfer.cpp):**
  - The owner spawn id is checked against the sender.
  - Group membership, range, resting, slots and template are checked again on accept.
  - Ownership is checked in the DB (`OwnerCharacterID`) before the move.
  - The offer is erased on the first answer, so it can't be accepted twice.
  - The answer must match the open offer's ids and merc id.
  - Merc::Depop doesn't save again, so the old owner can't be written back.
  - The upgrade reply checks the echoed 16-byte head and the merc id.
  - Sizes match the client (28 / 120). Result-code order is a known open item.
- **Merc rename 0x36db:** fixed size 132, terminated, grant-gated, name filter (alpha, 4-15, IsNameUsed).
- **Assist mode 0x0b72:** a 1-byte flag only.
- **Merc.cpp fork changes:** the assist gate, int32 spell ids and the death notice.
- **Race change (zone/race_change.cpp):**
  - Grant or rule checked on query and confirm.
  - Race, deity and start zone must match a `char_create_combinations` row for the player's class and expansions.
  - Illusion refused.
  - Grant consumed.
  - Race-restricted gear stops giving bonuses because bonuses.cpp checks `IsEquipable(GetBaseRace())`.
  - The byte-12 city mismatch is already known.
- **Trophy tribute, zone and world:**
  - Slot index bounds-checked.
  - A slot can only change to its own benefit at or below its max tier, while inactive.
  - Costs come from DB tiers and are compared with tribute points before the debit.
  - The guild handlers check GUILD_ACTION permission in the zone; world checks the edit lock owner, the inactive state and tier validity again.
  - New benefits reset the paid period.
  - Favor is debited only in world.
  - The opt-out of another member needs CHANGE_FOR_OTHERS and the same guild.
  - The SQL name lookup is escaped.
  - Layouts match the client (84/12/4/52/80/68 bytes and the catalog).
  - The tribute.cpp changes (trophy ids skipped in ChangeTributeSettings; the ToB trailer pointers are encoded synchronously because the default CLIENT_CONNECTINGALL doesn't defer the packet) are fine. So is #trophytribute.
- **Fellowship (fellowship.cpp, fellowship_vitality.cpp):**
  - Every action reloads membership from the DB.
  - Leader checks on remove, promote, disband and MOTD; LeaderOnlyInvite.
  - Accept needs a server-side pending invite.
  - The roster is counted under a row lock.
  - The camp builder alone can destroy the camp.
  - Instanced camps are blocked by default.
  - MOTD is NUL-clamped and escaped.
  - /fsay and CZ messages escape '%'.
  - Packet layouts (0x434 invite / action, 2564-byte roster, 28-byte vitality) match the client.
- **Decay corpse 0x7d50:** own player corpse only (char id), and only when empty.
- **PvP prompt reply 0x3588:** only within 30 s of a server prompt, once.
- **Uptime and ServerOP_WorldUptime:** size checked on both sides; the 8-byte reply matches the client.
- **Delegate ability:** leader and member checks; RoF2 delegation rank, toggle and deny reasons.
- **Leadership NPC inspect:** 412-byte struct, slots capped at 97.
- **Guild create:** strnlen(64) ≤ 60, alpha only, the existing gates.
- **Ability reuse timer:** never skill 0, seconds within the client's limit.
- **zone/client_hailstone_notices.cpp senders:** fixed fields NUL-padded, buffers zeroed.
- **zone/item_notices.cpp:** power clamped to capacity, crafter name `^`-free, 12/4/8+n layouts.
- **zone/find_locations.cpp:**
  - Catalog and connections are bounded by kMaxFindRows.
  - Kind 7 point checked as finite.
  - Guide size capped at 4 MiB.
  - Zone name escaped.
- **zone/first_use.cpp:** layout matches the client decoder (22- and 13-byte skips, the 45-byte minimum).
- **mob.cpp, spell_effects.cpp and client_process.cpp small-b:**
  - Gravity 0x7900/0x5688 sent only to the affected RoF2 client.
  - Body-type 8-byte packet.
  - SpawnArc 32 bytes.
  - CompleteCamp refactor.
- **world/client.cpp:** the refusal packets are empty and queued before Close.
