# Audit: bump (whole-client protocol pass, hailstone-client 24567ea28 against hailstorm d89f58d1f)

## Method

- **Client sizes:** every `AppPacket` encoder declared in the client's `src/net/*_packets.h`, `login.h` and `chat_server.h` (509 functions). Each was called with default arguments in a scratch program linked against the client's own built `libhailstone_engine.a`. That gives the real opcode and minimum size of each one.
- **Server sizes:** `sizeof` of every struct in `rof2_structs.h` and `eq_packet_structs.h`, compiled in the scratchpad.
- **Parsing:** every RoF2 `DECODE`/`ENCODE` block (brace-matched) and every `Client::Handle_OP_*` size check in `zone/*.cpp` were parsed, plus the world handlers by hand.
- **Server→client:** client decoder checks (455 decoders) were evaluated with their real constant values, then matched against the server's `ENCODE` output or `EQApplicationPacket(OP_X, sizeof(...))` allocations.
- **Manual review:** everything the scripts could not resolve was read by hand. That covers multi-action packets, custom encoders and fork-new handlers.
- Nothing in either repo was modified or built. Scratch tools and outputs are in `scratchpad/bump/`.

### bump-1: DECODE(OP_ChannelMessage) strcpy's client-sized names into 64-byte stack buffers
- Severity: critical
- Category: memory
- Where: common/patches/rof2.cpp:5904-5941 (RoF2 `DECODE(OP_ChannelMessage)`), macro common/misc_functions.h:30 (`VARSTRUCT_DECODE_STRING` = `strcpy`)   [upstream]
- Confidence: confirmed
- Trigger:
  - Any RoF2 client in a zone sends OP_ChannelMessage (0x2b2d) whose first C string (the sender) is longer than 63 bytes, for example 400 × 'A'.
  - `strcpy(Sender, InBuffer)` writes past `char Sender[64]` on the zone's stack, before any handler or state check runs. The decoder is called from `EQStreamProxy::PopPacket` (common/eq_stream_proxy.cpp:78) for every packet.
  - Result: a stack smash, which aborts the zone (stack protector) or worse. The same happens with `Target[64]`.
  - Without a NUL anywhere, the strcpy and `std::string old_message = InBuffer` also read past the heap buffer.
  - The client documents the hazard itself (hailstone-client src/net/zone_packets.cpp:1294-1296) and truncates to 63 bytes, so a legitimate Hailstone never triggers it. A modified client does.
- Fix: parse with an end pointer. Use `strnlen` bounded by the bytes remaining, copy with `strn0cpy` into the 64-byte fields, and invalidate the packet (`SetOpcode(OP_Unknown)`) when a field has no terminator or the fixed fields run past `size`. The same macro is used in other patches' decoders, so grep `VARSTRUCT_DECODE_STRING` in every `DECODE`.

### bump-2: DECODE(OP_BuyerItems) parses client counts and strings with no bounds, so any player can terminate the zone
- Severity: critical
- Category: memory
- Where: common/patches/rof2.cpp:5745-5812 (actions 6 and 7), 5815ff (BuyerSellItem), reserve calls at 5762 and 5778   [upstream, from e49ab924c]
- Confidence: confirmed
- Trigger: OP_BuyerItems (0x1a6a) is decoded for any in-zone RoF2 client, without buyer mode or any size check. Example payload: `{u32 6, u16 1, u32 slot, u8 1, u32 item, "\0", u32 icon, u32 qty, u8 0, u32 cost, u32 trade_items = 0xffffffff}`.
  - `trade_items.reserve(0xffffffff)` asks for about 200 GB, throws `std::bad_alloc`, and nothing on the decode path catches it. `std::terminate` takes down the zone.
  - Smaller counts make the `VARSTRUCT_DECODE_TYPE` and `strlen` loop read far past the buffer, which segfaults or puts heap garbage into the cereal payload.
  - The old buffer is also leaked: no `delete[]` of the original `pBuffer`.
- Protocol side (lower impact): when Hailstone's `write_line` (hailstone-client src/net/market_packets.cpp:532-535) sends a line whose `enabled` is false, it writes only `{slot, enabled}`. The decoder always reads the full line plus a 13-byte buyer tail, so a disabled line in a 0x1a6a 6/7 is read past its end.
- Fix: decode with a bounds-checked reader over `[pBuffer, pBuffer+size)` and cap `no_items` and `trade_items` (the buyer line limits). Stop at `enabled == 0` as the client writes it. On any overrun, invalidate the packet instead of throwing.

### bump-3: World's random-name handler writes 64 bytes into a client packet buffer of any size
- Severity: critical
- Category: memory
- Where: world/client.cpp:689-693 (`Client::HandleGenerateRandomNamePacket`)   [upstream]
- Confidence: confirmed
- Trigger: any account with a valid login key, at character select, sends OP_RandomNameGenerator (0x5954) with 0 to 7 bytes.
  - The handler does `memset(ngs->name, 0, 64); strcpy(ngs->name, newName)` at `pBuffer + 8` with no size check. A size-0 packet has no buffer, or a tiny one, so world dereferences null or overflows the heap.
  - World is a single process, so this is a server-wide outage, not one zone.
  - `HandleNameApprovalPacket` (world/client.cpp:566-580) also reads a 72-byte `NameApproval_Struct` and `strlen`s `n->name` with no size check. That one is only a read past the buffer.
- Fix: `if (app->size != sizeof(NameGeneration_Struct)) return true;` (the client sends exactly 72), and reply with a new packet instead of writing into the client's. Add `size == sizeof(NameApproval_Struct)` (the client sends 80: name[64], race, class, deity, flag), so accept `>= 72`.

### bump-4: Other RoF2 decoders read past short or unterminated packets; OP_Emote leaks zone heap to nearby players
- Severity: medium
- Category: memory
- Where:
  - common/patches/rof2.cpp:6112-6129 `DECODE(OP_Emote)`
  - 5607-5664 `DECODE(OP_Barter)`
  - 6559-6604 `DECODE(OP_RaidInvite)`
  - [upstream]
- Confidence: confirmed (Emote path traced to the broadcast); likely (the Barter and RaidInvite effects)
- Trigger:
  - **Emote:** `std::string old_message = (char*)&__eq_buffer[4]` with no size check and no terminator. A 1-to-4-byte packet, or one whose text has no NUL, reads heap past the packet.
    - Up to 1023 of those bytes are copied into `Emote_Struct`, which passes `Handle_OP_Emote`'s size check (zone/client_packet.cpp:6850).
    - Up to 512 of them are then broadcast with the sender's name to everyone in emote range, sender included (zone/client_packet.cpp:6896). That leaks zone heap contents, such as other players' chat or names.
  - **Barter:** reads the action from a packet of any size. For actions BuyerWelcomeMessage and BuyerItemInspect, `SETUP_DIRECT_DECODE` reads a full RoF2 struct from a shorter buffer.
  - **RaidInvite:** only `DECODE_LENGTH_ATLEAST(RaidGeneral_Struct)` is checked. For raidSetMotd and raidSetNote, `SETUP_VAR_DECODE` `strlen`s `motd`/`note`, which start at or past the end of a minimum-size packet.
  - All three decoders run for any in-zone RoF2 client before the handlers.
- Fix:
  - Emote: require `size >= 5` and use `strnlen(buf+4, size-4)`.
  - Barter: add `DECODE_LENGTH_ATLEAST(uint32)` plus `DECODE_LENGTH_EXACT` per case.
  - RaidInvite: `DECODE_LENGTH_ATLEAST` of the MOTD or note struct, and bound `strlen` by the bytes remaining.

### bump-5: /surname writes past the packet buffer when the surname has no terminator
- Severity: medium
- Category: memory
- Where: zone/client_packet.cpp:17723-17734 (`Handle_OP_Surname`)   [upstream]
- Confidence: likely (the write is certain; what it hits on the heap is not)
- Trigger:
  - A level 20+ character whose 7-day surname timer has expired (or a GM) sends OP_Surname (0x0423), 100 bytes, with all 32 bytes of `lastname` non-zero.
  - `for (c = surname->lastname; *c; c++) *c = toupper/tolower(*c)` runs off the end of the 100-byte heap buffer. It rewrites the following heap bytes (letters change case) until it meets a zero byte. That is a limited heap-corruption write.
  - The later `strlen(...) >= 20` check comes after the loop.
- Fix: `surname->lastname[sizeof(surname->lastname) - 1] = '\0';` (or `strnlen`) before the case loop.

### bump-6: Bandolier "hold" (action 3, 12 bytes) is dropped by the server's 40-byte check
- Severity: low
- Category: protocol
- Where: zone/client_packet.cpp:4028-4035 (`Handle_OP_Bandolier`); client src/net/player_packets.cpp:442-450 and game_connection_player.cpp:975   [upstream]
- Confidence: confirmed
- Trigger:
  - Holding the right button on a bandolier slot sends OP_Bandolier (0x7677) as `{u32 3, u8 set, u8 slot, u16 0, u32 shift?2:0}`, which is RoF2's own 12-byte layout.
  - The server requires `sizeof(BandolierCreate_Struct)` = 40 and has no case for action 3, so the slot-hold action does nothing. The client's header notes this.
- Fix: accept a 12-byte action 3 and implement it (put the slot's item on the cursor), or leave it as a known gap in the parity doc.

### bump-7: Client opcodes sent in normal play that have no RoF2 mapping on the server
- Severity: low
- Category: protocol
- Where: utils/patches/patch_RoF2.conf (no line). Client send sites:
  - `game_connection.cpp:1084`: 0x5968 PlayerIdleStatus, 8 bytes, sent on every 15-minute idle/active change.
  - `market` Find: 0x0e44, 4 bytes, from the bazaar or barter Find.
  - `game_connection_player.cpp`: 0x52f7 duel refusal (12 bytes) and 0x0522 character-time query (136 bytes).
  - 0x7d89 veteran reward claim.
  - Replies to server packets EQEmu never sends: 0x4f05, 0x74f4, 0x7b32 (zone compatibility), 0x3ed4 split-coin echo, 0x5067 coin-debit result, 0x40e5 session-kick reply.
- Confidence: confirmed (they are unmapped). These may already be in phase one's "NONE" class, which the parity doc does not list value by value.
- Trigger: each one arrives as OP_Unknown, so it is logged as an unknown opcode or raised as `EVENT_UNHANDLED_OPCODE`. Only 0x5968 and 0x0e44 are spontaneous in ordinary play. Nothing breaks, but logs and quest events see them.
- Fix: map 0x5968 to a no-op handler (as was done for `OP_OpenContainer`), and record the rest explicitly as do-not-map or NONE in `docs/hailstone-parity.md`.

## Opcode wire-value re-check (since phase one)

- **Client side:** 902 distinct values, from `opcodes_rof2.inc` plus `kOp*` in `src/`. The client changed by only 2 files in `src/net` since `1819c82b2` (`target_distance()`), with no opcode changes.
- **Server side:** 103 conf lines were added since `dd2e64ab9~1`. Every one agrees with the client's meaning for that value; the names differ, but the messages are the same.
- **No new mismatches.** There is no new value carrying two names, and no value the two sides use for different messages.
- **Pre-existing doubles, verified harmless:**
  - 0x0b9c (`OP_SetGuildRank`/`OP_GuildMemberRankAltBanker`) and 0x69b9 (`OP_GuildMemberUpdate`/`OP_GuildMemberDetails`) are only sent by the server. The client gives both names the same value too.
  - 0x36e8 (`OP_AvailableTask`/`OP_SharedTaskAddPlayer`): the opcode manager keeps the last line, so the incoming /taskaddplayer from the client correctly decodes to `OP_SharedTaskAddPlayer`, which checks 72 bytes = the client's 72.
- **Name-only differences (same message):**
  - `OP_FellowshipUpdate`=0x6e4d is the client's `FellowshipUpdateResponse`; `OP_FellowshipAction`=0x7121 is the client's `FellowshipUpdate`.
  - Upstream's buff rename: `OP_BuffDefinition`=0x659c (client `Buff`), `OP_RefreshBuffs`=0x3377 (`BuffCreate`), `OP_RefreshTargetBuffs`=0x4f4b (`TargetBuffs`), `OP_RefreshPetBuffs`=0x5882 (`PetBuffWindow`).
  - RoF2 now builds the refresh packets through `UF::BuffComponent::RefreshBuffs` (common/patches/uf.cpp:5129). Its layout `{u32 id, u32 tic, u8 all, u16 n, n × {slot, spell, tics, hits, cstr}, u8 type}` matches the client's `decode_buff_icons`. The single-buff `ENCODE(OP_BuffDefinition)` is 100 bytes, which is the client's strict 100.

## Fork changes to RoF2 encoders, checked against the client

- **`ENCODE(OP_ZoneSpawns)`:** refactored into `SerializeSpawnEntry` (rof2.cpp:4868). The body is token-for-token identical to upstream's loop.
- **`OP_PlayerProfile`:** the profile type at +4 and the signed buff spell id are consistent with the client.
- **`OP_SendCharInfo`:** the `memcpy` name change produces the same bytes.
- **`OP_NewZone`:** the guild banner flag only.
- **`OP_EvolveItem`:** a failure reply has no items; the client falls back to `handle_evolving_item`.
- **`OP_GuildBank`:** unknown actions are no longer sent.
- **New fork decoders** (Feedback 1148, Soulmark inquiry/add/update 192/456/5536, Petition check-in/bug/feedback/guide): each has an exact length check, and each matches the client's encoder size.

## Checked and clean

Also clean, besides the table below:

- **World:**
  - `OP_SendLoginInfo` 464 = `LoginInfo`.
  - `OP_EnterWorld` 72.
  - `OP_CharacterCreate` 96 (RoF2 decode, exact).
  - `OP_World_Client_CRC1..3` 2056.
  - `OP_DeleteCharacter`: a string, account-checked.
- **Multi-action packets, each action checked:**
  - `OP_GuildBank` deposit 16 and permissions 88.
  - `OP_GuildUpdate` rank-name and permission field order.
  - `OP_RaceChangeConfirm` 16.
  - `OP_Consent`/`OP_ConsentDeny` (< 64, by design).
  - `OP_AchievementRequest` 0 or 1 byte 0x30.
  - `OP_ClickObjectAction` 0/92.
  - `OP_Hide` 4.
  - `OP_ManaChange` 0 (stop cast).
  - `OP_CorpseDrop` 1.
  - `OP_DuelDecline` 8, deliberately dropped by the client's design (comment in game_connection_player.cpp:416).
  - `OP_RezzAnswer`/`OP_Translocate`: echoes of the server's 236/92.
- **Hailstone Server-added client→server handlers that take `(pBuffer, size)` and check it** (spot-read):
  - Housing: all 20 `Housing::Handle*`.
  - `GuildWar::HandleRequest`.
  - `NeighborhoodPoll::HandleVote`.
  - `Marketplace::HandlePurchase`.
  - Shroud select and stats, Monster Mission ability/item/stats (`MissionRoleRequest`).
  - Trophy tribute slot, toggle, edit and save.
  - Chat copy line.
  - Expedition find entrance.
  - Decay corpse.
  - Guild tribute opt-in, benefits, save, select and toggle (80/80/48/16/12 = the client).
- **Fork-new server→client senders, size = the client's strict check:**
  - `OP_AbilityReuseTimer` 8, `OP_SenseTrapDirection` 8, `OP_FirstUseDisplay` 4.
  - `OP_MercenaryTransfer`/`TransferResult` 28, `OP_MercenaryUpgradePrompt` 120.
  - `OP_LeadershipInspectNpc` 412, `OP_DelegateAbility` 92, `OP_LeadershipDelegationDenied` 8.
  - `OP_SetBodyType` 8.
  - Soulmark list 5536.
- **High-traffic upstream:**
  - Zone and position: `OP_ClientUpdate` 46 in / `PlayerPositionUpdateServer` out (no RoF2 encoder; native layout), `OP_SpawnAppearance` 8, `OP_WearChange` 27, `OP_ZoneChange` 100, `OP_NewZone` 948.
  - Inventory and items: `OP_MoveItem`/`OP_DeleteItem` 28.
  - Merchant: `OP_ShopRequest` 24, `OP_ShopPlayerBuy` 32, `OP_ShopPlayerSell` 20.
  - Loot: `OP_LootItem` 20, `OP_MoneyOnCorpse` 20.
  - Trade: `OP_TradeCoins` 12, `OP_TradeRequest`/`TradeRequestAck`/`TradeAcceptClick` 8 (echoes), `OP_TradeBusy` 12.
  - Combat and status: `OP_HPUpdate` 10, `OP_Action` 56, `OP_Damage` 30, `OP_Death`, `OP_ExpUpdate`, `OP_ManaChange`.
  - Money and environment: `OP_MoneyUpdate` 16, `OP_TimeOfDay`, `OP_Weather`.
  - Tasks: `OP_TaskActivityComplete` 24.
  - Group: `OP_GroupInvite` 148, `OP_GroupFollow` 152.
  - Guild: `OP_GuildMemberUpdate` 80.
  - Character select and world: `OP_ExpansionInfo` 68, `OP_LogServer` 560, `OP_ZoneServerInfo` 130, `OP_RandomNameGenerator` reply 72.

### Opcodes checked as clean (size and layout match; C->S = client encoder vs server decoder or handler, S->C = server output vs client strict decoder)

| Wire | Dir | Server name | Bytes |
|---|---|---|---|
| 0x009f | C->S | OP_SetRunMode | 4 |
| 0x0159 | C->S | OP_PetCommands | 12 |
| 0x02bc | C->S | OP_GuildTrophyOptInOut | 80 |
| 0x0339 | C->S | OP_AltCurrencyReclaim | 16 |
| 0x0340 | C->S | OP_LFGGetMatchesRequest | 16 |
| 0x0386 | C->S | OP_Bind_Wound | 8 |
| 0x0423 | C->S | OP_Surname | 100 |
| 0x04aa | C->S | OP_PVPLeaderBoardRequest | 4 |
| 0x075d | C->S | OP_TargetMouse | 4 |
| 0x08a6 | C->S | OP_PopupResponse | 8 |
| 0x0a23 | C->S | OP_AcceptNewTask | 12 |
| 0x0afb | C->S | OP_AugmentInfo | 76 |
| 0x0b0b | C->S | OP_SetGuildMOTD | 648 |
| 0x0bcf | C->S | OP_MoveCoin | 20 |
| 0x0c12 | C->S | OP_FellowshipKitRequest | 8 |
| 0x0ddd | C->S | OP_ShopPlayerBuy | 32 |
| 0x0ecb | C->S | OP_RespawnWindow | 4 |
| 0x0efa | C->S | OP_SwapSpell | 8 |
| 0x109d | C->S | OP_AutoAttack | 4 |
| 0x1126 | C->S | OP_VetClaimRequest | 80 |
| 0x1256 | C->S | OP_SoulmarkInquiry | 192 |
| 0x1287 | C->S | OP_CastSpell | 44 |
| 0x1444 | C->S | OP_GuildRemove | 140 |
| 0x14bf | C->S | OP_TradeRequestAck | 8 |
| 0x1649 | C->S | OP_GroupFollow | 152 |
| 0x1821 | C->S | OP_Sacrifice | 12 |
| 0x189c | C->S | OP_ItemVerifyRequest | 16 |
| 0x18ad | C->S | OP_DeleteItem | 28 |
| 0x1950 | C->S | OP_DzExpeditionInviteResponse | 80 |
| 0x1966 | C->S | OP_GMTraining | 448 |
| 0x1a3e | C->S | OP_PotionBelt | 12 |
| 0x1abc | C->S | OP_DzRemovePlayer | 72 |
| 0x2097 | C->S | OP_GMToggle | 68 |
| 0x243a | C->S | OP_Barter | 328 |
| 0x261d | C->S | OP_LoadSpellSet | 16 |
| 0x26a7 | C->S | OP_GMKick | 129 |
| 0x2703 | C->S | OP_Taunt | 4 |
| 0x2958 | C->S | OP_GuildUpdate | 4176 |
| 0x2a85 | C->S | OP_GMTrainSkill | 12 |
| 0x2c6c | C->S | OP_AdventureRequest | 12 |
| 0x2d18 | C->S | OP_ZoneChange | 100 |
| 0x2d25 | C->S | OP_PlayerStateRemove | 8 |
| 0x2eb3 | C->S | OP_UnderWorld | 16 |
| 0x2f9b | C->S | OP_AdventureMerchantSell | 24 |
| 0x3033 | C->S | OP_BlockedBuffs | 128 |
| 0x3165 | C->S | OP_LFGuild | 624 |
| 0x31df | C->S | OP_TraderShop | 132 |
| 0x31e6 | C->S | OP_ApplyPoison | 12 |
| 0x32ee | C->S | OP_MoveItem | 28 |
| 0x3342 | C->S | OP_GroupMentor | 68 |
| 0x3358 | C->S | OP_DeleteSpell | 8 |
| 0x34cb | C->S | OP_ClearBlockedBuffs | 1 |
| 0x354c | C->S | OP_CancelTrade | 8 |
| 0x36e8 | C->S | OP_AvailableTask, OP_SharedTaskAddPlayer | 72 |
| 0x3707 | C->S | OP_PVPLeaderBoardDetailsRequest | 68 |
| 0x3763 | C->S | OP_XTargetRequest | 13 |
| 0x3788 | C->S | OP_AltCurrencyPurchase | 12 |
| 0x378d | C->S | OP_EndGuildTributeMaster | 12 |
| 0x37f2 | C->S | OP_SharedTaskMakeLeader | 72 |
| 0x39e8 | C->S | OP_PickPocket | 18 |
| 0x39f0 | C->S | OP_CancelTask | 8 |
| 0x3a5d | C->S | OP_ShopSendParcel | 224 |
| 0x3a8f | C->S | OP_ClickDoor | 16 |
| 0x3acc | C->S | OP_ShroudRequestAbility | 8 |
| 0x3ae1 | C->S | OP_GMBecomeNPC | 8 |
| 0x3af1 | C->S | OP_RequestDuel | 8 |
| 0x3c54 | C->S | OP_MonsterMissionCatalog | 8 |
| 0x3cb0 | C->S | OP_AdventureInfoRequest | 4 |
| 0x3eba | C->S | OP_CombatAbility | 12 |
| 0x3f35 | C->S | OP_GuildManageBanker | 136 |
| 0x405b | C->S | OP_DzSwapPlayer | 136 |
| 0x40b6 | C->S | OP_AltCurrencySell | 20 |
| 0x40d7 | C->S | OP_RecipeAutoCombine | 40 |
| 0x4229 | C->S | OP_GroupMakeLeader | 456 |
| 0x424e | C->S | OP_AAAction | 16 |
| 0x43d2 | C->S | OP_GuildTributeDonatePlat | 20 |
| 0x4478 | C->S | OP_Assist | 4 |
| 0x4701 | C->S | OP_DzAddPlayer | 72 |
| 0x4865 | C->S | OP_SharedTaskRemovePlayer | 72 |
| 0x49a9 | C->S | OP_LFPCommand | 84 |
| 0x49e1 | C->S | OP_HideCorpse | 8 |
| 0x4a39 | C->S | OP_Save | 484 |
| 0x4aa1 | C->S | OP_ClickObject | 8 |
| 0x4b25 | C->S | OP_ShroudRequestItem | 8 |
| 0x4b70 | C->S | OP_Consume | 24 |
| 0x4cef | C->S | OP_ItemLinkClick | 52 |
| 0x4d25 | C->S | OP_InspectMessageUpdate | 256 |
| 0x4d38 | C->S | OP_SoulmarkUpdate | 5536 |
| 0x4d6b | C->S | OP_GMEndTraining | 8 |
| 0x4d7d | C->S | OP_LFPGetMatchesRequest | 12 |
| 0x4dc9 | C->S | OP_LootItem | 20 |
| 0x4de1 | C->S | OP_DzChooseZoneReply | 52 |
| 0x4eea | C->S | OP_MonsterMissionSelect | 12 |
| 0x4ef5 | C->S | OP_Trader | 4404 |
| 0x4f3e | C->S | OP_TributeItem | 24 |
| 0x4f7e | C->S | OP_TradeSkillRecipeInspect | 72 |
| 0x4fed | C->S | OP_ShopRequest | 24 |
| 0x5053 | C->S | OP_GuildPublicNote | 388 |
| 0x5089 | C->S | OP_ZoneEntry | 76 |
| 0x50f5 | C->S | OP_SoulmarkAdd | 456 |
| 0x5134 | C->S | OP_GuildBank | 24 |
| 0x51fd | C->S | OP_EnvDamage | 39 |
| 0x52e5 | C->S | OP_Shielding | 4 |
| 0x532a | C->S | OP_AltCurrencySellSelection | 80 |
| 0x543d | C->S | OP_DzMakeLeader | 72 |
| 0x5505 | C->S | OP_TradeBusy | 12 |
| 0x5578 | C->S | OP_FaceChange | 24 |
| 0x55ac | C->S | OP_RaidInvite | 140/204/1164 |
| 0x5602 | C->S | OP_Feedback | 1148 |
| 0x579a | C->S | OP_TradeSkillCombine | 24 |
| 0x57bc | C->S | OP_InspectRequest | 8 |
| 0x58fb | C->S | OP_TributeMoney | 12 |
| 0x5961 | C->S | OP_TributeUpdate | 48 |
| 0x5b72 | C->S | OP_AdventureMerchantPurchase | 16 |
| 0x5bcb | C->S | OP_GuildTributeDonateItem | 36 |
| 0x5cea | C->S | OP_FindPersonRequest | 40 |
| 0x5ec8 | C->S | OP_Disarm | 16 |
| 0x5f1c | C->S | OP_TaskHistoryRequest | 4 |
| 0x6060 | C->S | OP_LFGCommand | 80 |
| 0x607e | C->S | OP_GMDelCorpse | 129 |
| 0x6110 | C->S | OP_GroupInvite | 148 |
| 0x6146 | C->S | OP_BookButton | 16 |
| 0x6290 | C->S | OP_RecipesSearch | 80 |
| 0x62ac | C->S | OP_GMZoneRequest | 88 |
| 0x6326 | C->S | OP_SetStartCity | 1 |
| 0x64f2 | C->S | OP_BuffRemoveRequest | 8 |
| 0x6527 | C->S | OP_SetTitle | 8 |
| 0x659c | C->S | OP_BuffDefinition | 100 |
| 0x661b | C->S | OP_AugmentItem | 40 |
| 0x674b | C->S | OP_WhoAllRequest | 156 |
| 0x68d3 | C->S | OP_DuelAccept | 8 |
| 0x6922 | C->S | OP_AdventureMerchantRequest | 8 |
| 0x6a46 | C->S | OP_DuelDecline | 12 |
| 0x6a98 | C->S | OP_GuildPromote | 136 |
| 0x6bbf | C->S | OP_CharacterCreate | 96 |
| 0x6eae | C->S | OP_DoGroupLeadershipAbility | 8 |
| 0x6f15 | C->S | OP_Damage | 30 |
| 0x7013 | C->S | OP_ShopRetrieveParcel | 16 |
| 0x7053 | C->S | OP_GuildInviteAccept | 136 |
| 0x7093 | C->S | OP_AdventureLeaderboardRequest | 12 |
| 0x7099 | C->S | OP_GuildInvite | 136 |
| 0x70c0 | C->S | OP_ItemLinkResponse | 72 |
| 0x70e2 | C->S | OP_GroupRoles | 148 |
| 0x7177 | C->S | OP_Animation | 4 |
| 0x71b1 | C->S | OP_RecipesFavorite | 2008 |
| 0x71da | C->S | OP_RemoveTrap | 4 |
| 0x72df | C->S | OP_ReadBook | 8216 |
| 0x73f4 | C->S | OP_Bug | 8740 |
| 0x74bd | C->S | OP_LeadershipExpToggle | 1 |
| 0x7582 | C->S | OP_SharedTaskInviteResponse | 12 |
| 0x7666 | C->S | OP_OpenTributeMaster | 12 |
| 0x77b5 | C->S | OP_TradeRequest | 8 |
| 0x791b | C->S | OP_ShopPlayerSell | 20 |
| 0x79fc | C->S | OP_SelectTribute | 12 |
| 0x7aee | C->S | OP_CrystalCreate | 8 |
| 0x7b10 | C->S | OP_RandomReq | 8 |
| 0x7cfb | C->S | OP_EvolveItem | 24 |
| 0x7e09 | C->S | OP_GuildLeader | 128 |
| 0x7f80 | C->S | OP_ItemPreviewRequest | 80 |
| 0xaaba | C->S | OP_PickZone | 12 |
| 0x0026 | S->C | OP_UpdateLeadershipAA | 12 |
| 0x01b8 | S->C | OP_DeleteCharge | 28 |
| 0x071f | S->C | OP_PVPLeaderBoardReply | 8024 |
| 0x0727 | S->C | OP_GuildOptInOut | 88 |
| 0x097b | S->C | OP_ItemVerifyReply | 20 |
| 0x0c1e | S->C | OP_ClickObjectAction | 92 |
| 0x0ddd | S->C | OP_ShopPlayerBuy | 32 |
| 0x0de7 | S->C | OP_RemoveBlockedBuffs | 128 |
| 0x0eb4 | S->C | OP_LeadershipDelegationDenied | 8 |
| 0x106b | S->C | OP_RandomReply | 76 |
| 0x14bf | S->C | OP_TradeRequestAck | 8 |
| 0x1649 | S->C | OP_GroupFollow | 152 |
| 0x16d4 | S->C | OP_VetClaimReply | 80 |
| 0x1795 | S->C | OP_NewZone | 948 |
| 0x1821 | S->C | OP_Sacrifice | 12 |
| 0x18ad | S->C | OP_DeleteItem | 28 |
| 0x1a30 | S->C | OP_Sound | 68 |
| 0x1af3 | S->C | OP_SetFace | 24 |
| 0x1db6 | S->C | OP_RecipeReply | 84 |
| 0x1eec | S->C | OP_LevelUpdate | 12 |
| 0x1fb5 | S->C | OP_MarkNPC | 72 |
| 0x2060 | S->C | OP_GroupFollow2 | 152 |
| 0x20ae | S->C | OP_GuildTributeToggleReply | 40 |
| 0x20ed | S->C | OP_ExpUpdate | 8 |
| 0x2115 | S->C | OP_SetBodyType | 8 |
| 0x213f | S->C | OP_SimpleMessage | 12 |
| 0x217c | S->C | OP_MemorizeSpell | 16 |
| 0x21b4 | S->C | OP_GroupLeaderChange | 148 |
| 0x2370 | S->C | OP_AdventureStatsReply | 96 |
| 0x26a7 | S->C | OP_GMKick | 129 |
| 0x2797 | S->C | OP_LeadershipExpUpdate | 28 |
| 0x2814 | S->C | OP_SetGroupTarget | 72 |
| 0x2828 | S->C | OP_HPUpdate | 10 |
| 0x2b33 | S->C | OP_RaidDelegateAbility | 92 |
| 0x2c57 | S->C | OP_MobRename | 200 |
| 0x2d18 | S->C | OP_ZoneChange | 100 |
| 0x2d25 | S->C | OP_PlayerStateRemove | 8 |
| 0x2f9b | S->C | OP_AdventureMerchantSell | 24 |
| 0x3033 | S->C | OP_BlockedBuffs | 128 |
| 0x312a | S->C | OP_Illusion | 336 |
| 0x3165 | S->C | OP_LFGuild | var/8/616/624 |
| 0x31e6 | S->C | OP_ApplyPoison | 12 |
| 0x32ee | S->C | OP_MoveItem | 28 |
| 0x32f0 | S->C | OP_DzMemberListName | 76 |
| 0x3358 | S->C | OP_DeleteSpell | 8 |
| 0x3444 | S->C | OP_SharedTaskInvite | 136 |
| 0x354c | S->C | OP_CancelTrade | 8 |
| 0x3771 | S->C | OP_GuildSendActiveTributes | 40 |
| 0x3791 | S->C | OP_ManaUpdate | 10 |
| 0x384a | S->C | OP_ConsentResponse | 161 |
| 0x39f0 | S->C | OP_CancelTask | 8 |
| 0x3af1 | S->C | OP_RequestDuel | 8 |
| 0x3b26 | S->C | OP_GuildMemberRename | 132 |
| 0x3bc9 | S->C | OP_LevelAppearance | 64 |
| 0x3c21 | S->C | OP_RezzRequest | 236 |
| 0x3de9 | S->C | OP_DzSetLeaderName | 72 |
| 0x3e13 | S->C | OP_GuildMOTD | 648 |
| 0x3fcf | S->C | OP_RequestClientZoneChange | 176 |
| 0x40b6 | S->C | OP_AltCurrencySell | 20 |
| 0x40d7 | S->C | OP_RecipeAutoCombine | 40 |
| 0x4206 | S->C | OP_TradeCoins | 12 |
| 0x424e | S->C | OP_AAAction | 12 |
| 0x43d2 | S->C | OP_GuildTributeDonatePlat | 12 |
| 0x4478 | S->C | OP_Assist | 4 |
| 0x46ce | S->C | OP_GMLastName | 232 |
| 0x46f0 | S->C | OP_ShopParcelIcon | 4 |
| 0x4759 | S->C | OP_LFGAppearance | 8 |
| 0x47f1 | S->C | OP_ShopDeleteParcel | 16 |
| 0x486c | S->C | OP_InspectBuffs | 336 |
| 0x4aa1 | S->C | OP_ClickObject | 8 |
| 0x4b15 | S->C | OP_PVPStats | 4612 |
| 0x4b64 | S->C | OP_GMTrainSkillConfirm | 76 |
| 0x4c21 | S->C | OP_SetTitleReply | 40 |
| 0x4c44 | S->C | OP_ZoneServerInfo | 130 |
| 0x4d59 | S->C | OP_XTargetResponse | var/8 |
| 0x4dc9 | S->C | OP_LootItem | 20 |
| 0x4f3e | S->C | OP_TributeItem | 24 |
| 0x4fed | S->C | OP_ShopRequest | None/24 |
| 0x5070 | S->C | OP_TimeOfDay | 8 |
| 0x5189 | S->C | OP_DzExpeditionEndsWarning | 12 |
| 0x532a | S->C | OP_AltCurrencySellSelection | 88 |
| 0x5467 | S->C | OP_ManaChange | 20 |
| 0x5475 | S->C | OP_SendMaxCharacters | 12 |
| 0x559a | S->C | OP_PlayerStateAdd | 8 |
| 0x5829 | S->C | OP_TraderDelItem | 29 |
| 0x58e2 | S->C | OP_TargetCommand | 4 |
| 0x590d | S->C | OP_ExpansionInfo | 68 |
| 0x5961 | S->C | OP_TributeUpdate | 48 |
| 0x5a58 | S->C | OP_MarkRaidNPC | 72 |
| 0x5bcb | S->C | OP_GuildTributeDonateItem | 24 |
| 0x5e19 | S->C | OP_TaskActivityComplete | 24 |
| 0x5f42 | S->C | OP_EnduranceUpdate | 10 |
| 0x5f44 | S->C | OP_MoneyOnCorpse | 20 |
| 0x5f7a | S->C | OP_CashReward | 16 |
| 0x6110 | S->C | OP_GroupInvite | 148 |
| 0x62ac | S->C | OP_GMZoneRequest | 88 |
| 0x640c | S->C | OP_MoneyUpdate | 16 |
| 0x6517 | S->C | OP_Death | 32 |
| 0x6580 | S->C | OP_Translocate | 92 |
| 0x659c | S->C | OP_BuffDefinition | 100 |
| 0x65c3 | S->C | OP_AdventurePointsUpdate | 140 |
| 0x661e | S->C | OP_Weather | 8/12 |
| 0x69b9 | S->C | OP_GuildMemberDetails, OP_GuildMemberUpdate | 80 |
| 0x6f15 | S->C | OP_Damage | 30 |
| 0x70e2 | S->C | OP_GroupRoles | 148 |
| 0x7171 | S->C | OP_AdventureData | 2084 |
| 0x7177 | S->C | OP_Animation | 4 |
| 0x71ac | S->C | OP_InspectAnswer | 1860 |
| 0x724f | S->C | OP_ShopDelItem | 16 |
| 0x7280 | S->C | OP_DeleteSpawn | 5 |
| 0x72df | S->C | OP_ReadBook | 8216 |
| 0x742b | S->C | OP_Consider | 20 |
| 0x744c | S->C | OP_Action | 56 |
| 0x759e | S->C | OP_DisciplineUpdate | 1200 |
| 0x76b8 | S->C | OP_DelegateAbility | 92 |
| 0x791b | S->C | OP_ShopPlayerSell | 20 |
| 0x7994 | S->C | OP_WearChange | 27 |
| 0x7a11 | S->C | OP_ClearObject | 8 |
| 0x7ceb | S->C | OP_LogServer | 560 |
| 0x7d14 | S->C | OP_AAExpUpdate | 12 |
| 0x7dfc | S->C | OP_ClientUpdate | 24 |
| 0x7f4b | S->C | OP_DzExpeditionInvite | 272 |
| 0x7f79 | S->C | OP_AdventureLeaderboardReply | 7220 |
| 0x9119 | S->C | OP_DzExpeditionInfo | 208 |
