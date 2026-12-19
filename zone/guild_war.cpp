/*
	Guild war and peace, and the ServerOP_HousingGuildRelay handler. See guild_war.h.

	Wire layout (Hailstone client src/net/social_packets.h:404, social_packets.cpp:751-790; RoF2
	Handle_OP_GuildWar @0x4b72c0, Handle_Opcode_0x6718 @0x4b7230), 140 bytes:
	  +0x00 char[64] the other guild's member (as the requester typed it)
	  +0x40 char[64] the requester (offer) / the responder (answer, result)
	  +0x80 u32      the requester's guild id
	  +0x84 i32      days (war 1-14, peace 0)
	  +0x88 i32      the request flag (1; the client only shows an offer when it is nonzero), the answer
	                 (0 accept, -2 refuse) or the result (-2 refused, -5 failed; anything else is silent)
*/
#include "zone/guild_war.h"

#include "common/eq_packet.h"
#include "common/guilds.h"
#include "common/repositories/guild_relations_repository.h"
#include "common/servertalk.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/guild_mgr.h"
#include "zone/worldserver.h"
#include "zone/zone_state_systems.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>

#include "zone/zone_globals.h"

namespace {

constexpr uint32 kBodySize       = HousingGuildRelay::BodySize;
constexpr uint32 kNameOther      = 0x00;
constexpr uint32 kNameSelf       = 0x40;
constexpr uint32 kGuildOffset    = 0x80;
constexpr uint32 kDaysOffset     = 0x84;
constexpr uint32 kResultOffset   = HousingGuildRelay::ResultOffset;
constexpr int32  kResultAccepted = 0;
constexpr int32  kResultRefused  = -2;
constexpr int32  kResultFailed   = -5;
constexpr uint32 kOfferSeconds   = 15; // the client's confirmation lasts 10 seconds

constexpr uint32 kNeighborhoodBodySize = 4 + 64 + 64;

// An offer delivered to a leader in this zone, keyed by the leader's character id.
struct PendingOffer {
	uint32 requester_char_id{};
	uint32 requester_guild_id{};
	uint32 target_guild_id{};
	int32  days{};
	bool   war{};
	time_t expires{};
};
thread_local std::map<uint32, PendingOffer> g_offers;

std::string FixedName(const unsigned char *body, uint32 offset)
{
	char name[65] = {0};
	memcpy(name, body + offset, 64);
	return std::string(name);
}

void PutName(unsigned char *body, uint32 offset, const std::string &name)
{
	memset(body + offset, 0, 64);
	memcpy(body + offset, name.c_str(), std::min<size_t>(name.size(), 63));
}

int32 ReadI32(const unsigned char *body, uint32 offset)
{
	int32 v;
	memcpy(&v, body + offset, sizeof(v));
	return v;
}

void PutI32(unsigned char *body, uint32 offset, int32 v)
{
	memcpy(body + offset, &v, sizeof(v));
}

void SendBody(Client *c, EmuOpcode op, const unsigned char *body, uint32 size)
{
	EQApplicationPacket outapp(op, size);
	memcpy(outapp.pBuffer, body, size);
	c->QueuePacket(&outapp);
}

void Relay(uint8 kind, bool war, uint32 from, uint32 to, uint32 guild_id, const unsigned char *body, uint32 size)
{
	auto pack = std::make_unique<ServerPacket>(ServerOP_HousingGuildRelay, sizeof(ServerHousingGuildRelay_Struct));
	auto r    = reinterpret_cast<ServerHousingGuildRelay_Struct *>(pack->pBuffer);
	r->kind         = kind;
	r->war          = war ? 1 : 0;
	r->body_size    = static_cast<uint16>(std::min<uint32>(size, kBodySize));
	r->from_char_id = from;
	r->to_char_id   = to;
	r->guild_id     = guild_id;
	memcpy(r->body, body, r->body_size);
	worldserver.SendPacket(pack.get());
}

// A failure straight back to the requester, in this zone (client game_connection_social.cpp:2990:
// -5 prints 6703 / 6705).
void FailRequest(Client *c, const unsigned char *body, bool war, const std::string &why)
{
	unsigned char out[kBodySize];
	memcpy(out, body, kBodySize);
	PutI32(out, kResultOffset, kResultFailed);
	if (!why.empty()) {
		c->Message(Chat::Red, why.c_str());
	}
	SendBody(c, war ? OP_GuildWarResult : OP_GuildPeaceResult, out, kBodySize);
}

void ExpireOffers()
{
	const time_t now = time(nullptr);
	for (auto it = g_offers.begin(); it != g_offers.end();) {
		it = it->second.expires <= now ? g_offers.erase(it) : std::next(it);
	}
}

std::string GuildName(uint32 guild_id)
{
	const char *n = guild_mgr.GetGuildName(guild_id);
	return n ? std::string(n) : std::string();
}

} // namespace

bool GuildWar::AtWar(uint32 guild_a, uint32 guild_b)
{
	return GuildRelationsRepository::IsAtWar(database, guild_a, guild_b);
}

// OP_GuildWar / OP_GuildPeace from the requester (client game_connection_social.cpp:2106-2126,
// social_packets.cpp:751 encode_guild_war / encode_guild_peace).
void GuildWar::HandleRequest(Client *c, const unsigned char *body, uint32 len, bool war)
{
	if (!c || !body || len < kBodySize) {
		LogGuilds("Guild [{}] request of [{}] bytes from [{}] is too short", war ? "war" : "peace", len,
			c ? c->GetName() : "?");
		return;
	}
	unsigned char req[kBodySize];
	memcpy(req, body, kBodySize);

	if (!c->IsInAGuild() || c->GuildRank() != GUILD_LEADER) {
		FailRequest(c, req, war, war ? "Only a guild leader may declare war." : "Only a guild leader may offer peace.");
		return;
	}
	const std::string other = FixedName(req, kNameOther);
	int32 days = war ? ReadI32(req, kDaysOffset) : 0;
	if (war && (days < 1 || days > 14)) {
		FailRequest(c, req, war, "A guild war lasts from 1 to 14 days.");
		return;
	}
	if (other.empty()) {
		FailRequest(c, req, war, "You must name a member of the other guild.");
		return;
	}
	CharGuildInfo gci;
	if (!guild_mgr.GetCharInfo(other.c_str(), gci) || gci.guild_id == GUILD_NONE || !guild_mgr.GuildExists(gci.guild_id)) {
		FailRequest(c, req, war, fmt::format("{} is not a member of a guild.", other));
		return;
	}
	const uint32 own    = c->GuildID();
	const uint32 target = gci.guild_id;
	if (target == own) {
		FailRequest(c, req, war, "That is your own guild.");
		return;
	}
	GuildRelationsRepository::DeleteExpired(database);
	const bool at_war = AtWar(own, target);
	if (war && at_war) {
		FailRequest(c, req, war, fmt::format("Your guild is already at war with {}.", GuildName(target)));
		return;
	}
	if (!war && !at_war) {
		FailRequest(c, req, war, fmt::format("Your guild is not at war with {}.", GuildName(target)));
		return;
	}
	const auto *info = guild_mgr.GetGuildByGuildID(target);
	if (!info || !info->leader) {
		FailRequest(c, req, war, "");
		return;
	}

	// The offer the other leader sees: the requester in the second name, the requester's guild,
	// the days and the request flag (client game_connection_social.cpp:2972).
	PutName(req, kNameSelf, c->GetName());
	memcpy(req + kGuildOffset, &own, sizeof(own));
	PutI32(req, kDaysOffset, days);
	PutI32(req, kResultOffset, 1);
	Relay(HousingGuildRelay::WarPeaceOffer, war, c->CharacterID(), info->leader, target, req, kBodySize);
	c->Message(Chat::Yellow, fmt::format("Your offer of {} has been sent to the leader of {}.",
		war ? "war" : "peace", GuildName(target)).c_str());
	LogGuilds("[{}] ([{}]) offers [{}] ([{}] days) to guild [{}] leader [{}]", c->GetName(), own,
		war ? "war" : "peace", days, target, info->leader);
}

// OP_GuildWarResult / OP_GuildPeaceResult from the leader who was asked (client
// game_connection_player.cpp:695, social_packets.cpp:778 answer_guild_war_peace).
void GuildWar::HandleAnswer(Client *c, const unsigned char *body, uint32 len, bool war)
{
	if (!c || !body || len < kBodySize) {
		return;
	}
	ExpireOffers();
	auto it = g_offers.find(c->CharacterID());
	if (it == g_offers.end() || it->second.war != war) {
		LogGuilds("Guild [{}] answer from [{}] without a pending offer", war ? "war" : "peace", c->GetName());
		return;
	}
	const PendingOffer offer = it->second;
	g_offers.erase(it);

	unsigned char out[kBodySize];
	memcpy(out, body, kBodySize);
	// Only the server's own record counts: the guild, the days and the responder are rewritten.
	PutName(out, kNameSelf, c->GetName());
	memcpy(out + kGuildOffset, &offer.requester_guild_id, sizeof(offer.requester_guild_id));
	PutI32(out, kDaysOffset, offer.days);

	int32 result = ReadI32(body, kResultOffset) == kResultAccepted ? kResultAccepted : kResultRefused;
	if (!c->IsInAGuild() || c->GuildID() != offer.target_guild_id || c->GuildRank() != GUILD_LEADER ||
	    !guild_mgr.GuildExists(offer.requester_guild_id)) {
		result = kResultFailed;
	}
	if (result == kResultAccepted) {
		bool ok;
		if (war) {
			const uint32 ends = static_cast<uint32>(time(nullptr)) + static_cast<uint32>(offer.days) * 86400u;
			ok = GuildRelationsRepository::SetWar(database, offer.requester_guild_id, offer.target_guild_id, ends);
		} else {
			ok = GuildRelationsRepository::ClearPair(database, offer.requester_guild_id, offer.target_guild_id) >= 0;
		}
		if (!ok) {
			result = kResultFailed;
		}
	}
	PutI32(out, kResultOffset, result);
	if (result == kResultAccepted) {
		c->Message(Chat::Yellow, war
			? fmt::format("Your guild is now at war with {} for {} day(s).", GuildName(offer.requester_guild_id), offer.days).c_str()
			: fmt::format("Your guild is now at peace with {}.", GuildName(offer.requester_guild_id)).c_str());
	}
	Relay(HousingGuildRelay::WarPeaceResult, war, c->CharacterID(), offer.requester_char_id, offer.requester_guild_id,
		out, kBodySize);
	LogGuilds("[{}] answered guild [{}] from guild [{}]: [{}]", c->GetName(), war ? "war" : "peace",
		offer.requester_guild_id, result);
}

void GuildWar::BroadcastNeighborhoodCreated(uint32 guild_id, const std::string &creator, const std::string &neighborhood)
{
	// Client social_packets.cpp:637: u32 guild, char[64] creator, the name NUL-terminated within 64 bytes.
	unsigned char body[kNeighborhoodBodySize] = {0};
	memcpy(body, &guild_id, sizeof(guild_id));
	PutName(body, 4, creator);
	PutName(body, 68, neighborhood);
	Relay(HousingGuildRelay::NeighborhoodCreated, false, 0, 0, guild_id, body, kNeighborhoodBodySize);
}

void GuildWar::HandleRelay(const ServerPacket *pack)
{
	if (!pack || pack->size != sizeof(ServerHousingGuildRelay_Struct)) {
		return;
	}
	const auto *r = reinterpret_cast<const ServerHousingGuildRelay_Struct *>(pack->pBuffer);
	const bool war = r->war != 0;

	if (r->kind == HousingGuildRelay::NeighborhoodCreated) {
		// Client game_connection_social.cpp:2956: eqstr 5320 to every member of the guild.
		if (r->body_size < kNeighborhoodBodySize) {
			return;
		}
		for (auto &e : entity_list.GetClientList()) {
			Client *m = e.second;
			if (m && m->IsInAGuild() && m->GuildID() == r->guild_id) {
				SendBody(m, OP_GuildNeighborhoodCreated, r->body, kNeighborhoodBodySize);
			}
		}
		return;
	}
	if (r->body_size < kBodySize) {
		return;
	}
	Client *to = entity_list.GetClientByCharID(r->to_char_id);

	if (r->kind == HousingGuildRelay::WarPeaceOffer) {
		// Client game_connection_social.cpp:2972: shown to a rank 1 member of a guild, 10 seconds.
		if (!to || !to->IsInAGuild() || to->GuildID() != r->guild_id || to->GuildRank() != GUILD_LEADER) {
			unsigned char out[kBodySize];
			memcpy(out, r->body, kBodySize);
			PutI32(out, kResultOffset, kResultFailed);
			Relay(HousingGuildRelay::WarPeaceResult, war, r->to_char_id, r->from_char_id, 0, out, kBodySize);
			return;
		}
		ExpireOffers();
		PendingOffer o;
		o.requester_char_id  = r->from_char_id;
		memcpy(&o.requester_guild_id, r->body + kGuildOffset, sizeof(o.requester_guild_id));
		o.target_guild_id    = r->guild_id;
		o.days               = ReadI32(r->body, kDaysOffset);
		o.war                = war;
		o.expires            = time(nullptr) + kOfferSeconds;
		g_offers[to->CharacterID()] = o;
		SendBody(to, war ? OP_GuildWar : OP_GuildPeace, r->body, kBodySize);
		return;
	}

	if (r->kind == HousingGuildRelay::WarPeaceResult && to) {
		const int32 result = ReadI32(r->body, kResultOffset);
		if (result == kResultAccepted) {
			// The client prints nothing for an acceptance.
			const std::string responder = FixedName(r->body, kNameSelf);
			to->Message(Chat::Yellow, war
				? fmt::format("{} accepted your declaration of war.", responder).c_str()
				: fmt::format("{} accepted your offer of peace.", responder).c_str());
		}
		SendBody(to, war ? OP_GuildWarResult : OP_GuildPeaceResult, r->body, kBodySize);
	}
}

// Zone state (docs/server/zone-state.md 2.5, slice S5-10): the offers delivered to leaders in this zone.
namespace hs::zone_state {

void GatherGuildWars(SystemsState &out)
{
	for (const auto &[leader, o] : g_offers) {
		GuildWarOfferRecord r;
		r.requester_char_id  = o.requester_char_id;
		r.requester_guild_id = o.requester_guild_id;
		r.target_guild_id    = o.target_guild_id;
		r.days               = o.days;
		r.war                = o.war;
		r.expires            = static_cast<int64>(o.expires);
		out.guild_war_offers[leader] = r;
	}
}

void ApplyGuildWars(const SystemsState &in, Notes &)
{
	g_offers.clear();
	for (const auto &[leader, r] : in.guild_war_offers) {
		PendingOffer o;
		o.requester_char_id  = r.requester_char_id;
		o.requester_guild_id = r.requester_guild_id;
		o.target_guild_id    = r.target_guild_id;
		o.days               = r.days;
		o.war                = r.war;
		o.expires            = static_cast<time_t>(r.expires);
		g_offers[leader] = o;
	}
}

} // namespace hs::zone_state
