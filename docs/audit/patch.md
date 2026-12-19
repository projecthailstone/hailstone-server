# Audit: patch (client patch translation layer)

Base used for "fork-only": `git merge-base origin/develop-v2 hailstorm` = 2540b5e05. Relative to that, the fork changed only rof2.cpp, rof2_structs.h, rof2_limits.h, rof2_ops.h and eq_packet_structs.h. TOB (tob*.cpp/h), the titanium.cpp changes, common/patches/client_version.* and zone/client_version.* all come from upstream develop-v2 (KimLS / dannuic / straps-eq PRs #5067-#5128), so findings there are marked upstream.

TOB reachability: TOB::Register (tob.cpp:195-230) registers both a world and a zone signature from /server/assets/patches/patch_TOB.conf. That file is present in the live container, and RegisterAllPatches (patches.cpp:30-38) registers all seven patches. The loginserver also opens a TOB listener on 15900; compose doesn't publish that port. World:SupportedClients = `Titanium,SoF,SoD,UF,RoF,RoF2` stops a TOB client at character select (world/client.cpp:523-535), but nothing in zone checks the version. So any TOB, Titanium, SoF, SoD, UF or RoF decoder runs on a zone port (7000-7099/udp, published on the LAN) for anyone who sends a matching first packet. See patch-4 and patch-5.

### patch-1: OP_ChannelMessage decoders: stack overflow, and a null dereference on an empty packet (zone crash, before login)
- Severity: critical
- Category: memory
- Where: common/patches/rof2.cpp:5904-5940 (DECODE(OP_ChannelMessage)); same code in tob.cpp:7862, uf.cpp:3597, rof.cpp:4167; titanium.cpp:2564, sod.cpp:2852, sof.cpp:2344 read at offset sizeof(ChannelMessage_Struct) with no size check   [upstream]
- Confidence: confirmed
- Trigger: None of these decoders checks the packet size. RoF2, RoF, UF and TOB run `VARSTRUCT_DECODE_STRING(Sender, InBuffer)`, which is `strcpy` (misc_functions.h:30), into `char Sender[64]` / `char Target[64]` on the stack. Sending OP_ChannelMessage (RoF2 0x2b2d per patch_RoF2.conf) with a 200-byte sender string overflows the stack. The build uses _FORTIFY_SOURCE (rof2.cpp:3866 comment), so this aborts the process rather than giving code execution, but the zone still goes down. Sending the opcode with zero payload gives `pBuffer == nullptr` (BasePacket ctor, base_packet.cpp:24-36, allocates nothing for len 0; eqstream.cpp:153), so `strcpy(Sender, nullptr)` segfaults. The Titanium, SoD and SoF variants dereference `nullptr + sizeof(ChannelMessage_Struct)`. The decoder runs in EQStreamProxy::PopPacket (eq_stream_proxy.cpp:78) before any handler or state check. In zone, Handle_Connect_OP_ZoneEntry returns on a failed auth without closing the stream (zone/client_packet.cpp:1420-1427), and Client::Process keeps popping (client_process.cpp:613). So an attacker who sends no credentials at all can do this: open a session to any zone port, send OP_ZoneEntry of the right length with any name, then send an empty OP_ChannelMessage. The zone process crashes and every player in that zone is dropped.
- Fix: In every patch, check the size first (reject size < minimum), and parse with bounds-checked reads (`ReadString(std::string&, max)` / strnlen over the remaining bytes) instead of strcpy into fixed stack arrays.

### patch-2: OP_Emote decoders: no size check, null pointer read on an empty packet (zone crash, before login)
- Severity: critical
- Category: memory
- Where: common/patches/rof2.cpp:6112-6131 (DECODE(OP_Emote)); same in titanium.cpp:2735, sof.cpp:2536, sod.cpp:3045, uf.cpp:3827, rof.cpp:4397   [upstream]
- Confidence: confirmed
- Trigger: `std::string old_message = (char *)&__eq_buffer[4];` runs with no size check. An empty OP_Emote means __eq_buffer is nullptr, so the decoder reads address 4 and segfaults. Sizes 1-4 read past the heap buffer, and an unterminated 1028-byte body makes the strlen run off the end. It is reachable before login in the same way as patch-1. TOB's version (tob.cpp:8265) checks the size and uses strnlen, which shows the fix.
- Fix: Copy TOB's decoder: require size >= 5 and bound the read with strnlen(size - 4).

### patch-3: RoF2 OP_BuyerItems / OP_Barter / OP_Trader / OP_TraderShop / OP_BazaarSearch: unbounded parsing of client bytes
- Severity: critical
- Category: memory
- Where: common/patches/rof2.cpp:5745-5884 (DECODE(OP_BuyerItems)), 5607 (OP_Barter), 6723 (OP_Trader), 7278 (OP_TraderShop), 5667 (OP_BazaarSearch)   [upstream]
- Confidence: confirmed
- Trigger: This is the live Hailstone (RoF2) path.
  - All five decoders read `*(uint32*)__packet->pBuffer` (OP_BazaarSearch reads a uint8) before any size check. An empty packet is a null dereference, reachable before login as in patch-1.
  - OP_BuyerItems, BuyerSellItem branch: the decoder does `VARSTRUCT_DECODE_STRING(sell_item.item_name, buffer)` (rof2.cpp:5829). That is strcpy into `char item_name[64]` (eq_packet_structs.h:3394) of the stack-local `BuyerLineSellItem_Struct sell_item`, so a long item name overflows the stack.
  - In both branches, `trade_items` / `no_trade_items` is a client u32 passed to `reserve()` (rof2.cpp:5778, 5838). 0xFFFFFFFF throws length_error/bad_alloc out of the decoder and the process terminates.
  - Every strlen and VARSTRUCT_DECODE_TYPE walks past the end of the buffer.
  - The old `__packet->pBuffer` is never freed (5803, 5868), so the server leaks the packet's size on every OP_BuyerItems.
  - TOB's versions (tob.cpp:7693-7843, 7605, 8946, 9032) do all of this with bounds-checked reads and caps (MAX_BUYER_LINES, MAX_BUYER_COMPENSATION_ITEMS).
- Fix: Port TOB's bounds-checked OP_BuyerItems decoder to RoF2, and add `if (size < 4) invalidate` at the top of the other four.

### patch-4: Failed zone auth kicks the real player of that name and leaves the attacker's stream open
- Severity: high
- Category: authz
- Where: zone/client_packet.cpp:1420-1427 (Handle_Connect_OP_ZoneEntry)   [upstream; outside the strict patch scope, found while tracing patch-1]
- Confidence: confirmed
- Trigger: An attacker sends OP_ZoneEntry with a victim's name to the victim's zone port. GetAuth fails (wrong IP, no key), and the handler then calls `client->Save(); client->Kick("Failed auth check")` on the victim's live Client. It returns without closing the attacker's stream. Repeating this keeps any named player kicked, and it needs no account. The open stream is also what makes patch-1, patch-2 and patch-3 reachable before login.
- Fix: On auth failure, close the stream (`eqs->Close()` / client_state = CLIENT_KICKED) and don't touch the other client. Only the ghost check that runs after a successful auth should kick.

### patch-5: Every legacy patch, including TOB, is registered on world and zone streams of an RoF2-only server
- Severity: medium
- Category: config
- Where: common/patches/patches.cpp:30-38 (RegisterAllPatches); tob.cpp:195-230; rule World:SupportedClients (live DB value excludes only TOB); loginserver/client_manager.cpp:180-215 (TOB login listener)
- Confidence: confirmed
- Trigger: The stream identifier accepts any of seven signatures, so an attacker picks the weakest decoder set: the Titanium, SoF or SoD ChannelMessage/Emote decoders, or TOB's untested 11k lines. SupportedClients is enforced only at world character select, after login. The zone never checks it, and a player authorized through world as RoF2 can open the zone stream with a TOB or Titanium signature. Hailstone is RoF2-only.
- Fix: For this deployment, register only RoF2 (or skip patches whose opcode file is absent and remove the other patch_*.conf files), and set World:SupportedClients=RoF2. Also have zone reject a stream whose version isn't in SupportedClients.

### patch-6: OP_Shroud is passed unencoded to SoD and UF clients (internal struct and heap pointers on the wire)
- Severity: low
- Category: protocol
- Where: zone/shroud.cpp:586-604 (Client::SendShroudReplace), patch_SoD.conf (OP_Shroud=0x6d1f), patch_UF.conf (OP_Shroud=0x1643); sod_ops.h and uf_ops.h have no E(OP_Shroud), so PassEncoder runs (struct_strategy.cpp:33)
- Confidence: confirmed
- Trigger: A player takes a form. `entity_list.QueueClients(this, other, true)` sends the raw ShroudReplace_Struct (Spawn_Struct, PlayerProfile_Struct and so on, in the server's internal layout) to every SoD and UF client in the zone. Those clients have their own OP_Shroud layout, so they misparse it. If a SoD or UF client itself shrouds, it gets its full profile plus `InternalSerializedItem_Struct.inst` heap pointers, which leaks server addresses.
- Fix: Add EAT_ENCODE(OP_Shroud) to SoD and UF (and to any patch that maps the opcode), or send OP_Shroud only to RoF2 clients.

### patch-7: The client's failed-checkout reply on OP_PetitionCheckout is never sent
- Severity: low
- Category: protocol
- Where: zone/client_packet.cpp:13136-13156 (Handle_OP_PetitionCheckout); rof2.cpp ENCODE(OP_PetitionCheckout) (ENCODE_LENGTH_EXACT(Petition_Struct)); client src/net/petition_packets.cpp:24-28
- Confidence: confirmed
- Trigger: The client accepts a 4-byte 0xFFFFFFFF body as "checkout failed". When the petition is gone or already checked out, the server sends only a red chat message, and the RoF2 encoder would drop a 4-byte body anyway because of its exact-length check. The client's petition desk waits for its reply deadline instead of clearing the request.
- Fix: On failure, send a 4-byte 0xFFFFFFFF OP_PetitionCheckout, and let the encoder pass a 4-byte body through.

## Upstream, below the reporting threshold (noted, not ranked)
- rof2.cpp:5635 / tob.cpp:7637 OP_Barter BuyerWelcomeMessage and BuyerItemInspect: SETUP_DIRECT_DECODE with only a 4-byte check, so the decoder reads up to 328 bytes past the heap buffer. The welcome message can carry heap bytes to other players.
- rof2.cpp:6569/6582 and titanium.cpp:3058/3081 OP_RaidInvite raidSetMotd/raidSetNote: SETUP_VAR_DECODE runs strlen and a 1024-byte strncpy past the end of a buffer that only had to hold RaidGeneral_Struct.
- rof2.cpp:7466 OP_ZoneEntry: memcpy of a 64-byte unterminated name into the last field of the emu struct, then `strlen` in Handle_Connect_OP_ZoneEntry reads a few bytes past the end.
- zone/client_version.cpp:105 and :143: `sender->IsPet() && sender->GetOwner()->IsClient()` dereferences GetOwner() before its null check. GetOwner() can return null when IsPet() is true (the owner exists but its pet id differs).

## Checked and clean
- Fork RoF2 decoders: OP_Feedback (exact 1148, memchr-terminated), OP_SoulmarkInquiry / SoulmarkAdd / SoulmarkUpdate (exact size, static_assert'd equal field sizes, memchr termination), OP_PetitionCheckIn / Bug / Feedback / Guide (min/max size, gm text terminated), OP_FindPersonRequest (FindPersonRequestKind_Struct; zone accepts both sizes, client_packet.cpp:7101), OP_GuildBank deposit (size 16 matches client encode_guild_bank_deposit).
- Fork RoF2 encoders against the client: OP_PetitionUpdate (184 bytes = decode_petition_queue_update), OP_PetitionCheckout (2220 = kCheckoutSize, offsets 160/1196), OP_SoulmarkInquiry (0x15a0, gaps filtered by the SQL `type IN (1,2)`), OP_RealEstateContent (u32, lstr, u32 n, rows {u32,u32,u8,u32,7xu32,lstr,lstr,item} = read_re_item_row), OP_RealEstateInspect, OP_PlayerProfile profile_type (u32 after the checksum = client v.shroud_type), OP_TaskDescription trailer byte (= client reward_set), item Power/Placeable (layout unchanged), CharacterSelect name memcpy, EvolveItem empty-item reply, OP_AchievementReward inspect (exact size, instance/item id check), OP_MarketplaceItemPreview.
- Opcode values for every fork-added RoF2 op in utils/patches/patch_RoF2.conf match the live container and the client constants.
- rof2_structs.h / rof2_limits.h / rof2_ops.h changes: static_asserts hold; trophy tribute slots 410-419 and 460-463 don't overlap other ranges and are sent only.
- eq_packet_structs.h fork changes: no existing struct changed size (unknown0112 renamed to profile_type, spawnShroudOther replaced by internal-only structs), so no sizeof check breaks.
- TOB decoders (all ~110): size checks are present and string reads are bounded, except OP_ChannelMessage (patch-1) and the Barter sub-actions (noted above). Reviewed: BlockedBuffs (count bounded by size), BuyerItems, LFGuild, GuildBank, GuildUpdate, RaidInvite, RaidDelegateAbility, VetClaimRequest, Surname, CorpseDrag, Mark*NPC, Trader / TraderShop, Emote, MemorizeSpell, MoveItem, LoadSpellSet, the ItemLink* decoders.
- ss_define.h macros: SETUP_DIRECT_DECODE never checks length (callers must), and SETUP_VAR_DECODE uses unbounded strlen. Both are used safely in TOB and in the fork's RoF2 code, except where listed above.
- titanium.cpp develop-v2 changes (MessageComponent / BuffComponent): bounds OK. zone/client_version.* QueueClients helpers: cached per-version packets are OK, and SetRefreshType null-checks the packet.
