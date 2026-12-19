/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
	/* Connecting OpCode Handlers */
	void Handle_Connect_0x3e33(const EQApplicationPacket *app);
	void Handle_Connect_OP_MarketplaceRequestItems(const EQApplicationPacket *app);
	void Handle_Connect_OP_ClientReady(const EQApplicationPacket *app);
	void Handle_Connect_OP_ClientUpdate(const EQApplicationPacket *app);
	void Handle_Connect_OP_ReqClientSpawn(const EQApplicationPacket *app);
	void Handle_Connect_OP_ReqNewZone(const EQApplicationPacket *app);
	void Handle_Connect_OP_SendAAStats(const EQApplicationPacket *app);
	void Handle_Connect_OP_SendAATable(const EQApplicationPacket *app);
	void Handle_Connect_OP_SendExpZonein(const EQApplicationPacket *app);
	void Handle_Connect_OP_SendGuildTributes(const EQApplicationPacket *app);
	void Handle_Connect_OP_SendTributes(const EQApplicationPacket *app);
	void Handle_Connect_OP_SetDataRate(const EQApplicationPacket *app);
	void Handle_Connect_OP_SetServerFilter(const EQApplicationPacket *app);
	void Handle_Connect_OP_SpawnAppearance(const EQApplicationPacket *app);
	void Handle_Connect_OP_TGB(const EQApplicationPacket *app);
	void Handle_Connect_OP_UpdateAA(const EQApplicationPacket *app);
	void Handle_Connect_OP_WearChange(const EQApplicationPacket *app);
	void Handle_Connect_OP_WorldObjectsSent(const EQApplicationPacket *app);
	void Handle_Connect_OP_ZoneEntry(const EQApplicationPacket *app);
	/* Connected opcode handlers*/
	void Handle_OP_AAAction(const EQApplicationPacket *app);
	void Handle_OP_AchievementCompareRequest(const EQApplicationPacket *app);
	void Handle_OP_AchievementLinkRequest(const EQApplicationPacket *app);
	void Handle_OP_AchievementRequest(const EQApplicationPacket *app);
	void Handle_OP_AchievementReward(const EQApplicationPacket *app);
	void Handle_OP_RewardSelection(const EQApplicationPacket *app);
	void HandleRewardSelectionPacket(
		const EQApplicationPacket *app,
		RewardSelectionChannel channel
	);
	void Handle_OP_AcceptNewTask(const EQApplicationPacket *app);
	void Handle_OP_AdventureInfoRequest(const EQApplicationPacket *app);
	void Handle_OP_AdventureLeaderboardRequest(const EQApplicationPacket *app);
	void Handle_OP_AdventureMerchantPurchase(const EQApplicationPacket *app);
	void Handle_OP_AdventureMerchantRequest(const EQApplicationPacket *app);
	void Handle_OP_AdventureMerchantSell(const EQApplicationPacket *app);
	void Handle_OP_AdventureRequest(const EQApplicationPacket *app);
	void Handle_OP_AdventureStatsRequest(const EQApplicationPacket *app);
	void Handle_OP_AggroMeterLockTarget(const EQApplicationPacket *app);
	void Handle_OP_AltCurrencyMerchantRequest(const EQApplicationPacket *app);
	void Handle_OP_AltCurrencyPurchase(const EQApplicationPacket *app);
	void Handle_OP_AltCurrencyReclaim(const EQApplicationPacket *app);
	void Handle_OP_AltCurrencySell(const EQApplicationPacket *app);
	void Handle_OP_AltCurrencySellSelection(const EQApplicationPacket *app);
	void Handle_OP_Animation(const EQApplicationPacket *app);
	void Handle_OP_ApplyPoison(const EQApplicationPacket *app);
	void Handle_OP_Assist(const EQApplicationPacket *app);
	void Handle_OP_AssistGroup(const EQApplicationPacket *app);
	void Handle_OP_AugmentInfo(const EQApplicationPacket *app);
	void Handle_OP_AugmentItem(const EQApplicationPacket *app);
	void Handle_OP_AutoAttack(const EQApplicationPacket *app);
	void Handle_OP_AutoAttack2(const EQApplicationPacket *app);
	void Handle_OP_AutoFire(const EQApplicationPacket *app);
	void Handle_OP_Bandolier(const EQApplicationPacket *app);
	void Handle_OP_BankerChange(const EQApplicationPacket *app);
	void Handle_OP_Barter(const EQApplicationPacket *app);
	void Handle_OP_BazaarSearch(const EQApplicationPacket *app);
	void Handle_OP_Begging(const EQApplicationPacket *app);
	void Handle_OP_Bind_Wound(const EQApplicationPacket *app);
	void Handle_OP_BlockedBuffs(const EQApplicationPacket *app);
	void Handle_OP_BoardBoat(const EQApplicationPacket *app);
	void Handle_OP_BookButton(const EQApplicationPacket *app);
	void Handle_OP_BuffDefinition(const EQApplicationPacket *app);
	void Handle_OP_BuffRemoveRequest(const EQApplicationPacket *app);
	void Handle_OP_Bug(const EQApplicationPacket *app);
	void Handle_OP_Camp(const EQApplicationPacket *app);
	void Handle_OP_CancelTask(const EQApplicationPacket *app);
	void Handle_OP_CancelTrade(const EQApplicationPacket *app);
	void Handle_OP_CastSpell(const EQApplicationPacket *app);
	void Handle_OP_ChannelMessage(const EQApplicationPacket *app);
	void Handle_OP_ClearBlockedBuffs(const EQApplicationPacket *app);
	void Handle_OP_ClearNPCMarks(const EQApplicationPacket *app);
	void Handle_OP_ClearSurname(const EQApplicationPacket *app);
	void Handle_OP_ClickDoor(const EQApplicationPacket *app);
	void Handle_OP_ClickObject(const EQApplicationPacket *app);
	void Handle_OP_ClickObjectAction(const EQApplicationPacket *app);
	void Handle_OP_ClientTimeStamp(const EQApplicationPacket *app);
	void Handle_OP_ClientUpdate(const EQApplicationPacket *app);
//	void Handle_OP_CloseContainer(const EQApplicationPacket *app);
	void Handle_OP_CombatAbility(const EQApplicationPacket *app);
	void Handle_OP_ConfirmDelete(const EQApplicationPacket *app);
	void Handle_OP_Consent(const EQApplicationPacket *app);
	void Handle_OP_ConsentDeny(const EQApplicationPacket *app);
	void Handle_OP_Consider(const EQApplicationPacket *app);
	void Handle_OP_ConsiderCorpse(const EQApplicationPacket *app);
	void Handle_OP_Consume(const EQApplicationPacket *app);
	void Handle_OP_ControlBoat(const EQApplicationPacket *app);
	void Handle_OP_CorpseDrag(const EQApplicationPacket *app);
	void Handle_OP_CorpseDrop(const EQApplicationPacket *app);
	void Handle_OP_CreateObject(const EQApplicationPacket *app);
	void Handle_OP_CrystalCreate(const EQApplicationPacket *app);
	void Handle_OP_CrystalReclaim(const EQApplicationPacket *app);
	void Handle_OP_Damage(const EQApplicationPacket *app);
	void Handle_OP_Death(const EQApplicationPacket *app);
	void Handle_OP_DelegateAbility(const EQApplicationPacket *app);
	void Handle_OP_DeleteItem(const EQApplicationPacket *app);
	void Handle_OP_DeleteSpawn(const EQApplicationPacket *app);
	void Handle_OP_DeleteSpell(const EQApplicationPacket *app);
	void Handle_OP_Disarm(const EQApplicationPacket *app);
	void Handle_OP_DisarmTraps(const EQApplicationPacket *app);
	void Handle_OP_DoGroupLeadershipAbility(const EQApplicationPacket *app);
	void Handle_OP_DuelDecline(const EQApplicationPacket *app);
	void Handle_OP_DuelAccept(const EQApplicationPacket *app);
	void Handle_OP_Dye(const EQApplicationPacket *app);
	void Handle_OP_DzAddPlayer(const EQApplicationPacket *app);
	void Handle_OP_DzChooseZoneReply(const EQApplicationPacket *app);
	void Handle_OP_DzExpeditionInviteResponse(const EQApplicationPacket *app);
	void Handle_OP_DzListTimers(const EQApplicationPacket *app);
	void Handle_OP_DzMakeLeader(const EQApplicationPacket *app);
	void Handle_OP_DzPlayerList(const EQApplicationPacket *app);
	void Handle_OP_DzRemovePlayer(const EQApplicationPacket *app);
	void Handle_OP_DzSwapPlayer(const EQApplicationPacket *app);
	void Handle_OP_DzQuit(const EQApplicationPacket *app);
	void Handle_OP_Emote(const EQApplicationPacket *app);
	void Handle_OP_EndLootRequest(const EQApplicationPacket *app);
	void Handle_OP_EnvDamage(const EQApplicationPacket *app);
	void Handle_OP_EvolveItem(const EQApplicationPacket *app);
	void Handle_OP_FaceChange(const EQApplicationPacket *app);
	void Handle_OP_FeignDeath(const EQApplicationPacket *app);
	void Handle_OP_FindPersonRequest(const EQApplicationPacket *app);
	void Handle_OP_Fishing(const EQApplicationPacket *app);
	void Handle_OP_Forage(const EQApplicationPacket *app);
	void Handle_OP_FriendsWho(const EQApplicationPacket *app);
	void Handle_OP_GetGuildMOTD(const EQApplicationPacket *app);
	void Handle_OP_GetGuildsList(const EQApplicationPacket *app);
	void Handle_OP_GMBecomeNPC(const EQApplicationPacket *app);
	void Handle_OP_GMDelCorpse(const EQApplicationPacket *app);
	void Handle_OP_GMEmoteZone(const EQApplicationPacket *app);
	void Handle_OP_GMEndTraining(const EQApplicationPacket *app);
	void Handle_OP_GMFind(const EQApplicationPacket *app);
	void Handle_OP_GMGoto(const EQApplicationPacket *app);
	void Handle_OP_GMHideMe(const EQApplicationPacket *app);
	void Handle_OP_GMKick(const EQApplicationPacket *app);
	void Handle_OP_GMKill(const EQApplicationPacket *app);
	void Handle_OP_GMLastName(const EQApplicationPacket *app);
	void Handle_OP_GMNameChange(const EQApplicationPacket *app);
	void Handle_OP_GMSearchCorpse(const EQApplicationPacket *app);
	void Handle_OP_GMServers(const EQApplicationPacket *app);
	void Handle_OP_GMSummon(const EQApplicationPacket *app);
	void Handle_OP_GMToggle(const EQApplicationPacket *app);
	void Handle_OP_GMTraining(const EQApplicationPacket *app);
	void Handle_OP_GMTrainSkill(const EQApplicationPacket *app);
	void Handle_OP_GMZoneRequest(const EQApplicationPacket *app);
	void Handle_OP_GMZoneRequest2(const EQApplicationPacket *app);
	void Handle_OP_GroupAcknowledge(const EQApplicationPacket *app);
	void Handle_OP_GroupCancelInvite(const EQApplicationPacket *app);
	void Handle_OP_GroupDelete(const EQApplicationPacket *app);
	void Handle_OP_GroupDisband(const EQApplicationPacket *app);
	void Handle_OP_GroupFollow(const EQApplicationPacket *app);
	void Handle_OP_GroupFollow2(const EQApplicationPacket *app);
	void Handle_OP_GroupInvite(const EQApplicationPacket *app);
	void Handle_OP_GroupInvite2(const EQApplicationPacket *app);
	void Handle_OP_GroupMakeLeader(const EQApplicationPacket *app);
	void Handle_OP_GroupMentor(const EQApplicationPacket *app);
	void Handle_OP_GroupRoles(const EQApplicationPacket *app);
	void Handle_OP_GroupUpdate(const EQApplicationPacket *app);
	void Handle_OP_GuildBank(const EQApplicationPacket *app);
	void Handle_OP_GuildCreate(const EQApplicationPacket *app);
	void Handle_OP_GuildDelete(const EQApplicationPacket *app);
	void Handle_OP_GuildDemote(const EQApplicationPacket *app);
	void Handle_OP_GuildInvite(const EQApplicationPacket *app);
	void Handle_OP_GuildInviteAccept(const EQApplicationPacket *app);
	void Handle_OP_GuildLeader(const EQApplicationPacket *app);
	void Handle_OP_GuildManageBanker(const EQApplicationPacket *app);
	void Handle_OP_GuildNameRequest(const EQApplicationPacket *app);
	void Handle_OP_GuildOpenGuildWindow(const EQApplicationPacket *app);
	void Handle_OP_GuildBannerKitRequest(const EQApplicationPacket *app);
	void Handle_OP_GuildBannerStatusRequest(const EQApplicationPacket *app);
	void Handle_OP_GuildBannerSave(const EQApplicationPacket *app);
	void Handle_OP_GuildBannerPlant(const EQApplicationPacket *app);
	void Handle_OP_GuildBannerRemove(const EQApplicationPacket *app);
	void Handle_OP_GuildPeace(const EQApplicationPacket *app);
	void Handle_OP_GuildPromote(const EQApplicationPacket *app);
	void Handle_OP_GuildPublicNote(const EQApplicationPacket *app);
	void Handle_OP_GuildRemove(const EQApplicationPacket *app);
	void Handle_OP_GuildStatus(const EQApplicationPacket *app);
	void Handle_OP_GuildTributeModifyBenefits(const EQApplicationPacket* app);
	void Handle_OP_GuildTributeOptInOut(const EQApplicationPacket* app);
	void Handle_OP_GuildTributeSaveActiveTributes(const EQApplicationPacket* app);
	void Handle_OP_GuildTributeSelect(const EQApplicationPacket* app);
	void Handle_OP_GuildTributeToggle(const EQApplicationPacket* app);
	void Handle_OP_GuildUpdate(const EQApplicationPacket *app);
	void Handle_OP_GuildTributeDonateItem(const EQApplicationPacket* app);
	void Handle_OP_GuildTributeDonatePlat(const EQApplicationPacket* app);
	void Handle_OP_GuildWar(const EQApplicationPacket *app);
	void Handle_OP_HailstoneAddonMessage(const EQApplicationPacket *app);
	void Handle_OP_HailstoneGuild(const EQApplicationPacket *app);
	void Handle_OP_HailstoneContentRequest(const EQApplicationPacket *app);
	void Handle_OP_HailstoneSettingsRequest(const EQApplicationPacket *app);
	void Handle_OP_HailstoneManagementRequest(const EQApplicationPacket *app);
	void Handle_OP_HailstoneResumeRequest(const EQApplicationPacket *app);
	void Handle_OP_HsQuestNpcsRequest(const EQApplicationPacket *app);
	void Handle_OP_HsZoneLinksRequest(const EQApplicationPacket *app);
	void Handle_OP_Hide(const EQApplicationPacket *app);
	void Handle_OP_HideCorpse(const EQApplicationPacket *app);
	void Handle_OP_Ignore(const EQApplicationPacket *app);
	void Handle_OP_Illusion(const EQApplicationPacket *app);
	void Handle_OP_InspectAnswer(const EQApplicationPacket *app);
	void Handle_OP_InspectMessageUpdate(const EQApplicationPacket *app);
	void Handle_OP_InspectRequest(const EQApplicationPacket *app);
	void Handle_OP_InstillDoubt(const EQApplicationPacket *app);
	void Handle_OP_ItemLinkClick(const EQApplicationPacket *app);
	void Handle_OP_ItemLinkResponse(const EQApplicationPacket *app);
	void Handle_OP_ItemPreview(const EQApplicationPacket *app);
	void Handle_OP_ItemPreviewRequest(const EQApplicationPacket *app);
	void Handle_OP_ItemVerifyRequest(const EQApplicationPacket *app);
	void Handle_OP_Jump(const EQApplicationPacket *app);
	void Handle_OP_KeyRing(const EQApplicationPacket *app);
	void Handle_OP_KickPlayers(const EQApplicationPacket *app);
	void Handle_OP_LDoNButton(const EQApplicationPacket *app);
	void Handle_OP_LDoNDisarmTraps(const EQApplicationPacket *app);
	void Handle_OP_LDoNInspect(const EQApplicationPacket *app);
	void Handle_OP_LDoNOpen(const EQApplicationPacket *app);
	void Handle_OP_LDoNPickLock(const EQApplicationPacket *app);
	void Handle_OP_LDoNSenseTraps(const EQApplicationPacket *app);
	void Handle_OP_LeadershipExpToggle(const EQApplicationPacket *app);
	void Handle_OP_LeaveAdventure(const EQApplicationPacket *app);
	void Handle_OP_LeaveBoat(const EQApplicationPacket *app);
	void Handle_OP_LFGCommand(const EQApplicationPacket *app);
	void Handle_OP_LFGGetMatchesRequest(const EQApplicationPacket *app);
	void Handle_OP_LFGuild(const EQApplicationPacket *app);
	void Handle_OP_LFPCommand(const EQApplicationPacket *app);
	void Handle_OP_LFPGetMatchesRequest(const EQApplicationPacket *app);
	void Handle_OP_LoadSpellSet(const EQApplicationPacket *app);
	void Handle_OP_Logout(const EQApplicationPacket *app);
	void Handle_OP_LootItem(const EQApplicationPacket *app);
	void Handle_OP_LootRequest(const EQApplicationPacket *app);
	void Handle_OP_ManaChange(const EQApplicationPacket *app);
	void Handle_OP_MarketplaceRequestItems(const EQApplicationPacket *app);
	void Handle_OP_MarketplaceReady(const EQApplicationPacket *app);
	void Handle_OP_MarketplacePurchase(const EQApplicationPacket *app);
	void Handle_OP_Medding(const EQApplicationPacket *app);
	void Handle_OP_MemorizeSpell(const EQApplicationPacket *app);
	void Handle_OP_Mend(const EQApplicationPacket *app);
	void Handle_OP_MercenaryCommand(const EQApplicationPacket *app);
	void Handle_OP_MercenaryDataRequest(const EQApplicationPacket *app);
	void Handle_OP_MercenaryDataUpdateRequest(const EQApplicationPacket *app);
	void Handle_OP_MercenaryDismiss(const EQApplicationPacket *app);
	void Handle_OP_MercenaryHire(const EQApplicationPacket *app);
	void Handle_OP_MercenarySuspendRequest(const EQApplicationPacket *app);
	void Handle_OP_MercenarySwitch(const EQApplicationPacket *app);
	void Handle_OP_MercenaryTimerRequest(const EQApplicationPacket *app);
	void Handle_OP_MoveCoin(const EQApplicationPacket *app);
	void Handle_OP_MoveItem(const EQApplicationPacket *app);
	void Handle_OP_MoveMultipleItems(const EQApplicationPacket *app);
	void Handle_OP_OpenContainer(const EQApplicationPacket *app);
	void Handle_OP_OpenGuildTributeMaster(const EQApplicationPacket *app);
	void Handle_OP_OpenInventory(const EQApplicationPacket *app);
	void Handle_OP_OpenTributeMaster(const EQApplicationPacket *app);
	void Handle_OP_PetCommands(const EQApplicationPacket *app);
	void Handle_OP_Petition(const EQApplicationPacket *app);
    void Handle_OP_Feedback(const EQApplicationPacket *app);
	void Handle_OP_PetitionBug(const EQApplicationPacket *app);
    void Handle_OP_PetitionFeedback(const EQApplicationPacket *app);
    void Handle_OP_PetitionGuide(const EQApplicationPacket *app);
    void HandlePetitionLog(const EQApplicationPacket *app);
	void Handle_OP_PetitionCheckIn(const EQApplicationPacket *app);
	void Handle_OP_PetitionCheckout(const EQApplicationPacket *app);
	void Handle_OP_PetitionDelete(const EQApplicationPacket *app);
	void Handle_OP_PetitionRefresh(const EQApplicationPacket *app);
	void Handle_OP_SoulmarkInquiry(const EQApplicationPacket *app);
	void Handle_OP_SoulmarkAdd(const EQApplicationPacket *app);
    void Handle_OP_SoulmarkUpdate(const EQApplicationPacket *app);
    bool ValidateSoulmarkText(const std::string &text);
    void ResetSoulmarkSnapshot();
	bool ResolveSoulmarkTarget(const std::string &target_name, const std::string &target_pid, uint32 &account_id, uint32 &character_id, std::string &character_name);
	void SendSoulmarkList(uint32 account_id);
    void ResendSoulmarkSnapshot();
	void Handle_OP_PetitionResolve(const EQApplicationPacket *app);
	void Handle_OP_PetitionUnCheckout(const EQApplicationPacket *app);
	void Handle_OP_PlayerStateAdd(const EQApplicationPacket *app);
	void Handle_OP_PlayerStateRemove(const EQApplicationPacket *app);
	void Handle_OP_PickPocket(const EQApplicationPacket *app);
	void Handle_OP_PickZone(const EQApplicationPacket *app);
	void Handle_OP_PopupResponse(const EQApplicationPacket *app);
	void Handle_OP_PotionBelt(const EQApplicationPacket *app);
	void Handle_OP_PurchaseLeadershipAA(const EQApplicationPacket *app);
	void Handle_OP_PVPLeaderBoardDetailsRequest(const EQApplicationPacket *app);
	void Handle_OP_PVPLeaderBoardRequest(const EQApplicationPacket *app);
	void Handle_OP_QueryUCSServerStatus(const EQApplicationPacket *app);
	void Handle_OP_RaidCommand(const EQApplicationPacket *app);
	void Handle_OP_RaidDelegateAbility(const EQApplicationPacket* app);
	void Handle_OP_FellowshipAction(const EQApplicationPacket *app);
	void Handle_OP_FellowshipKitRequest(const EQApplicationPacket *app);
	void Handle_OP_OfflineMode(const EQApplicationPacket *app);
	void Handle_OP_MercenaryAssistMode(const EQApplicationPacket *app);
	void Handle_OP_MercenaryCallForAssist(const EQApplicationPacket *app);
	void Handle_OP_ChangeMercName(const EQApplicationPacket *app);
	void Handle_OP_Uptime(const EQApplicationPacket *app);
	void Handle_OP_DecayCorpse(const EQApplicationPacket *app);

	// [parity:small-a] begin
	void Handle_OP_BecomePVPPrompt(const EQApplicationPacket *app);
	void Handle_OP_ExpeditionFindEntrance(const EQApplicationPacket *app);
	// [parity:small-a] end

	// [parity:small-b] begin
	// [parity:small-b] end

	// [parity:race-change] begin
	void Handle_OP_RaceChangeQuery(const EQApplicationPacket *app);
	void Handle_OP_RaceChangeConfirm(const EQApplicationPacket *app);
	// [parity:race-change] end

	// [parity:trophy-tribute] begin
	void Handle_OP_TrophyTributeRequest(const EQApplicationPacket *app);
	void Handle_OP_TrophyTributeSlot(const EQApplicationPacket *app);
	void Handle_OP_TrophyTributeToggle(const EQApplicationPacket *app);
	void Handle_OP_GuildTrophyToggle(const EQApplicationPacket *app);
	void Handle_OP_GuildTrophyEdit(const EQApplicationPacket *app);
	void Handle_OP_GuildTrophySave(const EQApplicationPacket *app);
	void Handle_OP_GuildTrophyOptInOut(const EQApplicationPacket *app);
	void Handle_OP_EndGuildTributeMaster(const EQApplicationPacket *app);
	// [parity:trophy-tribute] end

	// [parity:merc-fellowship] begin
	void Handle_OP_MercenaryTransfer(const EQApplicationPacket *app);
	void Handle_OP_MercenaryTransferResult(const EQApplicationPacket *app);
	void Handle_OP_MercenaryUpgradeReply(const EQApplicationPacket *app);
	// [parity:merc-fellowship] end

	// [parity:find-misc] begin
	void Handle_OP_FindLocationInit(const EQApplicationPacket *app);
	void Handle_OP_FindConnectionsInit(const EQApplicationPacket *app);
	void Handle_OP_ChatCopyLine(const EQApplicationPacket *app);
	// [parity:find-misc] end

	// [parity:housing-guild] begin
	void Handle_OP_GuildPeaceResult(const EQApplicationPacket *app);
	void Handle_OP_GuildWarResult(const EQApplicationPacket *app);
	void Handle_OP_RealEstateAnchorOffer(const EQApplicationPacket *app);
	// [parity:housing-guild] end

	// [parity:shrouds] begin
	void Handle_OP_ShroudRequestStats(const EQApplicationPacket *app);
	void Handle_OP_ShroudSelect(const EQApplicationPacket *app);
	void Handle_OP_ShroudSelectCancel(const EQApplicationPacket *app);
	void Handle_OP_ShroudRequestAbility(const EQApplicationPacket *app);
	void Handle_OP_ShroudRequestItem(const EQApplicationPacket *app);
	void Handle_OP_AltStorage(const EQApplicationPacket *app);
	void Handle_OP_MonsterMissionCatalog(const EQApplicationPacket *app);
	void Handle_OP_MonsterMissionStats(const EQApplicationPacket *app);
	void Handle_OP_MonsterMissionAbility(const EQApplicationPacket *app);
	void Handle_OP_MonsterMissionItem(const EQApplicationPacket *app);
	void Handle_OP_MonsterMissionSelect(const EQApplicationPacket *app);
	// [parity:shrouds] end

	void Handle_OP_RaidClearNPCMarks(const EQApplicationPacket* app);
	void Handle_OP_RandomReq(const EQApplicationPacket* app);
	void Handle_OP_ReadBook(const EQApplicationPacket *app);
	void Handle_OP_RealEstatePurchase(const EQApplicationPacket *app);
	void Handle_OP_RealEstateMoveOut(const EQApplicationPacket *app);
	void Handle_OP_RealEstateOptOut(const EQApplicationPacket *app);
	void Handle_OP_RealEstateTransfer(const EQApplicationPacket *app);
	void Handle_OP_RealEstateOffer(const EQApplicationPacket *app);
	void Handle_OP_RealEstateSaveAccess(const EQApplicationPacket *app);
	void Handle_OP_RealEstateEscrow(const EQApplicationPacket *app);
	void Handle_OP_NeighborhoodPollVote(const EQApplicationPacket *app);
	void Handle_OP_RealEstateSearch(const EQApplicationPacket *app);
	void Handle_OP_RealEstateTravel(const EQApplicationPacket *app);
	void Handle_OP_RealEstateLeave(const EQApplicationPacket *app);
	void Handle_OP_RealEstateObjectMenu(const EQApplicationPacket *app);
	void Handle_OP_RealEstatePlaceRequest(const EQApplicationPacket *app);
	void Handle_OP_RealEstatePlaceConfirm(const EQApplicationPacket *app);
	void Handle_OP_RealEstateItemMove(const EQApplicationPacket *app);
	void Handle_OP_RealEstateMoveToInventory(const EQApplicationPacket *app);
	void Handle_OP_RealEstateStowPlaced(const EQApplicationPacket *app);
	void Handle_OP_RealEstateSwapHouses(const EQApplicationPacket *app);
	void Handle_OP_RealEstatePackCrate(const EQApplicationPacket *app);
	void Handle_OP_RealEstateInspect(const EQApplicationPacket *app);
	void Handle_OP_RecipeAutoCombine(const EQApplicationPacket *app);
	void Handle_OP_RecipeDetails(const EQApplicationPacket *app);
	void Handle_OP_RecipesFavorite(const EQApplicationPacket *app);
	void Handle_OP_RecipesSearch(const EQApplicationPacket *app);
	void Handle_OP_RemoveBlockedBuffs(const EQApplicationPacket *app);
	void Handle_OP_RemoveTrap(const EQApplicationPacket *app);
	void Handle_OP_Report(const EQApplicationPacket *app);
	void Handle_OP_RequestDuel(const EQApplicationPacket *app);
	void Handle_OP_RequestTitles(const EQApplicationPacket *app);
	void Handle_OP_RespawnWindow(const EQApplicationPacket *app);
	void Handle_OP_Rewind(const EQApplicationPacket *app);
	void Handle_OP_RezzAnswer(const EQApplicationPacket *app);
	void Handle_OP_Sacrifice(const EQApplicationPacket *app);
	void Handle_OP_SafeFallSuccess(const EQApplicationPacket *app);
	void Handle_OP_Save(const EQApplicationPacket *app);
	void Handle_OP_SaveOnZoneReq(const EQApplicationPacket *app);
	void Handle_OP_SelectTribute(const EQApplicationPacket *app);
	void Handle_OP_SenseHeading(const EQApplicationPacket *app);
	void Handle_OP_SenseTraps(const EQApplicationPacket *app);
	void Handle_OP_SetGuildMOTD(const EQApplicationPacket *app);
	void Handle_OP_SetRunMode(const EQApplicationPacket *app);
	void Handle_OP_SetServerFilter(const EQApplicationPacket *app);
	void Handle_OP_SetStartCity(const EQApplicationPacket *app);
	void Handle_OP_SetTitle(const EQApplicationPacket *app);
	void Handle_OP_Shielding(const EQApplicationPacket *app);
	void Handle_OP_ShopEnd(const EQApplicationPacket *app);
	void Handle_OP_ShopPlayerBuy(const EQApplicationPacket *app);
	void Handle_OP_ShopPlayerSell(const EQApplicationPacket *app);
	void Handle_OP_ShopRequest(const EQApplicationPacket *app);
	void Handle_OP_Sneak(const EQApplicationPacket *app);
	void Handle_OP_SpawnAppearance(const EQApplicationPacket *app);
	void Handle_OP_Split(const EQApplicationPacket *app);
	void Handle_OP_Surname(const EQApplicationPacket *app);
	void Handle_OP_SwapSpell(const EQApplicationPacket *app);
	void Handle_OP_TargetCommand(const EQApplicationPacket *app);
	void Handle_OP_TargetMouse(const EQApplicationPacket *app);
	void Handle_OP_TaskHistoryRequest(const EQApplicationPacket *app);
	void Handle_OP_TaskTimers(const EQApplicationPacket *app);
	void Handle_OP_Taunt(const EQApplicationPacket *app);
	void Handle_OP_TestBuff(const EQApplicationPacket *app);
	void Handle_OP_TGB(const EQApplicationPacket *app);
	void Handle_OP_Track(const EQApplicationPacket *app);
	void Handle_OP_TrackTarget(const EQApplicationPacket *app);
	void Handle_OP_TrackUnknown(const EQApplicationPacket *app);
	void Handle_OP_TradeAcceptClick(const EQApplicationPacket *app);
	void Handle_OP_TradeBusy(const EQApplicationPacket *app);
	void Handle_OP_Trader(const EQApplicationPacket *app);
	void Handle_OP_TradeRequest(const EQApplicationPacket *app);
	void Handle_OP_TradeRequestAck(const EQApplicationPacket *app);
	void Handle_OP_TraderShop(const EQApplicationPacket *app);
	void Handle_OP_TradeSkillCombine(const EQApplicationPacket *app);
	void Handle_OP_TradeSkillRecipeInspect(const EQApplicationPacket* app);
	void Handle_OP_Translocate(const EQApplicationPacket *app);
	void Handle_OP_TributeItem(const EQApplicationPacket *app);
	void Handle_OP_TributeMoney(const EQApplicationPacket *app);
	void Handle_OP_TributeToggle(const EQApplicationPacket *app);
	void Handle_OP_TributeUpdate(const EQApplicationPacket *app);
	void Handle_OP_UpdateAura(const EQApplicationPacket *app);
	void Handle_OP_VetClaimRequest(const EQApplicationPacket *app);
	void Handle_OP_VoiceMacroIn(const EQApplicationPacket *app);
	void Handle_OP_WearChange(const EQApplicationPacket *app);
	void Handle_OP_WhoAllRequest(const EQApplicationPacket *app);
	void Handle_OP_XTargetAutoAddHaters(const EQApplicationPacket *app);
	void Handle_OP_XTargetOpen(const EQApplicationPacket *app);
	void Handle_OP_XTargetRequest(const EQApplicationPacket *app);
	void Handle_OP_YellForHelp(const EQApplicationPacket *app);
	void Handle_OP_ZoneChange(const EQApplicationPacket *app);
	void Handle_OP_ResetAA(const EQApplicationPacket *app);
	void Handle_OP_MovementHistoryList(const EQApplicationPacket* app);
	void Handle_OP_UnderWorld(const EQApplicationPacket* app);

	// shared tasks
	void Handle_OP_SharedTaskRemovePlayer(const EQApplicationPacket *app);
	void Handle_OP_SharedTaskAddPlayer(const EQApplicationPacket *app);
	void Handle_OP_SharedTaskMakeLeader(const EQApplicationPacket *app);
	void Handle_OP_SharedTaskInviteResponse(const EQApplicationPacket *app);
	void Handle_OP_SharedTaskAccept(const EQApplicationPacket *app);
	void Handle_OP_SharedTaskQuit(const EQApplicationPacket *app);
	void Handle_OP_SharedTaskPlayerList(const EQApplicationPacket *app);

	void Handle_OP_ShopSendParcel(const EQApplicationPacket *app);
	void Handle_OP_ShopRetrieveParcel(const EQApplicationPacket *app);
