#pragma once

// Guild invitations across zones (docs/server/hailstone-native.md section 6), the parts that need no zone or world:
// world's pending invitations by invitee, the rank an invitation may offer, and the inviter's distinct-target limit.
// Every call takes an explicit `now` in milliseconds (any monotonic clock), so the tests drive time.
//
// World (world/world_guild_invites.cpp) holds the one table: an invitee zoning with the prompt open can still answer,
// and an answer is checked against what was offered (inviter, guild, and for an accept the offered rank), never
// against what the client says.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone {

// How long world keeps an invitation (RoF2's prompt lapses after about 10 s; the rest is slack for a zone change).
inline constexpr int64_t kGuildInviteLifetimeMs = 30000;

// An invitation may offer rank 2 (GUILD_LEADER + 1) to 8 (GUILD_RECRUIT), never rank 1 (leadership moves by
// OP_GuildLeader), and never a rank above the inviter's own: `rank` must be numerically greater than `inviter_rank`.
// Used for new members and for the same-zone promotion/demotion branch of OP_GuildInvite.
bool GuildInviteRankAllowed(uint32_t rank, uint32_t inviter_rank);

// A zone's own record of an invitation it showed the character (zone/guild_mgr.h): one offered in that zone (a new
// member, or a promotion of a member), or one world delivered for an inviter in another zone (world holds that one).
// It lives as long as world's (kGuildInviteLifetimeMs): an answer after that, or for another guild, finds nothing.
enum class ZoneGuildInviteKind : uint8_t {
	Join,      // a new member
	Promotion, // a member of that guild offered a higher rank
};

struct ZoneGuildInvite {
	uint32_t            guild_id   = 0;
	uint32_t            rank       = 0; // the offered rank, the only rank an accept can give
	uint32_t            inviter_id = 0; // the inviter's character id
	ZoneGuildInviteKind kind       = ZoneGuildInviteKind::Join;
	bool                via_world  = false;
	int64_t             expires    = 0;
};

// What the zone does with an OP_GuildInviteAccept (zone/client_packet.cpp Handle_OP_GuildInviteAccept).
enum class GuildAcceptRoute {
	ToWorld,      // world holds the invitation (or this zone has none valid): world checks the answer
	Refused,      // nothing valid recorded and world cannot be asked: dropped
	Declined,     // a decline of this zone's invitation: tell the inviter
	DeclinedNone, // a decline with nothing valid recorded and no world: only the invitee's message
	OtherGuild,   // a join while in another guild: refused, both told
	Join,         // add the character at the recorded rank
	Promote,      // set the member's rank to the recorded rank
};

// `record`: what the zone had recorded for the answering character (already taken out), if anything. `guild_id`: the
// guild the answer names. `decline`: the client's response declines. `in_guild` / `current_guild`: the character's
// guild now. `world_available`: Guild:InviteAcrossZones is on and world is connected.
GuildAcceptRoute RouteGuildAccept(
	const std::optional<ZoneGuildInvite> &record,
	uint32_t guild_id,
	bool decline,
	bool in_guild,
	uint32_t current_guild,
	bool world_available,
	int64_t now
);

struct GuildInvite {
	uint32_t    inviter_id = 0;
	std::string inviter;       // the inviter's name as world knows it
	uint32_t    guild_id = 0;
	uint32_t    rank = 0;      // the offered rank, the only rank an accept can give
	uint32_t    zone_id = 0;   // the zone it was delivered to (for logs; an answer may come from another zone)
	int64_t     expires = 0;
};

class GuildInviteTable {
public:
	enum class Answered {
		Accepted,  // `invite` is the recorded one; the record is gone
		Declined,  // the record is gone
		NoInvite,  // nothing pending (or it expired): refused
		Mismatch,  // a different inviter or guild, or an accept naming another rank: refused, the record stays
	};

	struct Answer {
		Answered    result = Answered::NoInvite;
		GuildInvite invite;
	};

	explicit GuildInviteTable(int64_t lifetime_ms = kGuildInviteLifetimeMs) : m_lifetime(lifetime_ms) {}

	// Records an invitation for `invitee_id`; false (nothing changes) when one is already pending and not expired.
	bool Offer(uint32_t invitee_id, GuildInvite invite, int64_t now);

	// The invitee's answer. `response` is OP_GuildInviteAccept's: >= `decline_from` declines, else it must equal the
	// recorded rank. The inviter name compares case-insensitively. `from_zone` is not checked.
	Answer Take(
		uint32_t invitee_id,
		std::string_view inviter,
		uint32_t guild_id,
		uint32_t response,
		uint32_t from_zone,
		int64_t now,
		uint32_t decline_from = 9
	);

	// Removes and returns every expired invitation, by invitee.
	std::vector<std::pair<uint32_t, GuildInvite>> Sweep(int64_t now);

	// Removes one without an answer (the invitee logged out, or could not be given it).
	std::optional<GuildInvite> Drop(uint32_t invitee_id);

	const GuildInvite *Find(uint32_t invitee_id, int64_t now) const;
	std::vector<uint32_t> Invitees() const;
	size_t Size() const { return m_pending.size(); }

private:
	int64_t                           m_lifetime;
	std::map<uint32_t, GuildInvite>   m_pending;
};

// At most `max` different targets per key (the inviter) in a sliding `window_ms`: inviting a target already counted
// in the window is always allowed. Ported from hailstone.lua's invite limiter.
class GuildInviteTargets {
public:
	explicit GuildInviteTargets(int64_t window_ms = 60000) : m_window(window_ms) {}

	// Counts `target` (case-insensitive) for `key` and answers whether it may go; a refusal counts nothing.
	bool Allow(uint32_t key, std::string_view target, uint32_t max, int64_t now);

	size_t Keys() const { return m_by_key.size(); }

private:
	int64_t m_window;
	// key -> target (lower case) -> when it was first counted in the window
	std::map<uint32_t, std::map<std::string, int64_t>> m_by_key;
};

} // namespace hailstone
