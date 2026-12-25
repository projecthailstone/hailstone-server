#pragma once

// The content feed (common/content_feed.h, docs/server/content-feed.md): the row builders, validation, the
// transfer body, the delta rule, and how a request is answered.

#include "common/compression.h"
#include "common/content_apply.h"
#include "common/content_domains.h"
#include "common/content_feed.h"
#include "common/database.h"
#include "common/fellowship_kit_domains.h"
#include "common/hailstone/client_policy_store.h"
#include "common/hailstone/fellowship_kits.h"
#include "common/hailstone_protocol.h"
#include "common/quest_data_domain.h"
#include "common/quest_data_refs.h"
#include "common/quest_data_store.h"
#include "cppunit/cpptest.h"
#include "fmt/format.h"

#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class ContentFeedTest : public Test::Suite {
public:
	ContentFeedTest()
	{
		TEST_ADD(ContentFeedTest::StructTest);
		TEST_ADD(ContentFeedTest::HashTest);
		TEST_ADD(ContentFeedTest::BuilderTest);
		TEST_ADD(ContentFeedTest::SkillCapTest);
		TEST_ADD(ContentFeedTest::ValidateTest);
		TEST_ADD(ContentFeedTest::BodyTest);
		TEST_ADD(ContentFeedTest::PlanTest);
		TEST_ADD(ContentFeedTest::RestoreTest);
		TEST_ADD(ContentFeedTest::AnswerTest);
		TEST_ADD(ContentFeedTest::PieceTest);
		TEST_ADD(ContentFeedTest::KeptTransferTest);
		TEST_ADD(ContentFeedTest::StateChangeTest);
		TEST_ADD(ContentFeedTest::ResendTest);
		TEST_ADD(ContentFeedTest::DeltaBaseTest);
		TEST_ADD(ContentFeedTest::GateTest);
		TEST_ADD(ContentFeedTest::DomainTableTest);
		TEST_ADD(ContentFeedTest::ServerOnlyBodyTest);
		TEST_ADD(ContentFeedTest::ServerOnlyRestoreTest);
		TEST_ADD(ContentFeedTest::ServerDomainTest);
		TEST_ADD(ContentFeedTest::HashedRowTest);
		TEST_ADD(ContentFeedTest::DomainHandlerTest);
		TEST_ADD(ContentFeedTest::DomainHooksTest);
		TEST_ADD(ContentFeedTest::KitDomainsTest);
		TEST_ADD(ContentFeedTest::PolicyServerDomainTest);
		TEST_ADD(ContentFeedTest::QuestDomainTest);
		TEST_ADD(ContentFeedTest::QuestFreshSetTest);
		TEST_ADD(ContentFeedTest::QuestInvalidTest);
		TEST_ADD(ContentFeedTest::QuestBootTest);
		TEST_ADD(ContentFeedTest::QuestDriftTest);
		TEST_ADD(ContentFeedTest::QuestMovedTest);
	}

private:
	using Rows = hs::content::Rows;
	using Row  = hs::content::Row;

	static constexpr uint64 kSet = 0x1122334455667788ull;

	static uint16 U16(const std::string& s, size_t at)
	{
		return static_cast<uint8>(s[at]) | (static_cast<uint8>(s[at + 1]) << 8);
	}
	static uint32 U32(const std::string& s, size_t at) { return U16(s, at) | (static_cast<uint32>(U16(s, at + 2)) << 16); }
	static uint64 U64(const std::string& s, size_t at) { return U32(s, at) | (static_cast<uint64>(U32(s, at + 4)) << 32); }

	// A spells_us.txt line for an id: 237 fields.
	static std::string SpellLine(int id, const std::string& name)
	{
		std::string line = std::to_string(id) + "^" + name;
		for (int i = 2; i < hs::content::kSpellLineFields; ++i) {
			line += "^0";
		}
		return line;
	}

	static Rows Source()
	{
		Rows rows;
		rows.push_back(hs::content::StringRow(6, 40, "Burns the target."));
		rows.push_back(hs::content::SpellRow(40, SpellLine(40, "Burn")));
		rows.push_back(hs::content::SpellRow(41, SpellLine(41, "Chill")));
		rows.push_back(hs::content::BaseDataRow(1, 1, "1^1^25^0^15^2^5^0.083^0^0.075"));
		rows.push_back(hs::content::ZoneRow(2, "qeynos2", "North Qeynos", 0));
		return rows;
	}

	// One decoded record of a transfer body.
	struct Record {
		uint8       domain = 0;
		uint8       op     = 0;
		std::string key;
		std::string payload;
	};
	struct Body {
		bool                ok   = false;
		uint64              set  = 0;
		uint32              from = 0;
		uint32              to   = 0;
		std::vector<Record> records;
	};
	static Body Decode(const std::string& body)
	{
		Body out;
		if (body.size() < sizeof(HailstoneContentBodyHeader) || U32(body, 0) != HAILSTONE_CONTENT_BODY_MAGIC ||
			U16(body, 4) != HAILSTONE_CONTENT_FORMAT) {
			return out;
		}
		out.set            = U64(body, 8);
		out.from           = U32(body, 16);
		out.to             = U32(body, 20);
		const uint32 count = U32(body, 24);
		size_t       at    = 28;
		for (uint32 i = 0; i < count; ++i) {
			if (at + 4 > body.size()) {
				return out;
			}
			Record r;
			r.domain             = static_cast<uint8>(body[at]);
			r.op                 = static_cast<uint8>(body[at + 1]);
			const size_t key_len = U16(body, at + 2);
			at += 4;
			if (at + key_len + 4 > body.size()) {
				return out;
			}
			r.key = body.substr(at, key_len);
			at += key_len;
			const size_t len = U32(body, at);
			at += 4;
			if (at + len > body.size()) {
				return out;
			}
			r.payload = body.substr(at, len);
			at += len;
			out.records.push_back(std::move(r));
		}
		out.ok = at == body.size();
		return out;
	}

	static hs::content::State Applied(const Rows& source, const hs::content::State& journal = {})
	{
		hs::content::State   next;
		hs::content::Changes changes;
		std::string          error;
		hs::content::Plan(journal, source, kSet, next, changes, error);
		return next;
	}

	static std::string Request(uint64 have_set, uint32 have, uint32 want, uint32 first, uint32 count)
	{
		HailstoneContentRequest r{};
		r.magic        = HAILSTONE_CONTENT_REQUEST_MAGIC;
		r.format       = HAILSTONE_CONTENT_FORMAT;
		r.have_set     = have_set;
		r.have_version = have;
		r.want_version = want;
		r.first_piece  = first;
		r.piece_count  = count;
		return std::string(reinterpret_cast<const char*>(&r), sizeof(r));
	}

	static uint16 Kind(const std::string& packet) { return U16(packet, 6); }

	// Joins the pieces of an answer and inflates them.
	static std::string Inflate(const std::vector<std::string>& packets)
	{
		std::string data;
		for (const auto& p : packets) {
			data.append(p, sizeof(HailstoneContentHeader), std::string::npos);
		}
		if (packets.empty()) {
			return {};
		}
		std::string body(U32(packets[0], 36), '\0');
		const auto  n = EQ::InflateData(data.data(), static_cast<uint32>(data.size()), body.data(), static_cast<uint32>(body.size()));
		body.resize(n);
		return body;
	}

	void StructTest()
	{
		TEST_ASSERT_EQUALS(sizeof(HailstoneServerHello), static_cast<size_t>(28));
		TEST_ASSERT_EQUALS(offsetof(HailstoneServerHello, content_version), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(offsetof(HailstoneServerHello, content_set_id), static_cast<size_t>(20));
		TEST_ASSERT_EQUALS(sizeof(HailstoneContentRequest), static_cast<size_t>(36));
		TEST_ASSERT_EQUALS(offsetof(HailstoneContentRequest, have_set), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneContentRequest, piece_count), static_cast<size_t>(28));
		TEST_ASSERT_EQUALS(sizeof(HailstoneContentHeader), static_cast<size_t>(40));
		TEST_ASSERT_EQUALS(offsetof(HailstoneContentHeader, raw_size), static_cast<size_t>(36));
		TEST_ASSERT_EQUALS(sizeof(HailstoneContentBodyHeader), static_cast<size_t>(28));
		TEST_ASSERT_EQUALS(HAILSTONE_CAP_CONTENT_FEED, static_cast<uint32>(1));
		// the magics spell HSCQ, HSCF and HSCB on the wire
		TEST_ASSERT(memcmp(&HAILSTONE_CONTENT_REQUEST_MAGIC, "HSCQ", 4) == 0);
		TEST_ASSERT(memcmp(&HAILSTONE_CONTENT_MAGIC, "HSCF", 4) == 0);
		TEST_ASSERT(memcmp(&HAILSTONE_CONTENT_BODY_MAGIC, "HSCB", 4) == 0);
	}

	void HashTest()
	{
		// 64-bit FNV-1a
		TEST_ASSERT_EQUALS(hs::content::Hash(""), 0xcbf29ce484222325ull);
		TEST_ASSERT_EQUALS(hs::content::Hash("a"), 0xaf63dc4c8601ec8cull);
		TEST_ASSERT_EQUALS(hs::content::Hash("foobar"), 0x85944171f73967e8ull);
	}

	void BuilderTest()
	{
		auto s = hs::content::StringRow(6, 40, "Burns the target.");
		TEST_ASSERT_EQUALS(static_cast<int>(s.domain), 1);
		TEST_ASSERT_EQUALS(s.key, std::string("6:40"));
		TEST_ASSERT_EQUALS(s.payload, std::string("Burns the target."));

		auto sp = hs::content::SpellRow(40, "40^Burn");
		TEST_ASSERT_EQUALS(static_cast<int>(sp.domain), 2);
		TEST_ASSERT_EQUALS(sp.key, std::string("40"));
		TEST_ASSERT_EQUALS(sp.payload, std::string("40^Burn"));

		auto b = hs::content::BaseDataRow(1, 16, "1^16^25^0^15^2^5^0.083^0^0.075");
		TEST_ASSERT_EQUALS(static_cast<int>(b.domain), 3);
		TEST_ASSERT_EQUALS(b.key, std::string("1:16"));

		auto z = hs::content::ZoneRow(2, "qeynos2", "North Qeynos", 0);
		TEST_ASSERT_EQUALS(static_cast<int>(z.domain), 5);
		TEST_ASSERT_EQUALS(z.key, std::string("2"));
		TEST_ASSERT_EQUALS(z.payload, std::string("qeynos2^North Qeynos^0"));

		// a NULL column is an empty field, where CONCAT_WS would drop it and shift the rest
		TEST_ASSERT_EQUALS(hs::content::FileLine({"3", "Summon Corpse", nullptr, "", "10000"}), std::string("3^Summon Corpse^^^10000"));
		TEST_ASSERT_EQUALS(hs::content::FileLine({nullptr}), std::string());
	}

	void SkillCapTest()
	{
		Rows        rows;
		std::string error;
		// two keys, out of order, a gap at level 2 and a level past the client's table
		TEST_ASSERT(hs::content::SkillCapRows({{2, 5, 1, 10}, {1, 0, 3, 20}, {1, 0, 1, 5}, {1, 0, 105, 400}}, rows, error));
		TEST_ASSERT_EQUALS(rows.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(static_cast<int>(rows[0].domain), 4);
		TEST_ASSERT_EQUALS(rows[0].key, std::string("1:0"));
		TEST_ASSERT_EQUALS(rows[0].payload.size(), static_cast<size_t>(2 + 2 * 4));
		TEST_ASSERT_EQUALS(U16(rows[0].payload, 0), static_cast<uint16>(4)); // levels 0 to 3
		TEST_ASSERT_EQUALS(U16(rows[0].payload, 2), static_cast<uint16>(0));
		TEST_ASSERT_EQUALS(U16(rows[0].payload, 4), static_cast<uint16>(5));
		TEST_ASSERT_EQUALS(U16(rows[0].payload, 6), static_cast<uint16>(0));
		TEST_ASSERT_EQUALS(U16(rows[0].payload, 8), static_cast<uint16>(20));
		TEST_ASSERT_EQUALS(rows[1].key, std::string("2:5"));
		TEST_ASSERT_EQUALS(U16(rows[1].payload, 0), static_cast<uint16>(2));
		TEST_ASSERT(hs::content::Validate(rows, error));

		// level 100 is the last one kept
		rows.clear();
		TEST_ASSERT(hs::content::SkillCapRows({{1, 0, 100, 300}, {1, 0, 101, 305}}, rows, error));
		TEST_ASSERT_EQUALS(U16(rows[0].payload, 0), static_cast<uint16>(101));
		TEST_ASSERT_EQUALS(U16(rows[0].payload, 2 + 2 * 100), static_cast<uint16>(300));
		// a key with nothing the client keeps is no row
		rows.clear();
		TEST_ASSERT(hs::content::SkillCapRows({{1, 0, 105, 300}}, rows, error));
		TEST_ASSERT(rows.empty());

		TEST_ASSERT(!hs::content::SkillCapRows({{1, 0, -1, 300}}, rows, error));
		TEST_ASSERT(!hs::content::SkillCapRows({{1, 0, 1, 70000}}, rows, error));
		TEST_ASSERT(!hs::content::SkillCapRows({{1, 0, 1, -1}}, rows, error));
		TEST_ASSERT(!hs::content::SkillCapRows({{-1, 0, 1, 1}}, rows, error));
		TEST_ASSERT(!hs::content::SkillCapRows({{1, 0, 1, 0}, {1, 0, 1, 5}}, rows, error));
	}

	void ValidateTest()
	{
		std::string error;
		TEST_ASSERT(hs::content::Validate(Source(), error));

		const auto bad = [](const Row& row) {
			std::string why;
			return !hs::content::Validate(row, why) && !why.empty();
		};

		// spells: the id's range, the field count, a line end, the id field
		TEST_ASSERT(bad(hs::content::SpellRow(0, SpellLine(0, "x"))));
		TEST_ASSERT(bad(hs::content::SpellRow(45001, SpellLine(45001, "x"))));
		TEST_ASSERT(!bad(hs::content::SpellRow(45000, SpellLine(45000, "x"))));
		TEST_ASSERT(bad(hs::content::SpellRow(40, SpellLine(40, "x") + "^0")));
		TEST_ASSERT(bad(hs::content::SpellRow(40, SpellLine(40, "a^b"))));
		TEST_ASSERT(bad(hs::content::SpellRow(40, SpellLine(40, "a\nb"))));
		TEST_ASSERT(bad(hs::content::SpellRow(40, SpellLine(41, "x"))));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_SPELLS, "4x", SpellLine(4, "x")}));

		// base data: level 1 to 100, class 1 to 16, ten fields
		TEST_ASSERT(!bad(hs::content::BaseDataRow(100, 16, "100^16^1^1^1^1^1^1^1^1")));
		TEST_ASSERT(bad(hs::content::BaseDataRow(0, 1, "0^1^1^1^1^1^1^1^1^1")));
		TEST_ASSERT(bad(hs::content::BaseDataRow(101, 1, "101^1^1^1^1^1^1^1^1^1")));
		TEST_ASSERT(bad(hs::content::BaseDataRow(1, 17, "1^17^1^1^1^1^1^1^1^1")));
		TEST_ASSERT(bad(hs::content::BaseDataRow(1, 1, "1^1^1^1^1^1^1^1^1")));
		TEST_ASSERT(bad(hs::content::BaseDataRow(1, 1, "1^2^1^1^1^1^1^1^1^1")));

		// skill caps: class 1 to 16, a skill the client knows, a count that fits the payload
		const std::string one("\x01\x00\x05\x00", 4);
		TEST_ASSERT(!bad({HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS, "16:77", one}));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS, "0:1", one}));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS, "17:1", one}));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS, "1:78", one}));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS, "1:1", std::string("\x02\x00\x05\x00", 4)}));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS, "1:1", std::string("\x00\x00", 2)}));
		std::string many;
		many.push_back(102);
		many.push_back(0);
		many.append(2 * 102, '\0');
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS, "1:1", many}));

		// zones: a short name, no '^' or line end in a name
		TEST_ASSERT(bad(hs::content::ZoneRow(2, "", "North Qeynos", 0)));
		TEST_ASSERT(bad(hs::content::ZoneRow(2, "qeynos2", "North^Qeynos", 0)));
		TEST_ASSERT(bad(hs::content::ZoneRow(2, "qeynos2", "North\nQeynos", 0)));
		TEST_ASSERT(bad(hs::content::ZoneRow(0, "qeynos2", "North Qeynos", 0)));

		// strings: any text, up to the payload limit
		TEST_ASSERT(!bad(hs::content::StringRow(6, 40, "a^b\nc")));
		TEST_ASSERT(!bad(hs::content::StringRow(6, 40, std::string(60000, 'x'))));
		TEST_ASSERT(bad(hs::content::StringRow(6, 40, std::string(60001, 'x'))));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_STRINGS, "6", "x"}));

		// an unknown domain, an empty key, the same row twice
		TEST_ASSERT(bad({9, "1", "x"}));
		TEST_ASSERT(bad({HAILSTONE_CONTENT_DOMAIN_STRINGS, "", "x"}));
		auto twice = Source();
		twice.push_back(hs::content::StringRow(6, 40, "again"));
		TEST_ASSERT(!hs::content::Validate(twice, error));
	}

	void BodyTest()
	{
		const auto state = Applied(Source());
		const auto body  = hs::content::BuildBody(state, 0);

		// the fixed head, byte for byte
		TEST_ASSERT_EQUALS(body.substr(0, 4), std::string("HSCB"));
		TEST_ASSERT_EQUALS(U16(body, 4), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(U16(body, 6), static_cast<uint16>(0));
		TEST_ASSERT_EQUALS(U64(body, 8), kSet);
		TEST_ASSERT_EQUALS(U32(body, 16), static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(U32(body, 20), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(U32(body, 24), static_cast<uint32>(5));
		// the first record: domain 1, upsert, key "6:40", the text
		TEST_ASSERT_EQUALS(static_cast<int>(body[28]), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(body[29]), 1);
		TEST_ASSERT_EQUALS(U16(body, 30), static_cast<uint16>(4));
		TEST_ASSERT_EQUALS(body.substr(32, 4), std::string("6:40"));
		TEST_ASSERT_EQUALS(U32(body, 36), static_cast<uint32>(17));
		TEST_ASSERT_EQUALS(body.substr(40, 17), std::string("Burns the target."));

		const auto d = Decode(body);
		TEST_ASSERT(d.ok);
		TEST_ASSERT_EQUALS(d.records.size(), static_cast<size_t>(5));
		for (size_t i = 1; i < d.records.size(); ++i) {
			TEST_ASSERT(d.records[i - 1].domain <= d.records[i].domain); // sorted by domain
		}
		TEST_ASSERT_EQUALS(d.records[1].key, std::string("40"));
		TEST_ASSERT_EQUALS(d.records[1].payload, SpellLine(40, "Burn"));
		TEST_ASSERT_EQUALS(d.records[4].payload, std::string("qeynos2^North Qeynos^0"));
	}

	void PlanTest()
	{
		hs::content::State   v1;
		hs::content::Changes changes;
		std::string          error;

		// the first apply: a new set at version 1, every row at 1
		TEST_ASSERT(hs::content::Plan({}, Source(), kSet, v1, changes, error));
		TEST_ASSERT_EQUALS(v1.set_id, kSet);
		TEST_ASSERT_EQUALS(v1.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(v1.rows.size(), static_cast<size_t>(5));
		TEST_ASSERT_EQUALS(changes.added, static_cast<size_t>(5));
		TEST_ASSERT(changes.fresh);
		for (const auto& [key, row] : v1.rows) {
			TEST_ASSERT_EQUALS(row.version, static_cast<uint32>(1));
			TEST_ASSERT_EQUALS(row.hash, hs::content::Hash(row.payload));
		}

		// nothing edited: nothing moves, and the set id is kept
		hs::content::State same;
		TEST_ASSERT(hs::content::Plan(v1, Source(), 99, same, changes, error));
		TEST_ASSERT_EQUALS(same.set_id, kSet);
		TEST_ASSERT_EQUALS(same.version, static_cast<uint32>(1));
		TEST_ASSERT(changes.keys.empty());
		TEST_ASSERT_EQUALS(changes.domains, static_cast<uint32>(0));
		TEST_ASSERT(!changes.fresh);

		// one spell edited, one deleted, one string added
		auto edited       = Source();
		edited[1].payload = SpellLine(40, "Scorch");
		edited.erase(edited.begin() + 2);
		edited.push_back(hs::content::StringRow(6, 41, "Chills the target."));
		hs::content::State v2;
		TEST_ASSERT(hs::content::Plan(v1, edited, 99, v2, changes, error));
		TEST_ASSERT_EQUALS(v2.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(changes.added, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(changes.changed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(changes.removed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(changes.keys.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(
			changes.domains,
			hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_STRINGS) | hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_SPELLS)
		);
		const auto ids = changes.SpellIds();
		TEST_ASSERT_EQUALS(ids.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(v2.rows.at({2, "40"}).version, static_cast<uint32>(2));
		TEST_ASSERT(v2.rows.at({2, "41"}).deleted);
		TEST_ASSERT_EQUALS(v2.rows.at({2, "41"}).version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(v2.rows.at({1, "6:41"}).version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(v2.rows.at({1, "6:40"}).version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(v2.rows.at({5, "2"}).version, static_cast<uint32>(1));

		// the delta from 1: the rows with a version above 1, the tombstone as a delete
		const auto delta = Decode(hs::content::BuildBody(v2, 1));
		TEST_ASSERT(delta.ok);
		TEST_ASSERT_EQUALS(delta.from, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(delta.to, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(delta.records.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(delta.records[0].key, std::string("6:41"));
		TEST_ASSERT_EQUALS(static_cast<int>(delta.records[0].op), 1);
		TEST_ASSERT_EQUALS(delta.records[1].key, std::string("40"));
		TEST_ASSERT_EQUALS(delta.records[1].payload, SpellLine(40, "Scorch"));
		TEST_ASSERT_EQUALS(delta.records[2].key, std::string("41"));
		TEST_ASSERT_EQUALS(static_cast<int>(delta.records[2].op), 2);
		TEST_ASSERT(delta.records[2].payload.empty());
		// from the current version there is nothing; a full body has no tombstones
		TEST_ASSERT(Decode(hs::content::BuildBody(v2, 2)).records.empty());
		const auto full = Decode(hs::content::BuildBody(v2, 0));
		TEST_ASSERT_EQUALS(full.records.size(), static_cast<size_t>(5));
		for (const auto& r : full.records) {
			TEST_ASSERT_EQUALS(static_cast<int>(r.op), 1);
		}

		// idempotence: the same source again changes nothing, and a tombstone stays where it was
		hs::content::State again;
		TEST_ASSERT(hs::content::Plan(v2, edited, 99, again, changes, error));
		TEST_ASSERT_EQUALS(again.version, static_cast<uint32>(2));
		TEST_ASSERT(changes.keys.empty());
		TEST_ASSERT(again.rows.at({2, "41"}).deleted);
		TEST_ASSERT_EQUALS(again.rows.at({2, "41"}).version, static_cast<uint32>(2));

		// a deleted row that comes back is new at the next version
		hs::content::State v3;
		TEST_ASSERT(hs::content::Plan(v2, Source(), 99, v3, changes, error));
		TEST_ASSERT_EQUALS(v3.version, static_cast<uint32>(3));
		TEST_ASSERT(!v3.rows.at({2, "41"}).deleted);
		TEST_ASSERT_EQUALS(v3.rows.at({2, "41"}).version, static_cast<uint32>(3));
		TEST_ASSERT(v3.rows.at({1, "6:41"}).deleted);
		// a delta spans versions: from 1 to 3 carries what 2 and 3 changed
		TEST_ASSERT_EQUALS(Decode(hs::content::BuildBody(v3, 1)).records.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(Decode(hs::content::BuildBody(v3, 2)).records.size(), static_cast<size_t>(3));

		// a source that fails validation applies nothing
		auto broken = Source();
		broken.push_back(hs::content::SpellRow(50000, SpellLine(50000, "x")));
		hs::content::State untouched = v1;
		changes                      = {};
		TEST_ASSERT(!hs::content::Plan(v1, broken, 99, untouched, changes, error));
		TEST_ASSERT(!error.empty());
		TEST_ASSERT_EQUALS(untouched.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(untouched.rows.size(), static_cast<size_t>(5));
		TEST_ASSERT(changes.keys.empty());
	}

	void RestoreTest()
	{
		const auto v1 = Applied(Source());
		auto       v2_source = Source();
		v2_source.erase(v2_source.begin() + 2);
		auto v2 = Applied(v2_source, v1);
		// what the journal table gives back: no payloads
		for (auto& [key, row] : v2.rows) {
			row.payload.clear();
		}

		// the source was edited since (spell 40) and no longer validates (a new spell beyond the client's limit)
		auto now       = v2_source;
		now[1].payload = SpellLine(40, "Scorch");
		now.push_back(hs::content::SpellRow(50000, SpellLine(50000, "x")));

		const auto served = hs::content::Restore(v2, now);
		TEST_ASSERT_EQUALS(served.set_id, kSet);
		TEST_ASSERT_EQUALS(served.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(served.rows.count({2, "40"}), static_cast<size_t>(0));    // edited: not served
		TEST_ASSERT_EQUALS(served.rows.count({2, "50000"}), static_cast<size_t>(0)); // never applied
		TEST_ASSERT(served.rows.at({2, "41"}).deleted);
		TEST_ASSERT_EQUALS(served.rows.at({1, "6:40"}).payload, std::string("Burns the target."));
		TEST_ASSERT_EQUALS(served.rows.at({1, "6:40"}).version, static_cast<uint32>(1));
	}

	void AnswerTest()
	{
		hs::content::Feed feed;
		// off: no answer
		TEST_ASSERT(feed.Answer(Request(0, 0, 0, 0, 16)).empty());
		TEST_ASSERT(!feed.Active());

		const auto v1 = Applied(Source());
		feed.SetState(v1);
		TEST_ASSERT(feed.Active());

		// a notice: 40 bytes, kind 2, the set and the version
		const auto notice = feed.Notice();
		TEST_ASSERT_EQUALS(notice.size(), static_cast<size_t>(40));
		TEST_ASSERT_EQUALS(notice.substr(0, 4), std::string("HSCF"));
		TEST_ASSERT_EQUALS(U16(notice, 4), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(Kind(notice), static_cast<uint16>(2));
		TEST_ASSERT_EQUALS(U64(notice, 8), kSet);
		TEST_ASSERT_EQUALS(U32(notice, 20), static_cast<uint32>(1));

		// malformed: a wrong size, magic or format, no pieces asked for
		TEST_ASSERT(feed.Answer("short").empty());
		auto wrong = Request(0, 0, 0, 0, 16);
		wrong[0]   = 'X';
		TEST_ASSERT(feed.Answer(wrong).empty());
		wrong    = Request(0, 0, 0, 0, 16);
		wrong[4] = 2;
		TEST_ASSERT(feed.Answer(wrong).empty());
		TEST_ASSERT(feed.Answer(Request(0, 0, 0, 0, 0)).empty());

		// a client with nothing gets the full transfer, whatever set it names
		auto full = feed.Answer(Request(0, 0, 0, 0, 16));
		TEST_ASSERT_EQUALS(full.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Kind(full[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(U64(full[0], 8), kSet);
		TEST_ASSERT_EQUALS(U32(full[0], 16), static_cast<uint32>(0)); // from
		TEST_ASSERT_EQUALS(U32(full[0], 20), static_cast<uint32>(1)); // to
		TEST_ASSERT_EQUALS(U32(full[0], 24), static_cast<uint32>(0)); // piece
		TEST_ASSERT_EQUALS(U32(full[0], 28), static_cast<uint32>(1)); // pieces
		TEST_ASSERT_EQUALS(U32(full[0], 32), static_cast<uint32>(full[0].size() - 40));
		const auto body = Inflate(full);
		TEST_ASSERT_EQUALS(body.size(), static_cast<size_t>(U32(full[0], 36)));
		TEST_ASSERT_EQUALS(body, hs::content::BuildBody(v1, 0));
		TEST_ASSERT_EQUALS(Kind(feed.Answer(Request(77, 0, 0, 0, 16))[0]), static_cast<uint16>(1));

		// current
		auto current = feed.Answer(Request(kSet, 1, 0, 0, 16));
		TEST_ASSERT_EQUALS(current.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(current[0].size(), static_cast<size_t>(40));
		TEST_ASSERT_EQUALS(Kind(current[0]), static_cast<uint16>(4));
		TEST_ASSERT_EQUALS(U32(current[0], 20), static_cast<uint32>(1));

		// another set's version: restart
		auto restart = feed.Answer(Request(77, 1, 0, 0, 16));
		TEST_ASSERT_EQUALS(restart.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Kind(restart[0]), static_cast<uint16>(3));
		TEST_ASSERT_EQUALS(U64(restart[0], 8), kSet);
		TEST_ASSERT_EQUALS(U32(restart[0], 20), static_cast<uint32>(1));
		// a piece past the end, a version the server has not reached
		TEST_ASSERT_EQUALS(Kind(feed.Answer(Request(0, 0, 1, 1, 16))[0]), static_cast<uint16>(3));
		TEST_ASSERT_EQUALS(Kind(feed.Answer(Request(0, 0, 5, 0, 16))[0]), static_cast<uint16>(3));

		// the version moves: a delta for a client at 1, the full transfer for a client ahead of the server
		auto edited       = Source();
		edited[1].payload = SpellLine(40, "Scorch");
		const auto v2     = Applied(edited, v1);
		feed.SetState(v2);
		auto delta = feed.Answer(Request(kSet, 1, 0, 0, 16));
		TEST_ASSERT_EQUALS(Kind(delta[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(U32(delta[0], 16), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(U32(delta[0], 20), static_cast<uint32>(2));
		const auto d = Decode(Inflate(delta));
		TEST_ASSERT(d.ok);
		TEST_ASSERT_EQUALS(d.records.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(d.records[0].payload, SpellLine(40, "Scorch"));
		auto ahead = feed.Answer(Request(kSet, 9, 0, 0, 16));
		TEST_ASSERT_EQUALS(Kind(ahead[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(U32(ahead[0], 16), static_cast<uint32>(0));

		// a transfer under way when the version moved: the full one to 1 is still kept, so it is still served
		auto old = feed.Answer(Request(0, 0, 1, 0, 16));
		TEST_ASSERT_EQUALS(Kind(old[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(U32(old[0], 20), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(Inflate(old), hs::content::BuildBody(v1, 0));
		// one that was never built is gone
		hs::content::Feed fresh;
		fresh.SetState(v2);
		TEST_ASSERT_EQUALS(Kind(fresh.Answer(Request(0, 0, 1, 0, 16))[0]), static_cast<uint16>(3));
		// the client already holds the transfer's target
		TEST_ASSERT_EQUALS(Kind(feed.Answer(Request(kSet, 2, 2, 0, 16))[0]), static_cast<uint16>(4));
	}

	void PieceTest()
	{
		// rows that do not compress, so the transfer spans several pieces
		Rows   source;
		uint32 seed = 12345;
		for (int i = 0; i < 4; ++i) {
			std::string text(50000, '\0');
			for (auto& c : text) {
				seed = seed * 1664525u + 1013904223u;
				c    = static_cast<char>(seed >> 24);
			}
			source.push_back(hs::content::StringRow(6, i + 1, text));
		}
		std::string error;
		TEST_ASSERT(hs::content::Validate(source, error));

		hs::content::Feed feed;
		feed.SetState(Applied(source));
		const auto t = feed.GetTransfer(0, 1);
		TEST_ASSERT(t != nullptr);
		const uint32 total  = static_cast<uint32>(t->data.size());
		const uint32 pieces = (total + 32767) / 32768;
		TEST_ASSERT(pieces >= 6);
		TEST_ASSERT_EQUALS(t->Pieces(), pieces);

		// the first request: two pieces
		auto first = feed.Answer(Request(0, 0, 0, 0, 2));
		TEST_ASSERT_EQUALS(first.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(first[0].size(), static_cast<size_t>(40 + 32768));
		TEST_ASSERT_EQUALS(U32(first[1], 24), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(U32(first[1], 28), pieces);
		TEST_ASSERT_EQUALS(U32(first[1], 32), total);
		TEST_ASSERT_EQUALS(U32(first[1], 36), t->raw_size);

		// the rest by want_version; a count past the end stops at the last piece, which is short
		auto rest = feed.Answer(Request(0, 0, 1, 2, 16));
		TEST_ASSERT_EQUALS(rest.size(), static_cast<size_t>(pieces - 2));
		TEST_ASSERT_EQUALS(U32(rest.back(), 24), pieces - 1);
		TEST_ASSERT_EQUALS(rest.back().size(), static_cast<size_t>(40 + total - (pieces - 1) * 32768));

		first.insert(first.end(), rest.begin(), rest.end());
		TEST_ASSERT_EQUALS(Inflate(first), hs::content::BuildBody(feed.GetState(), 0));

		// more than 16 pieces asked for: 16 are sent
		Rows big = source;
		for (int i = 4; i < 12; ++i) {
			std::string text(50000, '\0');
			for (auto& c : text) {
				seed = seed * 1664525u + 1013904223u;
				c    = static_cast<char>(seed >> 24);
			}
			big.push_back(hs::content::StringRow(6, i + 1, text));
		}
		hs::content::Feed large;
		large.SetState(Applied(big));
		TEST_ASSERT(large.GetTransfer(0, 1)->Pieces() > 16);
		TEST_ASSERT_EQUALS(large.Answer(Request(0, 0, 0, 0, 500)).size(), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(large.Answer(Request(0, 0, 0, 17, 1)).size(), static_cast<size_t>(1));
	}

	void KeptTransferTest()
	{
		hs::content::Feed feed;
		auto              source = Source();
		auto              state  = Applied(source);
		feed.SetState(state);
		feed.GetTransfer(0, 1);

		// each version leaves its transfers behind; only the last few are kept, and the current full one always
		for (int v = 2; v <= 14; ++v) {
			source[0].payload = "text " + std::to_string(v);
			state             = Applied(source, state);
			feed.SetState(state);
			TEST_ASSERT(feed.GetTransfer(0, v) != nullptr);
			TEST_ASSERT(feed.GetTransfer(v - 1, v) != nullptr);
		}
		TEST_ASSERT_EQUALS(feed.KeptTransfers(), hs::content::kKeptDeltas + 1);
		TEST_ASSERT(feed.GetTransfer(0, 14) != nullptr);
		TEST_ASSERT(feed.GetTransfer(13, 14) != nullptr);
		TEST_ASSERT(feed.GetTransfer(0, 2) == nullptr);
		TEST_ASSERT(feed.GetTransfer(0, 15) == nullptr);
	}

	// A kept transfer must not outlive the state it was cut from when another state takes its versions.
	void StateChangeTest()
	{
		constexpr uint64 other_set = 0x99aabbccddeeff00ull;

		// a new set at a version the old set also had
		hs::content::Feed feed;
		feed.SetState(Applied(Source()));
		TEST_ASSERT_EQUALS(Decode(Inflate(feed.Answer(Request(0, 0, 0, 0, 16)))).set, kSet);

		auto other_source       = Source();
		other_source[0].payload = "Another set's text.";
		hs::content::State   other;
		hs::content::Changes changes;
		std::string          error;
		TEST_ASSERT(hs::content::Plan({}, other_source, other_set, other, changes, error));
		TEST_ASSERT_EQUALS(other.version, static_cast<uint32>(1));
		feed.SetState(other);
		TEST_ASSERT_EQUALS(feed.KeptTransfers(), static_cast<size_t>(0));

		const auto packets = feed.Answer(Request(0, 0, 0, 0, 16));
		TEST_ASSERT_EQUALS(U64(packets[0], 8), other_set);
		const auto body = Decode(Inflate(packets));
		TEST_ASSERT(body.ok);
		TEST_ASSERT_EQUALS(body.set, other_set);
		TEST_ASSERT_EQUALS(body.records[0].payload, std::string("Another set's text."));

		// a Restore() state completed by an apply that leaves the version where it was
		const auto v1  = Applied(Source());
		auto       now = Source();
		now[1].payload = SpellLine(40, "Scorch");
		hs::content::Feed partial;
		partial.SetState(hs::content::Restore(v1, now));
		TEST_ASSERT_EQUALS(Decode(Inflate(partial.Answer(Request(0, 0, 0, 0, 16)))).records.size(), static_cast<size_t>(4));
		partial.SetState(v1);
		TEST_ASSERT_EQUALS(Decode(Inflate(partial.Answer(Request(0, 0, 0, 0, 16)))).records.size(), static_cast<size_t>(5));

		// the version going up within the set keeps them: a client may be half way through one
		feed.SetState(Applied(Source()));
		feed.GetTransfer(0, 1);
		auto v2_source       = Source();
		v2_source[0].payload = "Scorches the target.";
		feed.SetState(Applied(v2_source, feed.GetState()));
		TEST_ASSERT(feed.FindTransfer(0, 1) != nullptr);
	}

	// A row left out of a served state is marked in the journal and gets a new version at the next apply, even when
	// it is back at the content the journal knows.
	void ResendTest()
	{
		const auto v1  = Applied(Source());
		auto       now = Source();
		now[1].payload = SpellLine(40, "Scorch");
		now.erase(now.begin() + 2); // spell 41 is gone from the source

		std::vector<hs::content::RowKey> withheld;
		const auto                       served = hs::content::Restore(v1, now, &withheld);
		TEST_ASSERT_EQUALS(served.rows.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(withheld.size(), static_cast<size_t>(2));
		TEST_ASSERT(withheld[0] == hs::content::RowKey(2, "40"));
		TEST_ASSERT(withheld[1] == hs::content::RowKey(2, "41"));

		// what the journal holds after the marks
		auto journal = v1;
		for (const auto& key : withheld) {
			journal.rows.at(key).resend = true;
		}

		// a marked row is left out again, whatever it holds now
		withheld.clear();
		TEST_ASSERT_EQUALS(hs::content::Restore(journal, Source(), &withheld).rows.count({2, "40"}), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(withheld.size(), static_cast<size_t>(2));

		// the edit is taken back: the hashes are the journal's again, and the rows still go out
		hs::content::State   next;
		hs::content::Changes changes;
		std::string          error;
		TEST_ASSERT(hs::content::Plan(journal, Source(), 99, next, changes, error));
		TEST_ASSERT_EQUALS(next.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(changes.keys.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(changes.changed, static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(next.rows.at({2, "40"}).version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(next.rows.at({2, "41"}).version, static_cast<uint32>(2));
		TEST_ASSERT(!next.rows.at({2, "40"}).resend);
		TEST_ASSERT_EQUALS(next.rows.at({1, "6:40"}).version, static_cast<uint32>(1));

		// a client that synced from the served state at version 1 gets them
		hs::content::Feed feed;
		feed.SetState(next);
		const auto body = Decode(Inflate(feed.Answer(Request(kSet, 1, 0, 0, 16))));
		TEST_ASSERT(body.ok);
		TEST_ASSERT_EQUALS(body.records.size(), static_cast<size_t>(2));

		// once applied, nothing is marked: the next apply changes nothing
		TEST_ASSERT(hs::content::Plan(next, Source(), 99, next, changes, error));
		TEST_ASSERT_EQUALS(next.version, static_cast<uint32>(2));
		TEST_ASSERT(changes.keys.empty());
	}

	// Clients at versions between which no kept row changed share one delta, and delta builds are metered.
	void DeltaBaseTest()
	{
		hs::content::Feed feed;
		auto              source = Source();
		auto              state  = Applied(source);
		// the same row changes at every version: the rows end at versions 1 and 40
		for (int v = 2; v <= 40; ++v) {
			source[0].payload = "text " + std::to_string(v);
			state             = Applied(source, state);
		}
		feed.SetState(state);
		TEST_ASSERT_EQUALS(feed.DeltaBase(0), static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(feed.DeltaBase(1), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(feed.DeltaBase(39), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(feed.DeltaBase(40), static_cast<uint32>(40));

		for (uint32 have = 1; have < 40; ++have) {
			const auto packets = feed.Answer(Request(kSet, have, 0, 0, 16));
			TEST_ASSERT_EQUALS(Kind(packets[0]), static_cast<uint16>(1));
			TEST_ASSERT_EQUALS(U32(packets[0], 16), static_cast<uint32>(1));
			const auto body = Decode(Inflate(packets));
			TEST_ASSERT(body.ok);
			TEST_ASSERT_EQUALS(body.from, static_cast<uint32>(1));
			TEST_ASSERT_EQUALS(body.records.size(), static_cast<size_t>(1));
		}
		TEST_ASSERT_EQUALS(feed.KeptTransfers(), static_cast<size_t>(1)); // one build served them all

		// every version has its own row: each delta is its own build, kBuildBurst of them and then
		// kBuildPerSecond more each second
		hs::content::Feed busy;
		hs::content::State many;
		many.set_id  = kSet;
		many.version = 100;
		for (uint32 v = 1; v <= 100; ++v) {
			hs::content::Stored row;
			row.version = v;
			row.payload = "text";
			row.hash    = hs::content::Hash(row.payload);
			many.rows.emplace(hs::content::RowKey(1, "6:" + std::to_string(v)), std::move(row));
		}
		busy.SetState(many);
		uint32 built = 0;
		for (uint32 have = 1; have < 100; ++have) {
			built += U32(busy.Answer(Request(kSet, have, 0, 0, 1), 5000)[0], 16) != 0;
		}
		TEST_ASSERT_EQUALS(built, hs::content::kBuildBurst);
		// over the limit: the full transfer, not a new delta
		const auto over = busy.Answer(Request(kSet, 50, 0, 0, 1), 5000);
		TEST_ASSERT_EQUALS(Kind(over[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(U32(over[0], 16), static_cast<uint32>(0));
		// a kept delta and the full transfer cost nothing
		TEST_ASSERT_EQUALS(Kind(busy.Answer(Request(kSet, hs::content::kBuildBurst, 0, 0, 1), 5000)[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(Kind(busy.Answer(Request(0, 0, 0, 0, 1), 5000)[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(Kind(busy.Answer(Request(kSet, 50, 0, 0, 1), 6000)[0]), static_cast<uint16>(1));

		// an older version's transfer: whichever kept one fits what the client holds
		hs::content::Feed kept;
		kept.SetState(Applied(Source()));
		auto v2_source       = Source();
		v2_source[0].payload = "Scorches the target.";
		const auto v2 = Applied(v2_source, kept.GetState());
		kept.SetState(v2);
		kept.GetTransfer(1, 2);
		auto v3_source       = v2_source;
		v3_source[0].payload = "Sears the target.";
		kept.SetState(Applied(v3_source, v2));
		TEST_ASSERT(kept.FindTransferFor(1, 2) != nullptr);
		TEST_ASSERT(kept.FindTransferFor(0, 2) == nullptr);
		const auto old = kept.Answer(Request(kSet, 1, 2, 0, 16));
		TEST_ASSERT_EQUALS(Kind(old[0]), static_cast<uint16>(1));
		TEST_ASSERT_EQUALS(U32(old[0], 20), static_cast<uint32>(2));
	}

	void GateTest()
	{
		using Verdict = hs::content::RequestGate::Verdict;

		hs::content::Bucket bucket(4, 2);
		TEST_ASSERT(bucket.Take(4, 1000));
		TEST_ASSERT(!bucket.Take(1, 1000));
		TEST_ASSERT(!bucket.Take(1, 1499));
		TEST_ASSERT(bucket.Take(1, 1500));
		TEST_ASSERT(!bucket.Take(5, 60000)); // never more than its capacity
		TEST_ASSERT(bucket.Take(4, 60000));
		TEST_ASSERT(!bucket.Take(1, 10)); // the clock went back

		TEST_ASSERT_EQUALS(hs::content::RequestGate::Cost(Request(0, 0, 0, 0, 5)), static_cast<uint32>(5));
		TEST_ASSERT_EQUALS(hs::content::RequestGate::Cost(Request(0, 0, 0, 0, 0)), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(hs::content::RequestGate::Cost(Request(0, 0, 0, 0, 5000)), HAILSTONE_CONTENT_MAX_PIECES);
		TEST_ASSERT_EQUALS(hs::content::RequestGate::Cost("junk"), static_cast<uint32>(1));

		// what the contract allows goes straight through: 32 pieces outstanding
		hs::content::RequestGate gate;
		uint64                   now = 1000;
		TEST_ASSERT(gate.Offer(Request(0, 0, 0, 0, 16), now) == Verdict::Now);
		TEST_ASSERT(gate.Offer(Request(0, 0, 1, 16, 16), now) == Verdict::Now);

		// more waits, in order, and is handed back as the allowance returns
		TEST_ASSERT(gate.Offer(Request(0, 0, 1, 32, 16), now) == Verdict::Later);
		TEST_ASSERT(gate.Offer(Request(0, 0, 1, 48, 1), now) == Verdict::Later); // not ahead of the one waiting
		TEST_ASSERT(gate.Waiting());
		std::string request;
		TEST_ASSERT(!gate.Next(request, now));
		now += 16 * 1000 / hs::content::kGatePiecesPerSecond;
		TEST_ASSERT(gate.Next(request, now));
		TEST_ASSERT(request == Request(0, 0, 1, 32, 16));
		TEST_ASSERT(!gate.Next(request, now));
		now += 1000;
		TEST_ASSERT(gate.Next(request, now));
		TEST_ASSERT(request == Request(0, 0, 1, 48, 1));
		TEST_ASSERT(!gate.Waiting());

		// a flood: a bounded number waits, the rest is dropped, and what is answered follows the clock
		hs::content::RequestGate flooded;
		size_t                   answered = 0;
		size_t                   waiting  = 0;
		size_t                   dropped  = 0;
		for (int i = 0; i < 1000; ++i) {
			switch (flooded.Offer(Request(0, 0, 0, 0, 16), 1000)) {
				case Verdict::Now: ++answered; break;
				case Verdict::Later: ++waiting; break;
				case Verdict::Dropped: ++dropped; break;
			}
		}
		TEST_ASSERT_EQUALS(answered, static_cast<size_t>(hs::content::kGateBurstPieces / 16));
		TEST_ASSERT_EQUALS(waiting, hs::content::kGateWaiting);
		TEST_ASSERT_EQUALS(dropped, 1000 - answered - waiting);
		size_t later = 0;
		while (flooded.Next(request, 2000)) {
			++later;
		}
		TEST_ASSERT_EQUALS(later, static_cast<size_t>(hs::content::kGateBurstPieces / 16)); // capacity, not a second's worth times many

		// what is not a request is never kept
		hs::content::RequestGate junk;
		size_t                   passed = 0;
		for (int i = 0; i < 1000; ++i) {
			passed += junk.Offer("junk", 1000) == Verdict::Now;
		}
		TEST_ASSERT_EQUALS(passed, static_cast<size_t>(hs::content::kGateBurstPieces));
		TEST_ASSERT(!junk.Waiting());
	}
	// The one domain table (docs/server/step4-plan.md section 1).
	void DomainTableTest()
	{
		namespace c = hs::content;
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainPolicy), 6);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainKitCategories), 7);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kFirstServerDomain), 16);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainItems), 16);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainSpellServer), 17);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainAaRankPrereq), 21);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainQuests), 22);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainKits), 23);
		TEST_ASSERT_EQUALS(static_cast<int>(c::kDomainPolicyServer), 24);

		for (int d = 0; d <= 31; ++d) {
			const auto domain = static_cast<uint8>(d);
			TEST_ASSERT_EQUALS(c::ServerOnly(domain), d >= 16);
			const bool known = (d >= 1 && d <= 7) || (d >= 16 && d <= 24);
			TEST_ASSERT_EQUALS(c::KnownDomain(domain), known);
			TEST_ASSERT_EQUALS((c::kEveryDomain & c::DomainBit(domain)) != 0, known);
			TEST_ASSERT_EQUALS((c::kFedDomains & c::DomainBit(domain)) != 0, known && d < 16);
			TEST_ASSERT_EQUALS(std::string(c::DomainName(domain)) != "unknown", known);
		}
		// names are distinct: they label rows in errors and #content status
		std::set<std::string> names;
		for (int d = 0; d <= 31; ++d) {
			if (c::KnownDomain(static_cast<uint8>(d))) {
				TEST_ASSERT(names.insert(c::DomainName(static_cast<uint8>(d))).second);
			}
		}
		TEST_ASSERT_EQUALS(std::string(c::DomainName(c::kDomainQuests)), std::string("quest"));

		// a known domain without built-in checks passes on key and payload limits; an unknown one is refused
		std::string error;
		TEST_ASSERT(c::Validate(Row{c::kDomainKits, "1", "payload"}, error));
		TEST_ASSERT(c::Validate(Row{c::kDomainPolicy, "1", "[client]\n"}, error));
		TEST_ASSERT(c::Validate(Row{c::kDomainKitCategories, "12:3", "label"}, error));
		// a fed key is the wire's grammar, digits and ':'; a server-only key is free text
		TEST_ASSERT(!c::Validate(Row{c::kDomainPolicy, "client", "[client]\n"}, error));
		TEST_ASSERT(!error.empty());
		TEST_ASSERT(!c::Validate(Row{c::kDomainKitCategories, "1 ", "label"}, error));
		TEST_ASSERT(!c::Validate(Row{c::kDomainKitCategories, "-1", "label"}, error));
		TEST_ASSERT(c::Validate(Row{c::kDomainQuests, "guard_bob", "x"}, error));
		TEST_ASSERT(c::Validate(Row{c::kDomainPolicyServer, "camping.client_fast_camp", "on"}, error));
		TEST_ASSERT(!c::Validate(Row{c::kDomainKits, "", "payload"}, error));
		TEST_ASSERT(!c::Validate(Row{c::kDomainKits, "1", std::string(60001, 'x')}, error));
		TEST_ASSERT(!c::Validate(Row{8, "1", "x"}, error));
		TEST_ASSERT(!c::Validate(Row{25, "1", "x"}, error));
		TEST_ASSERT(!c::Validate(Row{0, "1", "x"}, error));
	}

	static Rows WithServerRows()
	{
		auto rows = Source();
		rows.push_back({hs::content::kDomainKits, "1", "kit one"});
		rows.push_back({hs::content::kDomainKits, "2", "kit two"});
		rows.push_back({hs::content::kDomainPolicyServer, "server", "[client]\nmin_build = 0.9.0\n"});
		return rows;
	}

	// Server-only rows are journaled and move the version, but never reach a transfer body.
	void ServerOnlyBodyTest()
	{
		namespace c = hs::content;
		c::State   v1;
		c::Changes changes;
		std::string error;
		TEST_ASSERT(c::Plan({}, WithServerRows(), kSet, v1, changes, error));
		TEST_ASSERT_EQUALS(v1.rows.size(), static_cast<size_t>(8));
		TEST_ASSERT(changes.domains & c::DomainBit(c::kDomainKits));
		TEST_ASSERT_EQUALS(v1.rows.at({c::kDomainKits, "1"}).version, static_cast<uint32>(1));

		// the full body holds the five fed rows only, and says so in its count
		const auto full = Decode(c::BuildBody(v1, 0));
		TEST_ASSERT(full.ok);
		TEST_ASSERT_EQUALS(full.records.size(), static_cast<size_t>(5));
		for (const auto& r : full.records) {
			TEST_ASSERT(!c::ServerOnly(r.domain));
		}
		TEST_ASSERT_EQUALS(c::BuildBody(v1, 0), c::BuildBody(Applied(Source()), 0));

		// an edit to a server-only row only: the version moves, its domain is named, the delta is empty
		auto edited       = WithServerRows();
		edited[5].payload = "kit one, edited";
		c::State v2;
		TEST_ASSERT(c::Plan(v1, edited, 99, v2, changes, error));
		TEST_ASSERT_EQUALS(v2.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(changes.domains, c::DomainBit(c::kDomainKits));
		TEST_ASSERT_EQUALS(changes.changed, static_cast<size_t>(1));
		const auto delta = Decode(c::BuildBody(v2, 1));
		TEST_ASSERT(delta.ok);
		TEST_ASSERT_EQUALS(delta.to, static_cast<uint32>(2));
		TEST_ASSERT(delta.records.empty());
		TEST_ASSERT_EQUALS(c::BuildBody(v2, 1).size(), sizeof(HailstoneContentBodyHeader));

		// a server-only delete is a journal tombstone, and still not in a body
		auto gone = edited;
		gone.erase(gone.begin() + 6); // kit 2
		gone.push_back(hs::content::StringRow(6, 41, "Chills the target."));
		c::State v3;
		TEST_ASSERT(c::Plan(v2, gone, 99, v3, changes, error));
		TEST_ASSERT(v3.rows.at({c::kDomainKits, "2"}).deleted);
		TEST_ASSERT_EQUALS(changes.removed, static_cast<size_t>(1));
		const auto delta3 = Decode(c::BuildBody(v3, 1));
		TEST_ASSERT_EQUALS(delta3.records.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(delta3.records[0].key, std::string("6:41"));

		// a client at 1 is answered with the empty delta to 2; clients at 1 and 2 share a base, since no fed row
		// carries version 2
		c::Feed feed;
		feed.SetState(v2);
		const auto answer = feed.Answer(Request(kSet, 1, 0, 0, 16));
		TEST_ASSERT_EQUALS(answer.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Kind(answer[0]), HAILSTONE_CONTENT_KIND_PIECE);
		const auto body = Decode(Inflate(answer));
		TEST_ASSERT(body.ok);
		TEST_ASSERT(body.records.empty());
		TEST_ASSERT_EQUALS(body.to, static_cast<uint32>(2));
		feed.SetState(v3);
		TEST_ASSERT_EQUALS(feed.DeltaBase(2), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(feed.DeltaBase(3), static_cast<uint32>(3));

		// the whole-content limit counts fed rows only (a server-only payload never travels)
		TEST_ASSERT(c::Validate(WithServerRows(), error));
	}

	// Restore treats a server-only row as a fed one (served unchanged, withheld changed); none is ever marked resend.
	void ServerOnlyRestoreTest()
	{
		namespace c = hs::content;
		auto journal = Applied(WithServerRows());
		for (auto& [key, row] : journal.rows) {
			row.payload.clear(); // the journal table holds no payloads
		}

		auto now       = WithServerRows();
		now[1].payload = SpellLine(40, "Scorch");   // a fed row edited
		now[5].payload = "kit one, edited";         // a server-only row edited
		now.push_back(c::SpellRow(50000, SpellLine(50000, "x"))); // and the source no longer validates

		std::vector<c::RowKey> withheld;
		const auto             served = c::Restore(journal, now, &withheld);
		TEST_ASSERT_EQUALS(served.rows.count({c::kDomainKits, "1"}), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(served.rows.at({c::kDomainKits, "2"}).payload, std::string("kit two"));
		TEST_ASSERT_EQUALS(served.rows.at({c::kDomainPolicyServer, "server"}).version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(served.rows.count({c::kDomainSpells, "40"}), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(withheld.size(), static_cast<size_t>(2));

		// only the fed row is marked
		auto marks = c::ResendKeys(journal, withheld);
		TEST_ASSERT_EQUALS(marks.size(), static_cast<size_t>(1));
		TEST_ASSERT(marks[0] == c::RowKey(c::kDomainSpells, "40"));
		// and not again once the journal marks it
		journal.rows.at({c::kDomainSpells, "40"}).resend = true;
		TEST_ASSERT(c::ResendKeys(journal, withheld).empty());

		// the next good apply versions the withheld server-only row because its hash differs
		now.pop_back();
		c::State   next;
		c::Changes changes;
		std::string error;
		TEST_ASSERT(c::Plan(journal, now, 99, next, changes, error));
		TEST_ASSERT_EQUALS(next.rows.at({c::kDomainKits, "1"}).version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(next.rows.at({c::kDomainKits, "2"}).version, static_cast<uint32>(1));
	}

	// Slice R3b: items (16) and spell server data (17) as hashed rows never appear in a body; a version that changed
	// only them gives an empty delta.
	void ServerDomainTest()
	{
		namespace c = hs::content;
		auto rows = Source();
		rows.push_back(c::HashedRow(c::kDomainItems, "1001", 0x1111));
		rows.push_back(c::HashedRow(c::kDomainItems, "1002", 0x2222));
		rows.push_back(c::HashedRow(c::kDomainSpellServer, "278", 0x3333));

		c::State    v1;
		c::Changes  changes;
		std::string error;
		TEST_ASSERT(c::Plan({}, rows, kSet, v1, changes, error));
		TEST_ASSERT(changes.domains & c::DomainBit(c::kDomainItems));
		TEST_ASSERT(changes.domains & c::DomainBit(c::kDomainSpellServer));
		TEST_ASSERT(c::BuildBody(v1, 0) == c::BuildBody(Applied(Source()), 0));
		TEST_ASSERT((changes.Ids(c::kDomainItems) == std::vector<uint32>{1001, 1002}));

		// only an item's hash moved: a new version, and an empty delta
		rows[rows.size() - 3].hash = 0x1112;
		c::State v2;
		TEST_ASSERT(c::Plan(v1, rows, kSet, v2, changes, error));
		TEST_ASSERT_EQUALS(v2.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(changes.domains, c::DomainBit(c::kDomainItems));
		TEST_ASSERT_EQUALS(changes.changed, static_cast<size_t>(1));
		const auto delta = Decode(c::BuildBody(v2, 1));
		TEST_ASSERT(delta.ok);
		TEST_ASSERT(delta.records.empty());
		TEST_ASSERT_EQUALS(delta.to, static_cast<uint32>(2));

		// a deleted item is a tombstone in the journal and still not in a body
		rows.pop_back();
		rows.pop_back();
		c::State v3;
		TEST_ASSERT(c::Plan(v2, rows, kSet, v3, changes, error));
		TEST_ASSERT(v3.rows.at({c::kDomainItems, "1002"}).deleted);
		TEST_ASSERT(v3.rows.at({c::kDomainSpellServer, "278"}).deleted);
		TEST_ASSERT(Decode(c::BuildBody(v3, 2)).records.empty());
	}

	// Row.hashed: Plan, Restore and Validate take the given hash and never read a payload.
	void HashedRowTest()
	{
		namespace c = hs::content;
		const auto item = c::HashedRow(c::kDomainItems, "1001", 42);
		TEST_ASSERT(item.hashed);
		TEST_ASSERT(item.payload.empty());
		TEST_ASSERT_EQUALS(c::RowHash(item), static_cast<uint64>(42));
		const c::Row fed{c::kDomainStrings, "6:40", "text"};
		TEST_ASSERT_EQUALS(c::RowHash(fed), c::Hash("text"));

		// Validate: a hashed row is fine in a server-only domain, never in a fed one, never with a payload
		std::string error;
		TEST_ASSERT(c::Validate(item, error));
		auto bad = c::HashedRow(c::kDomainSpells, "40", 1);
		TEST_ASSERT(!c::Validate(bad, error));
		TEST_ASSERT(error.find("carries its payload") != std::string::npos);
		bad         = item;
		bad.payload = "x";
		TEST_ASSERT(!c::Validate(bad, error));
		bad = c::HashedRow(30, "1", 1);
		TEST_ASSERT(!c::Validate(bad, error));
		// the payload limit is not a hashed row's concern
		auto big = c::HashedRow(c::kDomainItems, "7", 7);
		TEST_ASSERT(c::Validate(big, error));

		// Plan: the given hash is the row's; a moved hash is a change; the stored row has no payload
		c::Rows rows = {c::StringRow(6, 40, "Burns."), item};
		c::State    v1;
		c::Changes  changes;
		TEST_ASSERT(c::Plan({}, rows, kSet, v1, changes, error));
		const auto& stored = v1.rows.at({c::kDomainItems, "1001"});
		TEST_ASSERT_EQUALS(stored.hash, static_cast<uint64>(42));
		TEST_ASSERT(stored.payload.empty());
		c::State v1b;
		TEST_ASSERT(c::Plan(v1, rows, kSet, v1b, changes, error));
		TEST_ASSERT_EQUALS(v1b.version, static_cast<uint32>(1)); // same hash: nothing changed
		rows[1].hash = 43;
		c::State v2;
		TEST_ASSERT(c::Plan(v1, rows, kSet, v2, changes, error));
		TEST_ASSERT_EQUALS(v2.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(changes.changed, static_cast<size_t>(1));
		TEST_ASSERT(changes.keys[0] == c::RowKey(c::kDomainItems, "1001"));

		// Restore: served while the hash matches the journal, withheld (never marked) when it moved
		auto journal = v1;
		for (auto& [key, row] : journal.rows) {
			row.payload.clear();
		}
		std::vector<c::RowKey> withheld;
		rows[1].hash      = 42;
		const auto served = c::Restore(journal, rows, &withheld);
		TEST_ASSERT_EQUALS(served.rows.count({c::kDomainItems, "1001"}), static_cast<size_t>(1));
		TEST_ASSERT(withheld.empty());
		rows[1].hash         = 44;
		const auto served2   = c::Restore(journal, rows, &withheld);
		TEST_ASSERT_EQUALS(served2.rows.count({c::kDomainItems, "1001"}), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(withheld.size(), static_cast<size_t>(1));
		TEST_ASSERT(c::ResendKeys(journal, withheld).empty());
	}

	// A test handler for domain 23: what it was called with, and what it answers.
	struct Probe {
		int         reads     = 0;
		int         validates = 0;
		int         writes    = 0;
		uint32      version   = 0;
		size_t      next_rows = 0;
		bool        fail_read = false;
		bool        wrong     = false; // read gives a row of another domain
		int         errors    = 0;     // validate adds so many
		bool        warn      = false;
	};
	static Probe& P()
	{
		static Probe p;
		return p;
	}
	static bool ProbeRead(Database&, Rows& rows, std::string& error)
	{
		++P().reads;
		if (P().fail_read) {
			error = "the table is gone";
			return false;
		}
		rows.push_back({hs::content::kDomainKits, "1", "kit one"});
		rows.push_back({P().wrong ? hs::content::kDomainPolicyServer : hs::content::kDomainKits, "2", "kit two"});
		return true;
	}
	static void ProbeValidate(hs::content::ApplyContext& ctx)
	{
		++P().validates;
		P().version   = ctx.version;
		P().next_rows = ctx.next.rows.size();
		for (int i = 0; i < P().errors; ++i) {
			ctx.errors.push_back("kit " + std::to_string(i) + ": bad");
		}
		if (P().warn) {
			ctx.warnings.push_back("kit 1: no description");
		}
	}
	static bool ProbeWrite(hs::content::ApplyContext&, std::string& error)
	{
		++P().writes;
		if (P().errors) {
			error = "cannot write";
			return false;
		}
		return true;
	}

	void DomainHandlerTest()
	{
		namespace c = hs::content;
		P() = {};
		Database    db; // never connected: the handlers here do not use it
		std::string error;

		// what can be registered
		TEST_ASSERT(!c::RegisterDomainHandler({9}, &error));
		TEST_ASSERT(!error.empty());
		TEST_ASSERT(!c::RegisterDomainHandler({25}, &error));
		c::DomainHandler spells{c::kDomainSpells};
		spells.read = ProbeRead;
		TEST_ASSERT(!c::RegisterDomainHandler(spells, &error)); // the feed reads 1-5 itself
		spells.read = nullptr;
		TEST_ASSERT(c::RegisterDomainHandler(spells, &error));
		c::UnregisterDomainHandler(c::kDomainSpells);
		TEST_ASSERT(c::FindDomainHandler(c::kDomainSpells) == nullptr);

		c::DomainHandler kits{c::kDomainKits};
		kits.read     = ProbeRead;
		kits.validate = ProbeValidate;
		kits.write    = ProbeWrite;
		TEST_ASSERT(c::RegisterDomainHandler(kits, &error));
		TEST_ASSERT(c::FindDomainHandler(c::kDomainKits) != nullptr);
		TEST_ASSERT_EQUALS(c::DomainHandlers().size(), static_cast<size_t>(1));

		// read: appended after what is there
		auto source = Source();
		TEST_ASSERT(c::ReadHandlerRows(db, source, error));
		TEST_ASSERT_EQUALS(P().reads, 1);
		TEST_ASSERT_EQUALS(source.size(), static_cast<size_t>(7));
		TEST_ASSERT_EQUALS(static_cast<int>(source.back().domain), static_cast<int>(c::kDomainKits));
		// a failed read, and a row of another domain, fail the read
		P().fail_read = true;
		Rows failed;
		TEST_ASSERT(!c::ReadHandlerRows(db, failed, error));
		TEST_ASSERT(error.find("the table is gone") != std::string::npos);
		P().fail_read = false;
		P().wrong     = true;
		TEST_ASSERT(!c::ReadHandlerRows(db, failed, error));
		P().wrong = false;

		// validate: called after Plan with the planned state
		c::State                 next;
		c::Changes               changes;
		std::vector<std::string> warnings;
		P().warn = true;
		TEST_ASSERT(c::CheckApply(db, {}, source, kSet, next, changes, warnings, error));
		TEST_ASSERT_EQUALS(P().validates, 1);
		TEST_ASSERT_EQUALS(P().version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(P().next_rows, static_cast<size_t>(7));
		TEST_ASSERT_EQUALS(next.rows.size(), static_cast<size_t>(7));
		TEST_ASSERT_EQUALS(warnings.size(), static_cast<size_t>(1));
		P().warn = false;

		// its errors refuse the apply: nothing planned comes out
		const auto v1 = next;
		auto       edited = source;
		edited.back().payload = "kit two, broken";
		P().errors = 2;
		next       = v1;
		changes    = {};
		TEST_ASSERT(!c::CheckApply(db, v1, edited, 99, next, changes, warnings, error));
		TEST_ASSERT_EQUALS(P().validates, 2);
		TEST_ASSERT_EQUALS(error, std::string("kit 0: bad; kit 1: bad"));
		TEST_ASSERT_EQUALS(next.version, static_cast<uint32>(1));
		TEST_ASSERT(changes.keys.empty());
		// a source the feed's own checks refuse never reaches the handlers
		auto broken = source;
		broken.push_back(c::SpellRow(50000, SpellLine(50000, "x")));
		TEST_ASSERT(!c::CheckApply(db, v1, broken, 99, next, changes, warnings, error));
		TEST_ASSERT_EQUALS(P().validates, 2);

		// write: a failure is reported with its domain
		c::ApplyContext ctx{db, v1, v1, changes, 1, {}, {}};
		TEST_ASSERT(!c::WriteHandlers(ctx, error));
		TEST_ASSERT(error.find("kit") != std::string::npos);
		P().errors = 0;
		TEST_ASSERT(c::WriteHandlers(ctx, error));
		TEST_ASSERT_EQUALS(P().writes, 2);

		// no restore hook: undo is refused for the domain
		const std::string data = "x";
		TEST_ASSERT(!c::RestoreRow(db, c::kDomainKits, "1", &data, error));

		// at most 50 error lines
		std::vector<std::string> many(60, "bad");
		const auto               text = c::ErrorText(many);
		TEST_ASSERT(text.find("and 10 more") != std::string::npos);
		// and at most kMaxApplyErrorBytes of them: 60 lines of 100 bytes show the first 29
		std::vector<std::string> wide(60, std::string(100, 'e'));
		const auto               cut = c::ErrorText(wide);
		TEST_ASSERT(cut.size() < c::kMaxApplyErrorBytes + 64);
		TEST_ASSERT(cut.find("; and 31 more") != std::string::npos);
		// one error longer than the limit is cut, not dropped
		const auto one = c::ErrorText({std::string(5000, 'e')});
		TEST_ASSERT_EQUALS(one.size(), c::kMaxApplyErrorBytes);
		TEST_ASSERT(one.ends_with("..."));
		TEST_ASSERT(c::ErrorText({"a", "b"}) == "a; b");

		c::UnregisterDomainHandler(c::kDomainKits);
		TEST_ASSERT(c::DomainHandlers().empty());
		// with no handler the rows of a domain nobody reads are just rows
		Rows none;
		TEST_ASSERT(c::ReadHandlerRows(db, none, error));
		TEST_ASSERT(none.empty());
	}

	void DomainHooksTest()
	{
		namespace c = hs::content;
		c::DomainHooks   hooks;
		std::vector<int> calls;
		hooks.Add(c::kDomainKits, [&] { calls.push_back(23); });
		hooks.Add(c::kDomainZones, [&] { calls.push_back(5); });
		hooks.Add(c::kDomainKits, [&] { calls.push_back(230); });
		hooks.Add(40, [&] { calls.push_back(40); }); // not a domain: dropped
		TEST_ASSERT_EQUALS(hooks.Count(), static_cast<size_t>(3));

		TEST_ASSERT_EQUALS(hooks.Run(c::DomainBit(c::kDomainSpells)), static_cast<size_t>(0));
		TEST_ASSERT(calls.empty());
		TEST_ASSERT_EQUALS(hooks.Run(c::DomainBit(c::kDomainKits)), static_cast<size_t>(2));
		TEST_ASSERT(calls == std::vector<int>({23, 230}));

		// every domain: by domain, then in the order added
		calls.clear();
		TEST_ASSERT_EQUALS(hooks.Run(c::kEveryDomain), static_cast<size_t>(3));
		TEST_ASSERT(calls == std::vector<int>({5, 23, 230}));
	}

	// The seed of migration 14 as an apply reads it: Source() plus the kit categories (7), the kits (23), and the
	// spells and type-0 strings the kits name.
	static Rows KitSource()
	{
		namespace fs = hailstone::fellowship;
		auto                           rows = Source();
		std::vector<fs::Kit>           kits;
		std::map<uint8_t, std::string> categories;
		std::string                    error;
		fs::ParseSeed(fs::kSeedSql, kits, categories, error);
		for (const auto& [id, label] : categories) {
			rows.push_back({hs::content::kDomainKitCategories, std::to_string(id), label});
		}
		std::set<uint32_t> spells;
		std::set<uint32_t> strings;
		for (const auto& k : kits) {
			rows.push_back({hs::content::kDomainKits, std::to_string(k.kit_id), fs::Encode(k)});
			if (k.spell_id) {
				spells.insert(k.spell_id);
			}
			strings.insert(k.dbstr_id);
		}
		for (auto id : spells) {
			rows.push_back(hs::content::SpellRow(id, SpellLine(static_cast<int>(id), "Campfire")));
		}
		for (auto id : strings) {
			rows.push_back(hs::content::StringRow(0, id, "A campfire."));
		}
		return rows;
	}

	static Rows WithPayload(Rows rows, uint8 domain, const std::string& key, const std::string& payload)
	{
		for (auto& r : rows) {
			if (r.domain == domain && r.key == key) {
				r.payload = payload;
				return rows;
			}
		}
		rows.push_back({domain, key, payload});
		return rows;
	}

	static Rows Without(Rows rows, uint8 domain, const std::string& key)
	{
		std::erase_if(rows, [&](const Row& r) { return r.domain == domain && r.key == key; });
		return rows;
	}

	void KitDomainsTest()
	{
		namespace c = hs::content;
		Database    db; // never connected: validate does not use it
		std::string error;
		TEST_ASSERT(c::RegisterFellowshipKitDomains(&error));
		TEST_ASSERT(c::FindDomainHandler(c::kDomainKitCategories) != nullptr);
		TEST_ASSERT(c::FindDomainHandler(c::kDomainKits) != nullptr);

		const auto check = [&](const Rows& source, std::string& why) {
			c::State                 next;
			c::Changes               changes;
			std::vector<std::string> warnings;
			return c::CheckApply(db, {}, source, kSet, next, changes, warnings, why);
		};

		// the seed passes
		const auto seed = KitSource();
		TEST_ASSERT(check(seed, error));

		// and comes out with 7 fed, 23 server-only
		c::State   v1;
		c::Changes changes;
		TEST_ASSERT(c::Plan({}, seed, kSet, v1, changes, error));
		size_t fed_categories = 0;
		for (const auto& r : Decode(c::BuildBody(v1, 0)).records) {
			TEST_ASSERT(r.domain != c::kDomainKits);
			fed_categories += r.domain == c::kDomainKitCategories ? 1 : 0;
		}
		TEST_ASSERT_EQUALS(fed_categories, static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(hailstone::fellowship::KitsOf(v1).size(), static_cast<size_t>(54));

		// status: offered of all
		std::string status;
		c::HandlerStatus(db, v1, status);
		TEST_ASSERT(status.find("Fellowship kits: 54 offered of 54") != std::string::npos);

		// refused, and the reason names `part`
		const auto refused = [&](const Rows& source, const std::string& part) -> bool {
			std::string why;
			return !check(source, why) && why.find(part) != std::string::npos;
		};

		// domain 7
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKitCategories, "6", ""), "kit category 6"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKitCategories, "6", std::string(65, 'l')), "kit category 6"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKitCategories, "6", "Two\nlines"), "kit category 6"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKitCategories, "32", "Too high"), "kit category '32'"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKitCategories, "0", "Zero"), "kit category '0'"));
		// a new category is fine
		TEST_ASSERT(check(WithPayload(seed, c::kDomainKitCategories, "2", "Type: Spell Focus"), error));

		// domain 23
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKits, "7370", "7^7370^42297"), "kit 7370"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKits, "7370", "7^7370^42297^^1^0^"), "kit 7370"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKits, "7370", "7^7370^42297^^1^0^A^B"), "kit 7370"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKits, "0", "7^0^42297^^1^0^Zero"), "kit 0"));
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKits, "kit", "7^0^42297^^1^0^Name"), "kit kit"));
		// a category that is not a row, or was deleted
		TEST_ASSERT(refused(WithPayload(seed, c::kDomainKits, "7370", "2^7370^42297^^1^0^Kit"), "category 2"));
		TEST_ASSERT(refused(Without(seed, c::kDomainKitCategories, "7"), "category 7"));
		// a spell or a description that is not there
		TEST_ASSERT(refused(Without(seed, c::kDomainSpells, "7370"), "spell 7370"));
		TEST_ASSERT(refused(Without(seed, c::kDomainStrings, "0:42297"), "description 42297"));
		// spell 0 and description 0 need nothing
		TEST_ASSERT(check(WithPayload(seed, c::kDomainKits, "7370", "7^0^0^^1^0^Plain"), error));
		// disabled, a material and a negative sort are fine
		TEST_ASSERT(check(WithPayload(seed, c::kDomainKits, "7370", "7^7370^42297^0^0^-4^Kit"), error));
		// at most 1,000 kits
		auto many = seed;
		for (int i = 0; i < 950; ++i) {
			many.push_back({c::kDomainKits, std::to_string(100000 + i), "7^0^0^^1^0^Extra"});
		}
		TEST_ASSERT(refused(many, "more than 1000"));
		// every bad row is reported, not only the first
		auto two = WithPayload(seed, c::kDomainKits, "7370", "x");
		two      = WithPayload(two, c::kDomainKits, "7613", "y");
		TEST_ASSERT(refused(two, "kit 7613"));
		TEST_ASSERT(refused(two, "kit 7370"));

		// an edit to the kits only bumps the version, and no client body carries it
		c::State   v2;
		c::Changes delta;
		TEST_ASSERT(c::Plan(v1, WithPayload(seed, c::kDomainKits, "7370", "7^7370^42297^^0^20^Off"), kSet, v2, delta, error));
		TEST_ASSERT_EQUALS(v2.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(delta.domains, c::DomainBit(c::kDomainKits));
		TEST_ASSERT(Decode(c::BuildBody(v2, 1)).records.empty());

		c::UnregisterDomainHandler(c::kDomainKitCategories);
		c::UnregisterDomainHandler(c::kDomainKits);
	}

	// Domain 24, the policy's server keys (slice N8b): journaled and versioned, never in a body, served unchanged
	// and withheld when the table was edited since, and what world enforces comes from the served row.
	void PolicyServerDomainTest()
	{
		namespace c = hs::content;
		using Entries = std::vector<hs::policy::Entry>;
		Database    db; // never connected: read is not called, validate does not use it
		std::string error;
		TEST_ASSERT(hs::policy::RegisterDomains(&error));
		TEST_ASSERT(c::FindDomainHandler(c::kDomainPolicyServer) != nullptr);

		const auto with_policy = [](const Entries& table) {
			auto rows = Source();
			hs::policy::ClientRows(table, rows);
			hs::policy::ServerRows(table, rows);
			return rows;
		};
		const auto check = [&](const Rows& source, std::string& why) {
			c::State                 next;
			c::Changes               changes;
			std::vector<std::string> warnings;
			return c::CheckApply(db, {}, source, kSet, next, changes, warnings, why);
		};

		const Entries table = {{"client", "min_build", "1.0.0"}, {"camping", "client_fast_camp", "off"}, {"map", "vanilla", "on"}};
		c::Rows judged;
		hs::policy::Prepare(table, judged); // domain 6's judgement of the same table (its read)
		const auto source = with_policy(table);
		TEST_ASSERT(check(source, error));

		// one server-only row, key 1; the client form in 6 keeps fast camp and drops min_build
		c::State   v1;
		c::Changes changes;
		TEST_ASSERT(c::Plan({}, source, kSet, v1, changes, error));
		TEST_ASSERT(changes.domains & c::DomainBit(c::kDomainPolicyServer));
		TEST_ASSERT_EQUALS(
			v1.rows.at({c::kDomainPolicyServer, "1"}).payload,
			std::string("client.min_build = 1.0.0\ncamping.client_fast_camp = off\n")
		);
		size_t policy_records = 0;
		for (const auto& r : Decode(c::BuildBody(v1, 0)).records) {
			TEST_ASSERT(r.domain != c::kDomainPolicyServer);
			policy_records += r.domain == c::kDomainPolicy ? 1 : 0;
		}
		TEST_ASSERT_EQUALS(policy_records, static_cast<size_t>(1));
		bool served = false;
		auto policy = hs::policy::ServerPolicyOf(v1, &served);
		TEST_ASSERT(served && policy.min_build.has_value() && policy.min_build->major == 1 && !policy.client_fast_camp);
		std::string status;
		hs::policy::ServerDomainHandler().status(db, v1, status);
		TEST_ASSERT(status.find("Server policy: min_build 1.0.0, client_fast_camp off.") != std::string::npos);

		// raising min_build changes domain 24 only: the version moves, the client delta is empty
		Entries raised = table;
		raised[0].value = "2.0.0";
		const auto source2 = with_policy(raised);
		c::State   v2;
		TEST_ASSERT(c::Plan(v1, source2, kSet, v2, changes, error));
		TEST_ASSERT_EQUALS(v2.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(changes.domains, c::DomainBit(c::kDomainPolicyServer));
		TEST_ASSERT(Decode(c::BuildBody(v2, 1)).records.empty());
		TEST_ASSERT(hs::policy::ServerPolicyOf(v2).min_build->major == 2);

		// served: an unchanged row; withheld: a row edited since (and never marked resend)
		auto journal = v1;
		for (auto& [key, row] : journal.rows) {
			row.payload.clear(); // the journal table holds no payloads
		}
		std::vector<c::RowKey> withheld;
		auto                   restored = c::Restore(journal, source, &withheld);
		TEST_ASSERT(withheld.empty());
		policy = hs::policy::ServerPolicyOf(restored, &served);
		TEST_ASSERT(served && policy.min_build->major == 1 && !policy.client_fast_camp);

		restored = c::Restore(journal, source2, &withheld);
		TEST_ASSERT_EQUALS(withheld.size(), static_cast<size_t>(1));
		TEST_ASSERT(withheld[0] == c::RowKey(c::kDomainPolicyServer, "1"));
		TEST_ASSERT(c::ResendKeys(journal, withheld).empty());
		policy = hs::policy::ServerPolicyOf(restored, &served);
		TEST_ASSERT(!served && policy == hs::policy::ServerPolicy{}); // a withheld row: no server keys

		// no server keys left: a tombstone, and the defaults
		const Entries plain = {{"map", "vanilla", "on"}};
		c::State      v3;
		TEST_ASSERT(c::Plan(v1, with_policy(plain), kSet, v3, changes, error));
		TEST_ASSERT(v3.rows.at({c::kDomainPolicyServer, "1"}).deleted);
		policy = hs::policy::ServerPolicyOf(v3, &served);
		TEST_ASSERT(!served && policy == hs::policy::ServerPolicy{});
		TEST_ASSERT(hs::policy::ServerPolicyOf(c::State{}) == hs::policy::ServerPolicy{});

		// the strict check refuses a row it cannot read, or another key
		auto bad = Source();
		bad.push_back({c::kDomainPolicyServer, "1", "camping.client_fast_camp = maybe\n"});
		TEST_ASSERT(!check(bad, error));
		TEST_ASSERT(error.find("server policy: camping.client_fast_camp") != std::string::npos);
		auto other = Source();
		other.push_back({c::kDomainPolicyServer, "2", "camping.client_fast_camp = on\n"});
		TEST_ASSERT(!check(other, error));
		TEST_ASSERT(error.find("row key '2'") != std::string::npos);

		c::UnregisterDomainHandler(c::kDomainPolicy);
		c::UnregisterDomainHandler(c::kDomainPolicyServer);
	}

	// ---- quest data, domain 22 (docs/server/quest-data.md section 5, slice Q5) ----

	// A content database in memory for RunApply: the feed's own rows, the quest drafts, hs_quest_published and the
	// reference tables, with a transaction that a rollback undoes (journal and published table both).
	class QuestDb : public hs::content::ApplyStore {
	public:
		hs::content::State                    journal;
		Rows                                  fed;
		std::map<std::string, std::string>    drafts;
		std::map<std::string, std::string>    broken;
		hs::quests::data::PublishedMap        published;
		std::set<uint32>                      missing_items; // the items table lacks these
		bool                                  fail_write     = false; // the published write fails
		bool                                  in_transaction = false;
		int                                   writes_outside = 0; // published writes with no transaction open
		int                                   published_writes = 0;
		std::vector<hs::content::RowKey>      resend;

		Database& Db() override { return m_db; }
		bool EnsureTables(std::string&) override { return true; }
		bool BeginRead(std::string&) override { return true; }
		void EndRead() override {}
		bool ReadJournal(hs::content::State& j, std::string&) override
		{
			j = journal;
			return true;
		}
		bool ReadSource(Rows& rows, std::string& error) override
		{
			rows = fed;
			return hs::content::ReadHandlerRows(m_db, rows, error);
		}
		bool Begin(std::string&) override
		{
			m_saved_journal   = journal;
			m_saved_published = published;
			in_transaction    = true;
			return true;
		}
		bool Commit(std::string&) override
		{
			in_transaction = false;
			return true;
		}
		void Rollback() override
		{
			journal        = m_saved_journal;
			published      = m_saved_published;
			in_transaction = false;
		}
		bool WriteJournalBody(
			const hs::content::State& next, const hs::content::Changes& changes, std::string& error, hs::content::ApplyContext* ctx
		) override
		{
			if (changes.fresh) {
				journal.rows.clear();
			}
			for (const auto& key : changes.keys) {
				auto s = next.rows.at(key);
				s.payload.clear();
				journal.rows[key] = s;
			}
			journal.set_id  = next.set_id;
			journal.version = next.version;
			return !ctx || hs::content::WriteHandlers(*ctx, error);
		}
		bool MarkResend(const std::vector<hs::content::RowKey>& keys, std::string&) override
		{
			resend.insert(resend.end(), keys.begin(), keys.end());
			return true;
		}
		int  Lock(uint32, std::string&) override { return 1; }
		void Unlock() override {}

	private:
		Database                       m_db; // never connected
		hs::content::State             m_saved_journal;
		hs::quests::data::PublishedMap m_saved_published;
	};

	class QuestRefs : public hs::quests::data::RefLookup {
	public:
		explicit QuestRefs(QuestDb& db) : m_db(db) {}
		bool Existing(hs::quests::data::kinds::Ref ref, bool, const std::set<uint32>& ids, std::set<uint32>& out, std::string&) override
		{
			for (const auto id : ids) {
				if (ref != hs::quests::data::kinds::Ref::Item || !m_db.missing_items.count(id)) {
					out.insert(id);
				}
			}
			return true;
		}
		bool StackSizes(const std::set<uint32>& ids, std::map<uint32, int>& out, std::string&) override
		{
			for (const auto id : ids) {
				out[id] = 20;
			}
			return true;
		}
		bool ReferencedNames(std::set<std::string>&, bool& known, std::string&) override
		{
			known = false;
			return true;
		}

	private:
		QuestDb& m_db;
	};

	class QuestPublish : public hs::quests::data::PublishStore {
	public:
		explicit QuestPublish(QuestDb& db) : m_db(db), m_refs(db) {}
		bool ReadDrafts(std::map<std::string, std::string>& drafts, std::map<std::string, std::string>& broken, std::string&) override
		{
			drafts = m_db.drafts;
			broken = m_db.broken;
			return true;
		}
		bool ReadPublished(hs::quests::data::PublishedMap& out, bool with_body, std::string&) override
		{
			out = m_db.published;
			if (!with_body) {
				for (auto& [name, p] : out) {
					p.body.clear();
				}
			}
			return true;
		}
		bool WritePublished(const std::vector<std::pair<std::string, hs::quests::data::Published>>& rows, std::string& error) override
		{
			++m_db.published_writes;
			if (m_db.fail_write) {
				error = "Lock wait timeout exceeded";
				return false;
			}
			if (!m_db.in_transaction) {
				++m_db.writes_outside;
			}
			for (const auto& [name, p] : rows) {
				m_db.published[name] = p;
			}
			return true;
		}
		bool WrittenSince(uint32 since, bool& any, std::string&) override
		{
			any = false;
			for (const auto& [name, p] : m_db.published) {
				any = any || p.version > since;
			}
			return true;
		}
		bool ReadJournal(hs::quests::data::ExpectedMap& out, std::string&) override
		{
			out = hs::quests::data::ExpectedOf(m_db.journal);
			return true;
		}
		hs::quests::data::RefLookup& Refs() override { return m_refs; }
		bool GetDraft(const std::string& name, std::string& json, bool& found, std::string&) override
		{
			const auto it = m_db.drafts.find(name);
			found         = it != m_db.drafts.end();
			json          = found ? it->second : "";
			return true;
		}
		bool WriteDraft(const std::string& json, std::string& error) override
		{
			hs::quests::data::Quest q;
			if (!hs::quests::data::Parse(json, q, error)) {
				return false;
			}
			m_db.drafts[q.name] = hs::quests::data::Canonical(q);
			return true;
		}
		bool DeleteDraft(const std::string& name, std::string&) override
		{
			m_db.drafts.erase(name);
			return true;
		}

	private:
		QuestDb&  m_db;
		QuestRefs m_refs;
	};

	// A quest: hail answered with `text`, item 13915 handed in for `reward`.
	static std::string QuestJson(const std::string& name, const std::string& text, uint32 reward = 10070)
	{
		const auto json = fmt::format(
			R"({{"format": 1, "name": "{}", "title": "", "return_items": "rule", "enabled": true, "notes": "",)"
			R"( "say": [{{"keywords": [{{"match": "contains", "text": "hail"}}], "stop": true, "conditions": [],)"
			R"( "actions": [{{"kind": "say", "form": "say", "text": "{}"}}]}}],)"
			R"( "trade": [{{"items": [{{"item": 13915, "count": 1}}], "money": {{"platinum": 0, "gold": 0, "silver": 0, "copper": 0}},)"
			R"( "stop": true, "conditions_when": "before", "conditions": [], "actions": [{{"kind": "item", "form": "client", "item": {}}}]}}]}})",
			name,
			text,
			reward
		);
		std::string canonical, error;
		return hs::quests::data::Canonicalize(json, canonical, error) ? canonical : "bad test quest: " + error;
	}

	static hs::content::ApplyInput QuestInput(hs::content::ApplyKind kind, bool feed_loaded = true)
	{
		hs::content::ApplyInput in;
		in.kind        = kind;
		in.who         = "Tester";
		in.feed_loaded = feed_loaded;
		in.new_set_id  = kSet;
		return in;
	}

	// Registers domain 22 over `db` for one test; unregisters it and puts the SQL store back at the end.
	struct QuestDomain {
		explicit QuestDomain(QuestDb& db)
		{
			hs::content::FreezeDomainHandlers(false);
			hs::quests::data::SetPublishStoreFactory([&db](Database&) { return std::make_unique<QuestPublish>(db); });
			std::string error;
			ok = hs::quests::data::RegisterQuestDataDomain(&error);
		}
		~QuestDomain()
		{
			hs::content::UnregisterDomainHandler(hs::content::kDomainQuests);
			hs::quests::data::SetPublishStoreFactory({});
		}
		bool ok = false;
	};

	static std::string QuestStatus(QuestDb& db)
	{
		std::string out;
		hs::content::HandlerStatus(db.Db(), db.journal, out);
		return out;
	}

	// The published row of a live quest matches its draft and the journal.
	static bool PublishedMatches(QuestDb& db, const std::string& name)
	{
		namespace c = hs::content;
		const auto p = db.published.find(name);
		const auto j = db.journal.rows.find({c::kDomainQuests, name});
		const auto d = db.drafts.find(name);
		if (p == db.published.end() || j == db.journal.rows.end() || d == db.drafts.end() || p->second.deleted) {
			return false;
		}
		const auto compiled = hs::quests::data::Compile(d->second);
		return p->second.json_hash == j->second.hash && p->second.json_hash == c::Hash(d->second) &&
			p->second.body == compiled.body && p->second.hash == c::Hash(compiled.body) &&
			p->second.has_say && p->second.has_trade;
	}

	// Rows hashed, planned and journaled, never in a body; a version that changed only quests gives clients an
	// empty delta; the published table is written in the journal's transaction.
	void QuestDomainTest()
	{
		namespace c = hs::content;
		using Kind  = c::ApplyKind;
		QuestDb db;
		db.fed = Source();
		db.drafts["qeynos/Guard"]   = QuestJson("qeynos/Guard", "Move along.");
		db.drafts["qeynos/Captain"] = QuestJson("qeynos/Captain", "Report!");
		QuestDomain domain(db);
		TEST_ASSERT(domain.ok);
		TEST_ASSERT(c::FindDomainHandler(c::kDomainQuests) != nullptr);

		auto v1 = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(v1.ok && v1.changed);
		TEST_ASSERT_EQUALS(v1.next.version, static_cast<uint32>(1));
		TEST_ASSERT(v1.next.rows.count({c::kDomainQuests, "qeynos/Guard"}));
		TEST_ASSERT_EQUALS(v1.next.rows.at({c::kDomainQuests, "qeynos/Guard"}).hash, c::Hash(db.drafts["qeynos/Guard"]));
		TEST_ASSERT(v1.next.rows.at({c::kDomainQuests, "qeynos/Guard"}).payload.empty()); // hashed: no payload
		TEST_ASSERT(v1.changes.domains & c::DomainBit(c::kDomainQuests));
		TEST_ASSERT(PublishedMatches(db, "qeynos/Guard"));
		TEST_ASSERT(PublishedMatches(db, "qeynos/Captain"));
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Guard").version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(db.writes_outside, 0);
		TEST_ASSERT(hs::quests::data::ApplySummary(v1.changes) == "; 2 quests changed");

		// never in a transfer body, full or delta, and not counted in its size
		auto with_quests = Source();
		auto feed_only   = Source();
		size_t quest_records = 0;
		for (const auto& r : Decode(c::BuildBody(v1.next, 0)).records) {
			quest_records += r.domain == c::kDomainQuests ? 1 : 0;
		}
		TEST_ASSERT_EQUALS(quest_records, static_cast<size_t>(0));
		c::State plain;
		c::Changes plain_changes;
		std::string error;
		TEST_ASSERT(c::Plan({}, feed_only, kSet, plain, plain_changes, error));
		TEST_ASSERT(c::BuildBody(v1.next, 0) == c::BuildBody(plain, 0));

		// a version changing only a quest: the version moves, clients get an empty delta
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along, citizen.");
		auto v2 = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(v2.ok && v2.changed);
		TEST_ASSERT_EQUALS(v2.next.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(v2.changes.keys.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(v2.changes.domains, c::DomainBit(c::kDomainQuests));
		const auto delta = Decode(c::BuildBody(v2.next, 1));
		TEST_ASSERT(delta.records.empty());
		TEST_ASSERT_EQUALS(delta.to, static_cast<uint32>(2));
		TEST_ASSERT(PublishedMatches(db, "qeynos/Guard"));
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Guard").version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Captain").version, static_cast<uint32>(1)); // not rewritten
		TEST_ASSERT(hs::quests::data::ApplySummary(v2.changes) == "; 1 quest changed");

		// nothing new: no version, nothing written
		const int writes = db.published_writes;
		auto same = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(same.ok && !same.changed);
		TEST_ASSERT_EQUALS(same.next.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(db.published_writes, writes);

		// the write fails: the journal rolls back with it
		db.drafts["qeynos/Captain"] = QuestJson("qeynos/Captain", "Report at once!");
		db.fail_write = true;
		const auto journal_before   = db.journal.version;
		const auto published_before = db.published;
		auto failed = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(!failed.ok);
		TEST_ASSERT(failed.error.find("Lock wait timeout") != std::string::npos);
		TEST_ASSERT_EQUALS(db.journal.version, journal_before);
		TEST_ASSERT(db.journal.rows.at({c::kDomainQuests, "qeynos/Captain"}).hash != c::Hash(db.drafts["qeynos/Captain"]));
		TEST_ASSERT(db.published.at("qeynos/Captain").body == published_before.at("qeynos/Captain").body);
		db.fail_write = false;

		// the audit row fails after the published write: that write rolls back too
		const auto saved_sink = c::GetAuditSink();
		c::SetAuditSink([](Database&, const c::AppliedVersion&, std::string& why) {
			why = "hs_audit_log is full";
			return false;
		});
		auto unaudited = c::RunApply(db, QuestInput(Kind::Apply));
		c::SetAuditSink(saved_sink);
		TEST_ASSERT(!unaudited.ok);
		TEST_ASSERT_EQUALS(db.journal.version, journal_before);
		TEST_ASSERT(db.published.at("qeynos/Captain").body == published_before.at("qeynos/Captain").body);

		// and then it goes through
		auto v3 = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(v3.ok && v3.changed);
		TEST_ASSERT(PublishedMatches(db, "qeynos/Captain"));
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Captain").version, v3.next.version);

		// a deleted draft: a journal tombstone and a published one at the new version
		db.drafts.erase("qeynos/Captain");
		auto v4 = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(v4.ok && v4.changed);
		TEST_ASSERT(v4.next.rows.at({c::kDomainQuests, "qeynos/Captain"}).deleted);
		TEST_ASSERT(db.published.at("qeynos/Captain").deleted);
		TEST_ASSERT(db.published.at("qeynos/Captain").body.empty());
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Captain").version, v4.next.version);
		TEST_ASSERT(db.resend.empty()); // never marked resend
		(void) with_quests;
	}

	// A fresh set rewrites every published row at the set's first version; a live row of no quest is tombstoned.
	void QuestFreshSetTest()
	{
		namespace c = hs::content;
		using Kind  = c::ApplyKind;
		QuestDb db;
		db.fed = Source();
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along.");
		QuestDomain domain(db);
		TEST_ASSERT(domain.ok);
		for (int i = 0; i < 3; ++i) {
			db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along " + std::to_string(i));
			TEST_ASSERT(c::RunApply(db, QuestInput(Kind::Apply)).ok);
		}
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Guard").version, static_cast<uint32>(3));
		db.published["old/Ghost"] = db.published.at("qeynos/Guard");

		db.journal = {}; // the journal is gone: a new set
		auto in    = QuestInput(Kind::Apply);
		in.new_set_id = kSet + 1;
		auto fresh = c::RunApply(db, in);
		TEST_ASSERT(fresh.ok && fresh.changed && fresh.changes.fresh);
		TEST_ASSERT_EQUALS(fresh.next.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Guard").version, static_cast<uint32>(1));
		TEST_ASSERT(PublishedMatches(db, "qeynos/Guard"));
		TEST_ASSERT(db.published.at("old/Ghost").deleted);
	}

	// An invalid quest refuses the whole apply: nothing journaled, nothing published, a fed edit with it neither.
	void QuestInvalidTest()
	{
		namespace c = hs::content;
		using Kind  = c::ApplyKind;
		QuestDb db;
		db.fed = Source();
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along.");
		QuestDomain domain(db);
		TEST_ASSERT(domain.ok);
		auto v1 = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(v1.ok);
		const auto journal   = db.journal;
		const auto published = db.published;

		// a reward that does not exist, together with a string edit
		db.missing_items.insert(999999);
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Take this.", 999999);
		db.fed[0]                 = c::StringRow(6, 40, "Burns the target badly.");
		for (const auto kind : {Kind::Check, Kind::Apply}) {
			auto out = c::RunApply(db, QuestInput(kind));
			TEST_ASSERT(!out.ok);
			TEST_ASSERT(out.error.find("qeynos/Guard") != std::string::npos);
			TEST_ASSERT(out.error.find("999999") != std::string::npos);
			TEST_ASSERT(!out.problems.empty());
		}
		TEST_ASSERT_EQUALS(db.journal.version, journal.version);
		TEST_ASSERT_EQUALS(db.journal.rows.size(), journal.rows.size());
		for (const auto& [key, row] : journal.rows) {
			const auto it = db.journal.rows.find(key);
			TEST_ASSERT(it != db.journal.rows.end() && it->second.hash == row.hash && it->second.version == row.version);
		}
		TEST_ASSERT(db.published.at("qeynos/Guard").body == published.at("qeynos/Guard").body);

		// an item this apply deletes is missing for an unchanged quest too
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along.");
		db.missing_items          = {10070};
		auto gone = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(!gone.ok);
		TEST_ASSERT(gone.error.find("10070") != std::string::npos);
		db.missing_items.clear();

		// draft rows that make no document: read still succeeds, validate refuses
		db.broken["qeynos/Broken"] = "hs_quest_action rule 7 seq 1: args is not a JSON object of arguments";
		auto broken = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(!broken.ok);
		TEST_ASSERT(broken.error.find("qeynos/Broken") != std::string::npos);
		TEST_ASSERT(broken.error.find("no document") != std::string::npos);
		TEST_ASSERT_EQUALS(db.journal.version, journal.version);
		TEST_ASSERT(!db.published.count("qeynos/Broken"));
		db.broken.clear();

		// fixed: the string edit and the quest go out together
		auto fixed = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(fixed.ok && fixed.changed);
		TEST_ASSERT(fixed.changes.domains & c::DomainBit(c::kDomainStrings));
	}

	// An invalid quest at boot: clients still get the last applied version (feed active, version unchanged).
	void QuestBootTest()
	{
		namespace c = hs::content;
		using Kind  = c::ApplyKind;
		QuestDb db;
		db.fed = Source();
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along.");
		QuestDomain domain(db);
		TEST_ASSERT(domain.ok);
		TEST_ASSERT(c::RunApply(db, QuestInput(Kind::Apply)).ok);
		const auto version = db.journal.version;

		db.missing_items.insert(999999);
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Take this.", 999999);
		auto boot = c::RunApply(db, QuestInput(Kind::Boot, false));
		TEST_ASSERT(!boot.ok);
		TEST_ASSERT(boot.restored.has_value());
		TEST_ASSERT_EQUALS(boot.restored->version, version);
		TEST_ASSERT(boot.restored->rows.count({c::kDomainSpells, "40"})); // the fed rows are served
		TEST_ASSERT(!boot.restored->rows.count({c::kDomainQuests, "qeynos/Guard"})); // the edited quest is withheld
		TEST_ASSERT(db.resend.empty());                                                // and never marked

		c::Feed feed;
		feed.Adopt(std::move(boot));
		TEST_ASSERT(feed.Active());
		TEST_ASSERT_EQUALS(feed.Version(), version);
		TEST_ASSERT_EQUALS(db.journal.version, version);
		TEST_ASSERT(PublishedMatches(db, "qeynos/Guard") == false); // the draft moved on; the published row did not
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Guard").json_hash, db.journal.rows.at({c::kDomainQuests, "qeynos/Guard"}).hash);

		// #content status (world gives it the served state, which lacks the withheld quest) checks the published
		// table against the journal: the published row is what the journal holds, so no drift
		const auto served_status = [&]() {
			std::string out;
			c::HandlerStatus(db.Db(), feed.GetState(), out);
			return out;
		};
		TEST_ASSERT(!feed.GetState().rows.count({c::kDomainQuests, "qeynos/Guard"}));
		auto status = served_status();
		TEST_ASSERT(status.find("Quest data: 1 published.") != std::string::npos);
		TEST_ASSERT(status.find("drift") == std::string::npos);
		// a real drift still shows: the withheld quest's published row deleted by hand is missing from the journal's
		// view
		const auto kept = db.published.at("qeynos/Guard");
		db.published.erase("qeynos/Guard");
		TEST_ASSERT(served_status().find("1 missing (qeynos/Guard)") != std::string::npos);
		db.published["qeynos/Guard"] = kept;

		// and status agrees with the next apply: the draft put back, it has nothing to do (no row deleted)
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along.");
		auto next = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(next.ok && !next.changed);
		TEST_ASSERT(!db.published.at("qeynos/Guard").deleted);
		TEST_ASSERT(PublishedMatches(db, "qeynos/Guard"));
	}

	// Drift: a truncated, hand-edited or stale hs_quest_published shows in #content status and is repaired by the
	// next apply with no draft change; the version moves with bit 22 in its mask.
	void QuestDriftTest()
	{
		namespace c  = hs::content;
		namespace qd = hs::quests::data;
		using Kind   = c::ApplyKind;
		QuestDb db;
		db.fed = Source();
		db.drafts["qeynos/Guard"]   = QuestJson("qeynos/Guard", "Move along.");
		db.drafts["qeynos/Captain"] = QuestJson("qeynos/Captain", "Report!");
		QuestDomain domain(db);
		TEST_ASSERT(domain.ok);
		TEST_ASSERT(c::RunApply(db, QuestInput(Kind::Apply)).ok);
		auto status = QuestStatus(db);
		TEST_ASSERT(status.find("Quest data: 2 published.") != std::string::npos);
		TEST_ASSERT(status.find("drift") == std::string::npos);

		const auto repair = [&](uint32 expect_version) {
			auto out = c::RunApply(db, QuestInput(Kind::Apply));
			TEST_ASSERT(out.ok && out.changed);
			TEST_ASSERT_EQUALS(out.next.version, expect_version);
			TEST_ASSERT(out.changes.keys.empty());
			TEST_ASSERT_EQUALS(out.changes.domains, c::DomainBit(c::kDomainQuests));
			TEST_ASSERT(qd::ApplySummary(out.changes).find("repaired") != std::string::npos);
			TEST_ASSERT(PublishedMatches(db, "qeynos/Guard"));
			TEST_ASSERT(PublishedMatches(db, "qeynos/Captain"));
			TEST_ASSERT(QuestStatus(db).find("drift") == std::string::npos);
		};

		// truncated
		db.published.clear();
		status = QuestStatus(db);
		TEST_ASSERT(status.find("Quest data drift: 2 rows") != std::string::npos);
		TEST_ASSERT(status.find("2 missing (qeynos/Captain, qeynos/Guard)") != std::string::npos);
		// a check sees it too, and writes nothing
		auto check = c::RunApply(db, QuestInput(Kind::Check));
		TEST_ASSERT(check.ok && check.changed);
		TEST_ASSERT(db.published.empty());
		repair(2);
		TEST_ASSERT_EQUALS(db.published.at("qeynos/Guard").version, static_cast<uint32>(2));

		// a body edited by hand (its hash left alone): status reads no bodies (world's main loop), the apply finds it
		db.published.at("qeynos/Guard").body += " ";
		TEST_ASSERT(QuestStatus(db).find("drift") == std::string::npos);
		repair(3);

		// a body and its hash edited together: only the compiler knows
		auto& edited = db.published.at("qeynos/Captain");
		edited.body  = "return {}";
		edited.hash  = c::Hash(edited.body);
		repair(4);

		// another JSON hash, and a tombstone over a live quest
		db.published.at("qeynos/Guard").json_hash ^= 1;
		db.published.at("qeynos/Captain").deleted = true;
		status = QuestStatus(db);
		TEST_ASSERT(status.find("1 missing (qeynos/Captain)") != std::string::npos);
		TEST_ASSERT(status.find("1 differing (qeynos/Guard)") != std::string::npos);
		repair(5);

		// a live row of no quest
		db.published["qeynos/Ghost"] = db.published.at("qeynos/Guard");
		TEST_ASSERT(QuestStatus(db).find("1 not deleted (qeynos/Ghost)") != std::string::npos);
		repair(6);
		TEST_ASSERT(db.published.at("qeynos/Ghost").deleted);

		// flags and hooks edited by hand: only the compiler knows, and the apply repairs them on its own
		db.published.at("qeynos/Guard").has_trade = false;
		repair(7);
		db.published.at("qeynos/Captain").has_say = false;
		repair(8);
		db.published.at("qeynos/Guard").hooks = "on_death";
		repair(9);

		// repaired: the next apply has nothing to do
		auto quiet = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(quiet.ok && !quiet.changed);

		// the pure parts
		qd::ExpectedMap expected;
		expected["a"].json_hash = 1;
		qd::PublishedMap published;
		published["a"].json_hash = 1;
		published["a"].hash      = c::Hash("");
		TEST_ASSERT_EQUALS(qd::FindDrift(expected, published).Count(), static_cast<size_t>(0));
		expected["a"].body_hash = 7; // the compiler makes another body
		TEST_ASSERT_EQUALS(qd::FindDrift(expected, published).differ.size(), static_cast<size_t>(1));
		expected["a"].body_hash = c::Hash("");
		TEST_ASSERT_EQUALS(qd::FindDrift(expected, published).Count(), static_cast<size_t>(0));
		expected["a"].has_trade = true; // the compiler finds trade rules the row lacks
		TEST_ASSERT_EQUALS(qd::FindDrift(expected, published).differ.size(), static_cast<size_t>(1));
		expected["a"].has_trade = false;
		expected["a"].hooks     = "on_spawn";
		TEST_ASSERT_EQUALS(qd::FindDrift(expected, published).differ.size(), static_cast<size_t>(1));
		expected["a"].hooks = "";
		published["a"].body = "edited"; // a body that is not its hash: only when the bodies were read
		TEST_ASSERT_EQUALS(qd::FindDrift(expected, published).differ.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(qd::FindDrift(expected, published, false).Count(), static_cast<size_t>(0));
		TEST_ASSERT(qd::BrokenRow("a", "why").hash != c::Hash("why"));
	}
	// A drift repair another process journaled (hs-control's publish) moves no journal row: world's adopt of it, and
	// a world apply that catches up with it, still give zones domain 22 in the mask.
	void QuestMovedTest()
	{
		namespace c = hs::content;
		using Kind  = c::ApplyKind;
		const auto bit = c::DomainBit(c::kDomainQuests);
		QuestDb db;
		db.fed = Source();
		db.drafts["qeynos/Guard"] = QuestJson("qeynos/Guard", "Move along.");
		QuestDomain domain(db);
		TEST_ASSERT(domain.ok);

		c::Feed feed;
		auto    v1 = c::RunApply(db, QuestInput(Kind::Apply));
		TEST_ASSERT(v1.ok && v1.changed);
		TEST_ASSERT(feed.Adopt(std::move(v1)).ok);
		TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(c::HandlerMovedSince(db.Db(), 1), static_cast<uint32>(0));

		// "hs-control" repairs a hand-edited body at version 2; world serves 1
		db.published.at("qeynos/Guard").body += " ";
		auto v2 = c::RunApply(db, QuestInput(Kind::Publish));
		TEST_ASSERT(v2.ok && v2.changed);
		TEST_ASSERT_EQUALS(v2.next.version, static_cast<uint32>(2));
		TEST_ASSERT(v2.changes.keys.empty());
		TEST_ASSERT_EQUALS(c::HandlerMovedSince(db.Db(), 1), bit);
		TEST_ASSERT_EQUALS(c::HandlerMovedSince(db.Db(), 2), static_cast<uint32>(0));

		// world's adopt: no journal row above 1, bit 22 from the table
		auto in           = QuestInput(Kind::Adopt);
		in.served_set     = feed.SetId();
		in.served_version = feed.Version();
		auto adopt        = c::RunApply(db, in);
		TEST_ASSERT(adopt.ok && adopt.changed);
		TEST_ASSERT(adopt.changes.keys.empty());
		TEST_ASSERT(adopt.changes.domains & bit);

		// or world's own apply finds nothing to do and catches up with version 2: bit 22 still
		in                = QuestInput(Kind::Apply);
		in.served_set     = feed.SetId();
		in.served_version = feed.Version();
		auto apply        = c::RunApply(db, in);
		TEST_ASSERT(apply.ok && !apply.changed);
		TEST_ASSERT_EQUALS(apply.moved_domains, bit);
		auto served = feed.Adopt(std::move(apply));
		TEST_ASSERT(served.ok && served.changed);
		TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(2));
		TEST_ASSERT(served.changes.keys.empty());
		TEST_ASSERT(served.changes.domains & bit);
	}
};
