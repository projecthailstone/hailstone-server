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

// Same-session resync, slice C5-2 (docs/server/client-resume.md section 10): the bracket builder (begin and end in
// order, the count, the id hash with the own spawn once), the scope bits per reason, the client-asked rate limit, the
// precondition (a client not connected, a placeholder, no bit 3), and the spawn order (own spawn absent, nearest
// first, far and illusion spawns on their own). The zone half is `zone tests:client-resync`.

#include "common/hailstone/resume.h"
#include "common/hailstone/resync.h"
#include "common/hailstone_resume.h"

#include "cppunit/cpptest.h"

#include <cstring>
#include <string>
#include <vector>

class HailstoneResyncTest : public Test::Suite {
public:
	HailstoneResyncTest()
	{
		TEST_ADD(HailstoneResyncTest::ScopeBitsTest);
		TEST_ADD(HailstoneResyncTest::ScopePerReasonTest);
		TEST_ADD(HailstoneResyncTest::ScopeTextTest);
		TEST_ADD(HailstoneResyncTest::PreconditionTest);
		TEST_ADD(HailstoneResyncTest::RateLimitTest);
		TEST_ADD(HailstoneResyncTest::AskReasonTest);
		TEST_ADD(HailstoneResyncTest::AskTriggerTest);
		TEST_ADD(HailstoneResyncTest::SpawnOrderTest);
		TEST_ADD(HailstoneResyncTest::BracketTest);
		TEST_ADD(HailstoneResyncTest::BracketOrderTest);
	}

private:
	using Bytes = std::vector<uint8>;
	static constexpr uint32 kSameSession =
		HAILSTONE_RESYNC_SCOPE_SPAWNS | HAILSTONE_RESYNC_SCOPE_OBJECTS | HAILSTONE_RESYNC_SCOPE_XTARGET;

	void ScopeBitsTest()
	{
		// client-resume.md 4.1 and 10.1: bits 0-9, in this order.
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_SPAWNS, 1u << 0);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_DOORS, 1u << 1);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_OBJECTS, 1u << 2);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_VITALS, 1u << 3);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_INVENTORY, 1u << 4);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_TIME, 1u << 5);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_XTARGET, 1u << 6);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_GROUP, 1u << 7);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_TASKS, 1u << 8);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_PET, 1u << 9);
		TEST_ASSERT_EQUALS(HAILSTONE_RESYNC_SCOPE_ALL, 0x3ffu);
	}

	void ScopePerReasonTest()
	{
		using hs::resume::ResyncScopeFor;
		// Planned move: spawns, doors, objects, vitals, time, xtarget; no inventory, group, tasks or pet (buffered).
		const uint32 move = ResyncScopeFor(HAILSTONE_RESYNC_REASON_MOVE);
		TEST_ASSERT_EQUALS(move, 0x6fu);
		TEST_ASSERT((move & HAILSTONE_RESYNC_SCOPE_INVENTORY) == 0);
		TEST_ASSERT((move & (HAILSTONE_RESYNC_SCOPE_GROUP | HAILSTONE_RESYNC_SCOPE_TASKS | HAILSTONE_RESYNC_SCOPE_PET)) == 0);
		// ... unless the placeholder's buffer overflowed: then everything.
		TEST_ASSERT_EQUALS(ResyncScopeFor(HAILSTONE_RESYNC_REASON_MOVE, true), HAILSTONE_RESYNC_SCOPE_ALL);
		// Failover and same-host reconnect: everything (the stream lost what it was sent).
		TEST_ASSERT_EQUALS(ResyncScopeFor(HAILSTONE_RESYNC_REASON_FAILOVER), HAILSTONE_RESYNC_SCOPE_ALL);
		TEST_ASSERT_EQUALS(ResyncScopeFor(HAILSTONE_RESYNC_REASON_RECONNECT), HAILSTONE_RESYNC_SCOPE_ALL);
		// AFK return and client asked: spawns, objects, xtarget (section 11).
		TEST_ASSERT_EQUALS(ResyncScopeFor(HAILSTONE_RESYNC_REASON_AFK), kSameSession);
		TEST_ASSERT_EQUALS(ResyncScopeFor(HAILSTONE_RESYNC_REASON_CLIENT), kSameSession);
		TEST_ASSERT_EQUALS(kSameSession, 0x45u);
		// GM: everything; an unknown reason: nothing.
		TEST_ASSERT_EQUALS(ResyncScopeFor(HAILSTONE_RESYNC_REASON_GM), HAILSTONE_RESYNC_SCOPE_ALL);
		TEST_ASSERT_EQUALS(ResyncScopeFor(0), 0u);
		TEST_ASSERT_EQUALS(ResyncScopeFor(7), 0u);
		TEST_ASSERT_EQUALS(std::string(hs::resume::ResyncReasonName(HAILSTONE_RESYNC_REASON_AFK)), std::string("AFK return"));
		TEST_ASSERT_EQUALS(std::string(hs::resume::ResyncReasonName(99)), std::string("unknown"));
	}

	void ScopeTextTest()
	{
		using hs::resume::ParseResyncScope;
		using hs::resume::ResyncScopeText;
		TEST_ASSERT_EQUALS(ResyncScopeText(0), std::string("none"));
		TEST_ASSERT_EQUALS(ResyncScopeText(kSameSession), std::string("spawns,objects,xtarget"));
		TEST_ASSERT_EQUALS(
			ResyncScopeText(HAILSTONE_RESYNC_SCOPE_ALL),
			std::string("spawns,doors,objects,vitals,inventory,time,xtarget,group,tasks,pet")
		);
		TEST_ASSERT_EQUALS(ResyncScopeText(0x401), std::string("spawns,0x400"));

		uint32 s = 0;
		TEST_ASSERT(ParseResyncScope("all", s) && s == HAILSTONE_RESYNC_SCOPE_ALL);
		TEST_ASSERT(ParseResyncScope("same-session", s) && s == kSameSession);
		TEST_ASSERT(ParseResyncScope("AFK", s) && s == kSameSession);
		TEST_ASSERT(ParseResyncScope("spawns,doors", s) && s == 3);
		TEST_ASSERT(ParseResyncScope("Pet", s) && s == HAILSTONE_RESYNC_SCOPE_PET);
		TEST_ASSERT(ParseResyncScope("0x3ff", s) && s == 0x3ff);
		TEST_ASSERT(ParseResyncScope("69", s) && s == kSameSession);
		// Refused, and the scope is left as it was.
		s = 7;
		TEST_ASSERT(!ParseResyncScope("", s));
		TEST_ASSERT(!ParseResyncScope("spawn", s));
		TEST_ASSERT(!ParseResyncScope("spawns,", s));
		TEST_ASSERT(!ParseResyncScope("0", s));
		TEST_ASSERT(!ParseResyncScope("0x400", s));
		TEST_ASSERT(!ParseResyncScope("12abc", s));
		TEST_ASSERT_EQUALS(s, 7u);
	}

	void PreconditionTest()
	{
		using hs::resume::CheckResync;
		using R = hs::resume::ResyncRefusal;
		TEST_ASSERT(CheckResync(true, true, true, 1) == R::None);
		// A stock client (no bit 3) never gets one, whatever else holds.
		TEST_ASSERT(CheckResync(false, true, true, HAILSTONE_RESYNC_SCOPE_ALL) == R::NoCapability);
		TEST_ASSERT(CheckResync(false, false, false, 0) == R::NoCapability);
		// SendResync refuses a client that is not CLIENT_CONNECTED ...
		TEST_ASSERT(CheckResync(true, false, true, 1) == R::NotConnected);
		TEST_ASSERT(CheckResync(true, false, false, 1) == R::NotConnected);
		// ... and a placeholder or a held client (no real stream yet).
		TEST_ASSERT(CheckResync(true, true, false, 1) == R::NoStream);
		TEST_ASSERT(CheckResync(true, true, true, 0) == R::EmptyScope);
		TEST_ASSERT(CheckResync(true, true, true, 0x400) == R::EmptyScope);
		TEST_ASSERT_EQUALS(std::string(hs::resume::ResyncRefusalName(R::None)), std::string("none"));
	}

	void RateLimitTest()
	{
		hs::resume::ResyncRequestLimiter l;
		const uint64 t0 = 5'000'000;
		TEST_ASSERT_EQUALS(l.WaitLeftSeconds(t0, 30), 0u);
		TEST_ASSERT(l.Allow(t0, 30));                 // the first is always allowed
		TEST_ASSERT(!l.Allow(t0 + 1, 30));            // a second at once is dropped
		TEST_ASSERT_EQUALS(l.WaitLeftSeconds(t0 + 1, 30), 30u);
		TEST_ASSERT(!l.Allow(t0 + 29'001, 30));
		TEST_ASSERT_EQUALS(l.WaitLeftSeconds(t0 + 29'001, 30), 1u);
		TEST_ASSERT_EQUALS(l.Dropped(), 2u);
		TEST_ASSERT_EQUALS(l.DroppedSinceAllowed(), 2u);
		TEST_ASSERT(l.Allow(t0 + 30'000, 30));        // after the interval
		TEST_ASSERT_EQUALS(l.DroppedSinceAllowed(), 0u);
		TEST_ASSERT_EQUALS(l.Dropped(), 2u);
		TEST_ASSERT(!l.Allow(t0 + 30'500, 30));
		TEST_ASSERT_EQUALS(l.DroppedSinceAllowed(), 1u);
		// A drop does not move the window: the next is allowed 30 s after the last allowed one.
		TEST_ASSERT(l.Allow(t0 + 60'000, 30));
		// A clock that went back is no reason to refuse.
		TEST_ASSERT(l.Allow(t0, 30));
		// An interval of 0: every one allowed.
		hs::resume::ResyncRequestLimiter z;
		TEST_ASSERT(z.Allow(1, 0) && z.Allow(1, 0) && z.Allow(2, 0));
		TEST_ASSERT_EQUALS(z.Dropped(), 0u);
	}

	// C5-7: the client-asked reasons (4.2, kind 3) are named for the log; every reason is answered.
	void AskReasonTest()
	{
		using hs::resume::IsKnownAskReason;
		using hs::resume::ResyncAskReasonName;
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_ASK_MINIMIZED, 1u);
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_ASK_STALLED, 2u);
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_ASK_INCONSISTENT, 3u);
		TEST_ASSERT(IsKnownAskReason(1) && IsKnownAskReason(2) && IsKnownAskReason(3));
		TEST_ASSERT(!IsKnownAskReason(0) && !IsKnownAskReason(4) && !IsKnownAskReason(0xffffffffu));
		TEST_ASSERT_EQUALS(std::string(ResyncAskReasonName(1)), std::string("window back from minimized"));
		TEST_ASSERT_EQUALS(std::string(ResyncAskReasonName(2)), std::string("frame stalled"));
		TEST_ASSERT_EQUALS(std::string(ResyncAskReasonName(3)), std::string("inconsistency found"));
		TEST_ASSERT_EQUALS(std::string(ResyncAskReasonName(0)), std::string("unknown"));
		TEST_ASSERT_EQUALS(std::string(ResyncAskReasonName(77)), std::string("unknown"));
		// Only "the player is back" ends idle: minimized and stalled; inconsistency and unknown reasons do not.
		TEST_ASSERT(hs::resume::AskEndsIdle(1) && hs::resume::AskEndsIdle(2));
		TEST_ASSERT(!hs::resume::AskEndsIdle(3) && !hs::resume::AskEndsIdle(0) && !hs::resume::AskEndsIdle(77));
		// Asked with any reason, the scope is the same-session one (spawns, objects, xtarget).
		TEST_ASSERT_EQUALS(hs::resume::ResyncScopeFor(HAILSTONE_RESYNC_REASON_CLIENT), 0x45u);
	}

	// C5-7: the client's trigger thresholds (client-resume.md 11): minimized >= 5 min, a frame >= 10 s.
	void AskTriggerTest()
	{
		using hs::resume::ResyncAskFor;
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_ASK_MINIMIZED_MS, static_cast<uint64>(300'000));
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_ASK_STALL_MS, static_cast<uint64>(10'000));
		TEST_ASSERT_EQUALS(ResyncAskFor(0, 0), 0u);
		TEST_ASSERT_EQUALS(ResyncAskFor(0, 16), 0u);                // an ordinary frame
		TEST_ASSERT_EQUALS(ResyncAskFor(0, 9'999), 0u);             // just under
		TEST_ASSERT_EQUALS(ResyncAskFor(0, 10'000), 2u);            // a 10 s frame: stalled
		TEST_ASSERT_EQUALS(ResyncAskFor(0, 15'000), 2u);            // playprobe's `stall 15`
		TEST_ASSERT_EQUALS(ResyncAskFor(299'999, 0), 0u);           // minimized just under 5 min
		TEST_ASSERT_EQUALS(ResyncAskFor(299'999, 9'999), 0u);
		TEST_ASSERT_EQUALS(ResyncAskFor(300'000, 0), 1u);           // 5 min minimized
		TEST_ASSERT_EQUALS(ResyncAskFor(300'000, 300'000), 1u);     // minimized wins over its own slow frame
		TEST_ASSERT_EQUALS(ResyncAskFor(299'999, 10'000), 2u);      // a short minimize with a long frame: stalled
		TEST_ASSERT_EQUALS(ResyncAskFor(~0ull, ~0ull), 1u);
	}

	void SpawnOrderTest()
	{
		using hs::resume::ResyncSendsAlone;
		using hs::resume::ResyncSpawn;
		// Far is over 600 units; an illusion-race player always goes on its own.
		TEST_ASSERT(!ResyncSendsAlone(600.0f * 600.0f, false));
		TEST_ASSERT(ResyncSendsAlone(601.0f * 601.0f, false));
		TEST_ASSERT(ResyncSendsAlone(1.0f, true));
		TEST_ASSERT(!ResyncSendsAlone(0.0f, false));

		std::vector<ResyncSpawn> v = {
			{40, 800.0f * 800.0f, true, 0},  // far
			{7, 100.0f, false, 1},           // the own spawn: dropped
			{12, 25.0f, false, 2},
			{9, 25.0f, false, 3},            // same distance as 12: lower id first
			{0, 1.0f, false, 4},             // id 0: dropped
			{12, 2.0f, false, 5},            // 12 again: the first one stays
			{30, 4.0f, true, 6},             // an illusion, near
		};
		hs::resume::OrderResyncSpawns(v, 7);
		TEST_ASSERT_EQUALS(v.size(), static_cast<size_t>(4));
		TEST_ASSERT_EQUALS(v[0].id, 30u);
		TEST_ASSERT_EQUALS(v[1].id, 9u);
		TEST_ASSERT_EQUALS(v[2].id, 12u);
		TEST_ASSERT_EQUALS(v[2].index, 2u);
		TEST_ASSERT_EQUALS(v[3].id, 40u);
		TEST_ASSERT(v[3].alone && v[0].alone);
		for (const auto& s : v) {
			TEST_ASSERT(s.id != 7);
		}
	}

	void BracketTest()
	{
		hs::resume::ResyncBracket b(5, kSameSession, HAILSTONE_RESYNC_REASON_AFK);
		TEST_ASSERT(!b.Open());
		b.Record(99); // before begin: not counted
		TEST_ASSERT(b.End(1).empty()); // end before begin: nothing

		const Bytes begin = b.Begin(3);
		TEST_ASSERT_EQUALS(begin.size(), sizeof(HailstoneResumeResyncBegin));
		auto d = hs::resume::DecodeResyncBegin(begin.data(), begin.size());
		TEST_ASSERT(d.has_value());
		TEST_ASSERT_EQUALS(d->header.magic, HAILSTONE_RESUME_MAGIC);
		TEST_ASSERT_EQUALS(d->header.kind, HAILSTONE_RESUME_KIND_RESYNC_BEGIN);
		TEST_ASSERT_EQUALS(d->resync_id, 5u);
		TEST_ASSERT_EQUALS(d->scope, kSameSession);
		TEST_ASSERT_EQUALS(d->reason, HAILSTONE_RESYNC_REASON_AFK);
		TEST_ASSERT_EQUALS(d->spawn_count, 3u);
		TEST_ASSERT(b.Open());
		TEST_ASSERT(b.Begin(3).empty()); // a second begin: nothing

		b.Record(42);
		b.Record(3);
		b.Record(42); // a record sent twice counts twice, hashes once
		const Bytes end = b.End(7);
		TEST_ASSERT_EQUALS(end.size(), sizeof(HailstoneResumeResyncEnd));
		auto e = hs::resume::DecodeResyncEnd(end.data(), end.size());
		TEST_ASSERT(e.has_value());
		TEST_ASSERT_EQUALS(e->header.kind, HAILSTONE_RESUME_KIND_RESYNC_END);
		TEST_ASSERT_EQUALS(e->resync_id, 5u);
		TEST_ASSERT_EQUALS(e->spawns_sent, 3u);
		// FNV-1a 32 over 3, 7, 42 (the own spawn 7 included), worked out with Python, not with SpawnIdHash.
		TEST_ASSERT_EQUALS(e->id_hash, 4279536587u);
		TEST_ASSERT_EQUALS(b.IdHash(), 4279536587u);
		TEST_ASSERT_EQUALS(b.SpawnsSent(), 3u);
		TEST_ASSERT(!b.Open());
		b.Record(8); // after end: not counted
		TEST_ASSERT_EQUALS(b.SpawnsSent(), 3u);
		TEST_ASSERT(b.End(7).empty()); // a second end: nothing
	}

	void BracketOrderTest()
	{
		// A resync with no spawn records: the own spawn alone in the hash; one already recorded is not counted twice.
		hs::resume::ResyncBracket empty(1, HAILSTONE_RESYNC_SCOPE_DOORS, HAILSTONE_RESYNC_REASON_GM);
		empty.Begin(0);
		auto e = hs::resume::DecodeResyncEnd(empty.End(5).data(), sizeof(HailstoneResumeResyncEnd));
		TEST_ASSERT(e.has_value());
		TEST_ASSERT_EQUALS(e->spawns_sent, 0u);
		TEST_ASSERT_EQUALS(e->id_hash, 3132668352u);

		hs::resume::ResyncBracket own(2, HAILSTONE_RESYNC_SCOPE_SPAWNS, HAILSTONE_RESYNC_REASON_GM);
		own.Begin(1);
		own.Record(5);
		own.End(5);
		TEST_ASSERT_EQUALS(own.IdHash(), 3132668352u);
		// No own id (0) and no records: the FNV basis.
		hs::resume::ResyncBracket none(3, HAILSTONE_RESYNC_SCOPE_SPAWNS, HAILSTONE_RESYNC_REASON_GM);
		none.Begin(0);
		none.End(0);
		TEST_ASSERT_EQUALS(none.IdHash(), 2166136261u);
	}
};
