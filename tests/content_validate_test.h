#pragma once

// Slice R3b of the content registry (docs/server/content-registry.md section 6): the item columns and their
// kinds, the client's wire limits, the item and spell rules, retirements, and the legacy rows that only warn. Unit
// tests have no database: RunApply runs against ValidateStore, a content database in memory.

#include "common/content_apply.h"
#include "common/content_build.h"
#include "common/content_feed.h"
#include "common/content_validate.h"
#include "common/database.h"
#include "common/patches/rof2.h"
#include "common/repositories/items_repository.h"
#include "common/spdat.h"
#include "common/strings.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef HS_TEST_FIXTURES
#define HS_TEST_FIXTURES "tests/fixtures"
#endif

class ContentValidateTest : public Test::Suite {
public:
	ContentValidateTest()
	{
		TEST_ADD(ContentValidateTest::ItemColumnsTest);
		TEST_ADD(ContentValidateTest::ItemColumnKindsTest);
		TEST_ADD(ContentValidateTest::ItemWireTest);
		TEST_ADD(ContentValidateTest::ItemValidateTest);
		TEST_ADD(ContentValidateTest::SpellValidateTest);
		TEST_ADD(ContentValidateTest::RetireReferenceTest);
		TEST_ADD(ContentValidateTest::BaselineWarnTest);
		TEST_ADD(ContentValidateTest::ReadFailureTest);
		TEST_ADD(ContentValidateTest::ReferenceSqlTest);
	}

private:
	using Items   = ItemsRepository::Items;
	using Rows    = hs::content::Rows;
	using State   = hs::content::State;
	using Kind    = hs::content::ApplyKind;
	using RowClass = hs::content::RowClass;

	static constexpr uint64 kSet = 0x5566778899aabbccull;

	// ---- helpers ----

	static Items Item(int32 id, const std::string& name = "Test Item")
	{
		auto e = ItemsRepository::NewEntity();
		e.id   = id;
		e.Name = name;
		return e;
	}

	static std::string Bytes(const Items& row, const hs::content::ItemBuildRules& rules = {})
	{
		EQ::ItemData                      rec{};
		std::vector<hs::content::Problem> problems;
		hs::content::BuildItem(row, rules, hs::content::Strictness::kLegacy, rec, problems);
		return std::string(reinterpret_cast<const char*>(&rec), sizeof(rec));
	}

	static std::set<std::string> Columns(const hs::content::Findings& f, bool errors)
	{
		std::set<std::string> out;
		for (const auto& x : f) {
			if (x.error == errors) {
				out.insert(x.column);
			}
		}
		return out;
	}

	static size_t ErrorCount(const hs::content::Findings& f)
	{
		return static_cast<size_t>(std::count_if(f.begin(), f.end(), [](const auto& x) { return x.error; }));
	}

	static bool Mentions(const std::vector<std::string>& lines, const std::string& text)
	{
		return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; });
	}

	// A spell payload: 237 fields, id and name, the rest 0, then the fields given (by field number).
	static std::string SpellPayload(uint32 id, const std::map<int, std::string>& set = {})
	{
		std::vector<std::string> f(hs::content::kSpellLineFields, "0");
		f[0] = std::to_string(id);
		f[1] = "Spell " + std::to_string(id);
		for (const auto& [i, v] : set) {
			f[i] = v;
		}
		return Strings::Implode("^", f);
	}

	static hs::content::Row Spell(uint32 id, const std::map<int, std::string>& set = {})
	{
		return hs::content::SpellRow(id, SpellPayload(id, set));
	}

	// The row as SQL would hash it: the built columns' text.
	static uint64 ItemHash(const Items& row)
	{
		std::string text;
		for (const auto& c : hs::content::ItemColumnKinds()) {
			text += hs::content::FindItemColumn(c.name)->text(row);
			text += '\x1f';
		}
		return hs::content::Hash(text);
	}

	// Reads tests/fixtures/items_peq_sample.sql: the column list, then one tuple per line.
	static bool ReadFixture(std::vector<Items>& out, std::string& error)
	{
		std::ifstream in(std::string(HS_TEST_FIXTURES) + "/items_peq_sample.sql", std::ios::binary);
		if (!in) {
			error = "tests/fixtures/items_peq_sample.sql not found";
			return false;
		}
		std::vector<const hs::content::ItemColumnAccess*> columns;
		std::string                                       line;
		while (std::getline(in, line)) {
			if (line.rfind("INSERT INTO", 0) == 0) {
				const auto open  = line.find('(');
				const auto close = line.find(')', open);
				for (auto name : Strings::Split(line.substr(open + 1, close - open - 1), ',')) {
					name = Strings::Trim(name);
					name.erase(std::remove(name.begin(), name.end(), '`'), name.end());
					columns.push_back(hs::content::FindItemColumn(name));
					if (!columns.back()) {
						error = "unknown column " + name;
						return false;
					}
				}
				continue;
			}
			if (line.empty() || line[0] != '(') {
				continue;
			}
			std::vector<std::string> values;
			size_t                   i = 1;
			while (i < line.size()) {
				std::string v;
				if (line[i] == '\'') {
					++i;
					while (i < line.size() && line[i] != '\'') {
						if (line[i] == '\\' && i + 1 < line.size()) {
							const char n = line[i + 1];
							v += n == 'n' ? '\n' : n == 'r' ? '\r' : n == '0' ? '\0' : n;
							i += 2;
							continue;
						}
						v += line[i++];
					}
					++i; // the closing quote
				}
				else {
					while (i < line.size() && line[i] != ',' && line[i] != ')') {
						v += line[i++];
					}
					if (v == "NULL") {
						v.clear();
					}
				}
				values.push_back(v);
				if (i >= line.size() || line[i] == ')') {
					break;
				}
				++i; // the comma
			}
			if (values.size() != columns.size()) {
				error = "a fixture row has " + std::to_string(values.size()) + " values";
				return false;
			}
			auto e = ItemsRepository::NewEntity();
			for (size_t c = 0; c < columns.size(); ++c) {
				columns[c]->set(e, values[c]);
			}
			out.push_back(e);
		}
		return true;
	}

	// A content database in memory with items, damage shields and the reference tables.
	class ValidateStore : public hs::content::ApplyStore {
	public:
		State                                 journal;
		Rows                                  source;       // the feed's domains
		std::map<uint32, Items>               items;        // the items table
		std::vector<uint32>                   damage_shields;
		std::vector<hs::content::Reference>   references;   // what the reference tables hold
		int                                   item_reads = 0;

		Database& Db() override { return m_db; }
		bool EnsureTables(std::string&) override { return true; }
		bool BeginRead(std::string&) override { return true; }
		void EndRead() override {}
		bool ReadJournal(State& j, std::string&) override
		{
			j = journal;
			return true;
		}
		bool ReadSource(Rows& rows, std::string&) override
		{
			rows = source;
			return true;
		}
		bool Begin(std::string&) override { return true; }
		bool Commit(std::string&) override { return true; }
		void Rollback() override {}
		bool WriteJournalBody(const State& next, const hs::content::Changes& changes, std::string&, hs::content::ApplyContext*) override
		{
			if (changes.fresh) {
				journal.rows.clear();
			}
			for (const auto& key : changes.keys) {
				auto s    = next.rows.at(key);
				s.payload.clear();
				journal.rows[key] = s;
			}
			journal.set_id  = next.set_id;
			journal.version = next.version;
			return true;
		}
		bool MarkResend(const std::vector<hs::content::RowKey>&, std::string&) override { return true; }
		int  Lock(uint32, std::string&) override { return 1; }
		void Unlock() override {}

		bool fail_server_rows = false; // the hash read fails
		bool fail_item_ids    = false; // SELECT id FROM items fails

		bool ReadServerRows(Rows& rows, std::string& error) override
		{
			if (fail_server_rows) {
				error = "items could not be hashed: Lock wait timeout exceeded";
				return false;
			}
			for (const auto& [id, row] : items) {
				rows.push_back(hs::content::HashedRow(hs::content::kDomainItems, std::to_string(id), ItemHash(row)));
			}
			for (const auto id : damage_shields) {
				rows.push_back(hs::content::HashedRow(hs::content::kDomainSpellServer, std::to_string(id), id));
			}
			return true;
		}
		int ReadItemIds(std::vector<uint32>& ids, std::string& error) override
		{
			if (fail_item_ids) {
				error = "items could not be read: Lock wait timeout exceeded";
				return -1;
			}
			for (const auto& [id, row] : items) {
				ids.push_back(id);
			}
			return 1;
		}
		bool ReadItems(const std::vector<uint32>& ids, const std::function<void(const Items&)>& each, std::string& error) override
		{
			for (const auto id : ids) {
				const auto it = items.find(id);
				if (it == items.end()) {
					error = "items could not be read";
					return false;
				}
				++item_reads;
				each(it->second);
			}
			return true;
		}
		bool ReadReferences(uint8 domain, const std::vector<uint32>& ids, std::vector<hs::content::Reference>& out, std::string&) override
		{
			for (const auto& r : references) {
				if (r.domain == domain && std::find(ids.begin(), ids.end(), r.id) != ids.end()) {
					out.push_back(r);
				}
			}
			return true;
		}

	private:
		Database m_db; // never connected
	};

	static hs::content::ApplyInput Input(Kind kind)
	{
		hs::content::ApplyInput in;
		in.kind        = kind;
		in.who         = "Tester";
		in.feed_loaded = true;
		in.new_set_id  = kSet;
		return in;
	}

	// ---- tests ----

	// kItemBuiltColumns is exactly what BuildItem reads: changing a listed column moves the built bytes or the
	// validation result; changing any other column moves neither (so touching it makes no version).
	void ItemColumnsTest()
	{
		namespace c = hs::content;
		const auto built = c::ItemBuiltColumns();
		TEST_ASSERT_EQUALS(built.size(), c::ItemColumnKinds().size());
		TEST_ASSERT_EQUALS(c::ItemColumnAccessors().size(), ItemsRepository::Columns().size());
		std::set<std::string> seen;
		for (const auto& name : built) {
			TEST_ASSERT(c::FindItemColumn(name) != nullptr);
			TEST_ASSERT(seen.insert(name).second);
		}

		const auto base       = Item(5000);
		const auto base_bytes = Bytes(base);
		c::Findings base_findings;
		c::CheckItemColumns(base, true, base_findings);

		size_t listed = 0, unlisted = 0;
		for (const auto& a : c::ItemColumnAccessors()) {
			auto row = base;
			if (a.type == c::ItemColumnType::kText) {
				const auto& kinds  = c::ItemColumnKinds();
				const auto  kind   = std::find_if(kinds.begin(), kinds.end(), [&](const c::ItemColumn& k) {
                    return std::string(k.name) == a.name;
                });
				const bool  parsed = kind != kinds.end() && kind->checked_as == c::ColumnKind::kParsed;
				a.set(row, parsed ? "5" : a.text(row) + "x");
			}
			else if (a.type == c::ItemColumnType::kReal) {
				a.set(row, "1.5");
			}
			else {
				a.set(row, std::to_string(a.number(row) + 1));
			}

			c::Findings findings;
			c::CheckItemColumns(row, true, findings);
			const bool moved = Bytes(row) != base_bytes || findings.size() != base_findings.size();
			if (seen.count(a.name)) {
				++listed;
				if (!moved) {
					fprintf(stderr, "ItemColumnsTest: listed column %s changes nothing\n", a.name);
				}
				TEST_ASSERT(moved);
			}
			else {
				++unlisted;
				if (Bytes(row) != base_bytes) {
					fprintf(stderr, "ItemColumnsTest: unlisted column %s changes the record\n", a.name);
				}
				TEST_ASSERT(Bytes(row) == base_bytes);
			}
		}
		TEST_ASSERT_EQUALS(listed, built.size());
		TEST_ASSERT(unlisted > 0);

		// the SQL hash covers the listed columns and no bookkeeping column
		const auto sql = c::ItemHashSql();
		TEST_ASSERT(sql.find("CAST(`hp` AS CHAR)") != std::string::npos);
		TEST_ASSERT(sql.find("CAST(`range` AS CHAR)") != std::string::npos);
		for (const char* bookkeeping : {"`updated`", "`created`", "`serialized`", "`verified`", "`source`"}) {
			TEST_ASSERT(sql.find(bookkeeping) == std::string::npos);
		}
		TEST_ASSERT(sql.find("FROM `items`") != std::string::npos);
		TEST_ASSERT(c::DamageShieldHashSql().find("FROM `damageshieldtypes`") != std::string::npos);
		TEST_ASSERT_EQUALS(c::SqlHash("18446744073709551615"), static_cast<uint64>(18446744073709551615ull));
		TEST_ASSERT_EQUALS(c::SqlHash(nullptr), static_cast<uint64>(0));
	}

	// Stock PEQ rows through the column kinds: strict failures only on the known odd rows, and only on the column
	// that is odd; bool columns, sign-wrapped -1s and the documented transforms never fail; legacy only warns.
	void ItemColumnKindsTest()
	{
		namespace c = hs::content;
		std::vector<Items> rows;
		std::string        error;
		TEST_ASSERT(ReadFixture(rows, error));
		if (!error.empty()) {
			fprintf(stderr, "ItemColumnKindsTest: %s\n", error.c_str());
		}
		TEST_ASSERT_EQUALS(rows.size(), static_cast<size_t>(200));

		// computed from the stock table with the same rules (resists past 127, a light of 255, ...; bags hold up to
		// EQ::invbag::SLOT_COUNT, 200 since Big Bags, so stock bags of 12 to 16 slots pass). `odd` fails both
		// classes (a legacy row warns); `strict_only` fits the field's width but not its type (a negative cast time,
		// clairvoyance or material), so only a strict row refuses it and a legacy row keeps it without a warning.
		const std::map<int, std::set<std::string>> odd = {
			{29872, {"light"}},
			{93624, {"dr"}}, {99990, {"stacksize"}}, {146376, {"cr", "dr"}}, {148590, {"bardtype"}},
			{148592, {"bardtype"}}, {148593, {"bardtype"}}, {159966, {"dr"}},
		};
		const std::map<int, std::set<std::string>> strict_only = {
			{41525, {"material"}}, {51612, {"casttime"}}, {51613, {"casttime"}}, {81104, {"material"}},
			{89649, {"casttime"}}, {94957, {"clairvoyance"}}, {132805, {"clairvoyance"}}, {133146, {"clairvoyance"}},
			{148590, {"clairvoyance"}}, {148592, {"clairvoyance"}}, {148593, {"clairvoyance"}},
		};
		size_t skillmod_wrapped = 0, bool_odd = 0, parsed_empty = 0;
		for (const auto& row : rows) {
			c::Findings strict;
			c::CheckItemColumns(row, true, strict);
			const auto it       = odd.find(row.id);
			const auto expected = it == odd.end() ? std::set<std::string>{} : it->second;
			auto       strict_expected = expected;
			if (const auto s = strict_only.find(row.id); s != strict_only.end()) {
				strict_expected.insert(s->second.begin(), s->second.end());
			}
			if (Columns(strict, true) != strict_expected) {
				for (const auto& f : strict) {
					fprintf(stderr, "ItemColumnKindsTest: %s\n", f.Text().c_str());
				}
			}
			TEST_ASSERT(Columns(strict, true) == strict_expected);

			c::Findings legacy;
			c::CheckItemColumns(row, false, legacy);
			TEST_ASSERT_EQUALS(ErrorCount(legacy), static_cast<size_t>(0));
			TEST_ASSERT(Columns(legacy, false) == expected);

			skillmod_wrapped += row.skillmodtype == -1;
			bool_odd += row.norent == 255 || row.placeable != 0;
			parsed_empty += row.combateffects.empty();
		}
		// the fixture covers what it is for
		TEST_ASSERT(skillmod_wrapped >= 10);
		TEST_ASSERT(bool_odd >= 3);
		TEST_ASSERT(parsed_empty >= 5);
		std::set<c::ColumnKind> kinds;
		for (const auto& k : c::ItemColumnKinds()) {
			kinds.insert(k.kind);
			kinds.insert(k.checked_as);
		}
		TEST_ASSERT_EQUALS(kinds.size(), static_cast<size_t>(7));

		// a legacy row is still built exactly as before: clamped and cut, no matter what was found
		auto bag = std::find_if(rows.begin(), rows.end(), [](const Items& r) { return r.id == 17207; });
		TEST_ASSERT(bag != rows.end());
		bag->bagslots = EQ::invbag::SLOT_COUNT + 50;
		EQ::ItemData                rec{};
		std::vector<c::Problem>     problems;
		c::BuildItem(*bag, {}, c::Strictness::kLegacy, rec, problems);
		TEST_ASSERT_EQUALS(static_cast<int>(rec.BagSlots), static_cast<int>(EQ::invbag::SLOT_COUNT));
	}

	// RoF2::ItemWireLimits: one past each narrowing member's range is refused, its edge passes; every field
	// SerializeItem writes has an entry, and every entry is written.
	void ItemWireTest()
	{
		namespace c = hs::content;
		size_t narrowing = 0;
		for (const auto& l : RoF2::ItemWireLimits()) {
			if (!l.get) {
				TEST_ASSERT(l.set == nullptr);
				continue;
			}
			TEST_ASSERT(l.set != nullptr);
			if (l.wire_bits >= l.field_bits) {
				EQ::ItemData rec{};
				l.set(rec, 0, -1);
				c::Findings f;
				c::CheckItemWire(rec, 1, true, f);
				TEST_ASSERT(f.empty()); // widening, or a sign change: nothing lost
				continue;
			}
			++narrowing;
			const long long high = (1ll << l.wire_bits) - 1;
			for (int n = 0; n < l.count; ++n) {
				EQ::ItemData rec{};
				l.set(rec, n, high);
				c::Findings ok;
				c::CheckItemWire(rec, 1, true, ok);
				TEST_ASSERT(ok.empty());

				l.set(rec, n, high + 1);
				c::Findings strict;
				c::CheckItemWire(rec, 1, true, strict);
				TEST_ASSERT_EQUALS(strict.size(), static_cast<size_t>(1));
				if (!strict.empty()) {
					TEST_ASSERT(strict[0].error);
					TEST_ASSERT(strict[0].column.find(l.field) == 0);
				}
				c::Findings legacy;
				c::CheckItemWire(rec, 1, false, legacy);
				TEST_ASSERT_EQUALS(legacy.size(), static_cast<size_t>(1));
				TEST_ASSERT_EQUALS(ErrorCount(legacy), static_cast<size_t>(0));
			}
		}
		TEST_ASSERT(narrowing >= 2); // BookType into a byte, SkillModType through an int8

		// a -1 kept in a wider unsigned field (booktype -1 is 4294967295) is still -1 in the byte
		EQ::ItemData rec{};
		rec.BookType     = static_cast<uint32>(-1);
		rec.SkillModType = static_cast<uint32>(-1);
		c::Findings f;
		c::CheckItemWire(rec, 1, true, f);
		TEST_ASSERT(f.empty());
		rec.BookType = 300;
		c::CheckItemWire(rec, 1, true, f);
		TEST_ASSERT_EQUALS(f.size(), static_cast<size_t>(1));

		// the lint: SerializeItem's item->Field uses against the table
		std::ifstream in(std::string(HS_TEST_FIXTURES) + "/../../common/patches/rof2.cpp", std::ios::binary);
		TEST_ASSERT(static_cast<bool>(in));
		std::stringstream ss;
		ss << in.rdbuf();
		const auto source = ss.str();
		const auto start  = source.find("\tvoid SerializeItem(EQ::OutBuffer& ob, const EQ::ItemInstance *inst, int16 slot_id_in");
		TEST_ASSERT(start != std::string::npos);
		const auto end  = source.find("\n\t}\n", start);
		const auto body = source.substr(start, end - start);

		std::set<std::string> table;
		for (const auto& l : RoF2::ItemWireLimits()) {
			table.insert(l.field);
		}
		std::set<std::string> used;
		const std::regex      use(R"(item->([A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z_][A-Za-z0-9_]*)?))");
		for (auto it = std::sregex_iterator(body.begin(), body.end(), use); it != std::sregex_iterator(); ++it) {
			used.insert((*it)[1].str());
		}
		TEST_ASSERT(used.size() > 100);
		for (const auto& field : used) {
			if (!table.count(field)) {
				fprintf(stderr, "ItemWireTest: SerializeItem writes item->%s, which RoF2::ItemWireLimits lacks\n", field.c_str());
			}
			TEST_ASSERT(table.count(field) == 1);
		}
		for (const auto& field : table) {
			if (!used.count(field)) {
				fprintf(stderr, "ItemWireTest: RoF2::ItemWireLimits lists %s, which SerializeItem does not write\n", field.c_str());
			}
			TEST_ASSERT(used.count(field) == 1);
		}
	}

	// Each rule of 6.2, pass and fail, strict and legacy.
	void ItemValidateTest()
	{
		namespace c = hs::content;
		c::NextIds next;
		next.spells      = {278, 3};
		next.items_known = true;
		EQ::ItemData served_bag{};
		served_bag.ItemClass = EQ::item::ItemClassBag;
		served_bag.BagSlots  = 8;
		c::ItemCheckContext ctx{
			c::ItemBuildRules{}, next,
			[&](uint32 id, EQ::ItemData& out) {
				if (id != 17005) {
					return false;
				}
				out = served_bag;
				return true;
			}
		};

		const auto check = [&](const Items& row, RowClass cls, c::Findings& f) { return c::CheckItem(row, cls, ctx, f); };
		const auto refused = [&](Items row, const std::string& column) {
			c::Findings strict;
			const bool  ok = check(row, RowClass::kChanged, strict);
			const auto  cols = Columns(strict, true);
			if (ok || !cols.count(column)) {
				fprintf(stderr, "ItemValidateTest: expected %s refused, got:", column.c_str());
				for (const auto& x : strict) {
					fprintf(stderr, " [%s]", x.Text().c_str());
				}
				fprintf(stderr, "\n");
			}
			c::Findings legacy;
			const bool  legacy_ok = check(row, RowClass::kBaseline, legacy);
			return !ok && cols.count(column) && legacy_ok && !legacy.empty() && ErrorCount(legacy) == 0;
		};

		// a plain item passes
		c::Findings f;
		TEST_ASSERT(check(Item(5000), RowClass::kAdded, f));
		TEST_ASSERT(f.empty());

		// id: 1 to 1,048,575
		TEST_ASSERT(refused(Item(0), "id"));
		TEST_ASSERT(refused(Item(1048576), "id"));
		f.clear();
		TEST_ASSERT(check(Item(1048575), RowClass::kAdded, f));

		// exact: delay goes into a byte
		auto row  = Item(5000);
		row.delay = 256;
		TEST_ASSERT(refused(row, "delay"));
		// a strict row fits the field's own type: -1 in a byte would serve as 255, so it is refused there; a legacy
		// row keeps it (255 in the byte, as it always was) without a warning
		const auto refused_strict_only = [&](Items r, const std::string& column) {
			c::Findings strict, legacy;
			const bool  ok = check(r, RowClass::kChanged, strict);
			return !ok && Columns(strict, true).count(column) && check(r, RowClass::kBaseline, legacy) &&
				!Columns(legacy, false).count(column);
		};
		for (const auto set : {+[](Items& r) { r.delay = -1; }, +[](Items& r) { r.reqlevel = -1; },
		                       +[](Items& r) { r.size = -1; }, +[](Items& r) { r.clairvoyance = -25; },
		                       +[](Items& r) { r.casttime = -1500; }, +[](Items& r) { r.skillmodtype = -2; }}) {
			row = Item(5000);
			set(row);
			c::Findings strict;
			TEST_ASSERT(!check(row, RowClass::kChanged, strict));
			TEST_ASSERT_EQUALS(ErrorCount(strict), static_cast<size_t>(1));
		}
		row       = Item(5000);
		row.delay = -1;
		TEST_ASSERT(refused_strict_only(row, "delay"));
		row          = Item(5000);
		row.reqlevel = -1;
		TEST_ASSERT(refused_strict_only(row, "reqlevel"));
		// a documented -1 sentinel passes strict rows; a signed field takes its negatives
		row                 = Item(5000);
		row.skillmodtype    = -1;
		row.booktype        = -1;
		row.herosforgemodel = -1;
		row.hp              = -50;
		row.maxcharges      = -1;
		f.clear();
		TEST_ASSERT(check(row, RowClass::kChanged, f));
		TEST_ASSERT(f.empty());

		// clamped: a stat past 127; legacy clamps it as today
		row      = Item(5000);
		row.astr = 128;
		TEST_ASSERT(refused(row, "astr"));
		EQ::ItemData            rec{};
		std::vector<c::Problem> problems;
		c::BuildItem(row, {}, c::Strictness::kLegacy, rec, problems);
		TEST_ASSERT_EQUALS(static_cast<int>(rec.AStr), 127);

		// bagslots: 0 to EQ::invbag::SLOT_COUNT, no longer clamped for a strict row
		row          = Item(5000);
		row.bagslots = EQ::invbag::SLOT_COUNT + 1;
		TEST_ASSERT(refused(row, "bagslots"));
		row.bagslots = -1;
		TEST_ASSERT(refused(row, "bagslots"));
		row.bagslots = EQ::invbag::SLOT_COUNT;
		{
			c::Findings edge;
			TEST_ASSERT(check(row, RowClass::kChanged, edge));
			TEST_ASSERT(Columns(edge, true).empty());
		}

		// strings: the name fits its field and is not empty
		TEST_ASSERT(refused(Item(5000, std::string(64, 'n')), "Name"));
		TEST_ASSERT(refused(Item(5000, ""), "Name"));
		row         = Item(5000);
		row.idfile  = std::string(30, 'i');
		TEST_ASSERT(refused(row, "idfile"));

		// parsed: combateffects is empty or a number in -128..127
		row               = Item(5000);
		row.combateffects = "abc";
		TEST_ASSERT(refused(row, "combateffects"));
		row.combateffects = "200";
		TEST_ASSERT(refused(row, "combateffects"));
		row.combateffects = " 12"; // Strings::IsNumber says no: it would build as 0
		TEST_ASSERT(refused(row, "combateffects"));
		row.combateffects = "-12";
		f.clear();
		TEST_ASSERT(check(row, RowClass::kChanged, f));

		// bool and rule columns take any value
		row            = Item(5000);
		row.placeable  = 7;
		row.notransfer = 3;
		row.loregroup  = -1;
		f.clear();
		TEST_ASSERT(check(row, RowClass::kChanged, f));
		TEST_ASSERT(f.empty());

		// effects: 0, -1 or a live spell
		row             = Item(5000);
		row.clickeffect = 99999;
		TEST_ASSERT(refused(row, "clickeffect"));
		row.clickeffect = 278;
		row.focuseffect = -1;
		row.proceffect  = 3;
		f.clear();
		TEST_ASSERT(check(row, RowClass::kChanged, f));
		row.bardeffect = 12;
		TEST_ASSERT(refused(row, "bardeffect"));

		// the client's limits on the built record
		row          = Item(5000);
		row.booktype = 300;
		TEST_ASSERT(refused(row, "BookType"));

		// a container that was applied: it keeps its class and at least its slots
		auto bag      = Item(17005, "Backpack");
		bag.itemclass = EQ::item::ItemClassBag;
		bag.bagslots  = 10;
		f.clear();
		TEST_ASSERT(check(bag, RowClass::kChanged, f));
		bag.bagslots = 6;
		f.clear();
		TEST_ASSERT(!check(bag, RowClass::kChanged, f));
		TEST_ASSERT(Columns(f, true).count("bagslots"));
		bag.bagslots  = 8;
		bag.itemclass = 0;
		f.clear();
		TEST_ASSERT(!check(bag, RowClass::kChanged, f));
		TEST_ASSERT(Columns(f, true).count("itemclass"));
		// not applied before (added): no container rule
		bag.bagslots = 2;
		bag.itemclass = EQ::item::ItemClassBag;
		f.clear();
		TEST_ASSERT(check(Item(17006, "New Bag"), RowClass::kAdded, f));
		f.clear();
		auto other      = bag;
		other.id        = 17006;
		TEST_ASSERT(check(other, RowClass::kAdded, f));

		// the text of a finding names domain, key and column
		f.clear();
		row             = Item(1001);
		row.clickeffect = 44999;
		check(row, RowClass::kChanged, f);
		TEST_ASSERT_EQUALS(f.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(f[0].Text(), std::string("item 1001 clickeffect: spell 44999 does not exist (or is retired)"));
	}

	// Each rule of 6.3, pass and fail; kSpellIdEffects; and an apply that changes a spell is refused for them.
	void SpellValidateTest()
	{
		namespace c = hs::content;
		const auto& idx = c::SpellFieldIndex();
		TEST_ASSERT_EQUALS(idx.effectid[0], 86);
		TEST_ASSERT_EQUALS(idx.base[0], 20);
		TEST_ASSERT_EQUALS(idx.limit[0], 32);
		TEST_ASSERT_EQUALS(idx.max[0], 44);
		TEST_ASSERT_EQUALS(idx.components[0], 58);
		TEST_ASSERT_EQUALS(idx.noexpend[0], 66);
		TEST_ASSERT_EQUALS(idx.recourse, 150);

		// the table of the design: 23 effects, the slot each names
		TEST_ASSERT_EQUALS(c::SpellIdEffects().size(), static_cast<size_t>(23));
		TEST_ASSERT_EQUALS(c::EffectSpellId(SpellEffect::WeaponProc, 77, 0, 0), static_cast<int64>(77));
		TEST_ASSERT_EQUALS(c::EffectSpellId(SpellEffect::LimitSpell, -77, 0, 0), static_cast<int64>(77));
		TEST_ASSERT_EQUALS(c::EffectSpellId(SpellEffect::SkillAttackProc, 1000, 1, 77), static_cast<int64>(77));
		TEST_ASSERT_EQUALS(c::EffectSpellId(SpellEffect::TriggerOnCast, 100, 77, 0), static_cast<int64>(77));
		TEST_ASSERT_EQUALS(c::EffectSpellId(SpellEffect::CurrentHP, 77, 77, 77), static_cast<int64>(0));

		c::NextIds next;
		next.spells      = {40, 41, 77};
		next.items       = {13915};
		next.items_known = true;
		const auto check = [&](const std::map<int, std::string>& set, RowClass cls, c::Findings& f) {
			return c::CheckSpell(40, SpellPayload(40, set), cls, next, f);
		};
		const auto refused = [&](const std::map<int, std::string>& set, const std::string& column) {
			c::Findings strict;
			const bool  ok = check(set, RowClass::kChanged, strict);
			c::Findings legacy;
			const bool  legacy_ok = check(set, RowClass::kBaseline, legacy);
			return !ok && Columns(strict, true).count(column) && legacy_ok && ErrorCount(legacy) == 0 && !legacy.empty();
		};

		c::Findings f;
		TEST_ASSERT(check({}, RowClass::kChanged, f));
		TEST_ASSERT(f.empty());

		// effects: blank or known
		TEST_ASSERT(check({{idx.effectid[3], "254"}}, RowClass::kChanged, f));
		TEST_ASSERT(check({{idx.effectid[3], "526"}}, RowClass::kChanged, f));
		TEST_ASSERT(refused({{idx.effectid[3], "527"}}, "effectid4"));
		TEST_ASSERT(refused({{idx.effectid[0], "-1"}}, "effectid1"));

		// spell ids inside effect values
		TEST_ASSERT(check({{idx.effectid[0], "85"}, {idx.base[0], "77"}}, RowClass::kChanged, f));
		TEST_ASSERT(refused({{idx.effectid[0], "85"}, {idx.base[0], "78"}}, "effect slot 1 (effect 85)"));
		TEST_ASSERT(check({{idx.effectid[1], "139"}, {idx.base[1], "-77"}}, RowClass::kChanged, f));
		TEST_ASSERT(refused({{idx.effectid[1], "139"}, {idx.base[1], "-78"}}, "effect slot 2 (effect 139)"));
		TEST_ASSERT(refused({{idx.effectid[2], "288"}, {idx.max[2], "78"}}, "effect slot 3 (effect 288)"));
		TEST_ASSERT(refused({{idx.effectid[2], "340"}, {idx.limit[2], "78"}}, "effect slot 3 (effect 340)"));
		f.clear();
		TEST_ASSERT(check({{idx.effectid[2], "340"}, {idx.limit[2], "0"}}, RowClass::kChanged, f));

		// reagents: 0, -1 or a live item; not checked when the store has no items
		TEST_ASSERT(check({{idx.components[0], "13915"}, {idx.noexpend[1], "-1"}}, RowClass::kChanged, f));
		TEST_ASSERT(refused({{idx.components[0], "13916"}}, "components1"));
		TEST_ASSERT(refused({{idx.noexpend[3], "5"}}, "NoexpendReagent4"));
		{
			c::NextIds unknown;
			unknown.spells = next.spells;
			c::Findings u;
			TEST_ASSERT(c::CheckSpell(40, SpellPayload(40, {{idx.components[0], "13916"}}), RowClass::kChanged, unknown, u));
			TEST_ASSERT(u.empty());
		}

		// RecourseLink: 0 or a live spell
		TEST_ASSERT(check({{idx.recourse, "41"}}, RowClass::kChanged, f));
		TEST_ASSERT(refused({{idx.recourse, "42"}}, "RecourseLink"));

		// what a spell names, for retirements
		std::vector<uint32> items, spells;
		c::SpellReferences(
			SpellPayload(40, {{idx.components[0], "13915"}, {idx.recourse, "41"}, {idx.effectid[0], "85"}, {idx.base[0], "77"}}),
			&items, &spells
		);
		TEST_ASSERT(items == std::vector<uint32>{13915});
		TEST_ASSERT((spells == std::vector<uint32>{41, 77}));

		// damage shields name a live spell
		f.clear();
		TEST_ASSERT(c::CheckDamageShield(41, RowClass::kChanged, next, f));
		TEST_ASSERT(!c::CheckDamageShield(42, RowClass::kChanged, next, f));
		TEST_ASSERT(c::CheckDamageShield(42, RowClass::kUnchanged, next, f));
		TEST_ASSERT_EQUALS(f.size(), static_cast<size_t>(2));

		// through an apply: the first apply journals spells as baseline (a broken RecourseLink warns), a later
		// change to that spell is strict and refused, and nothing is written
		ValidateStore store;
		store.items[13915] = Item(13915, "Bone Chips");
		store.source       = {Spell(40, {{idx.recourse, "99"}}), Spell(41), hs::content::StringRow(6, 40, "Burns.")};
		auto first         = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(first.ok);
		TEST_ASSERT(Mentions(first.warnings, "spell 40 RecourseLink: spell 99 does not exist"));
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(1));

		store.source[0] = Spell(40, {{idx.recourse, "98"}});
		auto second     = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(!second.ok);
		TEST_ASSERT(Mentions(second.problems, "spell 40 RecourseLink: spell 98 does not exist"));
		TEST_ASSERT(second.message.find("Content not applied") == 0);
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(1));

		// a reagent naming an item the table lacks, on an apply (the store's item ids)
		store.source[0] = Spell(40, {{idx.components[0], "13916"}});
		auto third      = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(!third.ok);
		TEST_ASSERT(Mentions(third.problems, "components1: item 13916"));
		store.source[0] = Spell(40, {{idx.components[0], "13915"}});
		auto fourth     = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(fourth.ok);
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(2));
		// an unchanged spell is not judged again (the first apply's warning row is legacy)
		TEST_ASSERT(fourth.warnings.empty());
	}

	// Deletes of applied ids are retirements, refused while content still names them (with the table).
	void RetireReferenceTest()
	{
		namespace c = hs::content;

		TEST_ASSERT((c::ListIds("1001|1002") == std::vector<uint32>{1001, 1002}));
		TEST_ASSERT((c::ListIds("[1001, 1002]") == std::vector<uint32>{1001, 1002}));
		TEST_ASSERT((c::ListIds("1001") == std::vector<uint32>{1001}));
		TEST_ASSERT(c::ListIds("-5").empty());
		TEST_ASSERT(c::ListIds("1.5").empty());
		TEST_ASSERT(c::ListIds("").empty());
		TEST_ASSERT(c::ReferenceSources().size() >= 25);

		c::Findings f;
		const std::vector<c::Reference> refs = {
			{c::kDomainItems, 10, "lootdrop_entries"}, {c::kDomainItems, 10, "merchantlist"},
			{c::kDomainItems, 10, "lootdrop_entries"}, {c::kDomainSpells, 11, "npc_spells_entries"},
		};
		TEST_ASSERT_EQUALS(c::CheckRetirements(c::kDomainItems, {10, 11}, refs, f), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(f.size(), static_cast<size_t>(1));
		TEST_ASSERT(f[0].error);
		TEST_ASSERT_EQUALS(f[0].key, std::string("10"));
		TEST_ASSERT(f[0].reason.find("lootdrop_entries, merchantlist)") != std::string::npos);

		// items through a check: the boot journaled 10, 11 and 12 (slice R3c); 10 and 11 are gone since, and a loot
		// table names 10
		ValidateStore store;
		store.source = {Spell(40), Spell(41)};
		for (const int id : {10, 11, 12}) {
			store.items[id] = Item(id);
		}
		auto boot = hs::content::RunApply(store, Input(Kind::Boot));
		TEST_ASSERT(boot.ok);
		TEST_ASSERT(store.journal.rows.count({c::kDomainItems, "10"}) == 1);

		store.items.erase(10);
		store.items.erase(11);
		store.references = {{c::kDomainItems, 10, "lootdrop_entries"}};
		auto check       = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(!check.ok);
		TEST_ASSERT_EQUALS(check.problems.size(), static_cast<size_t>(1));
		TEST_ASSERT(Mentions(check.problems, "item 10: cannot be retired while content names it (lootdrop_entries)"));
		hs::content::Feed feed;
		const auto        answer = feed.Adopt(std::move(check));
		TEST_ASSERT(answer.message.find("Content check refused: 1 problem: item 10") == 0);

		// a spell's reagent names the item too
		const auto& idx  = c::SpellFieldIndex();
		store.references.clear();
		store.source[0] = Spell(40, {{idx.components[0], "11"}});
		auto by_spell   = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(!by_spell.ok);
		TEST_ASSERT(Mentions(by_spell.problems, "item 11: cannot be retired while content names it (spells_new (spell 40))"));

		// nothing names them: both are retirements, and the check passes
		store.source[0] = Spell(40);
		auto passed     = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(passed.ok);
		TEST_ASSERT_EQUALS(passed.server_changes.removed, static_cast<size_t>(2));
		TEST_ASSERT(passed.message.find("0 added, 0 changed, 2 retired") != std::string::npos);

		// spells through an apply: 41 deleted while spell 40's RecourseLink names it, then an NPC spell list
		auto applied = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(applied.ok);
		store.source    = {Spell(40, {{idx.recourse, "41"}})};
		auto named      = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(!named.ok); // the RecourseLink names a spell that is going too, and blocks the retirement
		TEST_ASSERT(Mentions(named.problems, "spell 41: cannot be retired while content names it (spells_new (spell 40))"));
		store.source     = {Spell(40)};
		store.references = {{c::kDomainSpells, 41, "npc_spells_entries"}};
		auto listed      = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(!listed.ok);
		TEST_ASSERT(Mentions(listed.problems, "spell 41: cannot be retired while content names it (npc_spells_entries)"));
		const auto version = store.journal.version;
		store.references.clear();
		auto retired = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(retired.ok);
		TEST_ASSERT_EQUALS(retired.changes.removed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(store.journal.version, version + 1);

		// an id added and deleted before any apply never reached the journal: nothing to retire
		store.source.push_back(Spell(42));
		store.source.pop_back();
		auto nothing = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(nothing.ok);
		TEST_ASSERT(!nothing.changed);
	}

	// Legacy rows never block: before items are journaled every row is baseline and only warns; once the boot has
	// journaled them (slice R3c) a check skips unchanged rows, check all lists them, and a change to a broken row is
	// refused.
	void BaselineWarnTest()
	{
		namespace c = hs::content;
		ValidateStore store;
		store.source = {Spell(278), Spell(3)};
		auto good    = Item(1001, "Cloth Cap");
		auto broken  = Item(1002, "Broken Cap");
		broken.astr  = 200;   // past the clamp
		broken.clickeffect = 99999; // a spell that does not exist
		store.items[1001] = good;
		store.items[1002] = broken;
		store.damage_shields = {278, 4000}; // 4000 is no spell

		// nothing journaled yet: a check judges every row as legacy and passes with warnings
		auto first = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(first.ok);
		TEST_ASSERT(first.problems.empty());
		TEST_ASSERT(Mentions(first.warnings, "item 1002 astr"));
		TEST_ASSERT(Mentions(first.warnings, "item 1002 clickeffect"));
		TEST_ASSERT(Mentions(first.warnings, "spell server data 4000 spellid"));
		TEST_ASSERT(first.message.find("Items and spell server data: 4 added") != std::string::npos);
		TEST_ASSERT_EQUALS(first.checked_rows, static_cast<size_t>(2 + 2 + 2)); // spells, items, damage shields

		// the boot journals them (baseline rows: the broken ones only warn)
		auto boot = hs::content::RunApply(store, Input(Kind::Boot));
		TEST_ASSERT(boot.ok);
		TEST_ASSERT(Mentions(boot.warnings, "item 1002 astr"));

		// nothing changed: a check reads no item row and warns about nothing; check all lists the broken rows
		store.item_reads = 0;
		auto quiet       = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(quiet.ok);
		TEST_ASSERT(quiet.warnings.empty());
		TEST_ASSERT_EQUALS(store.item_reads, 0);
		TEST_ASSERT(quiet.message.find("0 added, 0 changed, 0 retired") != std::string::npos);
		auto all = hs::content::RunApply(store, Input(Kind::CheckAll));
		TEST_ASSERT(all.ok);
		TEST_ASSERT(Mentions(all.warnings, "item 1002 astr"));
		TEST_ASSERT(Mentions(all.warnings, "spell server data 4000 spellid"));
		TEST_ASSERT_EQUALS(store.item_reads, 2);
		TEST_ASSERT(all.message.find("item 1002 astr") != std::string::npos);

		// a later change to the broken row is strict: refused, and the reasons are the answer
		store.items[1002].Name = "Broken Cap, renamed";
		auto refused           = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT(Mentions(refused.problems, "item 1002 astr"));
		TEST_ASSERT(Mentions(refused.problems, "item 1002 clickeffect: spell 99999 does not exist"));
		// the good row's edit passes, and is counted as a change
		store.items[1002]      = broken;
		store.items[1001].Name = "Cloth Cap, renamed";
		auto changed           = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(changed.ok);
		TEST_ASSERT_EQUALS(changed.server_changes.changed, static_cast<size_t>(1));
		// a new item is added (strict too)
		auto added           = Item(1040000, "Registry Test Item");
		added.clickeffect    = 12345;
		store.items[1040000] = added;
		auto new_item        = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(!new_item.ok);
		TEST_ASSERT(Mentions(new_item.problems, "item 1040000 clickeffect"));

		// an apply reads and judges the changed item only, and journals it (slice R3c)
		store.items.erase(1040000);
		store.item_reads = 0;
		auto apply       = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(apply.ok);
		TEST_ASSERT_EQUALS(store.item_reads, 1);
		TEST_ASSERT_EQUALS(apply.server_changes.changed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(store.journal.rows.at({c::kDomainItems, "1001"}).version, store.journal.version);
		TEST_ASSERT(store.journal.rows.at({c::kDomainItems, "1002"}).version < store.journal.version);
	}

	// utils/content_registry/check/references.sql is every query SqlApplyStore::ReadReferences can run (in_list "0"),
	// one per line: check.sh runs it against the real schema, so it must not drift from the code.
	void ReferenceSqlTest()
	{
		namespace c = hs::content;
		std::set<std::string> want;
		for (const auto& src : c::ReferenceSources()) {
			want.insert(c::ReferenceSql(src, "0") + ";");
		}
		want.insert(c::AaRankEffectsSql() + ";");

		std::ifstream in(
			std::string(HS_TEST_FIXTURES) + "/../../utils/content_registry/check/references.sql", std::ios::binary
		);
		TEST_ASSERT(static_cast<bool>(in));
		std::set<std::string> have;
		std::string           line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			if (!line.empty() && line.rfind("--", 0) != 0) {
				have.insert(line);
			}
		}
		for (const auto& w : want) {
			if (!have.count(w)) {
				fprintf(stderr, "ReferenceSqlTest: references.sql lacks: %s\n", w.c_str());
			}
		}
		for (const auto& h : have) {
			if (!want.count(h)) {
				fprintf(stderr, "ReferenceSqlTest: references.sql has a query the code does not run: %s\n", h.c_str());
			}
		}
		TEST_ASSERT(have == want);

		// a plain column takes the ids; a list or JSON column is read whole
		const c::ReferenceSource plain{c::kDomainItems, "merchantlist", "item", false, false};
		TEST_ASSERT_EQUALS(
			c::ReferenceSql(plain, "1,2"), std::string("SELECT DISTINCT `item` FROM `merchantlist` WHERE `item` IN (1,2)")
		);
	}

	// Since slice R3c items are journaled with the other domains: a failed hash read fails every kind, and nothing is
	// judged or journaled. A check whose read fails says it failed; it is no content problem.
	void ReadFailureTest()
	{
		ValidateStore store;
		store.source           = {Spell(278), Spell(3)};
		store.items[1001]      = Item(1001, "Cloth Cap");
		store.fail_server_rows = true;

		auto boot = hs::content::RunApply(store, Input(Kind::Boot));
		TEST_ASSERT(!boot.ok);
		TEST_ASSERT(boot.problems.empty());
		TEST_ASSERT(boot.error.find("items could not be hashed") != std::string::npos);
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(0));

		store.fail_server_rows = false;
		auto reboot            = hs::content::RunApply(store, Input(Kind::Boot));
		TEST_ASSERT(reboot.ok);
		TEST_ASSERT(store.journal.rows.count({hs::content::kDomainItems, "1001"}) == 1);

		// an apply refuses on a failed read
		store.fail_server_rows = true;
		store.source.push_back(Spell(41, {{hs::content::SpellFieldIndex().components[0], "1001"}}));
		auto apply = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(!apply.ok);
		TEST_ASSERT(apply.problems.empty());

		// a check whose hash read fails: "failed", with the read's error, never "refused: 1 problem"
		auto check = hs::content::RunApply(store, Input(Kind::Check));
		TEST_ASSERT(!check.ok);
		TEST_ASSERT(check.problems.empty());
		hs::content::Feed feed;
		const auto        answer = feed.Adopt(std::move(check));
		TEST_ASSERT(answer.message.find("Content check failed: items could not be hashed") == 0);
		TEST_ASSERT(answer.message.find("refused") == std::string::npos);
	}
};
