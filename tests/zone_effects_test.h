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

// Zone effects (docs/server/zone-state.md 10.1 and 10.3, slice S5-12; zone_effects_ext_test in the plan):
// hs_zone_effects' SQL, row parser and migration entry; kind 4's death data; reward credits (a matching grant is
// skipped once, a different one is not, credits expire); the grant context (a grant inside a client packet writes no
// kind 6 row, one in a quest event outside a packet does, the innermost event is the source); the restore plan (rows at
// or below the snapshot's seq left out, id order, loot taken folded into the death that made the corpse, merchant and
// container reloads once each, malformed rows noted). ZoneEffectsLiveTest runs the DB calls against a test schema
// (utils/zone_state/smoke/s5_12_zone_effects_db.sh): a row written in a unit that fails is gone with it, the load
// above a seq, the max seq, the prune and the sweep.

#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "common/hs_db_unit.h"
#include "common/hs_zone_effects.h"
#include "common/version.h"
#include "common/zone_state/format.h"
#include "cppunit/cpptest.h"

#include <cstdlib>
#include <string>
#include <vector>

class ZoneEffectsTest : public Test::Suite {
public:
	ZoneEffectsTest()
	{
		TEST_ADD(ZoneEffectsTest::KindTest);
		TEST_ADD(ZoneEffectsTest::DeathRoundTripTest);
		TEST_ADD(ZoneEffectsTest::DeathRefusedTest);
		TEST_ADD(ZoneEffectsTest::DeathPlaceTest);
		TEST_ADD(ZoneEffectsTest::DeathPlaceRefusedTest);
		TEST_ADD(ZoneEffectsTest::CorpseTimesTest);
		TEST_ADD(ZoneEffectsTest::SqlTest);
		TEST_ADD(ZoneEffectsTest::ParseRowTest);
		TEST_ADD(ZoneEffectsTest::MigrationTest);
		TEST_ADD(ZoneEffectsTest::EventKeyTest);
		TEST_ADD(ZoneEffectsTest::CreditsMatchTest);
		TEST_ADD(ZoneEffectsTest::CreditsExpireTest);
		TEST_ADD(ZoneEffectsTest::GrantInPacketTest);
		TEST_ADD(ZoneEffectsTest::GrantSourceTest);
		TEST_ADD(ZoneEffectsTest::GrantCreditSkipTest);
		TEST_ADD(ZoneEffectsTest::PlanSeqAndOrderTest);
		TEST_ADD(ZoneEffectsTest::PlanDeathFoldTest);
		TEST_ADD(ZoneEffectsTest::PlanReloadOnceTest);
		TEST_ADD(ZoneEffectsTest::PlanMalformedTest);
		TEST_ADD(ZoneEffectsTest::SweepKeepTest);
		TEST_ADD(ZoneEffectsTest::SweepBatchesTest);
	}

private:
	using Effect = hs::zone_effects::Effect;
	using Kind   = hs::zone_effects::Kind;

	static hs::zone_state::NpcLootItemRecord Loot(uint32 item, int16 equip_slot, uint16 charges = 1)
	{
		hs::zone_state::NpcLootItemRecord l;
		l.item_id    = item;
		l.equip_slot = equip_slot;
		l.charges    = charges;
		return l;
	}

	static Effect Row(uint64 id, uint64 seq, Kind kind, uint64 uid = 0, uint32 slot = 0)
	{
		Effect e;
		e.id          = id;
		e.zone_id     = 2;
		e.zone_seq    = seq;
		e.kind        = kind;
		e.entity_uid  = uid;
		e.slot        = slot;
		return e;
	}

	void KindTest()
	{
		for (uint32 k = 1; k <= 7; ++k) {
			TEST_ASSERT(hs::zone_effects::ValidKind(k));
			TEST_ASSERT(std::string(hs::zone_effects::KindName(static_cast<Kind>(k))) != "unknown");
		}
		TEST_ASSERT(!hs::zone_effects::ValidKind(0));
		TEST_ASSERT(!hs::zone_effects::ValidKind(8));
		TEST_ASSERT_EQUALS(std::string(hs::zone_effects::KindName(Kind::NpcDied)), std::string("npc_died"));
		TEST_ASSERT_EQUALS(std::string(hs::zone_effects::KindName(Kind::Grant)), std::string("grant"));
	}

	void DeathRoundTripTest()
	{
		namespace ze = hs::zone_effects;
		ze::DeathData d;
		d.corpse_uid  = (7ull << 32) | 99;
		d.npc_type_id = 1234;
		d.loot.push_back(Loot(13073, -1, 5));
		auto big = Loot(5001, 13);
		big.aug[2]       = 777;
		big.attuned      = true;
		big.custom_data  = "x=1";
		big.lootdrop_id  = 42;
		d.loot.push_back(big);
		const std::string bytes = ze::EncodeDeath(d);
		TEST_ASSERT(!bytes.empty());
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<uint8>(bytes[0])), static_cast<int>(ze::kDeathFormat));
		ze::DeathData back;
		std::string   error;
		TEST_ASSERT_MSG(ze::DecodeDeath(bytes, back, error), error.c_str());
		TEST_ASSERT(back == d);
		// deterministic bytes
		TEST_ASSERT(ze::EncodeDeath(back) == bytes);
		// no corpse, no loot: the smallest form
		ze::DeathData none;
		ze::DeathData none_back;
		TEST_ASSERT(ze::DecodeDeath(ze::EncodeDeath(none), none_back, error));
		TEST_ASSERT(none_back == none);
		TEST_ASSERT_EQUALS(ze::EncodeDeath(none).size(), static_cast<size_t>(1));
	}

	void DeathRefusedTest()
	{
		namespace ze = hs::zone_effects;
		ze::DeathData out;
		std::string   error;
		TEST_ASSERT(!ze::DecodeDeath("", out, error));
		TEST_ASSERT(!ze::DecodeDeath(std::string(1, '\x02'), out, error)); // unknown format
		ze::DeathData d;
		d.corpse_uid = 5;
		d.loot.push_back(Loot(1, 0));
		std::string bytes = ze::EncodeDeath(d);
		TEST_ASSERT(!ze::DecodeDeath(bytes.substr(0, bytes.size() - 1), out, error)); // truncated
		TEST_ASSERT(out == ze::DeathData{});
	}

	static hs::zone_effects::DeathData Placed()
	{
		hs::zone_effects::DeathData d;
		d.corpse_uid   = 900;
		d.npc_type_id  = 1234;
		d.loot         = {Loot(100, 13), Loot(200, -1, 3)};
		d.looters      = {501, 0, 502}; // the killer and a group member in slot 2
		d.placed       = true;
		d.name         = "a_gnoll007";
		d.x            = -12.5f;
		d.y            = 300.25f;
		d.z            = 3.75f;
		d.heading      = 128.0f;
		d.race         = 39;
		d.gender       = 2;
		d.class_id     = 1;
		d.deity        = 0;
		d.level        = 12;
		d.texture      = 1;
		d.helm_texture = 0;
		d.size         = 6.5f;
		d.use_model    = 0;
		d.died_at_ms   = 1797000000000ull;
		d.decay_ms     = 300000;
		d.unlock_ms    = 60000;
		return d;
	}

	// Review of S5-12: a kind 4 row carries who may loot, where and as what the corpse lay, and its timers, so a load
	// makes the corpse as it was (not open to all, not where the copy had the NPC, not with fresh timers), also when
	// the NPC is not in the copy.
	void DeathPlaceTest()
	{
		namespace ze = hs::zone_effects;
		const ze::DeathData d = Placed();
		const std::string bytes = ze::EncodeDeath(d);
		ze::DeathData back;
		std::string   error;
		TEST_ASSERT_MSG(ze::DecodeDeath(bytes, back, error), error.c_str());
		TEST_ASSERT(back == d);
		TEST_ASSERT(ze::EncodeDeath(back) == bytes);
		// timers off at the death travel as kTimerOff
		ze::DeathData off = d;
		off.decay_ms  = ze::kTimerOff;
		off.unlock_ms = ze::kTimerOff;
		TEST_ASSERT(ze::DecodeDeath(ze::EncodeDeath(off), back, error));
		TEST_ASSERT(back == off);
		// not placed: the look and place are not written, and come back empty
		ze::DeathData bare = d;
		bare.placed = false;
		TEST_ASSERT(ze::DecodeDeath(ze::EncodeDeath(bare), back, error));
		TEST_ASSERT(!back.placed);
		TEST_ASSERT(back.name.empty());
		TEST_ASSERT_EQUALS(back.race, 0u);
		TEST_ASSERT((back.looters == std::vector<uint32>{501, 0, 502}));
		TEST_ASSERT(ze::EncodeDeath(bare).size() < bytes.size());
		// a death row runs to about a hundred bytes and the loot
		TEST_ASSERT(bytes.size() < 160);
		// the plan carries all of it through, with the taken loot folded out
		Effect death  = Row(10, 101, Kind::NpcDied, 800, 55);
		death.data    = bytes;
		Effect loot1  = Row(11, 102, Kind::CorpseItemTaken, 900, static_cast<uint16>(int16(13)));
		loot1.item_id = 100;
		auto plan = ze::PlanRestore({death, loot1}, 100);
		TEST_ASSERT_EQUALS(plan.steps.size(), static_cast<size_t>(1));
		const auto &got = plan.steps[0].death;
		TEST_ASSERT(got.placed);
		TEST_ASSERT_EQUALS(got.name, std::string("a_gnoll007"));
		TEST_ASSERT((got.looters == std::vector<uint32>{501, 0, 502}));
		TEST_ASSERT_EQUALS(got.loot.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(got.loot[0].item_id, static_cast<uint32>(200));
		TEST_ASSERT_EQUALS(got.died_at_ms, d.died_at_ms);
	}

	void DeathPlaceRefusedTest()
	{
		namespace ze = hs::zone_effects;
		namespace zs = hs::zone_state;
		ze::DeathData out;
		std::string   error;
		const auto encoded = [](const zs::Fields &f) {
			return std::string(1, static_cast<char>(ze::kDeathFormat)) + f.bytes();
		};
		// a looter list ending in an empty slot (EncodeDeath never writes one)
		std::string looters;
		zs::PutVarint(looters, 501);
		zs::PutVarint(looters, 0);
		zs::Fields f1;
		f1.Varint(1, 900).Bytes(4, looters);
		TEST_ASSERT(!ze::DecodeDeath(encoded(f1), out, error));
		// a timer beyond 32 bits
		zs::Fields f2;
		f2.Varint(1, 900).Varint(21, 0x100000000ull);
		TEST_ASSERT(!ze::DecodeDeath(encoded(f2), out, error));
		// the place with the wrong wire type
		zs::Fields f3;
		f3.Varint(1, 900).Bool(5, true).Bytes(7, "x");
		TEST_ASSERT(!ze::DecodeDeath(encoded(f3), out, error));
		TEST_ASSERT(out == ze::DeathData{});
	}

	void CorpseTimesTest()
	{
		namespace ze = hs::zone_effects;
		const ze::DeathData d = Placed(); // decay 300 s, unlock 60 s
		const uint64        t0 = d.died_at_ms;
		// not recorded: the new corpse keeps its own timers, and its looters
		ze::DeathData old = d;
		old.died_at_ms    = 0;
		auto t = ze::CorpseTimesAt(old, t0 + 1000);
		TEST_ASSERT(!t.known);
		TEST_ASSERT(!t.decayed);
		TEST_ASSERT(t.keep_looters);
		// 20 s after the death: both run on from where they were
		t = ze::CorpseTimesAt(d, t0 + 20000);
		TEST_ASSERT(t.known && !t.decayed && t.keep_looters);
		TEST_ASSERT_EQUALS(t.decay_left_ms, 280000u);
		TEST_ASSERT_EQUALS(t.unlock_left_ms, 40000u);
		// 90 s: unlocked (open to all), still there
		t = ze::CorpseTimesAt(d, t0 + 90000);
		TEST_ASSERT(!t.decayed && !t.keep_looters);
		TEST_ASSERT_EQUALS(t.unlock_left_ms, ze::kTimerOff);
		TEST_ASSERT_EQUALS(t.decay_left_ms, 210000u);
		// 300 s: decayed, not made
		t = ze::CorpseTimesAt(d, t0 + 300000);
		TEST_ASSERT(t.decayed);
		// a clock behind the death's: nothing has gone by
		t = ze::CorpseTimesAt(d, t0 - 5000);
		TEST_ASSERT_EQUALS(t.decay_left_ms, 300000u);
		TEST_ASSERT_EQUALS(t.unlock_left_ms, 60000u);
		// timers off at the death stay off; the looters stay
		ze::DeathData off = d;
		off.decay_ms      = ze::kTimerOff;
		off.unlock_ms     = ze::kTimerOff;
		t = ze::CorpseTimesAt(off, t0 + 10000000);
		TEST_ASSERT(!t.decayed && t.keep_looters);
		TEST_ASSERT_EQUALS(t.decay_left_ms, ze::kTimerOff);
		TEST_ASSERT_EQUALS(t.unlock_left_ms, ze::kTimerOff);
	}

	void SqlTest()
	{
		namespace ze = hs::zone_effects;
		Effect e = Row(0, 77, Kind::NpcDied, 0x100000002ull, 9);
		e.instance_id  = 3;
		e.character_id = 501;
		e.item_id      = 13073;
		e.charges      = -1;
		e.coin         = 1234567890123ll;
		e.exp          = 5;
		e.aa_exp       = 6;
		e.data         = std::string("\x01\x00\xff", 3);
		const std::string ins = ze::InsertSql(e);
		TEST_ASSERT(ins.find("INSERT INTO `hs_zone_effects`") == 0);
		TEST_ASSERT(ins.find("VALUES (2, 3, 77, 4, 4294967298, 9, 501, 13073, -1, 1234567890123, 5, 6, X'0100FF')") !=
			std::string::npos);
		e.data.clear();
		TEST_ASSERT(ze::InsertSql(e).find(", NULL)") != std::string::npos);
		const std::string load = ze::LoadSql(2, 3, 40);
		TEST_ASSERT(load.find("`zone_id` = 2 AND `instance_id` = 3 AND `zone_seq` > 40 ORDER BY `id`") !=
			std::string::npos);
		TEST_ASSERT(load.find("HEX(COALESCE(`data`, ''))") != std::string::npos);
		TEST_ASSERT(ze::MaxSeqSql(2, 3).find("MAX(`zone_seq`)") != std::string::npos);
		TEST_ASSERT(ze::PruneSql(2, 3, 50, 100).find("`zone_seq` < 50 LIMIT 100") != std::string::npos);
		const std::string sweep = ze::SweepSql(65, 1000);
		TEST_ASSERT(sweep.find("`created_at` < NOW(3) - INTERVAL 65 MINUTE LIMIT 1000") != std::string::npos);
		// every statement names its table by the bare name (db_roles qualifies it on a split server)
		TEST_ASSERT(load.find("FROM `hs_zone_effects`") != std::string::npos);
	}

	void ParseRowTest()
	{
		namespace ze = hs::zone_effects;
		const char *cols[] = {"12", "77", "6", "4294967298", "3735928559", "501", "13073", "-1", "-25", "100", "0",
			"0100FF"};
		Effect e;
		TEST_ASSERT(ze::ParseRow(cols, 12, e));
		TEST_ASSERT_EQUALS(e.id, static_cast<uint64>(12));
		TEST_ASSERT_EQUALS(e.zone_seq, static_cast<uint64>(77));
		TEST_ASSERT(e.kind == Kind::Grant);
		TEST_ASSERT_EQUALS(e.entity_uid, 4294967298ull);
		TEST_ASSERT_EQUALS(e.slot, 3735928559u);
		TEST_ASSERT_EQUALS(e.charges, -1);
		TEST_ASSERT_EQUALS(e.coin, static_cast<int64>(-25));
		TEST_ASSERT_EQUALS(e.exp, static_cast<int64>(100));
		TEST_ASSERT(e.data == std::string("\x01\x00\xff", 3));
		const char *empty_data[] = {"1", "1", "1", "0", "0", "0", "0", "0", "0", "0", "0", ""};
		TEST_ASSERT(ze::ParseRow(empty_data, 12, e));
		TEST_ASSERT(e.data.empty());
		const char *bad_num[] = {"x", "1", "1", "0", "0", "0", "0", "0", "0", "0", "0", ""};
		TEST_ASSERT(!ze::ParseRow(bad_num, 12, e));
		const char *bad_hex[] = {"1", "1", "1", "0", "0", "0", "0", "0", "0", "0", "0", "ABC"};
		TEST_ASSERT(!ze::ParseRow(bad_hex, 12, e));
		const char *null_data[] = {"1", "1", "1", "0", "0", "0", "0", "0", "0", "0", "0", nullptr};
		TEST_ASSERT(!ze::ParseRow(null_data, 12, e));
		TEST_ASSERT(!ze::ParseRow(cols, 11, e));
	}

	void MigrationTest()
	{
		bool found = false;
		for (const auto &e : DatabaseUpdate::CustomEntries()) {
			if (e.check == "SHOW TABLES LIKE 'hs_zone_effects'") {
				found = true;
				TEST_ASSERT(!e.content_schema_update);
				TEST_ASSERT(e.phase == MigrationPhase::Expand);
				TEST_ASSERT(e.sql == hs::zone_effects::kCreateSql);
				TEST_ASSERT(e.version <= CUSTOM_BINARY_DATABASE_VERSION);
			}
		}
		TEST_ASSERT(found);
		TEST_ASSERT(hs::db::TableRole("hs_zone_effects") == hs::db::Role::Player);
		const std::string sql = hs::zone_effects::kCreateSql;
		for (const char *col : {"`id`", "`zone_id`", "`instance_id`", "`zone_seq`", "`kind`", "`entity_uid`", "`slot`",
			"`character_id`", "`item_id`", "`charges`", "`coin`", "`exp`", "`aa_exp`", "`data`", "`created_at`",
			"KEY `zone_seq` (`zone_id`, `instance_id`, `zone_seq`)"}) {
			TEST_ASSERT_MSG(sql.find(col) != std::string::npos, col);
		}
		TEST_ASSERT(sql.find("`coin` bigint") != std::string::npos);
		TEST_ASSERT(sql.find("`exp` bigint") != std::string::npos);
	}

	void EventKeyTest()
	{
		namespace ze = hs::zone_effects;
		TEST_ASSERT_EQUALS(ze::EventKey(31, "phase2"), ze::EventKey(31, "phase2"));
		TEST_ASSERT(ze::EventKey(31, "phase2") != ze::EventKey(31, "phase3"));
		TEST_ASSERT(ze::EventKey(31, "") != ze::EventKey(32, ""));
		// FNV-1a 32 of "0:" (a fixed value, so the key never changes across builds)
		uint32 h = 2166136261u;
		for (unsigned char c : std::string("0:")) {
			h ^= c;
			h *= 16777619u;
		}
		TEST_ASSERT_EQUALS(ze::EventKey(0, ""), h);
	}

	static hs::zone_effects::Grant ItemGrant(uint64 source, uint32 key, uint32 character, uint32 item, int32 charges)
	{
		hs::zone_effects::Grant g;
		g.source_uid   = source;
		g.event_key    = key;
		g.character_id = character;
		g.item_id      = item;
		g.charges      = charges;
		return g;
	}

	void CreditsMatchTest()
	{
		namespace ze = hs::zone_effects;
		const auto g    = ItemGrant(0x500000001ull, 77, 501, 13073, 1);
		Effect     row  = ze::GrantEffect(g);
		row.id          = 1;
		row.zone_seq    = 10;
		TEST_ASSERT(ze::GrantOf(row) == g);
		std::vector<Effect> rows{row, row, Row(3, 10, Kind::NpcDied, 5)};
		ze::CreditBook book;
		TEST_ASSERT_EQUALS(book.Arm(rows, 1000, 5000), static_cast<size_t>(2)); // the kind 4 row is no credit
		// another character, item, charge count, source or key does not match
		TEST_ASSERT(!book.Take(ItemGrant(0x500000001ull, 77, 502, 13073, 1), 1100));
		TEST_ASSERT(!book.Take(ItemGrant(0x500000001ull, 77, 501, 13074, 1), 1100));
		TEST_ASSERT(!book.Take(ItemGrant(0x500000001ull, 77, 501, 13073, 2), 1100));
		TEST_ASSERT(!book.Take(ItemGrant(0x500000002ull, 77, 501, 13073, 1), 1100));
		TEST_ASSERT(!book.Take(ItemGrant(0x500000001ull, 78, 501, 13073, 1), 1100));
		// the same grant matches as often as it was given, then no more
		TEST_ASSERT(book.Take(g, 1200));
		TEST_ASSERT(book.Take(g, 1300));
		TEST_ASSERT(!book.Take(g, 1400));
		TEST_ASSERT(book.empty());
		// coin and exp match by amount
		ze::Grant coin;
		coin.character_id = 501;
		coin.coin         = 1500;
		ze::Grant exp;
		exp.character_id = 501;
		exp.exp          = 300;
		book.Arm({ze::GrantEffect(coin), ze::GrantEffect(exp)}, 0, 5000);
		auto other_coin = coin;
		other_coin.coin = 1499;
		TEST_ASSERT(!book.Take(other_coin, 10));
		TEST_ASSERT(book.Take(exp, 10));
		TEST_ASSERT(book.Take(coin, 10));
	}

	void CreditsExpireTest()
	{
		namespace ze = hs::zone_effects;
		const auto g = ItemGrant(9, 1, 501, 13073, 1);
		ze::CreditBook book;
		book.Arm({ze::GrantEffect(g)}, 1000, 5000);
		TEST_ASSERT_EQUALS(book.Expire(5999), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(book.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(book.Expire(6000), static_cast<size_t>(1));
		TEST_ASSERT(book.empty());
		// a grant after the credit's time is handed out (Take expires first)
		book.Arm({ze::GrantEffect(g)}, 1000, 5000);
		TEST_ASSERT(!book.Take(g, 7000));
		TEST_ASSERT(book.empty());
	}

	void GrantInPacketTest()
	{
		namespace ze = hs::zone_effects;
		ze::GrantContext ctx;
		ze::Grant        g = ItemGrant(0, 0, 501, 13073, 1);
		// no event: no grant (a GM's #summonitem, a merchant's sale)
		TEST_ASSERT(ctx.Decide(g, 0) == ze::GrantContext::Decision::NotAGrant);
		// a quest event inside a client packet (a hand-in, a say): the packet's unit, no kind 6 row
		ctx.EnterPacket();
		auto prev = ctx.EnterSource(0x300000004ull, 31, "");
		TEST_ASSERT(ctx.Decide(g, 0) == ze::GrantContext::Decision::NotAGrant);
		ctx.LeaveSource(prev);
		ctx.LeavePacket();
		TEST_ASSERT_EQUALS(ctx.packet_depth(), 0);
		TEST_ASSERT(!ctx.source().on);
		// the same event from a quest timer, outside any packet: a grant
		prev = ctx.EnterSource(0x300000004ull, 31, "");
		TEST_ASSERT(ctx.Decide(g, 0) == ze::GrantContext::Decision::Write);
		TEST_ASSERT_EQUALS(g.source_uid, 0x300000004ull);
		TEST_ASSERT_EQUALS(g.event_key, ze::EventKey(31, ""));
		ctx.LeaveSource(prev);
		TEST_ASSERT(ctx.Decide(g, 0) == ze::GrantContext::Decision::NotAGrant);
	}

	void GrantSourceTest()
	{
		namespace ze = hs::zone_effects;
		ze::GrantContext ctx;
		ze::Grant        g = ItemGrant(0, 0, 501, 13073, 1);
		auto outer = ctx.EnterSource(11, 31, "phase1");   // a timer on NPC 11
		auto inner = ctx.EnterSource(22, 32, "5");        // signals NPC 22, which gives the item
		TEST_ASSERT(ctx.Decide(g, 0) == ze::GrantContext::Decision::Write);
		TEST_ASSERT_EQUALS(g.source_uid, static_cast<uint64>(22));
		TEST_ASSERT_EQUALS(g.event_key, ze::EventKey(32, "5"));
		ctx.LeaveSource(inner);
		ze::Grant g2 = ItemGrant(0, 0, 501, 13073, 1);
		TEST_ASSERT(ctx.Decide(g2, 0) == ze::GrantContext::Decision::Write);
		TEST_ASSERT_EQUALS(g2.source_uid, static_cast<uint64>(11));
		TEST_ASSERT_EQUALS(g2.event_key, ze::EventKey(31, "phase1"));
		ctx.LeaveSource(outer);
		TEST_ASSERT(!ctx.source().on);
	}

	void GrantCreditSkipTest()
	{
		namespace ze = hs::zone_effects;
		// first run: a timer gives the item; its row is the credit after the takeover
		ze::GrantContext first;
		ze::Grant        g = ItemGrant(0, 0, 501, 13073, 1);
		first.EnterSource(0x700000001ull, 31, "reward");
		TEST_ASSERT(first.Decide(g, 0) == ze::GrantContext::Decision::Write);
		Effect row   = ze::GrantEffect(g);
		row.id       = 9;
		row.zone_seq = 120;
		// the loaded zone: the replayed timer gives it again and is skipped once; a second give is a new grant
		ze::GrantContext again;
		auto plan = ze::PlanRestore({row}, 100);
		TEST_ASSERT_EQUALS(plan.credits.size(), static_cast<size_t>(1));
		again.credits().Arm(plan.credits, 0, 5000);
		again.EnterSource(0x700000001ull, 31, "reward");
		ze::Grant replay = ItemGrant(0, 0, 501, 13073, 1);
		TEST_ASSERT(again.Decide(replay, 100) == ze::GrantContext::Decision::Skip);
		ze::Grant second = ItemGrant(0, 0, 501, 13073, 1);
		TEST_ASSERT(again.Decide(second, 200) == ze::GrantContext::Decision::Write);
		// a credit not used in time is gone: the replay that comes late gives it (the player keeps the first)
		ze::GrantContext late;
		late.credits().Arm(plan.credits, 0, 5000);
		late.EnterSource(0x700000001ull, 31, "reward");
		ze::Grant slow = ItemGrant(0, 0, 501, 13073, 1);
		TEST_ASSERT(late.Decide(slow, 5000) == ze::GrantContext::Decision::Write);
		// inside a packet the credit is not looked at (and stays)
		ze::GrantContext packet;
		packet.credits().Arm(plan.credits, 0, 5000);
		packet.EnterPacket();
		packet.EnterSource(0x700000001ull, 31, "reward");
		ze::Grant in_packet = ItemGrant(0, 0, 501, 13073, 1);
		TEST_ASSERT(packet.Decide(in_packet, 10) == ze::GrantContext::Decision::NotAGrant);
		TEST_ASSERT_EQUALS(packet.credits().size(), static_cast<size_t>(1));
	}

	void PlanSeqAndOrderTest()
	{
		namespace ze = hs::zone_effects;
		std::vector<Effect> rows{
			Row(5, 101, Kind::ObjectTaken, 50),
			Row(2, 100, Kind::ObjectTaken, 20), // at the snapshot's seq: in the copy already
			Row(1, 99, Kind::ObjectDropped, 10),
			Row(4, 102, Kind::ObjectDropped, 40, 7),
		};
		auto plan = ze::PlanRestore(rows, 100);
		TEST_ASSERT_EQUALS(plan.steps.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(plan.steps[0].row.id, static_cast<uint64>(4)); // id order, not seq order
		TEST_ASSERT_EQUALS(plan.steps[1].row.id, static_cast<uint64>(5));
		TEST_ASSERT_EQUALS(plan.max_seq, static_cast<uint64>(102));
		TEST_ASSERT(plan.credits.empty());
		auto none = ze::PlanRestore(rows, 200);
		TEST_ASSERT(none.steps.empty());
		TEST_ASSERT_EQUALS(none.max_seq, static_cast<uint64>(0));
	}

	void PlanDeathFoldTest()
	{
		namespace ze = hs::zone_effects;
		ze::DeathData d;
		d.corpse_uid  = 900;
		d.npc_type_id = 1234;
		d.loot        = {Loot(100, 13), Loot(100, 14), Loot(200, -1, 3)};
		Effect death  = Row(10, 101, Kind::NpcDied, 800, 55);
		death.data    = ze::EncodeDeath(d);
		death.coin    = 1500;
		Effect loot1  = Row(11, 102, Kind::CorpseItemTaken, 900, static_cast<uint16>(int16(14)));
		loot1.item_id = 100;
		Effect coin   = Row(12, 102, Kind::CorpseItemTaken, 900);
		coin.coin     = 1500;
		Effect other  = Row(13, 103, Kind::CorpseItemTaken, 950, static_cast<uint16>(int16(-1))); // a corpse in the copy
		other.item_id = 300;
		Effect grant  = Row(14, 103, Kind::Grant, 800, 77);
		grant.character_id = 501;
		grant.item_id      = 13073;
		auto plan = ze::PlanRestore({grant, other, coin, loot1, death}, 100);
		TEST_ASSERT_EQUALS(plan.steps.size(), static_cast<size_t>(2));
		const auto &s = plan.steps[0];
		TEST_ASSERT(s.kind == Kind::NpcDied);
		TEST_ASSERT_EQUALS(s.row.entity_uid, static_cast<uint64>(800));
		TEST_ASSERT_EQUALS(s.death.corpse_uid, static_cast<uint64>(900));
		TEST_ASSERT_EQUALS(s.corpse_coin, static_cast<int64>(0)); // its coin was looted too
		TEST_ASSERT_EQUALS(s.death.loot.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(s.death.loot[0].equip_slot, static_cast<int16>(13)); // the slot-14 one was taken
		TEST_ASSERT_EQUALS(s.death.loot[1].item_id, static_cast<uint32>(200));
		TEST_ASSERT(plan.steps[1].kind == Kind::CorpseItemTaken);
		TEST_ASSERT_EQUALS(plan.steps[1].row.entity_uid, static_cast<uint64>(950));
		TEST_ASSERT_EQUALS(plan.credits.size(), static_cast<size_t>(1));
		TEST_ASSERT(plan.notes.empty());
		// a loot of an item the death did not record is noted, and the loot left as recorded
		Effect stray  = Row(15, 104, Kind::CorpseItemTaken, 900, 0);
		stray.item_id = 999;
		auto noted = ze::PlanRestore({death, stray}, 100);
		TEST_ASSERT_EQUALS(noted.notes.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(noted.steps[0].death.loot.size(), static_cast<size_t>(3));
		// an item matched by id when its slot differs (the loot window's slot is not the equip slot)
		Effect by_id  = Row(16, 104, Kind::CorpseItemTaken, 900, 50);
		by_id.item_id = 200;
		auto matched = ze::PlanRestore({death, by_id}, 100);
		TEST_ASSERT_EQUALS(matched.steps[0].death.loot.size(), static_cast<size_t>(2));
		TEST_ASSERT(matched.notes.empty());
	}

	void PlanReloadOnceTest()
	{
		namespace ze = hs::zone_effects;
		auto plan = ze::PlanRestore({
			Row(1, 101, Kind::MerchantStock, 0, 7),
			Row(2, 101, Kind::ContainerChanged, 30, 4001),
			Row(3, 102, Kind::MerchantStock, 0, 8),
			Row(4, 103, Kind::MerchantStock, 0, 7),
			Row(5, 103, Kind::ContainerChanged, 30, 4001),
			Row(6, 103, Kind::ContainerChanged, 31, 4002),
		}, 100);
		std::vector<uint64> ids;
		for (const auto &s : plan.steps) {
			ids.push_back(s.row.id);
		}
		TEST_ASSERT((ids == std::vector<uint64>{3, 4, 5, 6}));
	}

	void PlanMalformedTest()
	{
		namespace ze = hs::zone_effects;
		Effect bad_kind = Row(1, 101, static_cast<Kind>(9));
		Effect bad_data = Row(2, 101, Kind::NpcDied, 800);
		bad_data.data   = std::string(1, '\x07');
		auto plan = ze::PlanRestore({bad_kind, bad_data}, 100);
		TEST_ASSERT_EQUALS(plan.notes.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(plan.steps.size(), static_cast<size_t>(1)); // the NPC still stays dead, with no corpse
		TEST_ASSERT_EQUALS(plan.steps[0].death.corpse_uid, static_cast<uint64>(0));
		TEST_ASSERT_EQUALS(plan.max_seq, static_cast<uint64>(101));
	}

	void SweepKeepTest()
	{
		namespace ze = hs::zone_effects;
		// R-W2: the crash window (30) plus the oldest kept full (30) plus the margin
		TEST_ASSERT_EQUALS(ze::SweepKeepMinutes(30), 65u);
		TEST_ASSERT(ze::SweepKeepMinutes(1) > ze::kOldestFullMinutes);
	}

	// Review of S5-12: world's sweep goes on while a batch deletes the full limit, so a busy server's rows do not grow
	// past what one statement per run deletes; it stops when caught up, at the batch cap, at the time budget and on a
	// failure.
	void SweepBatchesTest()
	{
		namespace ze = hs::zone_effects;
		int64  backlog = 23;
		int    calls   = 0;
		uint64 clock   = 0;
		const auto batch = [&] {
			++calls;
			clock += 10;
			const int64 n = std::min<int64>(backlog, 5);
			backlog -= n;
			return n;
		};
		const auto elapsed = [&] { return clock; };
		TEST_ASSERT_EQUALS(ze::SweepBatches(batch, 5, 20, 1000, elapsed), static_cast<int64>(23));
		TEST_ASSERT_EQUALS(calls, 5); // 5+5+5+5+3: the short batch ends it
		backlog = 100, calls = 0, clock = 0;
		TEST_ASSERT_EQUALS(ze::SweepBatches(batch, 5, 3, 1000, elapsed), static_cast<int64>(15)); // the batch cap
		TEST_ASSERT_EQUALS(calls, 3);
		backlog = 100, calls = 0, clock = 0;
		TEST_ASSERT_EQUALS(ze::SweepBatches(batch, 5, 20, 25, elapsed), static_cast<int64>(15)); // the time budget
		TEST_ASSERT_EQUALS(calls, 3);
		backlog = 0, calls = 0;
		TEST_ASSERT_EQUALS(ze::SweepBatches(batch, 5, 20, 1000, elapsed), static_cast<int64>(0));
		TEST_ASSERT_EQUALS(calls, 1);
		int fails = 0;
		TEST_ASSERT_EQUALS(ze::SweepBatches([&] { return ++fails == 1 ? int64{5} : int64{-1}; }, 5, 20, 1000, elapsed),
			static_cast<int64>(5)); // a failure after a full batch keeps what was deleted
		TEST_ASSERT_EQUALS(ze::SweepBatches([] { return int64{-1}; }, 5, 20, 1000, elapsed), static_cast<int64>(-1));
		// the numbers world runs with: well above the busy-server write rate (a few hundred thousand rows an hour)
		TEST_ASSERT(static_cast<uint64>(ze::kSweepBatch) * 3600 / ze::kSweepEverySeconds >= 300000);
	}
};

class ZoneEffectsLiveTest : public Test::Suite {
public:
	static bool Enabled()
	{
		const char *v      = std::getenv("HS_TEST_DB");
		const char *schema = std::getenv("HS_TEST_DB_SCHEMA");
		if (!v || std::string(v) != "1" || !schema || !*schema || !EQEmuConfig::get()) {
			std::printf("ZoneEffectsLiveTest: skipped (set HS_TEST_DB=1 and HS_TEST_DB_SCHEMA to a test schema; "
			            "utils/zone_state/smoke/s5_12_zone_effects_db.sh does both)\n");
			return false;
		}
		return true;
	}

	ZoneEffectsLiveTest() { TEST_ADD(ZoneEffectsLiveTest::LiveTest); }

private:
	struct Conn : DBcore {
		bool Connect()
		{
			const auto *c = EQEmuConfig::get();
			return Open(c->DatabaseHost.c_str(), c->DatabaseUsername.c_str(), c->DatabasePassword.c_str(),
			            std::getenv("HS_TEST_DB_SCHEMA"), c->DatabasePort);
		}
		std::string One(const std::string &sql)
		{
			auto r = QueryDatabase(sql);
			if (!r.Success() || r.RowCount() != 1) {
				return "<failed>";
			}
			auto row = r.begin();
			return row[0] ? row[0] : "<null>";
		}
	};

	static hs::zone_effects::Effect Make(hs::zone_effects::Kind kind, uint64 seq, uint32 instance = 0)
	{
		hs::zone_effects::Effect e;
		e.zone_id     = 2;
		e.instance_id = instance;
		e.zone_seq    = seq;
		e.kind        = kind;
		e.entity_uid  = (5ull << 32) | seq;
		return e;
	}

	void LiveTest()
	{
		namespace ze = hs::zone_effects;
		Conn a;
		a.SetOptions(DBcoreOptions::ZoneUnits());
		TEST_ASSERT(a.Connect());
		TEST_ASSERT(a.QueryDatabase("DROP TABLE IF EXISTS hs_zone_effects").Success());
		TEST_ASSERT(a.QueryDatabase(ze::kCreateSql).Success());

		// a row written in a unit that fails is gone with it (R-W1: it commits or rolls back with its action)
		{
			hs::db::UnitScope u(a, "OP_LootItem (fails)", 501);
			TEST_ASSERT(ze::DbWrite(a, Make(ze::Kind::CorpseItemTaken, 10)));
			hs::db::FailCurrentUnit("test");
		}
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_zone_effects"), std::string("0"));

		// committed rows: a death with its data, a loot, a grant; another instance's row
		ze::DeathData d;
		d.corpse_uid  = 900;
		d.npc_type_id = 1234;
		hs::zone_state::NpcLootItemRecord l;
		l.item_id    = 13073;
		l.equip_slot = -1;
		l.charges    = 2;
		d.loot.push_back(l);
		auto death  = Make(ze::Kind::NpcDied, 11);
		death.data  = ze::EncodeDeath(d);
		death.coin  = 12345678901ll;
		auto loot   = Make(ze::Kind::CorpseItemTaken, 12);
		loot.entity_uid   = d.corpse_uid; // a kind 1 row names the corpse it was taken from
		loot.item_id      = 13073;
		loot.slot         = 0xFFFF;
		loot.character_id = 501;
		ze::Grant g;
		g.source_uid   = 77;
		g.event_key    = ze::EventKey(31, "t");
		g.character_id = 501;
		g.exp          = 300;
		auto grant     = ze::GrantEffect(g);
		grant.zone_id  = 2;
		grant.zone_seq = 13;
		{
			hs::db::UnitScope u(a, "catch-all", 0);
			TEST_ASSERT(ze::DbWrite(a, death));
			TEST_ASSERT(ze::DbWrite(a, loot));
			TEST_ASSERT(ze::DbWrite(a, grant));
			TEST_ASSERT(ze::DbWrite(a, Make(ze::Kind::ObjectTaken, 14, 9)));
		}
		std::vector<ze::Effect> rows;
		std::string             error;
		TEST_ASSERT(ze::DbLoad(a, 2, 0, 0, rows, error));
		TEST_ASSERT_MSG(error.empty(), error.c_str());
		TEST_ASSERT_EQUALS(rows.size(), static_cast<size_t>(3));
		TEST_ASSERT(rows[0].kind == ze::Kind::NpcDied);
		TEST_ASSERT(rows[0].data == death.data);
		TEST_ASSERT_EQUALS(rows[0].coin, death.coin);
		TEST_ASSERT_EQUALS(rows[0].entity_uid, death.entity_uid);
		TEST_ASSERT(rows[1].slot == 0xFFFF && rows[1].item_id == 13073 && rows[1].character_id == 501);
		TEST_ASSERT(ze::GrantOf(rows[2]) == g);
		TEST_ASSERT(rows[0].id < rows[1].id && rows[1].id < rows[2].id);
		// above a seq
		TEST_ASSERT(ze::DbLoad(a, 2, 0, 11, rows, error));
		TEST_ASSERT_EQUALS(rows.size(), static_cast<size_t>(2));
		// the restore plan from the DB's rows
		TEST_ASSERT(ze::DbLoad(a, 2, 0, 10, rows, error));
		auto plan = ze::PlanRestore(rows, 10);
		TEST_ASSERT_EQUALS(plan.steps.size(), static_cast<size_t>(1)); // the loot folded into the death
		TEST_ASSERT(plan.steps[0].death.loot.empty());
		TEST_ASSERT_EQUALS(plan.credits.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(plan.max_seq, static_cast<uint64>(13));
		// max seq per zone and instance
		uint64 max = 0;
		TEST_ASSERT(ze::DbMaxSeq(a, 2, 0, max));
		TEST_ASSERT_EQUALS(max, static_cast<uint64>(13));
		TEST_ASSERT(ze::DbMaxSeq(a, 2, 9, max));
		TEST_ASSERT_EQUALS(max, static_cast<uint64>(14));
		TEST_ASSERT(ze::DbMaxSeq(a, 3, 0, max));
		TEST_ASSERT_EQUALS(max, static_cast<uint64>(0));
		// prune below a seq: only this zone and instance
		TEST_ASSERT_EQUALS(ze::DbPrune(a, 2, 0, 13), static_cast<int64>(2));
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_zone_effects"), std::string("2"));
		// the sweep takes only rows older than its minutes, at most its limit per run
		TEST_ASSERT(a.QueryDatabase(
			"UPDATE hs_zone_effects SET created_at = NOW(3) - INTERVAL 70 MINUTE WHERE instance_id = 9").Success());
		TEST_ASSERT_EQUALS(ze::DbSweep(a, ze::SweepKeepMinutes(30), 10), static_cast<int64>(1));
		TEST_ASSERT_EQUALS(ze::DbSweep(a, ze::SweepKeepMinutes(30), 10), static_cast<int64>(0));
		TEST_ASSERT_EQUALS(a.One("SELECT COUNT(*) FROM hs_zone_effects"), std::string("1"));

		TEST_ASSERT(a.QueryDatabase("DROP TABLE IF EXISTS hs_zone_effects").Success());
	}
};
