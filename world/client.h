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

#pragma once

#include "common/content_feed.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone/caps.h"
#include "common/hs_world_warm.h"
#include "common/emu_opcodes.h"
#include "common/eq_packet_structs.h"
#include "common/inventory_profile.h"
#include "common/linked_list.h"
#include "common/timer.h"
#include "world/cliententry.h"

#include <string>
#include <vector>

class EQApplicationPacket;
class EQStreamInterface;
class ZoneServer;

class Client {
public:
	Client(EQStreamInterface* ieqs);
	~Client();

	bool	Process();
	void	SendCharInfo();
	void	SendMaxCharCreate();
	void	SendMembership();
	void	SendMembershipSettings();
	void	EnterWorld(bool TryBootup = true);
	void	TellClientZoneUnavailable();
	void	QueuePacket(const EQApplicationPacket* app, bool ack_req = true);
	void	Clearance(int8 response);
	void	SendGuildList();
	void	SendEnterWorld(std::string name);
	void	SendExpansionInfo();
	void	SendLogServer();
	void	SendApproveWorld();
	void	SendPostEnterWorld();
	void    SendGuildTributeFavorAndTimer(uint32 favor, uint32 time_remaining);
	void    SendGuildTributeOptInToggle(const GuildTributeMemberToggle* in);

	inline uint32		GetIP()				{ return ip; }
	inline uint16		GetPort()			{ return port; }
	inline uint32		GetZoneID()			{ return zone_id; }
	inline uint32		GetInstanceID()		{ return instance_id; }
	inline uint32		WaitingForBootup()	{ return zone_waiting_for_bootup; }
	inline const char *	GetAccountName()	{ if (cle) { return cle->AccountName(); } return "NOCLE"; }
	inline int16		GetAdmin()			{ if (cle) { return cle->Admin(); } return 0; }
	inline uint32		GetAccountID()		{ if (cle) { return cle->AccountID(); } return 0; }
	inline uint32		GetWID()			{ if (cle) { return cle->GetID(); } return 0; }
	inline uint32		GetLSID()			{ if (cle) { return cle->LSID(); } return 0; }
	// The Hailstone handshake as the zone is told it: the client's protocol, and the capability bits the client
	// has, was offered in this connection's handshake, and world still has. A client decides at the handshake, so
	// a bit world gained afterwards is not one it was offered.
	uint16 GetHailstoneProtocol() const { return m_hailstone_protocol; }
	uint32 GetHailstoneCaps() const { return hs::caps::Negotiated(m_hailstone_caps, m_hailstone_offered_caps, HailstoneServerCaps()); }
	bool   IsContentFeedClient() const { return (GetHailstoneCaps() & HAILSTONE_CAP_CONTENT_FEED) != 0; }
	uint32 GetHailstoneContent() const { return m_hailstone_content; } // the content version its hello named
	// The play session (docs/server/client-resume.md 5.2): drawn at OP_EnterWorld from character select, kept in
	// the CLE across zoning. 0 before OP_EnterWorld.
	uint64 GetHailstoneSession() const { return m_hailstone_session; }
	bool   IsPlayerZoning() const { return is_player_zoning; }
	inline const char*	GetLSKey()			{ if (cle) { return cle->GetLSKey(); } return "NOKEY"; }
	inline uint32		GetCharID()			{ return charid; }
	inline const char*	GetCharName()		{ return char_name; }
	inline EQ::versions::ClientVersion	GetClientVersion()	{ return m_ClientVersion; }
	inline ClientListEntry* GetCLE()		{ return cle; }
	inline void			SetCLE(ClientListEntry* iCLE)			{ cle = iCLE; }
	bool StoreCharacter(
		uint32 account_id,
		PlayerProfile_Struct *p_player_profile_struct,
		EQ::InventoryProfile *p_inventory_profile
	);

private:

	uint32	ip;
	uint16	port;
	uint32	charid;
	char	char_name[64];
	uint32	zone_id;
	uint32	instance_id;
	bool	is_player_zoning;
	Timer	autobootup_timeout;
	uint32	zone_waiting_for_bootup;
	bool	enter_world_triggered;

	bool StartInTutorial;

	// From the Hailstone handshake in OP_SendLoginInfo (common/hailstone_protocol.h); protocol 0 = none sent.
	uint16      m_hailstone_protocol = 0;
	uint32      m_hailstone_caps     = 0;
	uint32      m_hailstone_offered_caps = 0; // the caps of the handshake this connection was sent
	hs::content::RequestGate m_content_gate; // meters this connection's content requests
	uint32      m_hailstone_content  = 0;
	std::string m_hailstone_build;
	uint64      m_hailstone_session = 0; // TakeHailstoneSession

	// W5-4b (world-ha.md 5.4, 5.6): an OP_EnterWorld held while another session's lease on the character is live
	std::vector<uint8>             m_enter_packet;
	bool                           m_enter_waiting       = false;
	bool                           m_enter_lease_checked = false; // the held packet runs again: no second check
	uint64                         m_enter_deadline      = 0;
	uint64                         m_enter_next          = 0;
	std::vector<hs::warm::Intent> m_intents; // this login's character writes, for the zone (SendIntents)
	hs::lease::Mode LeaseMode() const;
	bool   HoldForLease(const EQApplicationPacket* app);
	void   ProcessLeaseWait();
	void   AddIntent(hs::warm::Intent::Kind kind, uint8 slot = 0, uint32 zone = 0);
	uint32 BindZone(uint8 slot, uint32& instance);
	uint32 SafeReturnIntent(uint32 instance_zone_id, uint32 instance);
	void   SendIntents(ZoneServer* zs);
	void   DeleteCharacterUnlessOnline(const std::string& name);
	EQ::versions::ClientVersion m_ClientVersion;
	uint32 m_ClientVersionBit;
	bool OPCharCreate(char *name, CharCreate_Struct *cc);

	void TakeHailstoneSession();
	void SetClassStartingSkills( PlayerProfile_Struct *pp );
	void SetRaceStartingSkills( PlayerProfile_Struct *pp );
	void SetRacialLanguages( PlayerProfile_Struct *pp );
	void SetClassLanguages(PlayerProfile_Struct *pp);

	ClientListEntry* cle;
	Timer	connect;
	bool seen_character_select;

	bool HandlePacket(const EQApplicationPacket *app);
	bool HandleNameApprovalPacket(const EQApplicationPacket *app);
	bool HandleSendLoginInfoPacket(const EQApplicationPacket *app);
	bool HandleGenerateRandomNamePacket(const EQApplicationPacket *app);
	bool HandleCharacterCreateRequestPacket(const EQApplicationPacket *app);
	bool HandleCharacterCreatePacket(const EQApplicationPacket *app);
	bool HandleEnterWorldPacket(const EQApplicationPacket *app);
	void SendEnterWorldRefusal(EmuOpcode op);
	void RefuseCharacter();
	bool HandleDeleteCharacterPacket(const EQApplicationPacket *app);
	bool HandleZoneChangePacket(const EQApplicationPacket *app);
	bool HandleChecksumPacket(const EQApplicationPacket *app);
	bool ChecksumVerificationCRCEQGame(uint64 checksum);
	bool ChecksumVerificationCRCSkillCaps(uint64 checksum);
	bool ChecksumVerificationCRCBaseData(uint64 checksum);

	EQStreamInterface* eqs;
	bool CanTradeFVNoDropItem();
	void RecordPossibleHack(const std::string& message);
	void SendUnsupportedClientPacket(const std::string& message);
	void ReadHailstoneHello(const EQApplicationPacket *app);
	bool IsHailstoneAdmitted() const;
	// [client] min_build (the served policy's server keys): true when unset, or this client's Hailstone build is at
	// or above it. Checked at character select and OP_EnterWorld only, never on a zoning login.
	bool IsHailstoneBuildAdmitted() const;
	void SendHailstoneHandshake();
	void SendHailstoneSession();
	// OP_HailstoneSelectMessage (0x1446, hailstone-native.md 7, slice W5-4n) when bit 4 was negotiated: the client
	// shows `text` at character select (in place of the next OP_ZoneUnavail's popup with REPLACES_NEXT). Returns
	// whether it was sent; a stock RoF2 client (or a Hailstone build without the bit) is sent nothing.
	bool SendHailstoneSelectMessage(uint16 reason, uint16 flags, std::string_view text);
	uint32 HailstoneServerCaps() const;
	bool HandleHailstoneContentRequest(const EQApplicationPacket *app);
	void AnswerHailstoneContentRequest(std::string_view request);

	void LoadDataBucketsCache();
	void ClearDataBucketsCache();
};

bool CheckCharCreateInfoSoF(CharCreate_Struct *cc);
