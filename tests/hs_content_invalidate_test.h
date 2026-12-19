#pragma once

// ServerOP_HsContentInvalidate (docs/server/management.md "Zone invalidation", slice M4a): encode and decode, the
// exact bytes, a wrong size, magic, format or count dropped, two packets merged (ids united, mask and flags OR'd,
// version the higher), the reload types a publish may ask for, and unknown bits dropped on decode.

#include "common/hs_content_invalidate.h"
#include "common/server_reload_types.h"
#include "cppunit/cpptest.h"

#include <string>

class HsContentInvalidateTest : public Test::Suite {
public:
	HsContentInvalidateTest()
	{
		TEST_ADD(HsContentInvalidateTest::RoundTripTest);
		TEST_ADD(HsContentInvalidateTest::BytesTest);
		TEST_ADD(HsContentInvalidateTest::WrongSizeTest);
		TEST_ADD(HsContentInvalidateTest::MagicFormatCountTest);
		TEST_ADD(HsContentInvalidateTest::MergeTest);
		TEST_ADD(HsContentInvalidateTest::EmptyTest);
		TEST_ADD(HsContentInvalidateTest::ReloadNamesTest);
		TEST_ADD(HsContentInvalidateTest::EncodeRefusesTest);
		TEST_ADD(HsContentInvalidateTest::DecodeDropsUnknownBitsTest);
		TEST_ADD(HsContentInvalidateTest::DescribeTest);
		TEST_ADD(HsContentInvalidateTest::RunTypesTest);
		TEST_ADD(HsContentInvalidateTest::RepopFlagTest);
		TEST_ADD(HsContentInvalidateTest::SpawnEntriesQueryTest);
	}

private:
	using Invalidate = hs::content::invalidate::Invalidate;

	static uint64_t Bit(int type) { return 1ull << type; }

	static Invalidate Sample()
	{
		Invalidate in;
		in.flags        = hs::content::invalidate::kFlagQuests;
		in.version      = 118;
		in.reload_mask  = Bit(ServerReload::Type::Loot) | Bit(ServerReload::Type::Merchants);
		in.npc_types    = {1001, 2002, 3003};
		in.spawn_groups = {77};
		return in;
	}

	// empty when Encode refuses (no packet is that short, so every check after it fails)
	static std::string Bytes(const Invalidate& in)
	{
		std::string out;
		if (!hs::content::invalidate::Encode(in, out)) {
			out.clear();
		}
		return out;
	}

	static bool DecodeOk(const std::string& bytes, Invalidate& out, std::string* error_out = nullptr)
	{
		std::string error;
		const bool  ok = hs::content::invalidate::Decode(bytes.data(), bytes.size(), out, error);
		if (error_out) {
			*error_out = error;
		}
		return ok;
	}

	static void PutU32(std::string& b, size_t at, uint32_t v)
	{
		for (int i = 0; i < 4; ++i) {
			b[at + i] = static_cast<char>((v >> (8 * i)) & 0xff);
		}
	}

	void RoundTripTest()
	{
		const auto in    = Sample();
		const auto bytes = Bytes(in);
		TEST_ASSERT_EQUALS(bytes.size(), static_cast<size_t>(28 + 4 * 4));
		Invalidate out;
		TEST_ASSERT(DecodeOk(bytes, out));
		TEST_ASSERT_EQUALS(out.flags, in.flags);
		TEST_ASSERT_EQUALS(out.version, 118u);
		TEST_ASSERT(out.reload_mask == in.reload_mask);
		TEST_ASSERT(out.npc_types == in.npc_types);
		TEST_ASSERT(out.spawn_groups == in.spawn_groups);

		// no ids at all: the header alone
		Invalidate quests;
		quests.flags   = hs::content::invalidate::kFlagQuests | hs::content::invalidate::kFlagResetTimers;
		quests.version = 5;
		const auto q   = Bytes(quests);
		TEST_ASSERT_EQUALS(q.size(), static_cast<size_t>(28));
		TEST_ASSERT(DecodeOk(q, out));
		TEST_ASSERT_EQUALS(out.flags, quests.flags);
		TEST_ASSERT(out.npc_types.empty() && out.spawn_groups.empty());
	}

	void BytesTest()
	{
		const auto b = Bytes(Sample());
		// little-endian: "HSCI", format 1, flags, version, mask, counts, ids ascending
		TEST_ASSERT_EQUALS(b.substr(0, 4), std::string("HSCI"));
		TEST_ASSERT_EQUALS(static_cast<int>(b[4]), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(b[5]), 0);
		TEST_ASSERT_EQUALS(static_cast<int>(b[6]), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(b[8])), 118);
		const uint64_t mask = Bit(ServerReload::Type::Loot) | Bit(ServerReload::Type::Merchants);
		for (int i = 0; i < 8; ++i) {
			TEST_ASSERT_EQUALS(
				static_cast<unsigned>(static_cast<unsigned char>(b[12 + i])),
				static_cast<unsigned>((mask >> (8 * i)) & 0xff)
			);
		}
		TEST_ASSERT_EQUALS(static_cast<int>(b[20]), 3);
		TEST_ASSERT_EQUALS(static_cast<int>(b[24]), 1);
		// 1001 = 0x03e9, then 2002, 3003, then the spawn group 77
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(b[28])), 0xe9);
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(b[29])), 0x03);
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(b[40])), 77);
	}

	void WrongSizeTest()
	{
		const auto good = Bytes(Sample());
		Invalidate out;
		std::string error;
		TEST_ASSERT(!DecodeOk(good + std::string(1, '\0'), out, &error));
		TEST_ASSERT(error.find("counts say") != std::string::npos);
		TEST_ASSERT(!DecodeOk(good.substr(0, good.size() - 1), out));
		TEST_ASSERT(!DecodeOk(good.substr(0, 27), out, &error));
		TEST_ASSERT(error.find("header") != std::string::npos);
		TEST_ASSERT(!DecodeOk(std::string(), out));
		// a count that says one id more than the packet holds
		auto more = good;
		PutU32(more, 24, 2);
		TEST_ASSERT(!DecodeOk(more, out));
		// a dropped packet leaves nothing behind
		TEST_ASSERT(out.Empty() && out.version == 0);
	}

	void MagicFormatCountTest()
	{
		const auto good = Bytes(Sample());
		Invalidate out;
		std::string error;

		auto magic = good;
		magic[0]   = 'X';
		TEST_ASSERT(!DecodeOk(magic, out, &error));
		TEST_ASSERT(error.find("magic") != std::string::npos);

		auto format = good;
		format[4]   = 2;
		TEST_ASSERT(!DecodeOk(format, out, &error));
		TEST_ASSERT(error.find("format") != std::string::npos);

		// over the id limit, even with the bytes to match
		Invalidate big;
		for (uint32_t i = 0; i <= hs::content::invalidate::kMaxIds; ++i) {
			big.npc_types.insert(i);
		}
		std::string bytes;
		TEST_ASSERT(!hs::content::invalidate::Encode(big, bytes, &error));
		big.npc_types.erase(0);
		TEST_ASSERT(hs::content::invalidate::Encode(big, bytes));
		TEST_ASSERT(DecodeOk(bytes, out));
		TEST_ASSERT_EQUALS(out.npc_types.size(), static_cast<size_t>(hs::content::invalidate::kMaxIds));
		bytes += std::string(4, '\0');
		PutU32(bytes, 20, hs::content::invalidate::kMaxIds + 1);
		TEST_ASSERT(!DecodeOk(bytes, out, &error));
		TEST_ASSERT(error.find("limit") != std::string::npos);
	}

	void MergeTest()
	{
		// two packets as the zone gets them between two ticks: nothing of the first is lost
		auto a = Sample();
		Invalidate b;
		b.flags        = hs::content::invalidate::kFlagResetTimers;
		b.version      = 117; // an older publish's packet arriving late
		b.reload_mask  = Bit(ServerReload::Type::Factions) | Bit(ServerReload::Type::Loot);
		b.npc_types    = {2002, 4004};
		b.spawn_groups = {78, 77};

		std::string bytes_a = Bytes(a), bytes_b = Bytes(b);
		Invalidate pending, in;
		TEST_ASSERT(DecodeOk(bytes_a, in));
		pending.Merge(in);
		TEST_ASSERT(DecodeOk(bytes_b, in));
		pending.Merge(in);

		TEST_ASSERT_EQUALS(pending.version, 118u);
		TEST_ASSERT_EQUALS(
			pending.flags,
			static_cast<uint16_t>(hs::content::invalidate::kFlagQuests | hs::content::invalidate::kFlagResetTimers)
		);
		TEST_ASSERT(
			pending.reload_mask ==
			(Bit(ServerReload::Type::Loot) | Bit(ServerReload::Type::Merchants) | Bit(ServerReload::Type::Factions))
		);
		TEST_ASSERT((pending.npc_types == std::set<uint32_t>{1001, 2002, 3003, 4004}));
		TEST_ASSERT((pending.spawn_groups == std::set<uint32_t>{77, 78}));

		// merging the same packet again changes nothing (a re-sent publish)
		auto again = pending;
		again.Merge(a);
		TEST_ASSERT(again.npc_types == pending.npc_types && again.reload_mask == pending.reload_mask &&
			again.version == pending.version && again.flags == pending.flags);
	}

	void EmptyTest()
	{
		Invalidate in;
		TEST_ASSERT(in.Empty());
		in.version = 9;
		TEST_ASSERT(in.Empty()); // a version alone is no work
		in.spawn_groups.insert(1);
		TEST_ASSERT(!in.Empty());
		Invalidate q;
		q.flags = hs::content::invalidate::kFlagQuests;
		TEST_ASSERT(!q.Empty());
	}

	void ReloadNamesTest()
	{
		using hs::content::invalidate::ReloadTypeByName;
		TEST_ASSERT(ReloadTypeByName("Loot") == std::optional<int>(ServerReload::Type::Loot));
		TEST_ASSERT(ReloadTypeByName("loot") == std::optional<int>(ServerReload::Type::Loot));
		TEST_ASSERT(ReloadTypeByName("NPCSpells") == std::optional<int>(ServerReload::Type::NPCSpells));
		TEST_ASSERT(ReloadTypeByName("NPC Spells") == std::optional<int>(ServerReload::Type::NPCSpells));
		TEST_ASSERT(ReloadTypeByName("npc_spells") == std::optional<int>(ServerReload::Type::NPCSpells));
		TEST_ASSERT(ReloadTypeByName("merchants") == std::optional<int>(ServerReload::Type::Merchants));
		// not content, or carried elsewhere (quests are a flag; base data and zones are the feed's)
		TEST_ASSERT(!ReloadTypeByName("Rules"));
		TEST_ASSERT(!ReloadTypeByName("Opcodes"));
		TEST_ASSERT(!ReloadTypeByName("Quests"));
		TEST_ASSERT(!ReloadTypeByName("WorldRepop"));
		TEST_ASSERT(!ReloadTypeByName("Base Data"));
		TEST_ASSERT(!ReloadTypeByName("ZoneData"));
		TEST_ASSERT(!ReloadTypeByName(""));
		TEST_ASSERT(!ReloadTypeByName("nonsense"));

		TEST_ASSERT(hs::content::invalidate::ReloadAllowed(ServerReload::Type::Tasks));
		TEST_ASSERT(!hs::content::invalidate::ReloadAllowed(ServerReload::Type::Commands));
		TEST_ASSERT(!hs::content::invalidate::ReloadAllowed(0));
		TEST_ASSERT(!hs::content::invalidate::ReloadAllowed(64));
		TEST_ASSERT_EQUALS(
			hs::content::invalidate::ReloadNames(Bit(ServerReload::Type::Merchants) | Bit(ServerReload::Type::Loot)),
			std::string("Loot, Merchants")
		);
		TEST_ASSERT_EQUALS(hs::content::invalidate::ReloadNames(0), std::string("none"));
	}

	void EncodeRefusesTest()
	{
		std::string bytes, error;
		Invalidate  in;
		in.reload_mask = Bit(ServerReload::Type::Rules);
		TEST_ASSERT(!hs::content::invalidate::Encode(in, bytes, &error));
		TEST_ASSERT(error.find("may not") != std::string::npos);
		in.reload_mask = 0;
		in.flags       = 0x80;
		TEST_ASSERT(!hs::content::invalidate::Encode(in, bytes, &error));
	}

	void DecodeDropsUnknownBitsTest()
	{
		// a newer world's bits this build does not know are dropped, the rest kept
		auto bytes = Bytes(Sample());
		bytes[6]   = static_cast<char>(0x81); // quests + an unknown flag
		bytes[12 + ServerReload::Type::Rules / 8] |= static_cast<char>(1 << (ServerReload::Type::Rules % 8));
		bytes[19]  = static_cast<char>(0x80); // bit 63
		Invalidate out;
		TEST_ASSERT(DecodeOk(bytes, out));
		TEST_ASSERT_EQUALS(out.flags, hs::content::invalidate::kFlagQuests);
		TEST_ASSERT(out.reload_mask == (Bit(ServerReload::Type::Loot) | Bit(ServerReload::Type::Merchants)));
	}

	void DescribeTest()
	{
		TEST_ASSERT_EQUALS(
			hs::content::invalidate::Describe(Sample()),
			std::string("version 118, reloads [Loot, Merchants], 3 NPC types, 1 spawn group, quests")
		);
		Invalidate none;
		none.version = 4;
		TEST_ASSERT_EQUALS(hs::content::invalidate::Describe(none), std::string("version 4, nothing to reload"));
	}

	// the four static-data types are one Zone::ReloadStaticData: a merged publish runs it once
	void RunTypesTest()
	{
		using hs::content::invalidate::RunTypes;
		const auto all_static = Bit(ServerReload::Type::Doors) | Bit(ServerReload::Type::Objects) |
			Bit(ServerReload::Type::GroundSpawns) | Bit(ServerReload::Type::StaticZoneData);
		TEST_ASSERT((RunTypes(all_static | Bit(ServerReload::Type::Loot)) ==
			RunTypes(Bit(ServerReload::Type::Loot) | Bit(ServerReload::Type::StaticZoneData))));
		const auto two = RunTypes(Bit(ServerReload::Type::Doors) | Bit(ServerReload::Type::Objects));
		TEST_ASSERT_EQUALS(two.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(two[0], static_cast<int>(ServerReload::Type::StaticZoneData));
		TEST_ASSERT_EQUALS(RunTypes(Bit(ServerReload::Type::Loot)).size(), static_cast<size_t>(1));
		// what is not allowed never runs
		TEST_ASSERT(RunTypes(Bit(ServerReload::Type::Rules)).empty());
		TEST_ASSERT(RunTypes(0).empty());
	}

	// the repop flag travels, merges, and is work on its own
	void RepopFlagTest()
	{
		namespace inv = hs::content::invalidate;
		Invalidate repop;
		repop.version = 5;
		repop.flags   = inv::kFlagRepop;
		TEST_ASSERT(!repop.Empty());
		Invalidate out;
		TEST_ASSERT(DecodeOk(Bytes(repop), out));
		TEST_ASSERT_EQUALS(out.flags, inv::kFlagRepop);
		auto pending = Sample();
		pending.Merge(out);
		TEST_ASSERT_EQUALS(pending.flags, static_cast<uint16_t>(inv::kFlagQuests | inv::kFlagRepop));
		TEST_ASSERT_EQUALS(
			inv::Describe(pending),
			std::string("version 118, reloads [Loot, Merchants], 3 NPC types, 1 spawn group, quests, repop")
		);
	}

	// a re-read spawn group's entries as the boot load reads them: npc_types.spawn_limit for each entry, the content
	// filter applied, no join of spawngroup (the stock by-id load's spawngroup.spawn_limit = '0' cartesian join)
	void SpawnEntriesQueryTest()
	{
		const auto q = hs::content::invalidate::SpawnEntriesQuery(77, " AND (spawnentry.min_expansion <= 9)");
		TEST_ASSERT(q.find("npc_types.spawn_limit AS sl") != std::string::npos);
		TEST_ASSERT(q.find("spawnentry.npcID = npc_types.id") != std::string::npos);
		TEST_ASSERT(q.find("spawnentry.spawngroupID = 77 ") != std::string::npos);
		TEST_ASSERT(q.find("spawnentry.min_expansion <= 9") != std::string::npos);
		for (auto at = q.find("spawngroup"); at != std::string::npos; at = q.find("spawngroup", at + 1)) {
			TEST_ASSERT(q.compare(at, 12, "spawngroupID") == 0); // spawngroup only as spawnentry's column
		}
		TEST_ASSERT(q.find("spawn_limit = '0'") == std::string::npos);
		const auto from = q.find("FROM ");
		TEST_ASSERT(from != std::string::npos && q.compare(from, 29, "FROM spawnentry, npc_types WH") == 0);
	}
};
