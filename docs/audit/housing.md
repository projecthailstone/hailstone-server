# Audit: housing (housing, neighborhoods, guild war, guild banner, marketplace, petitions)

Server `hailstorm` @ d89f58d1f. Client: hailstone-client src/net/real_estate_packets.*, game_connection_real_estate.cpp, game_connection_player.cpp, social_packets.cpp, marketplace_packets.cpp, guild_banner_packets.cpp, neighborhood_poll_packets.cpp, petition_packets.cpp.

### housing-1: A stale plot transfer offer survives the sale and lets the recipient take a later buyer's plot, with its escrow and items
- Severity: high
- Category: economy / authz
- Where: zone/housing.cpp:1831 (HandleTransfer: `g_pending_transfers[plot_id] = to->CharacterID()`), 1854-1884 (HandleTransferAccept), 1745-1775 (HandleMoveOut), 1955-1968 (OnClientDisconnect)
- Confidence: confirmed
- Trigger: A owns plot P and offers it on 0x507f to his alt B, who is in the same zone and does not answer. The map stores only plot to recipient. It records no offerer and no expiry. A then sells P on 0x792c and gets the escrow back. HandleMoveOut never clears `g_pending_transfers`. Victim C buys P; HandlePurchase takes any plot id from any zone. C pays the price, deposits escrow and places furniture. B, still in the zone process, sends 0x5a63 with +0xb9 = 1. The accept checks only that the recipient matches and that `plot.owner_type == 4`. It then runs `UPDATE ... WHERE owner_type = 4 AND owner_id = <current owner, C>`, so P moves to B. B can withdraw C's escrow (owner = HousePerm_All) and take back every tradeable item C placed. C's NO DROP items are stuck, because only the placer may take them and C no longer has access. OnClientDisconnect only drops entries where the leaving character is the recipient, so the offer lasts as long as B stays in the zone.
- Fix: Store the offerer's character id (and an expiry) with the pending offer, and require `owner_id = offerer` in the accept UPDATE. Also erase any offer for the plot on sale, transfer and purchase.

### housing-2: A plot transfer can only be accepted if the recipient's client already holds the plot's record; otherwise it is silently treated as a decline
- Severity: medium
- Category: protocol
- Where: zone/housing.cpp:1821-1831 (HandleTransfer sends only the 0xbc offer), 1844-1849 (body[0xb9] == 0 counts as a decline and erases the offer). Client: src/net/game_connection_player.cpp:660-671
- Confidence: likely (the client side is confirmed; whether the recipient happens to hold the record depends on where they have stood)
- Trigger: The client writes the answer into +0xb9 only `if (real_estate_.record(re))`. Otherwise it sends the body back unchanged, with +0xb9 = 0. The server sends the recipient no 0x63fd/0x6fd0 record before the offer. A recipient who never stood on or clicked that plot therefore declines automatically, even when they click Yes.
- Fix: Send the plot's record (SendRecord with OP_RealEstateRecordUpdate) to the recipient just before the 0x5a63 offer.

### housing-3: One guild officer can take a guild plot's whole escrow as personal coin
- Severity: medium
- Category: authz / economy
- Where: zone/housing.cpp:743-748 (IsOwner: any member whose rank has GUILD_ACTION_REAL_ESTATE_GUILD_PLOT_SELL), 1754-1756 (HandleMoveOut refunds `escrow_balance` with `AddMoneyToPP` to the seller), 2118-2143 (escrow withdraw, action 1/7, gated only on HousePerm_WithdrawUpkeep, which IsOwner grants)
- Confidence: confirmed
- Trigger: Members fund a guild plot's escrow. Anyone may deposit (action 0/3/4 have no grant check), and the starter escrow comes out of the buyer's price. Any officer with the plot-sell permission sends 0x2aa6 action 7 (withdraw all), or sells the plot on 0x792c, and the whole balance goes into that officer's own inventory.
- Fix: For owner_type 8, send the escrow to the guild bank or tribute, or require the guild leader, or disallow coin withdrawal from guild plots.

### housing-4: The Opt Out toggle switches off upkeep permanently at no cost (rule on by default), and the starter escrow can be withdrawn at once
- Severity: medium
- Category: economy
- Where: common/ruletypes.h:1227 (`Housing:OptOutSuspendsUpkeep` default true); zone/housing.cpp:572-578 (ReconcileUpkeep skips billing and clears expiry), 1925-1951 (HandleOptOut: any owner, any time), 1680-1687 (starter escrow = min(7 days upkeep, price)), 2118-2146 (withdraw)
- Confidence: confirmed
- Trigger: Right after buying, the owner sends 0x6573 {plot, 1}. From then on the plot is never billed and never expires. Opting out has no downside: placing, storing and the other handlers do not look at opt_out. The owner can also withdraw the starter escrow (action 7) straight away, which refunds up to 7 days of upkeep from the purchase price. Upkeep as a coin sink and the expiry mechanism are therefore both optional for every player.
- Fix: Default the rule to off, or give opting out a cost or restriction (for example, no placing while opted out). Make the starter escrow non-withdrawable, or don't take it out of the price.

### housing-5: A plot owner can send any named player to bind whenever they come within 150 units of the lot, even outside it
- Severity: medium
- Category: authz
- Where: zone/housing.cpp:1455-1474 (UpdateOccupancy: the nearest lot within `Housing:PlotRadius` = 150 counts as standing on it), 1492-1496 (`GoToBind()` when Enter is missing), 2019-2028 / 2055-2060 (HandleSaveAccess accepts any character name with any group), 726 (group 6 grants 0)
- Confidence: confirmed
- Trigger: The owner saves access on 0x3146 with the victim's name in group 6, which grants nothing. Each second, UpdateOccupancy picks the nearest lot within 150 units, even when the player is not inside the lot's volume. If that lot is the owner's, the victim loses Enter and is sent to bind. That happens every time they walk the street past it, and permanently if the neighborhood's zone-in or safe point is within the radius. In the other direction, unlisted visitors always get the Enter floor (line 801), so an owner who sets group 0 (Everyone) to no Enter changes nothing.
- Fix: Deny entry only inside the lot's volume (PointInVolume), and push the player out of the lot instead of sending them to bind. Apply the group 0 mask to unlisted visitors.

### housing-6: A non-owner manager can add Owner's Club rows that bypass the "not more than you hold" check
- Severity: low
- Category: authz
- Where: zone/housing.cpp:2019-2022 (clubs collected), 2031-2053 (the non-owner check covers groups and people, not clubs), 2067-2072 (clubs inserted)
- Confidence: confirmed
- Trigger: A character the owner gave a custom group with Manage but without, for example, WithdrawUpkeep saves access with the club `_Guild<own rank>` or `_Fellowship` mapped to group 5 (0x1FFF). If they are in the owner's guild or fellowship, EffectiveGrant (777-797) now gives them everything, including escrow withdrawal. With the default masks, Trustee already holds Withdraw, so this only matters with custom masks.
- Fix: Apply the same `new_masks[group] & ~own` check to club rows in the non-owner branch.

### housing-7: The object menu spawns a housing NPC for any plot's object, in whatever zone the requester is in
- Severity: low
- Category: authz / dos
- Where: zone/housing.cpp:2432-2451 (HandleObjectMenu: LoadObject(object_id, estate) with no zone or plot check, then EnsureNpc), 1106-1125 (EnsureNpc spawns at the row's coordinates in the current zone)
- Confidence: confirmed (needs rows in `house_npc_item`, which ships empty)
- Trigger: A 0x21ec request naming the estate and object id of a placed NPC item from another neighborhood spawns that npc_types row (for example a banker or merchant) in the requester's zone, at that plot's coordinates. One spawn per object per zone. Separately, a killed housing NPC is spawned again by the next zone-in (1432-1434).
- Fix: Require the estate to be one of ZonePlots() before LoadObject/EnsureNpc, as HandleInspect does.

### housing-8: Place confirm doesn't check again that the bag is empty, so the bag's contents are deleted
- Severity: low
- Category: correctness
- Where: zone/housing.cpp:2560 (the empty-bag check happens only in HandlePlaceRequest), 2663-2697 (HandlePlaceConfirm: captures the bag alone, then `DeleteItemInInventory(slot, 0)`)
- Confidence: confirmed
- Trigger: A player puts items into a placeable bag between 0x626e and 0x711a. The row stores only the bag, and the bag's contents are destroyed. This loses items (self-harm), it does not duplicate them.
- Fix: Repeat the IsClassBag/GetTotalItemCount and evolving checks at confirm.

### housing-9: Swap houses moves an object to another plot without checking capacity, and keeps its old coordinates
- Severity: low
- Category: correctness
- Where: zone/housing.cpp:2923-2963 (HandleSwapHouses)
- Confidence: confirmed
- Trigger: The owner of two plots sends 0x21ba. The row's `real_estate_id` changes, but `x/y/z/stored_in` don't, and the target's capacity is not checked. The target plot can exceed its capacity, and a placed object ends up outside the target lot, possibly at a point in another zone. An anchor moved this way teleports people to the source coordinates inside the target zone (CastAnchor 3137-3140). The target zone's clients get no 0x1045.
- Fix: Check the target's capacity, set `stored_in = 3` on the move (or require it to be stored already), and despawn the NPC.

### housing-10: Pack crate changes every row without telling clients or spawning NPCs; unpacking places shed items at stale coordinates
- Severity: low
- Category: correctness
- Where: zone/housing.cpp:2989-2997 (HandlePackCrate)
- Confidence: confirmed
- Trigger: 0x613d {1} sets every placed object to stored with no 0x2a9e and no DespawnNpc. 0x613d {0} sets every shed item to placed, without a volume check or 0x1045. Items stored from inventory have x/y/z = 0, so they come out at the zone origin on the next zone-in.
- Fix: Run the same per-row path as HandleStowPlaced (broadcast and despawn). Leave unpacking out until crates are ported.

### housing-11: Plot-id and travel handlers work from anywhere
- Severity: low
- Category: authz
- Where: zone/housing.cpp:1536-1546 (HandlePurchase loads any plot id, with no zone or standing check), 2368-2411 (HandleTravel: any plot or neighborhood id moves the player there from any zone, with only `GetAggroCount() > 0` checked)
- Confidence: confirmed
- Trigger: A 0x218c {neighborhood id} from deep in a dungeon (not on any NPC's hate list) zones the player to that neighborhood's safe point. It works as a free evacuation or teleport. Purchases of a plot in a zone the buyer isn't in also work (this is what housing-1 relies on).
- Fix: Require a neighborhood zone (or the neighborhood window context) and a cooldown for travel. Require the buyer to be in the plot's zone for purchase.

### housing-12: The NO DROP and lore checks on taking an item back cover only the base item, not its augments
- Severity: low
- Category: authz
- Where: zone/housing.cpp:2840 (NoDrop/attuned check on `item` only), 2845 (CheckLoreConflict on the base item); augments are restored by BuildRowItem 964-966
- Confidence: likely (needs a placeable, tradeable item with an augment slot)
- Trigger: Player A places a tradeable placeable item that holds a NO DROP augment, on a plot where player B has RemoveItem. B takes it back on 0x2036 and receives the NO DROP augment. Lore augments are not checked against B's inventory either.
- Fix: Use the item instance's IsDroppable (which also checks augments) and the lore check for each augment.

### housing-13: Accepting a transfer ignores the recipient's plot cap
- Severity: low
- Category: correctness
- Where: zone/housing.cpp:1879-1889 (HandleTransferAccept); compare 1593-1599 (HandlePurchase checks `Housing:MaxPlotsPerCharacter`)
- Confidence: confirmed
- Trigger: Characters holding the maximum number of plots can receive more through 0x507f/0x5a63 between alts.
- Fix: Apply the MaxPlotsPerCharacter count in the accept before the UPDATE.

### housing-14: The transfer offer leaves the offerer's name blank in the client's prompt
- Severity: low
- Category: protocol
- Where: zone/housing.cpp:1823-1827 (name written at +0x6c only). Client: src/net/game_connection_real_estate.cpp:274-288 (eqstr 7636 "%1 from %2", where %2 = `text0c`, the text at +0x0c)
- Confidence: confirmed
- Trigger: Every offer shows "Do you wish to accept <estate> from ?".
- Fix: Also write the requester's name at +0x0c.

### housing-15: Guild banner kits are never used up, and each plant writes to the DB and broadcasts to the whole zone
- Severity: low
- Category: economy / dos
- Where: zone/guild_banner.cpp:338-410 (HandlePlant: `CountItem(kit_id)` only; REPLACE plus upsert, then BroadcastPlanted to every client in the zone)
- Confidence: confirmed
- Trigger: A member with GUILD_ACTION_BANNER_PLANT and one kit can plant in any zone any number of times, keeping the kit each time. Spamming 0x(GuildBannerPlant) causes 2 DB writes and a zone-wide packet per request.
- Fix: Consume the kit for a new plant (or check its charges), restrict which zones allow banners, and rate-limit planting.

## Protocol cross-check (server vs Hailstone client), no mismatch found
- 0x2698 catalog (definitions + cost sets), 0x6fd0/0x63fd record, 0x2691 replies (form B record, plot list target 4, neighborhood list target 1, members target 2), 0x49df areas (88-byte rows), 0x1045 placed item (7-dword tail), 0x626e place reply (7-byte index, codes n+1), 0x485d access (7 groups), 0x2aa7 owned list, 0x76c6 toggle (0x6c bytes, byte 0x68), 0x21ea NPC item, 0x2a9e remove, 0x21ec menu (768 bytes), 0x7bb1 anchor offer and 84-byte accept, 0x1228 / 0x66bf / 0x68ba dwords, 0x45be u8 ack, 0x087f content feed (rof2.cpp encoder, f08[7] matches counters[7]).
- C→S: 0x45be / 0x792c / 0x507f / 0x5a63 (0xbc), 0x2aa6 escrow (cstrings then n × 16), 0x3146, 0x2691 (0xe0), 0x218c, 0x626e (60), 0x711a (0x60), 0x3424 (48), 0x2036 (44), 0x21ba (24, fields at +8), 0x613d, 0x58c7, 0x6573: server size checks and offsets agree.
- Guild war/peace 0x1ffb/0x67e3/0x6718/0x2f3e (140 bytes) and 0x1d3c neighborhood created (132): agree.
- Marketplace 0x1e9f catalog (u8 tail `u2114`), 0x77a7 states, 0x4b7f wallet, 0x0a37 result, 0x4a74 purchase (0x50): agree.
- Guild banner status (188), kit list (16 + 137n), token, kit request (141+), save (24), plant (82), remove (8+): agree.
- Neighborhood poll catalog, labels, eligibility, results, receipts, vote (13 + 4n): agree.
- Petition reminder 0x0dd4 (NUL-terminated, at most 1024): agrees.

## Checked and clean
- housing.cpp memory safety: every handler checks the length before ReadU32/ParseKey/memcpy (Purchase 0xB4, MoveOut 4, Transfer/Accept 0xbc, OptOut 8, SaveAccess bounded loop with nlen ≤ 64, Escrow cstring skip bounded, ObjectMenu 0x28/0x2F8, Place 0x28, Confirm 0x48, ItemMove 0x30, ToInventory 0x11/0x28, SwapHouses 24, Inspect 8, AnchorAccept 84). No unterminated strings reach SQL; all string SQL uses Strings::Escape; numeric ids are formatted as integers.
- Item placement and storage dupe paths: row written before the item is consumed (a failure leaves a copy, never a dupe); take-back deletes the row with a RowsAffected == 1 check before giving the item; give-back uses TryStacking/PushItemOnCursor with the remaining charges (no partial-merge dupe); placement sessions are keyed by character and checked again by serial and item id at confirm; the content feed and inspect only encode while the client is CLIENT_CONNECTED (no use-after-free through deferred packets).
- The Trader/real-estate flow: housing actions need StandingPlot in a neighborhood zone; trader lookups are by serial and fail cleanly when the item is gone; trade-window slots are not searched by FindBySerial.
- Purchase reserve-then-charge with rollback; MoveOut clears with an escrow-equality guard; escrow withdraw is atomic (`escrow_balance >= n`); deposit amount capped at 0x7FFFFFFF × coin multiplier.
- Guild rank checks: guild plot buy (BUY), sell (SELL), writ (BUY, one neighborhood per guild), war/peace (GUILD_LEADER on request and answer, offer keyed by the answering leader with a 15 s expiry), banner save/plant/remove (their own actions, remove limited to the member's own guild).
- zone/guild_war.cpp, common/repositories/guild_relations_repository.h, world/zoneserver.cpp ServerOP_HousingGuildRelay (exact size check, routes by CLE, bounces a -5 for an offline target; requester guild and days are set by the server before relaying), zone/worldserver.cpp relay case.
- zone/neighborhood_poll.cpp (vote size 13 + 4n, n ≤ 512, choice validated against the poll, answer limit enforced).
- zone/marketplace.cpp (price and quantity server-side, quantity ≤ 10 / max_qty, funds, lore and room checked before charging, partial-delivery refund). Note: `-static_cast<int>(total)` would wrap only for a price × quantity above 2^31, which needs an admin-set price and a balance that large.
- zone/petitions.cpp and the petition handlers (status-gated, checkout ownership enforced in SQL, strn0cpy into fixed buffers, escape buffers sized 2n+1).
- Housing migrations (custom 1, 3, 7): keys and unique constraints are consistent with the code's queries.
