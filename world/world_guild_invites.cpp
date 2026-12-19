#include "world/world_guild_invites.h"

#include "common/eqemu_logsys.h"
#include "common/guilds.h"
#include "common/hailstone/guild_invite_table.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "world/cliententry.h"
#include "world/clientlist.h"
#include "world/zoneserver.h"

#include <chrono>
#include <cstring>

namespace WorldGuildInvites {

namespace {

hailstone::GuildInviteTable &Table()
{
	static hailstone::GuildInviteTable table(hailstone::kGuildInviteLifetimeMs);
	return table;
}

int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()
	).count();
}

void SendTo(ZoneServer *to, const ServerHailstoneGuildInvite_Struct &s)
{
	ServerPacket pack(ServerOP_HailstoneGuildInvite, sizeof(s));
	std::memcpy(pack.pBuffer, &s, sizeof(s));
	to->SendPacket(&pack);
}

// The zone a character is in now, or null.
ZoneServer *ZoneOf(uint32 char_id)
{
	auto cle = char_id ? ClientList::Instance()->FindCLEByCharacterID(char_id) : nullptr;
	if (!cle || cle->Online() != CLE_Status::InZone || !cle->Server()) {
		return nullptr;
	}
	return cle->Server();
}

bool StillOnline(uint32 char_id)
{
	auto cle = ClientList::Instance()->FindCLEByCharacterID(char_id);
	return cle && (cle->Online() == CLE_Status::InZone || cle->Online() == CLE_Status::Zoning);
}

// Action 4 to the inviter's zone (or `fallback` when world cannot place the inviter).
void TellInviter(ServerHailstoneGuildInvite_Struct s, uint8 result, ZoneServer *fallback = nullptr)
{
	s.action = HailstoneGuildInviteAction::Result;
	s.result = result;
	ZoneServer *to = ZoneOf(s.inviter_char_id);
	if (!to) {
		to = fallback;
	}
	if (!to) {
		return;
	}
	SendTo(to, s);
}

ServerHailstoneGuildInvite_Struct FromRecord(uint32 invitee_id, const hailstone::GuildInvite &i, const char *invitee)
{
	ServerHailstoneGuildInvite_Struct s{};
	s.guild_id        = i.guild_id;
	s.rank            = i.rank;
	s.inviter_char_id = i.inviter_id;
	s.invitee_char_id = invitee_id;
	strn0cpy(s.inviter, i.inviter.c_str(), sizeof(s.inviter));
	strn0cpy(s.invitee, invitee, sizeof(s.invitee));
	return s;
}

void Invite(ZoneServer *from, ServerHailstoneGuildInvite_Struct in)
{
	auto cle = ClientList::Instance()->FindCharacter(in.invitee);
	if (!cle || cle->Online() != CLE_Status::InZone || !cle->Server()) {
		TellInviter(in, HailstoneGuildInviteResult::NotOnline, from);
		return;
	}
	strn0cpy(in.invitee, cle->name(), sizeof(in.invitee));
	in.invitee_char_id = cle->CharID();
	if (in.invitee_char_id == 0 || in.invitee_char_id == in.inviter_char_id) {
		TellInviter(in, HailstoneGuildInviteResult::NotOnline, from);
		return;
	}
	if (cle->GuildID() != GUILD_NONE && cle->GuildID() != 0) {
		TellInviter(in, HailstoneGuildInviteResult::InAGuild, from);
		return;
	}

	hailstone::GuildInvite invite;
	invite.inviter_id = in.inviter_char_id;
	invite.inviter    = in.inviter;
	invite.guild_id   = in.guild_id;
	invite.rank       = in.rank;
	invite.zone_id    = cle->zone();
	if (!Table().Offer(in.invitee_char_id, invite, NowMs())) {
		TellInviter(in, HailstoneGuildInviteResult::Considering, from);
		return;
	}

	LogGuilds(
		"[{}] ([{}]) invites [{}] ([{}]) into guild [{}] at rank [{}] across zones",
		in.inviter, in.inviter_char_id, in.invitee, in.invitee_char_id, in.guild_id, in.rank
	);
	in.action = HailstoneGuildInviteAction::Deliver;
	in.result = 0;
	SendTo(cle->Server(), in);
}

void Answer(ZoneServer *from, const ServerHailstoneGuildInvite_Struct &in)
{
	auto answer = Table().Take(in.invitee_char_id, in.inviter, in.guild_id, in.rank, 0, NowMs(), GUILD_INVITE_DECLINE);
	switch (answer.result) {
		case hailstone::GuildInviteTable::Answered::NoInvite:
			LogGuilds(
				"Guild invite answer from [{}] ([{}]) naming [{}], guild [{}]: no invitation, refused",
				in.invitee, in.invitee_char_id, in.inviter, in.guild_id
			);
			return;
		case hailstone::GuildInviteTable::Answered::Mismatch:
			LogGuilds(
				"Guild invite answer from [{}] ([{}]) naming [{}], guild [{}], response [{}]: not what was offered, refused",
				in.invitee, in.invitee_char_id, in.inviter, in.guild_id, in.rank
			);
			return;
		case hailstone::GuildInviteTable::Answered::Declined: {
			auto s = FromRecord(in.invitee_char_id, answer.invite, in.invitee);
			// A zone that could not show the invitation says why; otherwise the player declined.
			const uint8 result = in.result >= HailstoneGuildInviteResult::NotOnline &&
				in.result <= HailstoneGuildInviteResult::Considering ? in.result : HailstoneGuildInviteResult::Declined;
			TellInviter(s, result);
			return;
		}
		case hailstone::GuildInviteTable::Answered::Accepted: {
			if (in.result != 0) {
				return; // an undeliverable notice is never an accept
			}
			auto s   = FromRecord(in.invitee_char_id, answer.invite, in.invitee);
			s.action = HailstoneGuildInviteAction::Join;
			SendTo(from, s); // the zone the invitee answered from
			return;
		}
	}
}

} // namespace

void HandleZoneMessage(ZoneServer *from, ServerPacket *pack)
{
	if (!from || pack->size != sizeof(ServerHailstoneGuildInvite_Struct)) {
		LogGuilds("ServerOP_HailstoneGuildInvite of size [{}], expected [{}]", pack->size, sizeof(ServerHailstoneGuildInvite_Struct));
		return;
	}
	auto in = *reinterpret_cast<const ServerHailstoneGuildInvite_Struct *>(pack->pBuffer);
	in.inviter[sizeof(in.inviter) - 1] = '\0';
	in.invitee[sizeof(in.invitee) - 1] = '\0';

	switch (in.action) {
		case HailstoneGuildInviteAction::Invite:
			Invite(from, in);
			break;
		case HailstoneGuildInviteAction::Answer:
			Answer(from, in);
			break;
		case HailstoneGuildInviteAction::Result:
			TellInviter(in, in.result);
			break;
		default:
			LogGuilds("ServerOP_HailstoneGuildInvite from a zone with unexpected action [{}]", in.action);
			break;
	}
}

void Process()
{
	static int64_t next = 0;
	const int64_t  now  = NowMs();
	if (now < next) {
		return;
	}
	next = now + 1000;

	auto &table = Table();
	if (table.Size() == 0) {
		return;
	}
	for (auto &[invitee_id, invite] : table.Sweep(now)) {
		auto cle = ClientList::Instance()->FindCLEByCharacterID(invitee_id);
		TellInviter(FromRecord(invitee_id, invite, cle ? cle->name() : ""), HailstoneGuildInviteResult::Expired);
	}
	for (uint32 invitee_id : table.Invitees()) {
		if (StillOnline(invitee_id)) {
			continue;
		}
		if (auto invite = table.Drop(invitee_id)) {
			auto cle = ClientList::Instance()->FindCLEByCharacterID(invitee_id);
			TellInviter(FromRecord(invitee_id, *invite, cle ? cle->name() : ""), HailstoneGuildInviteResult::NotOnline);
		}
	}
}

} // namespace WorldGuildInvites
