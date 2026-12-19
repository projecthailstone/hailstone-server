#include "common/hailstone/guild_invite_table.h"

#include <cctype>
#include <iterator>

namespace hailstone {

namespace {

constexpr uint32_t kHighestOfferableRank = 2; // GUILD_LEADER + 1 (common/guilds.h)
constexpr uint32_t kLowestRank           = 8; // GUILD_RECRUIT

std::string Lower(std::string_view s)
{
	std::string out(s);
	for (auto &c : out) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return out;
}

} // namespace

bool GuildInviteRankAllowed(uint32_t rank, uint32_t inviter_rank)
{
	return rank >= kHighestOfferableRank && rank <= kLowestRank && rank > inviter_rank;
}

GuildAcceptRoute RouteGuildAccept(
	const std::optional<ZoneGuildInvite> &record,
	uint32_t guild_id,
	bool decline,
	bool in_guild,
	uint32_t current_guild,
	bool world_available,
	int64_t now
)
{
	const bool valid = record && record->guild_id == guild_id && now < record->expires;
	// World answers its own invitations, and any answer this zone cannot tie to one (the invitee may have zoned).
	if (!valid || record->via_world) {
		if (world_available) {
			return GuildAcceptRoute::ToWorld;
		}
		return decline ? GuildAcceptRoute::DeclinedNone : GuildAcceptRoute::Refused;
	}
	if (decline) {
		return GuildAcceptRoute::Declined;
	}
	if (record->kind == ZoneGuildInviteKind::Promotion) {
		// Only a member still in that guild: a removed member never rejoins through an old promotion.
		return in_guild && current_guild == guild_id ? GuildAcceptRoute::Promote : GuildAcceptRoute::Refused;
	}
	if (in_guild) {
		return current_guild == guild_id ? GuildAcceptRoute::Refused : GuildAcceptRoute::OtherGuild;
	}
	return GuildAcceptRoute::Join;
}

bool GuildInviteTable::Offer(uint32_t invitee_id, GuildInvite invite, int64_t now)
{
	if (Find(invitee_id, now)) {
		return false;
	}
	invite.expires        = now + m_lifetime;
	m_pending[invitee_id] = std::move(invite);
	return true;
}

GuildInviteTable::Answer GuildInviteTable::Take(
	uint32_t invitee_id,
	std::string_view inviter,
	uint32_t guild_id,
	uint32_t response,
	uint32_t from_zone,
	int64_t now,
	uint32_t decline_from
)
{
	(void) from_zone; // the invitee may have zoned since the invitation was delivered
	Answer out;
	auto   it = m_pending.find(invitee_id);
	if (it == m_pending.end() || it->second.expires <= now) {
		out.result = Answered::NoInvite;
		return out;
	}
	const GuildInvite &i = it->second;
	if (i.guild_id != guild_id || Lower(i.inviter) != Lower(inviter)) {
		out.result = Answered::Mismatch;
		return out;
	}
	const bool decline = response >= decline_from;
	if (!decline && response != i.rank) {
		out.result = Answered::Mismatch;
		return out;
	}
	out.result = decline ? Answered::Declined : Answered::Accepted;
	out.invite = std::move(it->second);
	m_pending.erase(it);
	return out;
}

std::vector<std::pair<uint32_t, GuildInvite>> GuildInviteTable::Sweep(int64_t now)
{
	std::vector<std::pair<uint32_t, GuildInvite>> out;
	for (auto it = m_pending.begin(); it != m_pending.end();) {
		if (it->second.expires <= now) {
			out.emplace_back(it->first, std::move(it->second));
			it = m_pending.erase(it);
		}
		else {
			++it;
		}
	}
	return out;
}

std::optional<GuildInvite> GuildInviteTable::Drop(uint32_t invitee_id)
{
	auto it = m_pending.find(invitee_id);
	if (it == m_pending.end()) {
		return std::nullopt;
	}
	GuildInvite out = std::move(it->second);
	m_pending.erase(it);
	return out;
}

const GuildInvite *GuildInviteTable::Find(uint32_t invitee_id, int64_t now) const
{
	auto it = m_pending.find(invitee_id);
	if (it == m_pending.end() || it->second.expires <= now) {
		return nullptr;
	}
	return &it->second;
}

std::vector<uint32_t> GuildInviteTable::Invitees() const
{
	std::vector<uint32_t> out;
	out.reserve(m_pending.size());
	for (const auto &e : m_pending) {
		out.push_back(e.first);
	}
	return out;
}

bool GuildInviteTargets::Allow(uint32_t key, std::string_view target, uint32_t max, int64_t now)
{
	// Forget targets that left the window, for every key (the map stays as small as the inviters of the last window).
	for (auto k = m_by_key.begin(); k != m_by_key.end();) {
		for (auto t = k->second.begin(); t != k->second.end();) {
			t = now - t->second >= m_window ? k->second.erase(t) : std::next(t);
		}
		k = k->second.empty() ? m_by_key.erase(k) : std::next(k);
	}

	const std::string name = Lower(target);
	auto             &seen = m_by_key[key];
	if (seen.count(name)) {
		return true;
	}
	if (seen.size() >= max) {
		if (seen.empty()) {
			m_by_key.erase(key);
		}
		return false;
	}
	seen.emplace(name, now);
	return true;
}

} // namespace hailstone
