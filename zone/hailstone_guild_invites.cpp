#include "zone/hailstone_guild_invites.h"

#include "common/eq_packet_structs.h"
#include "common/eqemu_logsys.h"
#include "common/guilds.h"
#include "common/hailstone/guild_invite_table.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/guild_mgr.h"
#include "zone/worldserver.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>

#include "zone/zone_globals.h"

namespace HailstoneGuildInvites {

namespace {

// OP_HailstoneGuild / OP_HailstoneGuildReply (hailstone-client src/net/social_packets.h): u32 magic, u16 version,
// u16 action, char name[64], u32 guild, u32 value.
constexpr uint32 kMagic      = 0x47534d4e;
constexpr uint16 kVersion    = 1;
constexpr uint16 kHello      = 0;
constexpr uint32 kPacketSize = 80;

int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()
	).count();
}

std::string Field(const char *s, size_t size)
{
	return std::string(s, strnlen(s, size));
}

// A character name as players type it: letters only (EQEmu names), so nothing odd reaches world or the logs.
bool PlausibleName(const std::string &name)
{
	if (name.empty() || name.size() >= 64) {
		return false;
	}
	for (char ch : name) {
		if (!std::isalpha(static_cast<unsigned char>(ch))) {
			return false;
		}
	}
	return true;
}

ServerHailstoneGuildInvite_Struct Blank(uint8 action)
{
	ServerHailstoneGuildInvite_Struct s{};
	s.action = action;
	return s;
}

void Send(const ServerHailstoneGuildInvite_Struct &s)
{
	ServerPacket pack(ServerOP_HailstoneGuildInvite, sizeof(s));
	std::memcpy(pack.pBuffer, &s, sizeof(s));
	worldserver.SendPacket(&pack);
}

// The invitee's zone could not show or complete the invitation: world clears its record and tells the inviter.
void SendUndeliverable(const ServerHailstoneGuildInvite_Struct &in, uint8 result)
{
	auto out   = in;
	out.action = HailstoneGuildInviteAction::Answer;
	out.result = result;
	out.rank   = GUILD_INVITE_DECLINE;
	Send(out);
}

hailstone::GuildInviteTargets &Targets()
{
	thread_local static hailstone::GuildInviteTargets targets(60000); // per zone thread (H5-3b)
	return targets;
}

void Deliver(const ServerHailstoneGuildInvite_Struct &in)
{
	Client *c = entity_list.GetClientByCharID(in.invitee_char_id);
	if (!c) {
		SendUndeliverable(in, HailstoneGuildInviteResult::NotOnline);
		return;
	}
	if (c->IsInAGuild()) {
		SendUndeliverable(in, HailstoneGuildInviteResult::InAGuild);
		return;
	}
	if (c->GetPendingGuildInvitation()) {
		SendUndeliverable(in, HailstoneGuildInviteResult::Considering);
		return;
	}

	guild_mgr.RecordInvite(
		c->CharacterID(), in.guild_id, static_cast<uint8>(in.rank), in.inviter_char_id,
		hailstone::ZoneGuildInviteKind::Join, true
	);
	c->SetPendingGuildInvitation(true);

	// As the same-zone path sends it (Client::Handle_OP_GuildInvite).
	EQApplicationPacket app(OP_GuildInvite, sizeof(GuildCommand_Struct));
	auto                gc = reinterpret_cast<GuildCommand_Struct *>(app.pBuffer);
	strn0cpy(gc->othername, c->GetName(), sizeof(gc->othername));
	strn0cpy(gc->myname, in.inviter, sizeof(gc->myname));
	gc->guildeqid = static_cast<uint16>(in.guild_id);
	gc->officer   = in.rank;
	c->QueuePacket(&app);

	LogGuilds(
		"[{}] ([{}]) invites [{}] ([{}]) from another zone into guild [{}] at rank [{}]",
		in.inviter, in.inviter_char_id, c->GetName(), c->CharacterID(), in.guild_id, in.rank
	);
}

void TellInviter(const ServerHailstoneGuildInvite_Struct &in)
{
	Client *c = entity_list.GetClientByCharID(in.inviter_char_id);
	if (!c) {
		return;
	}
	switch (in.result) {
		case HailstoneGuildInviteResult::NotOnline:
			c->Message(Chat::Red, "Prospective guild member %s is not online.", in.invitee);
			break;
		case HailstoneGuildInviteResult::InAGuild:
			c->Message(Chat::Red, "Player is in a guild.");
			break;
		case HailstoneGuildInviteResult::Considering:
			c->Message(Chat::Red, "That person is already considering a guild invitation.");
			break;
		case HailstoneGuildInviteResult::Declined:
			c->Message(Chat::Yellow, "The player declined the guild invite.");
			break;
		case HailstoneGuildInviteResult::Joined:
			c->Message(Chat::Yellow, "%s has joined the guild.", in.invitee);
			break;
		case HailstoneGuildInviteResult::Expired:
			c->Message(Chat::Yellow, "Your guild invitation to %s has expired.", in.invitee);
			break;
		case HailstoneGuildInviteResult::Failed:
			c->Message(Chat::Red, "%s accepted your guild invitation, but could not be added to the guild.", in.invitee);
			break;
		default:
			break;
	}
}

void Join(const ServerHailstoneGuildInvite_Struct &in)
{
	auto result = [&](uint8 r) {
		auto out   = in;
		out.action = HailstoneGuildInviteAction::Result;
		out.result = r;
		Send(out);
	};

	Client *c = entity_list.GetClientByCharID(in.invitee_char_id);
	if (!c) {
		LogGuilds("Join for [{}] ([{}]) into guild [{}]: not in this zone any more", in.invitee, in.invitee_char_id, in.guild_id);
		result(HailstoneGuildInviteResult::NotOnline);
		return;
	}
	if (c->IsInAGuild()) {
		LogGuilds("Join for [{}] into guild [{}] refused: now in guild [{}]", c->GetName(), in.guild_id, c->GuildID());
		c->Message(Chat::Yellow, "You are already in a guild.  Please leave that guild first.");
		result(HailstoneGuildInviteResult::InAGuild);
		return;
	}
	// World has already used up the invitation, so a join that cannot complete tells both sides.
	auto failed = [&]() {
		c->Message(Chat::Red, "You could not be added to the guild.");
		result(HailstoneGuildInviteResult::Failed);
	};
	if (in.rank <= GUILD_LEADER || in.rank > GUILD_RECRUIT) {
		LogGuilds("Join for [{}] into guild [{}] refused: rank [{}]", c->GetName(), in.guild_id, in.rank);
		failed();
		return;
	}
	if (!guild_mgr.GetGuildByGuildID(in.guild_id)) {
		guild_mgr.RefreshGuild(in.guild_id); // a guild this zone has not loaded yet
	}
	if (!guild_mgr.GetGuildByGuildID(in.guild_id)) {
		LogGuilds("Join for [{}] into guild [{}] refused: no such guild (deleted?)", c->GetName(), in.guild_id);
		failed();
		return;
	}
	if (!guild_mgr.SetGuild(c, in.guild_id, static_cast<uint8>(in.rank))) {
		LogGuilds("Join for [{}] into guild [{}] at rank [{}] failed", c->GetName(), in.guild_id, in.rank);
		failed();
		return;
	}
	c->SetGuildListDirty(false);
	// World forwards ServerOP_GuildMemberAdd only to zones that already hold a member of the guild, so a new member
	// alone in its zone gets its ranks, rank names and roster here.
	c->SendGuildRanks();
	c->SendGuildRankNames();
	c->SendGuildMembersList();

	LogGuilds(
		"Adding [{}] ([{}]) to guild [{}] ([{}]) at rank [{}], invited by [{}] from another zone",
		c->GetName(), c->CharacterID(), guild_mgr.GetGuildName(in.guild_id), in.guild_id, in.rank, in.inviter
	);
	result(HailstoneGuildInviteResult::Joined);
}

} // namespace

bool AcrossZones()
{
	return RuleB(Guild, InviteAcrossZones);
}

void HandleHello(Client *c, const EQApplicationPacket *app)
{
	if (!c || app->size < kPacketSize) {
		return;
	}
	uint32 magic = 0;
	uint16 version = 0, action = 0;
	std::memcpy(&magic, app->pBuffer, 4);
	std::memcpy(&version, app->pBuffer + 4, 2);
	std::memcpy(&action, app->pBuffer + 6, 2);
	if (magic != kMagic || version != kVersion) {
		return;
	}
	if (action != kHello) {
		LogGuilds("Dropped Hailstone guild packet action [{}] from [{}]", action, c->GetName());
		return;
	}

	// Value 0: no script invitations; the client sends the stock packets, which world carries across zones.
	EQApplicationPacket out(OP_HailstoneGuildReply, kPacketSize);
	std::memcpy(out.pBuffer, &kMagic, 4);
	std::memcpy(out.pBuffer + 4, &kVersion, 2);
	std::memcpy(out.pBuffer + 6, &kHello, 2);
	c->QueuePacket(&out);
}

bool SendInvite(Client *inviter, const std::string &invitee, uint32 rank)
{
	if (!AcrossZones()) {
		return false;
	}
	if (!hailstone::GuildInviteRankAllowed(rank, inviter->GuildRank())) {
		inviter->Message(Chat::Red, "Invalid rank.");
		return true;
	}
	if (!PlausibleName(invitee)) {
		inviter->Message(Chat::Red, "Prospective guild member %s is not online.", invitee.c_str());
		return true;
	}
	const uint32 max = static_cast<uint32>(std::max(0, RuleI(Guild, InviteTargetsPerMinute)));
	if (!Targets().Allow(inviter->CharacterID(), invitee, max, NowMs())) {
		inviter->Message(
			Chat::Red,
			"You have invited %u players in the last minute; wait before inviting more.",
			max
		);
		LogGuilds("[{}] invites too many players across zones; [{}] refused", inviter->GetName(), invitee);
		return true;
	}
	if (!worldserver.Connected()) {
		inviter->Message(Chat::Red, "Error: World server disconnected");
		return true;
	}

	auto s            = Blank(HailstoneGuildInviteAction::Invite);
	s.guild_id        = inviter->GuildID();
	s.rank            = rank;
	s.inviter_char_id = inviter->CharacterID();
	strn0cpy(s.inviter, inviter->GetName(), sizeof(s.inviter));
	strn0cpy(s.invitee, invitee.c_str(), sizeof(s.invitee));
	Send(s);

	LogGuilds(
		"[{}] ([{}]) invites [{}] in another zone into guild [{}] at rank [{}]",
		inviter->GetName(), inviter->CharacterID(), invitee, s.guild_id, rank
	);
	return true;
}

bool SendAnswer(Client *invitee, const std::string &inviter, uint32 guild_id, uint32 response)
{
	if (!AcrossZones() || !worldserver.Connected()) {
		return false;
	}
	auto s            = Blank(HailstoneGuildInviteAction::Answer);
	s.guild_id        = guild_id;
	s.rank            = response;
	s.invitee_char_id = invitee->CharacterID();
	strn0cpy(s.inviter, inviter.c_str(), sizeof(s.inviter));
	strn0cpy(s.invitee, invitee->GetName(), sizeof(s.invitee));
	Send(s);
	return true;
}

void HandleWorldMessage(ServerPacket *pack)
{
	if (pack->size != sizeof(ServerHailstoneGuildInvite_Struct)) {
		LogGuilds("ServerOP_HailstoneGuildInvite of size [{}], expected [{}]", pack->size, sizeof(ServerHailstoneGuildInvite_Struct));
		return;
	}
	auto in = *reinterpret_cast<const ServerHailstoneGuildInvite_Struct *>(pack->pBuffer);
	in.inviter[sizeof(in.inviter) - 1] = '\0';
	in.invitee[sizeof(in.invitee) - 1] = '\0';

	switch (in.action) {
		case HailstoneGuildInviteAction::Deliver:
			Deliver(in);
			break;
		case HailstoneGuildInviteAction::Result:
			TellInviter(in);
			break;
		case HailstoneGuildInviteAction::Join:
			Join(in);
			break;
		default:
			LogGuilds("ServerOP_HailstoneGuildInvite with unexpected action [{}]", in.action);
			break;
	}
}

} // namespace HailstoneGuildInvites
