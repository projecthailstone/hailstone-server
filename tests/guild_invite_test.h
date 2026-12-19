#pragma once

// Guild invitations (common/hailstone/guild_invite_table.h): world's pending table, the rank an invitation may offer,
// and the inviter's distinct-target limit. docs/server/hailstone-native.md section 6.

#include "common/hailstone/guild_invite_table.h"
#include "cppunit/cpptest.h"

#include <optional>
#include <string>

class GuildInviteTest : public Test::Suite {
	using Table    = hailstone::GuildInviteTable;
	using Answered = hailstone::GuildInviteTable::Answered;
	using Route    = hailstone::GuildAcceptRoute;
	using Kind     = hailstone::ZoneGuildInviteKind;

public:
	GuildInviteTest()
	{
		TEST_ADD(GuildInviteTest::OfferTest);
		TEST_ADD(GuildInviteTest::DuplicateTest);
		TEST_ADD(GuildInviteTest::SweepTest);
		TEST_ADD(GuildInviteTest::OtherInviterTest);
		TEST_ADD(GuildInviteTest::OtherGuildTest);
		TEST_ADD(GuildInviteTest::NoOfferTest);
		TEST_ADD(GuildInviteTest::RankForgeTest);
		TEST_ADD(GuildInviteTest::DeclineTest);
		TEST_ADD(GuildInviteTest::ZonedTest);
		TEST_ADD(GuildInviteTest::ExpiredAnswerTest);
		TEST_ADD(GuildInviteTest::DropTest);
		TEST_ADD(GuildInviteTest::RankBoundTest);
		TEST_ADD(GuildInviteTest::TargetsTest);
		TEST_ADD(GuildInviteTest::RouteJoinTest);
		TEST_ADD(GuildInviteTest::RouteForgeTest);
		TEST_ADD(GuildInviteTest::RouteExpiryTest);
		TEST_ADD(GuildInviteTest::RoutePromotionTest);
		TEST_ADD(GuildInviteTest::RouteWorldTest);
	}

private:
	static hailstone::GuildInvite Invite(uint32_t rank = 8, uint32_t guild = 7, const char *inviter = "Alda")
	{
		hailstone::GuildInvite i;
		i.inviter_id = 100;
		i.inviter    = inviter;
		i.guild_id   = guild;
		i.rank       = rank;
		i.zone_id    = 202;
		return i;
	}

	void OfferTest()
	{
		Table t(30000);
		TEST_ASSERT(t.Offer(5, Invite(), 1000));
		TEST_ASSERT_EQUALS(1u, (unsigned) t.Size());
		auto f = t.Find(5, 1000);
		TEST_ASSERT(f != nullptr);
		TEST_ASSERT_EQUALS(31000, (int) f->expires);
		TEST_ASSERT_EQUALS(8u, f->rank);
		auto a = t.Take(5, "Alda", 7, 8, 202, 2000);
		TEST_ASSERT(a.result == Answered::Accepted);
		TEST_ASSERT_EQUALS(8u, a.invite.rank);
		TEST_ASSERT_EQUALS(7u, a.invite.guild_id);
		TEST_ASSERT_EQUALS(100u, a.invite.inviter_id);
		TEST_ASSERT_EQUALS(0u, (unsigned) t.Size());
		// Answered once: a second accept finds nothing.
		TEST_ASSERT(t.Take(5, "Alda", 7, 8, 202, 2000).result == Answered::NoInvite);
	}

	void DuplicateTest()
	{
		Table t(30000);
		TEST_ASSERT(t.Offer(5, Invite(), 0));
		TEST_ASSERT(!t.Offer(5, Invite(6, 9, "Bren"), 100)); // already considering
		TEST_ASSERT_EQUALS(7u, t.Find(5, 100)->guild_id);
		TEST_ASSERT(t.Offer(6, Invite(), 100)); // another invitee is free
		// Once expired, a new offer replaces it.
		TEST_ASSERT(t.Offer(5, Invite(6, 9, "Bren"), 30000));
		TEST_ASSERT_EQUALS(9u, t.Find(5, 30000)->guild_id);
	}

	void SweepTest()
	{
		Table t(30000);
		t.Offer(5, Invite(), 0);
		t.Offer(6, Invite(), 10000);
		TEST_ASSERT(t.Sweep(29999).empty());
		auto gone = t.Sweep(30000);
		TEST_ASSERT_EQUALS(1u, (unsigned) gone.size());
		TEST_ASSERT_EQUALS(5u, gone[0].first);
		TEST_ASSERT_EQUALS(std::string("Alda"), gone[0].second.inviter);
		TEST_ASSERT_EQUALS(1u, (unsigned) t.Size());
		TEST_ASSERT(t.Find(5, 30000) == nullptr);
		TEST_ASSERT_EQUALS(1u, (unsigned) t.Sweep(40000).size());
		TEST_ASSERT_EQUALS(0u, (unsigned) t.Size());
	}

	void OtherInviterTest()
	{
		Table t(30000);
		t.Offer(5, Invite(), 0);
		TEST_ASSERT(t.Take(5, "Bren", 7, 8, 202, 10).result == Answered::Mismatch);
		// A refused answer leaves the invitation for the real one; a decline naming someone else cannot cancel it.
		TEST_ASSERT(t.Take(5, "Bren", 7, 9, 202, 10).result == Answered::Mismatch);
		TEST_ASSERT(t.Find(5, 10) != nullptr);
		// Names compare case-insensitively.
		TEST_ASSERT(t.Take(5, "aLDA", 7, 8, 202, 10).result == Answered::Accepted);
	}

	void OtherGuildTest()
	{
		Table t(30000);
		t.Offer(5, Invite(), 0);
		TEST_ASSERT(t.Take(5, "Alda", 8, 8, 202, 10).result == Answered::Mismatch);
		TEST_ASSERT(t.Find(5, 10) != nullptr);
	}

	void NoOfferTest()
	{
		Table t(30000);
		TEST_ASSERT(t.Take(5, "Alda", 7, 8, 202, 10).result == Answered::NoInvite);
		TEST_ASSERT(t.Take(5, "Alda", 7, 9, 202, 10).result == Answered::NoInvite);
		t.Offer(6, Invite(), 0);
		TEST_ASSERT(t.Take(5, "Alda", 7, 8, 202, 10).result == Answered::NoInvite);
	}

	void RankForgeTest()
	{
		Table t(30000);
		t.Offer(5, Invite(8), 0);
		// The client's response must be the offered rank: rank 1 (leader) or any other is refused.
		TEST_ASSERT(t.Take(5, "Alda", 7, 1, 202, 10).result == Answered::Mismatch);
		TEST_ASSERT(t.Take(5, "Alda", 7, 2, 202, 10).result == Answered::Mismatch);
		TEST_ASSERT(t.Take(5, "Alda", 7, 0, 202, 10).result == Answered::Mismatch);
		auto a = t.Take(5, "Alda", 7, 8, 202, 10);
		TEST_ASSERT(a.result == Answered::Accepted);
		TEST_ASSERT_EQUALS(8u, a.invite.rank);
	}

	void DeclineTest()
	{
		Table t(30000);
		t.Offer(5, Invite(), 0);
		auto a = t.Take(5, "Alda", 7, 9, 202, 10);
		TEST_ASSERT(a.result == Answered::Declined);
		TEST_ASSERT_EQUALS(100u, a.invite.inviter_id);
		TEST_ASSERT_EQUALS(0u, (unsigned) t.Size());
		t.Offer(5, Invite(), 20);
		TEST_ASSERT(t.Take(5, "Alda", 7, 0xFFFFFFFFu, 202, 30).result == Answered::Declined);
	}

	void ZonedTest()
	{
		Table t(30000);
		t.Offer(5, Invite(), 0); // delivered to zone 202
		auto a = t.Take(5, "Alda", 7, 8, 33, 9000); // answered from zone 33 after zoning
		TEST_ASSERT(a.result == Answered::Accepted);
		TEST_ASSERT_EQUALS(202u, a.invite.zone_id);
	}

	void ExpiredAnswerTest()
	{
		Table t(30000);
		t.Offer(5, Invite(), 0);
		TEST_ASSERT(t.Take(5, "Alda", 7, 8, 202, 30000).result == Answered::NoInvite);
	}

	void DropTest()
	{
		Table t(30000);
		t.Offer(5, Invite(), 0);
		t.Offer(6, Invite(), 0);
		auto ids = t.Invitees();
		TEST_ASSERT_EQUALS(2u, (unsigned) ids.size());
		auto d = t.Drop(5);
		TEST_ASSERT(d.has_value());
		TEST_ASSERT_EQUALS(std::string("Alda"), d->inviter);
		TEST_ASSERT(!t.Drop(5).has_value());
		TEST_ASSERT_EQUALS(1u, (unsigned) t.Size());
	}

	void RankBoundTest()
	{
		using hailstone::GuildInviteRankAllowed;
		// The leader (1) may offer 2 to 8, never 1.
		TEST_ASSERT(!GuildInviteRankAllowed(1, 1));
		TEST_ASSERT(GuildInviteRankAllowed(2, 1));
		TEST_ASSERT(GuildInviteRankAllowed(8, 1));
		TEST_ASSERT(!GuildInviteRankAllowed(9, 1));
		TEST_ASSERT(!GuildInviteRankAllowed(0, 1));
		// An officer (3) may offer only ranks below its own.
		TEST_ASSERT(!GuildInviteRankAllowed(2, 3));
		TEST_ASSERT(!GuildInviteRankAllowed(3, 3));
		TEST_ASSERT(GuildInviteRankAllowed(4, 3));
		TEST_ASSERT(GuildInviteRankAllowed(8, 3));
		// A recruit (8) can offer nothing.
		TEST_ASSERT(!GuildInviteRankAllowed(8, 8));
		TEST_ASSERT(!GuildInviteRankAllowed(0xFFFFFFFFu, 1));
	}

	void TargetsTest()
	{
		hailstone::GuildInviteTargets t(60000);
		const char *names[] = {"Ana", "Bo", "Cy", "Di", "Ed", "Fy"};
		for (int i = 0; i < 5; ++i) {
			TEST_ASSERT(t.Allow(100, names[i], 5, i * 1000));
		}
		TEST_ASSERT(!t.Allow(100, "Fy", 5, 5000)); // a sixth different target
		TEST_ASSERT(t.Allow(100, "ANA", 5, 6000)); // one already counted always goes
		TEST_ASSERT(t.Allow(200, "Fy", 5, 6000)); // another inviter has its own count
		// The window slides: Ana leaves at 60 s, so one more target fits; Bo is still counted until 61 s.
		TEST_ASSERT(t.Allow(100, "Fy", 5, 60000));
		TEST_ASSERT(!t.Allow(100, "Gil", 5, 60500));
		TEST_ASSERT(t.Allow(100, "Gil", 5, 61000));
		// A limit of 0 refuses everyone; old keys are forgotten.
		TEST_ASSERT(!t.Allow(300, "Ana", 0, 200000));
		TEST_ASSERT_EQUALS(0u, (unsigned) t.Keys());
	}

	static constexpr uint32_t kNone = 0xFFFFFFFFu; // GUILD_NONE

	static std::optional<hailstone::ZoneGuildInvite> Zone(
		Kind kind = Kind::Join, uint32_t guild = 7, uint32_t rank = 8, bool via_world = false, int64_t expires = 31000)
	{
		hailstone::ZoneGuildInvite i;
		i.guild_id   = guild;
		i.rank       = rank;
		i.inviter_id = 100;
		i.kind       = kind;
		i.via_world  = via_world;
		i.expires    = expires;
		return i;
	}

	static Route R(
		const std::optional<hailstone::ZoneGuildInvite> &rec, uint32_t guild, bool decline, uint32_t current,
		bool world, int64_t now = 2000)
	{
		return hailstone::RouteGuildAccept(rec, guild, decline, current != kNone, current, world, now);
	}

	void RouteJoinTest()
	{
		// A same-zone invitation, answered in time, by a guildless character.
		TEST_ASSERT(R(Zone(), 7, false, kNone, true) == Route::Join);
		TEST_ASSERT(R(Zone(), 7, false, kNone, false) == Route::Join);
		TEST_ASSERT(R(Zone(), 7, true, kNone, true) == Route::Declined);
		// In another guild by now: refused, both told.
		TEST_ASSERT(R(Zone(), 7, false, 9, true) == Route::OtherGuild);
		// Already in that guild (joined some other way): a join record changes nothing.
		TEST_ASSERT(R(Zone(), 7, false, 7, false) == Route::Refused);
	}

	void RouteForgeTest()
	{
		// No record: never joined here; world (which holds nothing either) or dropped.
		TEST_ASSERT(R(std::nullopt, 7, false, kNone, true) == Route::ToWorld);
		TEST_ASSERT(R(std::nullopt, 7, false, kNone, false) == Route::Refused);
		TEST_ASSERT(R(std::nullopt, 7, true, kNone, false) == Route::DeclinedNone);
		// A record for guild 7 answered as guild 9: not that invitation.
		TEST_ASSERT(R(Zone(), 9, false, kNone, true) == Route::ToWorld);
		TEST_ASSERT(R(Zone(), 9, false, kNone, false) == Route::Refused);
	}

	void RouteExpiryTest()
	{
		// An invitation left open (the invitee camped or ignored it) lapses: a later accept finds nothing.
		TEST_ASSERT(R(Zone(), 7, false, kNone, false, 30999) == Route::Join);
		TEST_ASSERT(R(Zone(), 7, false, kNone, false, 31000) == Route::Refused);
		TEST_ASSERT(R(Zone(), 7, false, kNone, true, 86400000) == Route::ToWorld);
		TEST_ASSERT(R(Zone(Kind::Promotion, 7, 3), 7, false, 7, false, 31000) == Route::Refused);
	}

	void RoutePromotionTest()
	{
		// A promotion is taken only by a member still in that guild.
		TEST_ASSERT(R(Zone(Kind::Promotion, 7, 3), 7, false, 7, true) == Route::Promote);
		TEST_ASSERT(R(Zone(Kind::Promotion, 7, 3), 7, true, 7, true) == Route::Declined);
		// Removed since: never a rejoin as an officer.
		TEST_ASSERT(R(Zone(Kind::Promotion, 7, 3), 7, false, kNone, false) == Route::Refused);
		TEST_ASSERT(R(Zone(Kind::Promotion, 7, 3), 7, false, kNone, true) == Route::Refused);
		// Now in another guild.
		TEST_ASSERT(R(Zone(Kind::Promotion, 7, 3), 7, false, 9, true) == Route::Refused);
	}

	void RouteWorldTest()
	{
		// World's invitations are answered by world only, never joined locally (not even without world).
		auto w = Zone(Kind::Join, 7, 8, true);
		TEST_ASSERT(R(w, 7, false, kNone, true) == Route::ToWorld);
		TEST_ASSERT(R(w, 7, true, kNone, true) == Route::ToWorld);
		TEST_ASSERT(R(w, 7, false, kNone, false) == Route::Refused);
		TEST_ASSERT(R(w, 7, true, kNone, false) == Route::DeclinedNone);
	}
};
