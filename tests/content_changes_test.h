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

// Change sets (common/content_changes, docs/server/management.md slice M4b): canonical rows, quest_scripts hashed
// over path and body only, the conflict rule, the write order, SQL built only from descriptor columns, the review
// rule, and the merge of pending change sets' effects. Slice M6: the content tables' descriptors, column types and
// ranges, partial rows, references and orphans, NPC/spawn effects, revert row building, read-back hashes, and the
// document hooks.

#include "cppunit/cpptest.h"
#include "common/content_changes.h"
#include "common/content_feed.h"
#include "common/hs_content_invalidate.h"
#include "common/dbcore.h"
#include "common/server_reload_types.h"

#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

class ContentChangesTest : public Test::Suite {
public:
	ContentChangesTest()
	{
		TEST_ADD(ContentChangesTest::CanonicalFormTest);
		TEST_ADD(ContentChangesTest::CanonicalRoundTripTest);
		TEST_ADD(ContentChangesTest::HashTest);
		TEST_ADD(ContentChangesTest::ReloadTablesArePublishableTest);
		TEST_ADD(ContentChangesTest::ScriptsHashedOverPathAndBodyTest);
		TEST_ADD(ContentChangesTest::KeyAndRowFromRequestTest);
		TEST_ADD(ContentChangesTest::SqlFromDescriptorTest);
		TEST_ADD(ContentChangesTest::RowFromSelectTest);
		TEST_ADD(ContentChangesTest::NullRowValuesTest);
		TEST_ADD(ContentChangesTest::ConflictTest);
		TEST_ADD(ContentChangesTest::RebaseTest);
		TEST_ADD(ContentChangesTest::RevertTest);
		TEST_ADD(ContentChangesTest::SameRowsTest);
		TEST_ADD(ContentChangesTest::DirectEditsHashTest);
		TEST_ADD(ContentChangesTest::WriteOrderTest);
		TEST_ADD(ContentChangesTest::StatesTest);
		TEST_ADD(ContentChangesTest::ReviewAuthorTest);
		TEST_ADD(ContentChangesTest::ReviewApproverTest);
		TEST_ADD(ContentChangesTest::ReviewScriptsTest);
		TEST_ADD(ContentChangesTest::EffectsTest);
		TEST_ADD(ContentChangesTest::MergePendingTest);
		TEST_ADD(ContentChangesTest::MergePendingSplitsTest);
		TEST_ADD(ContentChangesTest::DescriptorsTest);
		TEST_ADD(ContentChangesTest::EmoteRowsTest);
		TEST_ADD(ContentChangesTest::BotSpellRowsTest);
		TEST_ADD(ContentChangesTest::AuraRowsTest);
		TEST_ADD(ContentChangesTest::EvolutionRowsTest);
		TEST_ADD(ContentChangesTest::RecipeRowsTest);
		TEST_ADD(ContentChangesTest::ColumnFromSchemaTest);
		TEST_ADD(ContentChangesTest::IntegerRangeTest);
		TEST_ADD(ContentChangesTest::DecimalAndFloatTest);
		TEST_ADD(ContentChangesTest::TextEnumDateTest);
		TEST_ADD(ContentChangesTest::InstallColumnsTest);
		TEST_ADD(ContentChangesTest::CheckRowTest);
		TEST_ADD(ContentChangesTest::FillRowTest);
		TEST_ADD(ContentChangesTest::ReferencesTest);
		TEST_ADD(ContentChangesTest::OrphansTest);
		TEST_ADD(ContentChangesTest::ContentEffectsTest);
		TEST_ADD(ContentChangesTest::ContentWriteOrderTest);
		TEST_ADD(ContentChangesTest::ContentRevertTest);
		TEST_ADD(ContentChangesTest::FloatHashStableTest);
		TEST_ADD(ContentChangesTest::DocumentDescriptorTest);
		TEST_ADD(ContentChangesTest::NormalizeKeyTest);
		TEST_ADD(ContentChangesTest::JournalKeysTest);
		TEST_ADD(ContentChangesTest::AaChangeSetTest);
		TEST_ADD(ContentChangesTest::GlobalLootRowsTest);
		TEST_ADD(ContentChangesTest::StartingItemsRowsTest);
		TEST_ADD(ContentChangesTest::GridRowsTest);
		TEST_ADD(ContentChangesTest::ZoneRowsTest);
	}

private:
	using RowValues = hs::content::changes::RowValues;

	static std::string Esc(const std::string& s)
	{
		std::string out;
		for (const char c : s) {
			if (c == '\'' || c == '\\') {
				out += '\\';
			}
			out += c;
		}
		return out;
	}

	static const hs::content::changes::TableInfo& Scripts()
	{
		return *hs::content::changes::FindTable("quest_scripts");
	}

	void CanonicalFormTest()
	{
		using namespace hs::content::changes;
		RowValues row{{"b", std::string("x")}, {"a", std::nullopt}, {"c", std::string("q\"\\\n\x01")}};
		TEST_ASSERT_EQUALS(CanonicalJson(row), std::string("{\"a\":null,\"b\":\"x\",\"c\":\"q\\\"\\\\\\u000a\\u0001\"}"));
		TEST_ASSERT_EQUALS(CanonicalJson(row, {"a", "c"}), std::string("{\"b\":\"x\"}"));
		TEST_ASSERT_EQUALS(CanonicalJson({}), std::string("{}"));
		// bytes that are not UTF-8 are copied as they are
		RowValues raw{{"body", std::string("\xff\xfe")}};
		TEST_ASSERT_EQUALS(CanonicalJson(raw), std::string("{\"body\":\"\xff\xfe\"}"));
		TEST_ASSERT_EQUALS(KeyJson({{"path", std::string("qeynos2/Guard_Bob.lua")}}), std::string("{\"path\":\"qeynos2/Guard_Bob.lua\"}"));
	}

	void CanonicalRoundTripTest()
	{
		using namespace hs::content::changes;
		RowValues row{
			{"body", std::string("line1\nline2\t\"q\" \\ \x01\x1f \xff end")},
			{"path", std::string("qeynos2/a b.lua")},
			{"nothing", std::nullopt},
			{"empty", std::string()},
		};
		RowValues back;
		TEST_ASSERT(ParseCanonical(CanonicalJson(row), back));
		TEST_ASSERT(back == row);
		TEST_ASSERT(ParseCanonical("{}", back));
		TEST_ASSERT(back.empty());
		TEST_ASSERT(!ParseCanonical("{\"a\":1}", back));
		TEST_ASSERT(!ParseCanonical("{\"a\":\"x\"", back));
		TEST_ASSERT(!ParseCanonical("[\"a\"]", back));
		TEST_ASSERT(!ParseCanonical("{\"a\":\"\\u0100\"}", back));
	}

	// a publish refuses a reload type it does not know, so an editable table with one cannot be published
	void ReloadTablesArePublishableTest()
	{
		for (const auto* table : hs::content::changes::Tables()) {
			if (table->editable && table->live == hs::content::changes::Live::Reload) {
				TEST_ASSERT_MSG(hs::content::invalidate::ReloadAllowed(table->reload_type), table->name.c_str());
			}
		}
	}

	void HashTest()
	{
		using namespace hs::content::changes;
		// SHA-256("{}")
		TEST_ASSERT_EQUALS(HexOf(CanonicalHash("{}")), std::string("44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a"));
		TEST_ASSERT_EQUALS(CanonicalHash("{}").size(), static_cast<size_t>(32));
		TEST_ASSERT(UnhexOf(HexOf("\x01\xff")) == std::optional<std::string>("\x01\xff"));
		TEST_ASSERT(!UnhexOf("abc"));
		TEST_ASSERT(!UnhexOf("zz"));
	}

	void ScriptsHashedOverPathAndBodyTest()
	{
		using namespace hs::content::changes;
		const auto& t = Scripts();
		TEST_ASSERT_EQUALS(t.columns.size(), static_cast<size_t>(2));
		RowValues stored{
			{"path", std::string("qeynos2/Guard_Bob.lua")},
			{"body", std::string("quest.npc({zone = \"qeynos2\", file = \"Guard_Bob\"}, {})")},
			{"checksum", std::string("0123")},
			{"attach", std::string("qeynos2/Guard_Bob")},
			{"attach_sum", std::string("0123")},
			{"handlers", std::string("2")},
			{"updated_at", std::string("2026-12-12 10:00:00")},
			{"updated_by", std::string("import")},
		};
		const auto h = CanonicalHash(CanonicalJson(stored, t.server_maintained));
		TEST_ASSERT_EQUALS(
			CanonicalJson(stored, t.server_maintained),
			std::string("{\"body\":\"quest.npc({zone = \\\"qeynos2\\\", file = \\\"Guard_Bob\\\"}, {})\",\"path\":\"qeynos2/Guard_Bob.lua\"}")
		);
		// a zone rewriting attach, attach_sum, handlers (and data_name) or a new updated_at is no conflict
		auto rewritten          = stored;
		rewritten["attach"]     = std::string("");
		rewritten["attach_sum"] = std::nullopt;
		rewritten["handlers"]   = std::nullopt;
		rewritten["data_name"]  = std::string("Guard_Bob");
		rewritten["updated_at"] = std::string("2026-12-12 11:00:00");
		TEST_ASSERT(CanonicalHash(CanonicalJson(rewritten, t.server_maintained)) == h);
		// the body is
		auto edited    = stored;
		edited["body"] = std::string("-- changed");
		TEST_ASSERT(CanonicalHash(CanonicalJson(edited, t.server_maintained)) != h);
	}

	void KeyAndRowFromRequestTest()
	{
		using namespace hs::content::changes;
		const auto& t = Scripts();
		RowValues   key, row;
		std::string error;
		TEST_ASSERT(KeyValues(t, {{"path", std::string("a/b.lua")}}, key, error));
		TEST_ASSERT(!KeyValues(t, {}, key, error));
		TEST_ASSERT(!KeyValues(t, {{"path", std::string("")}}, key, error));
		TEST_ASSERT(!KeyValues(t, {{"path", std::string("a")}, {"body", std::string("x")}}, key, error));
		TEST_ASSERT(KeyValues(t, {{"path", std::string("a/b.lua")}}, key, error));

		// a whole row of descriptor columns; the key may be left out of it
		TEST_ASSERT(RowFromRequest(t, key, {{"body", std::string("x")}}, row, error));
		TEST_ASSERT(row["path"] == std::optional<std::string>("a/b.lua"));
		// a name the descriptor does not have, or one the server keeps, is refused
		TEST_ASSERT(!RowFromRequest(t, key, {{"body", std::string("x")}, {"`; DROP TABLE x; --", std::string("1")}}, row, error));
		TEST_ASSERT(!RowFromRequest(t, key, {{"body", std::string("x")}, {"attach", std::string("y")}}, row, error));
		TEST_ASSERT(error.find("kept by the server") != std::string::npos);
		// missing a column, or a row for another key
		TEST_ASSERT(!RowFromRequest(t, key, {}, row, error));
		TEST_ASSERT(!RowFromRequest(t, key, {{"body", std::string("x")}, {"path", std::string("c.lua")}}, row, error));
	}

	void SqlFromDescriptorTest()
	{
		using namespace hs::content::changes;
		const auto& t   = Scripts();
		const hs::content::changes::Escape esc = &ContentChangesTest::Esc;
		RowValues   key{{"path", std::string("q'x.lua")}};
		TEST_ASSERT_EQUALS(
			SelectSql(t, key, esc, true),
			std::string("SELECT LENGTH(`body`), `body`, `path` FROM `quest_scripts` WHERE `path` = 'q\\'x.lua' FOR UPDATE")
		);
		TEST_ASSERT_EQUALS(
			SelectSql(t, key, esc, false), std::string("SELECT LENGTH(`body`), `body`, `path` FROM `quest_scripts` WHERE `path` = 'q\\'x.lua'")
		);
		RowValues row{{"path", std::string("q'x.lua")}, {"body", std::string("a'b")}};
		TEST_ASSERT_EQUALS(
			InsertSql(t, row, {{"checksum", "'c'"}, {"handlers", "2"}}, esc),
			std::string("INSERT INTO `quest_scripts` (`body`, `path`, `checksum`, `handlers`) VALUES ('a\\'b', 'q\\'x.lua', 'c', 2)")
		);
		TEST_ASSERT_EQUALS(
			UpdateSql(t, key, row, {{"attach", "''"}}, esc),
			std::string("UPDATE `quest_scripts` SET `body` = 'a\\'b', `path` = 'q\\'x.lua', `attach` = '' WHERE `path` = 'q\\'x.lua'")
		);
		TEST_ASSERT_EQUALS(DeleteSql(t, key, esc), std::string("DELETE FROM `quest_scripts` WHERE `path` = 'q\\'x.lua'"));
		// extra columns must be server-maintained ones; a row missing a descriptor column writes nothing
		TEST_ASSERT(InsertSql(t, row, {{"evil", "1"}}, esc).empty());
		TEST_ASSERT(UpdateSql(t, key, row, {{"body", "'x'"}}, esc).empty());
		TEST_ASSERT(InsertSql(t, {{"path", std::string("a")}}, {}, esc).empty());
		// names a request gives never reach the SQL: only the descriptor's columns are written
		RowValues extra_cols = row;
		extra_cols["sneaky"] = std::string("1");
		TEST_ASSERT(InsertSql(t, extra_cols, {}, esc).find("sneaky") == std::string::npos);
	}

	void RowFromSelectTest()
	{
		using namespace hs::content::changes;
		const std::string        body("a\0b", 3);
		std::vector<const char*> fields{"3", body.data(), "x.lua"};
		const auto               row = RowFromSelect(Scripts(), fields);
		TEST_ASSERT(row.at("body") == std::optional<std::string>(body));
		TEST_ASSERT(row.at("path") == std::optional<std::string>("x.lua"));
		const auto nulls = RowFromSelect(Scripts(), {nullptr, nullptr, nullptr});
		TEST_ASSERT(!nulls.at("body") && !nulls.at("path"));
	}

	void NullRowValuesTest()
	{
		using namespace hs::content::changes;
		const auto& t = Scripts();
		RowValues   key{{"path", std::string("a.lua")}}, row;
		std::string error;
		// quest_scripts.body and path are NOT NULL: a request's null is refused, never dereferenced
		TEST_ASSERT(!RowFromRequest(t, key, {{"path", std::string("a.lua")}, {"body", std::nullopt}}, row, error));
		TEST_ASSERT(error.find("must not be null") != std::string::npos);
		TEST_ASSERT(!RowFromRequest(t, key, {{"body", std::nullopt}}, row, error));
		TEST_ASSERT(!RowFromRequest(t, key, {{"path", std::nullopt}, {"body", std::string("x")}}, row, error));
		// a key column given as null is refused by KeyValues
		TEST_ASSERT(!KeyValues(t, {{"path", std::nullopt}}, key, error));
		// a nullable column takes null
		TableInfo n = t;
		n.nullable  = {"body"};
		TEST_ASSERT(RowFromRequest(n, {{"path", std::string("a.lua")}}, {{"body", std::nullopt}}, row, error));
		TEST_ASSERT(!row["body"]);
	}

	void RevertTest()
	{
		using namespace hs::content::changes;
		const std::string v1 = "{\"body\":\"v1\",\"path\":\"a.lua\"}";
		const std::string v2 = "{\"body\":\"v2\",\"path\":\"a.lua\"}";
		// an update puts back the old body, based on the published one
		RowChange upd;
		upd.table     = "quest_scripts";
		upd.key       = "{\"path\":\"a.lua\"}";
		upd.op        = Op::Update;
		upd.base_hash = CanonicalHash(v1);
		upd.base_row  = v1;
		upd.new_row   = v2;
		upd.seq       = 3;
		auto r        = RevertOf(upd);
		TEST_ASSERT(r.op == Op::Update);
		TEST_ASSERT(r.table == upd.table && r.key == upd.key);
		TEST_ASSERT(r.base_hash == std::optional<std::string>(CanonicalHash(v2)));
		TEST_ASSERT(r.base_row == std::optional<std::string>(v2));
		TEST_ASSERT(r.new_row == std::optional<std::string>(v1));
		// the revert of the revert is the original change
		auto rr = RevertOf(r);
		TEST_ASSERT(rr.op == Op::Update && rr.base_row == upd.base_row && rr.new_row == upd.new_row && rr.base_hash == upd.base_hash);
		// an insert becomes a delete of what it made
		RowChange ins = upd;
		ins.op        = Op::Insert;
		ins.base_hash = std::nullopt;
		ins.base_row  = std::nullopt;
		r             = RevertOf(ins);
		TEST_ASSERT(r.op == Op::Delete);
		TEST_ASSERT(r.base_hash == std::optional<std::string>(CanonicalHash(v2)));
		TEST_ASSERT(r.base_row == std::optional<std::string>(v2));
		TEST_ASSERT(!r.new_row);
		TEST_ASSERT(CheckBase(r, CanonicalHash(v2)) == Conflict::None);
		// a delete becomes an insert of what it removed, with no base
		RowChange del = upd;
		del.op        = Op::Delete;
		del.new_row   = std::nullopt;
		r             = RevertOf(del);
		TEST_ASSERT(r.op == Op::Insert);
		TEST_ASSERT(!r.base_hash && !r.base_row);
		TEST_ASSERT(r.new_row == std::optional<std::string>(v1));
		TEST_ASSERT(CheckBase(r, std::nullopt) == Conflict::None);
		// the revert of a delete's revert deletes again, based on the body put back
		rr = RevertOf(r);
		TEST_ASSERT(rr.op == Op::Delete && rr.base_hash == std::optional<std::string>(CanonicalHash(v1)) && !rr.new_row);
	}

	void SameRowsTest()
	{
		using namespace hs::content::changes;
		std::vector<RowChange> a(2);
		a[0].table   = "quest_scripts";
		a[0].key     = "{\"path\":\"a.lua\"}";
		a[0].new_row = "{\"body\":\"v2\",\"path\":\"a.lua\"}";
		a[0].seq     = 1;
		a[1]         = a[0];
		a[1].key     = "{\"path\":\"b.lua\"}";
		a[1].seq     = 2;
		auto b       = a;
		TEST_ASSERT(SameRows(a, b));
		b[1].new_row = "{\"body\":\"v3\",\"path\":\"b.lua\"}";
		TEST_ASSERT(!SameRows(a, b)); // a row replaced while the publish checked
		b = a;
		b.push_back(a[0]);
		TEST_ASSERT(!SameRows(a, b)); // a row added
		b = a;
		b[0].op = Op::Delete;
		TEST_ASSERT(!SameRows(a, b));
		b              = a;
		b[0].base_hash = CanonicalHash("x");
		TEST_ASSERT(!SameRows(a, b));
		TEST_ASSERT(SameRows({}, {}));
	}

	void DirectEditsHashTest()
	{
		using namespace hs::content::changes;
		std::vector<DirectEdit> edits{{3, "spells:100", 11, false}, {1, "items:5", 22, false}};
		const auto              h = DirectEditsHash(edits);
		TEST_ASSERT_EQUALS(h.size(), static_cast<size_t>(64));
		// order does not matter
		std::vector<DirectEdit> swapped{edits[1], edits[0]};
		TEST_ASSERT_EQUALS(DirectEditsHash(swapped), h);
		// a row edited again (another hash), one more row, a row deleted: another hash
		auto again    = edits;
		again[0].hash = 12;
		TEST_ASSERT(DirectEditsHash(again) != h);
		auto more = edits;
		more.push_back({3, "spells:101", 1, false});
		TEST_ASSERT(DirectEditsHash(more) != h);
		auto gone       = edits;
		gone[1].deleted = true;
		TEST_ASSERT(DirectEditsHash(gone) != h);
		// none is a fixed value, not empty
		TEST_ASSERT_EQUALS(DirectEditsHash({}), HexOf(CanonicalHash("")));
		// keys cannot run into each other
		TEST_ASSERT(DirectEditsHash({{1, "a:1", 0, false}, {1, "b", 0, false}}) != DirectEditsHash({{1, "a", 0, false}, {1, "1:b", 0, false}}));
	}

	void ConflictTest()
	{
		using namespace hs::content::changes;
		const auto h1 = CanonicalHash("{\"a\":\"1\"}");
		const auto h2 = CanonicalHash("{\"a\":\"2\"}");
		RowChange  ins;
		ins.op = Op::Insert;
		TEST_ASSERT(CheckBase(ins, std::nullopt) == Conflict::None);
		TEST_ASSERT(CheckBase(ins, h1) == Conflict::Exists);
		RowChange upd;
		upd.op        = Op::Update;
		upd.base_hash = h1;
		TEST_ASSERT(CheckBase(upd, h1) == Conflict::None);
		TEST_ASSERT(CheckBase(upd, h2) == Conflict::Changed);
		TEST_ASSERT(CheckBase(upd, std::nullopt) == Conflict::Gone);
		RowChange del = upd;
		del.op        = Op::Delete;
		TEST_ASSERT(CheckBase(del, h1) == Conflict::None);
		TEST_ASSERT(CheckBase(del, h2) == Conflict::Changed);
		TEST_ASSERT(CheckBase(del, std::nullopt) == Conflict::Gone);
		RowChange nobase;
		nobase.op = Op::Update;
		TEST_ASSERT(CheckBase(nobase, h1) == Conflict::Changed);
		TEST_ASSERT_EQUALS(std::string(ConflictText(Conflict::Changed)), std::string("changed since it was drafted"));
	}

	// slice M8: a put keeps a drafted update's or delete's base unless it rebases onto the row now
	void RebaseTest()
	{
		using namespace hs::content::changes;
		// no draft of the row yet: the base is the row now
		auto c = ChooseBase(std::nullopt, Op::Update, false, false);
		TEST_ASSERT(!c.keep_drafted && c.error.empty());
		// a drafted update or delete keeps its base, with or without a base_hash
		TEST_ASSERT(ChooseBase(Op::Update, Op::Update, false, false).keep_drafted);
		TEST_ASSERT(ChooseBase(Op::Update, Op::Update, true, false).keep_drafted);
		TEST_ASSERT(ChooseBase(Op::Delete, Op::Update, true, false).keep_drafted);
		TEST_ASSERT(ChooseBase(Op::Update, Op::Delete, false, false).keep_drafted);
		// a drafted insert has no base to keep
		TEST_ASSERT(!ChooseBase(Op::Insert, Op::Insert, false, false).keep_drafted);
		// a rebase moves the drafted row onto the given base
		c = ChooseBase(Op::Update, Op::Update, true, true);
		TEST_ASSERT(!c.keep_drafted && c.error.empty());
		c = ChooseBase(Op::Delete, Op::Delete, true, true);
		TEST_ASSERT(!c.keep_drafted && c.error.empty());
		// and is refused without a base_hash, without a drafted change, or for an insert
		TEST_ASSERT(!ChooseBase(Op::Update, Op::Update, false, true).error.empty());
		TEST_ASSERT(!ChooseBase(std::nullopt, Op::Update, true, true).error.empty());
		TEST_ASSERT(!ChooseBase(Op::Insert, Op::Insert, true, true).error.empty());
		TEST_ASSERT(!ChooseBase(Op::Update, Op::Insert, true, true).error.empty());
		// a drafted insert whose key now exists becomes an update of that row in one put (with its base_hash)
		c = ChooseBase(Op::Insert, Op::Update, true, true);
		TEST_ASSERT(!c.keep_drafted && c.error.empty());
		TEST_ASSERT(!ChooseBase(Op::Insert, Op::Update, false, true).error.empty());
		TEST_ASSERT(!ChooseBase(Op::Insert, Op::Delete, true, true).error.empty());

		// the columns a partial put leaves out: from the draft, but from the row now for a rebase, so the other
		// side's change of a column the put leaves out is kept (the draft still holds the old base's value)
		// (FillRowTest checks the filled row)
		RowValues drafted{{"chance", std::string("50")}, {"item_charges", std::string("1")}};
		RowValues now{{"chance", std::string("10")}, {"item_charges", std::string("7")}};
		TEST_ASSERT(PartialFillFrom(drafted, now, false) == std::optional<RowValues>(drafted));
		TEST_ASSERT(PartialFillFrom(std::nullopt, now, false) == std::optional<RowValues>(now));
		TEST_ASSERT(PartialFillFrom(drafted, now, true) == std::optional<RowValues>(now));
		TEST_ASSERT(!PartialFillFrom(std::nullopt, std::nullopt, false));
	}

	void WriteOrderTest()
	{
		using namespace hs::content::changes;
		// quest_scripts (order 100) is the parent of a table the descriptors do not know (ordered last)
		std::vector<RowChange> rows(6);
		rows[0].table = "quest_scripts"; rows[0].key = "{\"path\":\"b\"}"; rows[0].op = Op::Delete;
		rows[1].table = "zz_child";      rows[1].key = "{\"id\":\"1\"}";   rows[1].op = Op::Insert;
		rows[2].table = "quest_scripts"; rows[2].key = "{\"path\":\"a\"}"; rows[2].op = Op::Update;
		rows[3].table = "zz_child";      rows[3].key = "{\"id\":\"2\"}";   rows[3].op = Op::Delete;
		rows[4].table = "quest_scripts"; rows[4].key = "{\"path\":\"c\"}"; rows[4].op = Op::Insert;
		rows[5].table = "quest_scripts"; rows[5].key = "{\"path\":\"a2\"}"; rows[5].op = Op::Delete;
		const auto order = WriteOrder(rows);
		TEST_ASSERT_EQUALS(order.size(), static_cast<size_t>(6));
		// deletes first, children before parents
		TEST_ASSERT(order[0] == &rows[3]);
		TEST_ASSERT(order[1] == &rows[5]);
		TEST_ASSERT(order[2] == &rows[0]);
		// then inserts and updates, parents before children, by key
		TEST_ASSERT(order[3] == &rows[2]);
		TEST_ASSERT(order[4] == &rows[4]);
		TEST_ASSERT(order[5] == &rows[1]);
	}

	void StatesTest()
	{
		using namespace hs::content::changes;
		for (const auto s : {State::Draft, State::Submitted, State::Approved, State::Rejected, State::Published,
							 State::Abandoned, State::Failed}) {
			TEST_ASSERT(ParseState(StateName(s)) == s);
		}
		TEST_ASSERT(!ParseState("review"));
		TEST_ASSERT(ParseOp("delete") == Op::Delete);
		TEST_ASSERT(!ParseOp("upsert"));
	}

	static hs::content::changes::Who Developer(uint32_t id)
	{
		hs::content::changes::Who w;
		w.id     = id;
		w.edit   = true;
		w.submit = true;
		return w;
	}
	static hs::content::changes::Who Admin(uint32_t id)
	{
		auto w        = Developer(id);
		w.publish     = true;
		w.approve     = true;
		w.quests_edit = true;
		return w;
	}

	void ReviewAuthorTest()
	{
		using namespace hs::content::changes;
		const SetInfo dev_draft{State::Draft, 7, false};
		// a content developer's publish becomes a submit
		auto d = Decide(Action::Publish, dev_draft, Developer(7));
		TEST_ASSERT(d.allowed && d.review && d.next == State::Submitted);
		TEST_ASSERT(Decide(Action::Submit, dev_draft, Developer(7)).allowed);
		// nobody else submits or publishes the draft
		TEST_ASSERT_EQUALS(Decide(Action::Submit, dev_draft, Developer(8)).status, 403);
		TEST_ASSERT_EQUALS(Decide(Action::Publish, dev_draft, Admin(1)).status, 403);
		// an admin publishes their own directly
		d = Decide(Action::Publish, SetInfo{State::Draft, 1, true}, Admin(1));
		TEST_ASSERT(d.allowed && !d.review && d.next == State::Published);
		// failed and rejected ones too (after a fix)
		TEST_ASSERT(Decide(Action::Publish, SetInfo{State::Failed, 1, false}, Admin(1)).allowed);
		TEST_ASSERT(Decide(Action::Submit, SetInfo{State::Rejected, 7, false}, Developer(7)).allowed);
		// a submitted one is frozen and waits
		const SetInfo submitted{State::Submitted, 7, false};
		TEST_ASSERT_EQUALS(Decide(Action::Edit, submitted, Developer(7)).status, 409);
		TEST_ASSERT_EQUALS(Decide(Action::Publish, submitted, Admin(1)).status, 409);
		TEST_ASSERT_EQUALS(Decide(Action::Submit, submitted, Developer(7)).status, 409);
		// gm and read_only: no edit, no submit
		hs::content::changes::Who gm;
		gm.id = 9;
		TEST_ASSERT_EQUALS(Decide(Action::Edit, SetInfo{State::Draft, 9, false}, gm).status, 403);
		TEST_ASSERT_EQUALS(Decide(Action::Publish, SetInfo{State::Draft, 9, false}, gm).status, 403);
		// published and abandoned are final; a published one reverts
		TEST_ASSERT_EQUALS(Decide(Action::Abandon, SetInfo{State::Published, 7, false}, Developer(7)).status, 409);
		TEST_ASSERT(Decide(Action::Abandon, submitted, Developer(7)).allowed);
		TEST_ASSERT(Decide(Action::Revert, SetInfo{State::Published, 1, false}, Developer(7)).allowed);
		TEST_ASSERT_EQUALS(Decide(Action::Revert, SetInfo{State::Draft, 1, false}, Admin(1)).status, 409);
	}

	void ReviewApproverTest()
	{
		using namespace hs::content::changes;
		const SetInfo submitted{State::Submitted, 7, false};
		// an admin approves or rejects someone else's
		auto d = Decide(Action::Approve, submitted, Admin(1));
		TEST_ASSERT(d.allowed && d.next == State::Approved);
		TEST_ASSERT(Decide(Action::Reject, submitted, Admin(1)).next == State::Rejected);
		// never their own, and a developer never
		TEST_ASSERT_EQUALS(Decide(Action::Approve, SetInfo{State::Submitted, 1, false}, Admin(1)).status, 403);
		TEST_ASSERT_EQUALS(Decide(Action::Approve, submitted, Developer(8)).status, 403);
		TEST_ASSERT_EQUALS(Decide(Action::Reject, submitted, Developer(8)).status, 403);
		// only a submitted one is approved; an approved one can still be rejected
		TEST_ASSERT_EQUALS(Decide(Action::Approve, SetInfo{State::Draft, 7, false}, Admin(1)).status, 409);
		TEST_ASSERT(Decide(Action::Reject, SetInfo{State::Approved, 7, false}, Admin(1)).allowed);
		// an approved one is published by an approver, not by the developer
		const SetInfo approved{State::Approved, 7, false};
		d = Decide(Action::Publish, approved, Admin(2));
		TEST_ASSERT(d.allowed && !d.review && d.next == State::Published);
		TEST_ASSERT_EQUALS(Decide(Action::Publish, approved, Developer(7)).status, 403);
		// an approver may edit a draft of someone else's (the author too); a developer may not
		TEST_ASSERT(Decide(Action::Edit, SetInfo{State::Draft, 7, false}, Admin(1)).allowed);
		TEST_ASSERT_EQUALS(Decide(Action::Edit, SetInfo{State::Draft, 7, false}, Developer(8)).status, 403);
	}

	void ReviewScriptsTest()
	{
		using namespace hs::content::changes;
		// quests.edit is owner and admin only until the step 5 sandbox (answer 34): a developer can neither draft
		// scripts nor publish, approve or revert a change set holding them
		TEST_ASSERT_EQUALS(Decide(Action::Edit, SetInfo{State::Draft, 7, true}, Developer(7)).status, 403);
		TEST_ASSERT_EQUALS(Decide(Action::Publish, SetInfo{State::Draft, 7, true}, Developer(7)).status, 403);
		TEST_ASSERT_EQUALS(Decide(Action::Revert, SetInfo{State::Published, 1, true}, Developer(7)).status, 403);
		auto approver        = Admin(2);
		approver.quests_edit = false; // a token cut below quests.edit
		TEST_ASSERT_EQUALS(Decide(Action::Approve, SetInfo{State::Submitted, 7, true}, approver).status, 403);
		TEST_ASSERT_EQUALS(Decide(Action::Publish, SetInfo{State::Approved, 7, true}, approver).status, 403);
		TEST_ASSERT(Decide(Action::Publish, SetInfo{State::Approved, 7, true}, Admin(2)).allowed);
		TEST_ASSERT(Decide(Action::Edit, SetInfo{State::Draft, 1, true}, Admin(1)).allowed);
	}

	void EffectsTest()
	{
		using namespace hs::content::changes;
		std::vector<RowChange> rows(1);
		rows[0].table = "quest_scripts";
		auto e        = EffectsOf(rows, false);
		TEST_ASSERT(e.quests && !e.reset_quest_timers);
		TEST_ASSERT(!EffectsOf({}, false).quests);
		e = EffectsOf({}, true);
		TEST_ASSERT(e.quests && e.reset_quest_timers);
	}

	void MergePendingTest()
	{
		using namespace hs::content::changes;
		std::vector<hs::content::changes::Pending> pending(3);
		pending[0].id = 42; pending[0].version = 118; pending[0].effects.quests = true;
		pending[1].id = 41; pending[1].version = 117; pending[1].effects.reload_mask = 1ull << 3; pending[1].effects.npc_types = {5, 6};
		pending[2].id = 43; pending[2].version = 120; pending[2].effects.npc_types = {6, 7}; pending[2].effects.reset_quest_timers = true;
		const auto out = MergePending(pending);
		TEST_ASSERT_EQUALS(out.size(), static_cast<size_t>(1));
		const auto& m = out[0];
		TEST_ASSERT(m.changesets == std::set<uint32_t>({41, 42, 43}));
		TEST_ASSERT_EQUALS(m.version, 120u);
		TEST_ASSERT(m.quests && m.reset_quest_timers);
		TEST_ASSERT_EQUALS(m.reload_mask, 1ull << 3);
		TEST_ASSERT(m.npc_types == std::set<uint32_t>({5, 6, 7}));
		TEST_ASSERT(MergePending({}).empty());
	}

	void MergePendingSplitsTest()
	{
		using namespace hs::content::changes;
		// two change sets whose NPC type ids together pass the 65,536 limit go in two requests
		std::vector<hs::content::changes::Pending> pending(3);
		for (uint32_t i = 0; i < 40000; ++i) {
			pending[0].effects.npc_types.insert(i);
			pending[1].effects.npc_types.insert(100000 + i);
		}
		pending[0].id = 1; pending[0].version = 10;
		pending[1].id = 2; pending[1].version = 11;
		pending[2].id = 3; pending[2].version = 12; pending[2].effects.quests = true;
		const auto out = MergePending(pending);
		TEST_ASSERT_EQUALS(out.size(), static_cast<size_t>(2));
		TEST_ASSERT(out[0].changesets == std::set<uint32_t>({1}));
		TEST_ASSERT_EQUALS(out[0].version, 10u);
		TEST_ASSERT(out[1].changesets == std::set<uint32_t>({2, 3}));
		TEST_ASSERT_EQUALS(out[1].version, 12u);
		TEST_ASSERT(out[1].quests && !out[0].quests);
	}
	// ---- slice M6 ----

	using ColumnInfo = hs::content::changes::ColumnInfo;

	// One column as information_schema would describe it.
	static ColumnInfo Col(const std::string& name, const std::string& column_type, bool nullable = false,
		std::optional<std::string> def = std::nullopt, const std::string& extra = "", const std::string& charset = "latin1")
	{
		std::string data_type = column_type.substr(0, column_type.find_first_of("( "));
		std::optional<std::string> len, octets, precision, scale;
		const auto open = column_type.find('(');
		if (open != std::string::npos && data_type != "enum" && data_type != "set") {
			const auto inside = column_type.substr(open + 1, column_type.find(')') - open - 1);
			if (data_type == "varchar" || data_type == "char") {
				len    = inside;
				octets = std::to_string(std::stoull(inside) * (charset == "utf8mb4" ? 4 : 1));
			}
			else if (data_type == "decimal") {
				precision = inside.substr(0, inside.find(','));
				scale     = inside.substr(inside.find(',') + 1);
			}
		}
		if (data_type == "text") {
			len    = "65535";
			octets = "65535";
		}
		const bool text = data_type == "varchar" || data_type == "char" || data_type == "text" || data_type == "enum";
		return hs::content::changes::ColumnFromSchema(
			name, data_type, column_type, nullable ? "YES" : "NO", text ? std::optional<std::string>(charset) : std::nullopt,
			len, octets, precision, scale, def, extra
		);
	}

	static const hs::content::changes::TableInfo& Table(const char* name)
	{
		return *hs::content::changes::FindTable(name);
	}

	// Minimal schemas of the loot tables and items (the tests' own; a real server reads information_schema).
	void InstallLoot()
	{
		using namespace hs::content::changes;
		std::string e;
		TEST_ASSERT(InstallColumns("items", {Col("id", "int(11)"), Col("Name", "varchar(64)", false, std::string("''"))}, {"id"}, e));
		TEST_ASSERT(InstallColumns("loottable", {Col("id", "int(11) unsigned"), Col("name", "varchar(255)", false, std::string("''"))}, {"id"}, e));
		TEST_ASSERT(InstallColumns("lootdrop", {Col("id", "int(11) unsigned"), Col("name", "varchar(255)", false, std::string("''"))}, {"id"}, e));
		TEST_ASSERT(InstallColumns("loottable_entries", {
			Col("loottable_id", "int(11) unsigned"), Col("lootdrop_id", "int(11) unsigned"),
			Col("probability", "float", false, std::string("100")),
		}, {"loottable_id", "lootdrop_id"}, e));
		TEST_ASSERT(InstallColumns("lootdrop_entries", {
			Col("lootdrop_id", "int(11) unsigned"), Col("item_id", "int(11)"), Col("chance", "float", false, std::string("1")),
			Col("item_charges", "smallint(2) unsigned", false, std::string("1")),
		}, {"lootdrop_id", "item_id"}, e));
		TEST_ASSERT(InstallColumns("npc_types", {
			Col("id", "int(11)"), Col("name", "text"), Col("loottable_id", "int(11) unsigned", false, std::string("0")),
			Col("armortint_id", "int(10) unsigned", false, std::string("0")),
		}, {"id"}, e));
		TEST_ASSERT(InstallColumns("npc_types_tint", {Col("id", "smallint(5) unsigned"), Col("tint_set_name", "text")}, {"id"}, e));
		TEST_ASSERT(InstallColumns("spawngroup", {Col("id", "int(11)"), Col("name", "varchar(50)", false, std::string("''"))}, {"id"}, e));
		TEST_ASSERT(InstallColumns("spawnentry", {
			Col("spawngroupID", "int(11)"), Col("npcID", "int(11)"), Col("chance", "smallint(4)", false, std::string("0")),
		}, {"spawngroupID", "npcID"}, e));
		TEST_ASSERT(InstallColumns("spawn2", {
			Col("id", "int(11)"), Col("spawngroupID", "int(11)", false, std::string("0")),
			Col("zone", "varchar(32)", true, std::string("NULL")), Col("x", "float", false, std::string("0")),
		}, {"id"}, e));
		TEST_ASSERT(InstallColumns("merchantlist", {Col("merchantid", "int(11)"), Col("slot", "int(11) unsigned"), Col("item", "int(11)", false, std::string("0"))}, {"merchantid", "slot"}, e));
		TEST_ASSERT(InstallColumns("spells_new", {Col("id", "int(11)"), Col("name", "varchar(64)", true, std::string("NULL"))}, {"id"}, e));
	}

	static hs::content::changes::RowChange Change(const std::string& table, const std::string& key, hs::content::changes::Op op,
		std::optional<std::string> before, std::optional<std::string> after)
	{
		using namespace hs::content::changes;
		RowChange c;
		c.table    = table;
		c.key      = key;
		c.op       = op;
		c.base_row = before;
		if (before) {
			c.base_hash = CanonicalHash(*before);
		}
		c.new_row = after;
		return c;
	}

	void EmoteRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("npc_emotes", {
			Col("id", "int(11)"), Col("emoteid", "int(10) unsigned"), Col("event_", "tinyint(4)"),
			Col("type", "tinyint(4)"), Col("text", "text")
		}, {"id"}, error));
		const auto& t = Table("npc_emotes");
		TEST_ASSERT(t.editable && t.live == Live::Reload && t.reload_type == ServerReload::NPCEmotes);
		RowValues row{{"id","10"}, {"emoteid","42"}, {"event_","0"}, {"type","0"}, {"text","100% ready, $name"}};
		TEST_ASSERT(CheckRow(t, row).empty());
		row["event_"] = "8";
		row["type"] = "3";
		row["text"] = std::string(512, 'a') + "\xc3\xa9";
		TEST_ASSERT(CheckRow(t, row).empty());
		for (const auto& [key, value] : std::vector<std::pair<std::string, std::string>>{
			{"id","0"}, {"emoteid","0"}, {"event_","9"}, {"type","4"}, {"type","-1"},
			{"text"," \t"}, {"text",std::string("a\0b", 3)}, {"text",std::string(513, 'a') + "\xc3\xa9"}
		}) {
			auto bad = row;
			bad[key] = value;
			TEST_ASSERT(!CheckRow(t, bad).empty());
		}
		const auto effects = EffectsOf({
			Change("npc_emotes", "{\"id\":\"10\"}", Op::Update, std::string("{}"), std::string("{}")),
			Change("npc_emotes", "{\"id\":\"11\"}", Op::Delete, std::string("{}"), std::nullopt)
		}, false);
		TEST_ASSERT(effects.reload_mask == (1ull << ServerReload::NPCEmotes));
		TEST_ASSERT(effects.npc_types.empty() && effects.repop_zones.empty());
	}

	void EvolutionRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("items_evolving_details", {
			Col("id","int unsigned"), Col("item_id","int unsigned"), Col("item_evo_id","int unsigned"),
			Col("item_evolve_level","int unsigned"), Col("type","int unsigned"), Col("sub_type","varchar(200)"),
			Col("required_amount","bigint")
		}, {"id"}, error));
		const auto& t = Table("items_evolving_details");
		TEST_ASSERT(t.editable && t.live == Live::ZoneBoot && t.refs.size() == 1);
		RowValues row{{"id","1"},{"item_id","5"},{"item_evo_id","2"},{"item_evolve_level","1"},
			{"type","1"},{"sub_type","0"},{"required_amount","9223372036854775807"}};
		TEST_ASSERT(CheckRow(t, row).empty());
		for (const auto& [key, value] : std::vector<std::pair<std::string, std::string>>{
			{"id","0"},{"item_id","0"},{"item_evo_id","0"},{"item_evolve_level","128"},{"type","5"},
			{"sub_type","4"},{"required_amount","-1"},{"required_amount","9223372036854775808"}
		}) {
			auto bad = row;
			bad[key] = value;
			TEST_ASSERT(!CheckRow(t, bad).empty());
		}
		row["type"] = "3";
		row["sub_type"] = "1.2";
		TEST_ASSERT(CheckRow(t, row).empty());
		for (const auto sub : {"1.", "1.1", "01.2", "0", "1,2", "65535"}) {
			row["sub_type"] = sub;
			TEST_ASSERT(!CheckRow(t, row).empty());
		}
		row["type"] = "99";
		row["sub_type"] = "1";
		row["required_amount"] = "0";
		TEST_ASSERT(CheckRow(t, row).empty());
	}

	void AuraRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("auras", {
			Col("type","int"), Col("npc_type","int"), Col("name","varchar(64)"), Col("spell_id","int"),
			Col("distance","int"), Col("aura_type","int"), Col("spawn_type","int"), Col("movement","int"),
			Col("duration","int"), Col("icon","int"), Col("cast_time","int")
		}, {"type"}, error));
		const auto& t = Table("auras");
		TEST_ASSERT(t.editable && t.live == Live::OnDemand && t.refs.size() == 3);
		RowValues row{{"type","2"},{"npc_type","1"},{"name","Test"},{"spell_id","3"},{"distance","60"},
			{"aura_type","1"},{"spawn_type","0"},{"movement","0"},{"duration","5400"},{"icon","-1"},{"cast_time","-1"}};
		TEST_ASSERT(CheckRow(t, row).empty());
		row["name"] = std::string(61, 'a') + "\xc3\xa9";
		row["distance"] = "46340";
		row["duration"] = row["cast_time"] = "2147483";
		row["aura_type"] = "6";
		row["spawn_type"] = row["movement"] = "2";
		TEST_ASSERT(CheckRow(t, row).empty());
		for (const auto& [key, value] : std::vector<std::pair<std::string, std::string>>{
			{"name"," \t"}, {"name",std::string("a\0b", 3)}, {"name",std::string(62, 'a') + "\xc3\xa9"},
			{"type","1"}, {"npc_type","0"}, {"spell_id","1"}, {"distance","46341"}, {"distance","-1"},
			{"aura_type","7"}, {"movement","3"}, {"spawn_type","3"}, {"duration","-1"}, {"duration","2147484"},
			{"cast_time","2147484"}, {"cast_time","-2"}, {"icon","-2"}
		}) {
			auto bad = row;
			bad[key] = value;
			TEST_ASSERT(!CheckRow(t, bad).empty());
		}
	}

	void BotSpellRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("bot_spells_entries", {
			Col("id","int"), Col("npc_spells_id","int"), Col("spell_id","int"), Col("type","int"),
			Col("minlevel","int"), Col("maxlevel","int"), Col("min_hp","int"), Col("max_hp","int"),
			Col("bucket_name","text"), Col("bucket_value","text"), Col("bucket_comparison","int"), Col("resist_adjust","int")
		}, {"id"}, error));
		const auto& t = Table("bot_spells_entries");
		TEST_ASSERT(t.reload_type == ServerReload::NPCSpells && t.refs.size() == 2);
		RowValues row{{"id","1"},{"npc_spells_id","3002"},{"spell_id","3"},{"type","0"},{"minlevel","1"},
			{"maxlevel","255"},{"min_hp","20"},{"max_hp","0"},{"bucket_name",""},{"bucket_value",""},
			{"bucket_comparison","0"},{"resist_adjust","-32768"}};
		for (const auto type : {"0","57","100","101","113","200","201","202","203"}) {
			row["type"] = type;
			TEST_ASSERT(CheckRow(t, row).empty());
		}
		for (const auto type : {"58","99","114","199","204"}) {
			row["type"] = type;
			TEST_ASSERT(!CheckRow(t, row).empty());
		}
		row["type"] = "1";
		for (const auto& [key, value] : RowValues{{"maxlevel","0"},{"min_hp","101"},{"max_hp","19"},
			{"spell_id","1"},{"npc_spells_id","0"},{"bucket_name","gate"},{"bucket_comparison","10"},{"resist_adjust","32768"}}) {
			auto bad = row;
			bad[key] = value;
			TEST_ASSERT(!CheckRow(t, bad).empty());
		}
	}

	void RecipeRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("tradeskill_recipe", {Col("id","int"), Col("name","text"), Col("quest","tinyint")}, {"id"}, error));
		const auto& parent = Table("tradeskill_recipe");
		TEST_ASSERT(parent.live == Live::OnDemand && std::string(LiveName(parent.live)) == "on_demand");
		TEST_ASSERT(CheckRow(parent, {{"id","1"},{"name","Bread"},{"quest","0"}}).empty());
		TEST_ASSERT(!CheckRow(parent, {{"id","1"},{"name"," "},{"quest","2"}}).empty());
		TEST_ASSERT(InstallColumns("tradeskill_recipe_entries", {
			Col("id","int"), Col("recipe_id","int"), Col("item_id","int"), Col("iscontainer","tinyint"),
			Col("componentcount","tinyint"), Col("successcount","tinyint"), Col("failcount","tinyint"), Col("salvagecount","tinyint")
		}, {"id"}, error));
		const auto& t = Table("tradeskill_recipe_entries");
		TEST_ASSERT(t.order > parent.order && t.refs.size() == 1 && t.refs.front().table == parent.name);
		RowValues row{{"id","2"},{"recipe_id","1"},{"item_id","15"},{"iscontainer","1"},
			{"componentcount","0"},{"successcount","0"},{"failcount","0"},{"salvagecount","0"}};
		TEST_ASSERT(CheckRow(t, row).empty());
		row["componentcount"] = "1";
		TEST_ASSERT(!CheckRow(t, row).empty());
		row["iscontainer"] = "0";
		TEST_ASSERT(CheckRow(t, row).empty());
		for (const auto& [field, value] : std::vector<std::pair<std::string, std::string>>{
			{"componentcount","0"}, {"componentcount","11"}, {"successcount","-1"}, {"salvagecount","128"},
			{"item_id","0"}, {"recipe_id","0"}, {"failcount","-1"}
		}) {
			auto bad = row;
			bad[field] = value;
			TEST_ASSERT(!CheckRow(t, bad).empty());
		}
		row["successcount"] = "127";
		TEST_ASSERT(CheckRow(t, row).empty());
		TEST_ASSERT(RecipeProblem(true, false, 1, 10, 1).empty());
		TEST_ASSERT(RecipeProblem(true, true, 1, 1, 0).empty());
		TEST_ASSERT(RecipeProblem(false, false, 0, 0, 0).empty());
		TEST_ASSERT(!RecipeProblem(true, false, 1, 11, 1).empty());
		TEST_ASSERT(!RecipeProblem(true, false, 1, 1, 0).empty());
		TEST_ASSERT(!RecipeProblem(true, true, 0, 1, 0).empty());
		TEST_ASSERT(!RecipeProblem(true, true, 1, 0, 0).empty());
		std::vector<RowChange> rows{
			Change(t.name, R"({"id":"2"})", Op::Update, std::string(R"({"recipe_id":"1"})"), std::string(R"({"recipe_id":"8"})")),
			Change(parent.name, R"({"id":"9"})", Op::Delete, std::string("{}"), std::nullopt)
		};
		TEST_ASSERT(RecipeIdsOf(rows) == std::set<uint32_t>({1, 8, 9}));
		TEST_ASSERT(EffectsOf(rows, false).reload_mask == 0);
		TEST_ASSERT(!Table("alternate_currency").editable && !Table("alternate_currency").read_only_why.empty());
	}

	void DescriptorsTest()
	{
		using namespace hs::content::changes;
		// every table management.md's "Table descriptors" lists, with how it goes live
		for (const char* name : {"npc_types", "npc_types_tint", "npc_spells", "npc_spells_entries", "spells_new", "base_data", "items",
				 "damageshieldtypes", "horses", "start_zones", "starting_items",
				 "blocked_spells", "books", "fishing", "forage", "skill_caps",
				 "aa_ability", "aa_ranks", "aa_rank_effects", "aa_rank_prereqs", "hs_fellowship_kit_categories",
				 "hs_fellowship_kits", "loottable", "loottable_entries", "lootdrop", "lootdrop_entries", "global_loot", "merchantlist",
				 "faction_list", "faction_base_data", "faction_list_mod", "npc_faction", "npc_faction_entries",
				 "faction_association", "tasks", "task_activities", "tasksets", "spawngroup", "spawnentry", "grid",
				 "grid_entries", "graveyard", "spawn2"}) {
			const auto* t = FindTable(name);
			TEST_ASSERT(t != nullptr);
			TEST_ASSERT(t && t->from_schema);
		}
		TEST_ASSERT(Table("npc_types").live == Live::NpcTypes);
		TEST_ASSERT(Table("spells_new").live == Live::Feed);
		TEST_ASSERT(Table("base_data").live == Live::Feed &&
			Table("base_data").journal_domain == hs::content::kDomainBaseData);
		TEST_ASSERT(Table("base_data").journal_key == std::vector<std::string>({"level", "class"}));
		TEST_ASSERT(Table("skill_caps").live == Live::Feed &&
			Table("skill_caps").journal_domain == hs::content::kDomainSkillCaps &&
			Table("skill_caps").journal_key == std::vector<std::string>({"class_id", "skill_id"}) &&
			Table("skill_caps").journal_grouped && Table("skill_caps").check_row != nullptr);
		TEST_ASSERT(Table("damageshieldtypes").editable && Table("damageshieldtypes").live == Live::Feed &&
			Table("damageshieldtypes").journal_domain == hs::content::kDomainSpellServer &&
			Table("damageshieldtypes").journal_key == std::vector<std::string>({"spellid"}));
		TEST_ASSERT(Table("damageshieldtypes").refs.size() == 1 &&
			Table("damageshieldtypes").refs.front().column == "spellid" &&
			Table("damageshieldtypes").refs.front().table == "spells_new" &&
			Table("damageshieldtypes").refs.front().target == "id" &&
			!Table("damageshieldtypes").refs.front().zero_is_none);
		TEST_ASSERT(Table("horses").live == Live::ZoneBoot && !Table("horses").editable &&
			!Table("horses").read_only_why.empty());
		TEST_ASSERT(Table("start_zones").live == Live::OnDemand && !Table("start_zones").editable &&
			Table("start_zones").refs.size() == 2 && !Table("start_zones").read_only_why.empty());
		TEST_ASSERT(Table("start_zones").refs[0].column == "zone_id" &&
			Table("start_zones").refs[0].target == "zoneidnumber" && !Table("start_zones").refs[0].zero_is_none);
		TEST_ASSERT(Table("start_zones").refs[1].column == "bind_id" &&
			Table("start_zones").refs[1].target == "zoneidnumber" && Table("start_zones").refs[1].zero_is_none);
		TEST_ASSERT(Table("starting_items").live == Live::OnDemand && Table("starting_items").editable &&
			Table("starting_items").refs.size() == 8 && Table("starting_items").check_row != nullptr);
		TEST_ASSERT(Table("starting_items").refs.back().column == "zone_id_list" &&
			Table("starting_items").refs.back().table == "zone" && Table("starting_items").refs.back().list_separator == '|');
		TEST_ASSERT(Table("blocked_spells").live == Live::ZoneBoot && Table("blocked_spells").refs.size() == 2);
		TEST_ASSERT(Table("blocked_spells").refs[0].column == "spellid" &&
			Table("blocked_spells").refs[0].table == "spells_new" && Table("blocked_spells").refs[0].zero_is_none);
		TEST_ASSERT(Table("blocked_spells").refs[1].column == "zoneid" &&
			Table("blocked_spells").refs[1].table == "zone" && !Table("blocked_spells").refs[1].zero_is_none);
		TEST_ASSERT(Table("books").live == Live::OnDemand);
		TEST_ASSERT(Table("fishing").live == Live::OnDemand && Table("fishing").refs.size() == 3);
		TEST_ASSERT(Table("forage").live == Live::OnDemand && Table("forage").refs.size() == 2);
		TEST_ASSERT(Table("fishing").refs[0].column == "zoneid" && Table("fishing").refs[0].table == "zone" &&
			Table("fishing").refs[0].zero_is_none);
		TEST_ASSERT(Table("fishing").refs[1].column == "Itemid" && Table("fishing").refs[1].table == "items" &&
			!Table("fishing").refs[1].zero_is_none);
		TEST_ASSERT(Table("fishing").refs[2].column == "npc_id" && Table("fishing").refs[2].table == "npc_types" &&
			Table("fishing").refs[2].zero_is_none);
		TEST_ASSERT(Table("forage").refs[0].column == "zoneid" && Table("forage").refs[0].table == "zone" &&
			Table("forage").refs[0].zero_is_none);
		TEST_ASSERT(Table("forage").refs[1].column == "Itemid" && Table("forage").refs[1].table == "items" &&
			!Table("forage").refs[1].zero_is_none);
		TEST_ASSERT(Table("hs_fellowship_kits").live == Live::Feed);
		TEST_ASSERT(Table("lootdrop_entries").live == Live::Reload && Table("lootdrop_entries").reload_type == ServerReload::Loot);
		TEST_ASSERT(Table("global_loot").live == Live::ZoneBoot && Table("global_loot").refs.size() == 1);
		TEST_ASSERT(Table("merchantlist").reload_type == ServerReload::Merchants);
		TEST_ASSERT(Table("npc_spells").reload_type == ServerReload::NPCSpells);
		TEST_ASSERT(Table("npc_faction").reload_type == ServerReload::Factions);
		TEST_ASSERT(Table("tasksets").reload_type == ServerReload::Tasks);
		TEST_ASSERT(Table("spawnentry").live == Live::SpawnGroups && Table("spawnentry").id_column == "spawngroupID");
		TEST_ASSERT(Table("grid").live == Live::ZoneBoot && Table("grid_entries").live == Live::ZoneBoot);
		TEST_ASSERT(Table("graveyard").live == Live::ZoneBoot);
		TEST_ASSERT(Table("grid").order > Table("zone").order && Table("grid_entries").order > Table("grid").order &&
			Table("spawn2").order > Table("grid_entries").order);
		TEST_ASSERT(Table("grid").editable && Table("grid_entries").editable);
		TEST_ASSERT(Table("grid").check_row != nullptr && Table("grid_entries").check_row != nullptr);
		TEST_ASSERT(Table("grid").refs.size() == 1 && !Table("grid").refs[0].IsComposite() &&
			Table("grid").refs[0].column == "zoneid" && Table("grid").refs[0].table == "zone" &&
			Table("grid").refs[0].target == "zoneidnumber" && !Table("grid").refs[0].zero_is_none);
		TEST_ASSERT(Table("grid_entries").refs.size() == 2 && !Table("grid_entries").refs[0].IsComposite() &&
			Table("grid_entries").refs[0].column == "zoneid" && Table("grid_entries").refs[0].table == "zone" &&
			Table("grid_entries").refs[0].target == "zoneidnumber" && !Table("grid_entries").refs[0].zero_is_none &&
			Table("grid_entries").refs[1].IsComposite() && Table("grid_entries").refs[1].table == "grid" &&
			Table("grid_entries").refs[1].columns == std::vector<std::string>({"zoneid", "gridid"}) &&
			Table("grid_entries").refs[1].targets == std::vector<std::string>({"zoneid", "id"}) &&
			!Table("grid_entries").refs[1].zero_is_none);
		TEST_ASSERT(Table("graveyard").editable);
		TEST_ASSERT(Table("zone").refs.size() == 1 && Table("zone").refs.front().column == "graveyard_id" &&
			Table("zone").refs.front().table == "graveyard" && Table("zone").refs.front().zero_is_none);
		TEST_ASSERT(Table("spawn2").live == Live::Spawn2 && Table("spawn2").zone_column == "zone");
		// AAs editable now the registry serves them (R5; slice M6b); items editable (R3c is in); the client policy (M6b)
		for (const char* aa : {"aa_ability", "aa_ranks", "aa_rank_effects", "aa_rank_prereqs"}) {
			TEST_ASSERT(Table(aa).editable && Table(aa).live == Live::Feed);
		}
		TEST_ASSERT(Table("items").editable);
		TEST_ASSERT(FindTable("hs_client_policy") && Table("hs_client_policy").editable && Table("hs_client_policy").from_schema);
		// quest_scripts is known without information_schema
		TEST_ASSERT(Table("quest_scripts").loaded && !Table("quest_scripts").from_schema);
		TEST_ASSERT(std::string(LiveName(Live::SpawnGroups)) == "spawn_groups");
		// parents before children
		TEST_ASSERT(Table("loottable").order < Table("loottable_entries").order);
		TEST_ASSERT(Table("npc_types").order < Table("spawnentry").order);
		// the descriptors' references (management.md: lootdrop_entries.item_id -> items.id, spawnentry.npcID ->
		// npc_types.id, merchantlist.item -> items.id, npc_types.loottable_id -> loottable.id with 0 none, ...)
		const auto has_ref = [](const char* table, const char* column, const char* target_table, bool zero_none) {
			for (const auto& r : Table(table).refs) {
				if (r.column == column && r.table == target_table && r.target == "id" && r.zero_is_none == zero_none) {
					return true;
				}
			}
			return false;
		};
		TEST_ASSERT(has_ref("lootdrop_entries", "item_id", "items", false));
		TEST_ASSERT(has_ref("spawnentry", "npcID", "npc_types", false));
		TEST_ASSERT(has_ref("merchantlist", "item", "items", false));
		TEST_ASSERT(has_ref("npc_types", "loottable_id", "loottable", true));
		TEST_ASSERT(has_ref("npc_types", "npc_faction_id", "npc_faction", true));
		TEST_ASSERT(has_ref("npc_types", "npc_spells_id", "npc_spells", true));
		TEST_ASSERT(has_ref("task_activities", "taskid", "tasks", false));
		TEST_ASSERT(has_ref("hs_fellowship_kits", "category_id", "hs_fellowship_kit_categories", false));
	}

	void ColumnFromSchemaTest()
	{
		using namespace hs::content::changes;
		auto c = ColumnFromSchema("level", "tinyint", "tinyint(2) unsigned", "NO", std::nullopt, std::nullopt, std::nullopt,
			std::string("3"), std::string("0"), std::string("1"), "");
		TEST_ASSERT(c.is_unsigned && !c.nullable && c.has_default && c.default_value == std::optional<std::string>("1"));
		TEST_ASSERT(c.Writable() && !c.Binary());
		// enum members with a doubled quote; a quoted default with one
		c = ColumnFromSchema("kind", "enum", "enum('a','it''s','b')", "YES", std::string("latin1"), std::string("4"),
			std::string("4"), std::nullopt, std::nullopt, std::string("'it''s'"), "");
		TEST_ASSERT(c.values == std::vector<std::string>({"a", "it's", "b"}));
		TEST_ASSERT(c.nullable && c.default_value == std::optional<std::string>("it's"));
		// DEFAULT NULL, no default, an expression default
		c = ColumnFromSchema("x", "int", "int(11)", "YES", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
			std::string("NULL"), "");
		TEST_ASSERT(c.has_default && !c.default_value);
		c = ColumnFromSchema("x", "int", "int(11)", "NO", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
			std::nullopt, "");
		TEST_ASSERT(!c.has_default);
		c = ColumnFromSchema("t", "timestamp", "timestamp", "NO", std::nullopt, std::nullopt, std::nullopt, std::nullopt,
			std::nullopt, std::string("current_timestamp()"), "on update current_timestamp()");
		TEST_ASSERT(!c.has_default && c.on_update && !c.Writable());
		// generated and unknown types are read-only; blobs are binary
		TEST_ASSERT(!Col("g", "int(11)", false, std::nullopt, "VIRTUAL GENERATED").Writable());
		TEST_ASSERT(!Col("p", "point").Writable());
		TEST_ASSERT(Col("b", "blob").Binary() && Col("b", "blob").Writable());
		TEST_ASSERT(Col("ai", "int(11)", false, std::nullopt, "auto_increment").auto_increment);
		TEST_ASSERT(Col("u", "varchar(10)", false, std::nullopt, "", "utf8mb4").utf8);
	}

	void IntegerRangeTest()
	{
		using namespace hs::content::changes;
		const auto ok = [](const ColumnInfo& c, const char* v) { return CheckValue(c, std::string(v)).empty(); };
		const auto ti = Col("a", "tinyint(4)"), tu = Col("a", "tinyint(3) unsigned");
		TEST_ASSERT(ok(ti, "127") && ok(ti, "-128") && !ok(ti, "128") && !ok(ti, "-129"));
		TEST_ASSERT(ok(tu, "255") && ok(tu, "0") && ok(tu, "-0") && !ok(tu, "256") && !ok(tu, "-1"));
		TEST_ASSERT(CheckValue(tu, std::string("256")) == "256 is above 255");
		TEST_ASSERT(CheckValue(tu, std::string("-1")) == "-1 is below 0");
		const auto sm = Col("a", "smallint(6)"), md = Col("a", "mediumint(8) unsigned"), in = Col("a", "int(11)"), iu = Col("a", "int(10) unsigned");
		TEST_ASSERT(ok(sm, "32767") && !ok(sm, "32768") && ok(sm, "-32768") && !ok(sm, "-32769"));
		TEST_ASSERT(ok(md, "16777215") && !ok(md, "16777216"));
		TEST_ASSERT(ok(in, "2147483647") && !ok(in, "2147483648") && ok(in, "-2147483648"));
		TEST_ASSERT(ok(iu, "4294967295") && !ok(iu, "4294967296"));
		const auto bu = Col("a", "bigint(20) unsigned"), bs = Col("a", "bigint(20)");
		TEST_ASSERT(ok(bu, "18446744073709551615") && !ok(bu, "18446744073709551616") && !ok(bu, "99999999999999999999999"));
		TEST_ASSERT(ok(bs, "9223372036854775807") && !ok(bs, "9223372036854775808") && ok(bs, "-9223372036854775808"));
		// leading zeros are a number; anything else is not
		TEST_ASSERT(ok(tu, "007"));
		for (const char* bad : {"", "abc", "1.5", "1e3", " 1", "1 ", "+1", "--1", "0x10"}) {
			TEST_ASSERT(!ok(in, bad));
		}
		// NULL: only for a nullable column
		TEST_ASSERT(CheckValue(in, std::nullopt) == "must not be NULL");
		TEST_ASSERT(CheckValue(Col("a", "int(11)", true), std::nullopt).empty());
	}

	void DecimalAndFloatTest()
	{
		using namespace hs::content::changes;
		const auto ok = [](const ColumnInfo& c, const char* v) { return CheckValue(c, std::string(v)).empty(); };
		const auto d  = Col("a", "decimal(5,2)");
		TEST_ASSERT(d.precision == 5 && d.scale == 2);
		TEST_ASSERT(ok(d, "123.45") && ok(d, "-999.99") && ok(d, "0.5") && ok(d, "12") && ok(d, "000123.4"));
		TEST_ASSERT(!ok(d, "1234.5") && !ok(d, "1.234") && !ok(d, "1.") && !ok(d, ".5") && !ok(d, "a"));
		const auto f = Col("a", "float"), g = Col("a", "double");
		TEST_ASSERT(ok(f, "1.5") && ok(f, "-0.25") && ok(f, "1e3") && ok(f, "100"));
		TEST_ASSERT(!ok(f, "") && !ok(f, "abc") && !ok(f, "1.5x") && !ok(f, " 1") && !ok(f, "inf") && !ok(f, "nan"));
		TEST_ASSERT(!ok(f, "1e39") && ok(g, "1e39"));
	}

	void TextEnumDateTest()
	{
		using namespace hs::content::changes;
		const auto ok = [](const ColumnInfo& c, const std::string& v) { return CheckValue(c, v).empty(); };
		// latin1 VARCHAR counts bytes; utf8 counts characters and refuses bytes that are not UTF-8
		const auto l = Col("a", "varchar(5)"), u = Col("a", "varchar(5)", false, std::nullopt, "", "utf8mb4");
		TEST_ASSERT(ok(l, "abcde") && !ok(l, "abcdef") && !ok(l, "\xc3\xa9\xc3\xa9\xc3\xa9"));
		TEST_ASSERT(ok(u, "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9") && !ok(u, "abcdef") && !ok(u, "\xff"));
		TEST_ASSERT(CheckValue(l, std::string("abcdef")) == "is 6 bytes, longer than 5");
		TEST_ASSERT(ok(Col("t", "text"), std::string(65535, 'x')) && !ok(Col("t", "text"), std::string(65536, 'x')));
		// ENUM and SET members, exactly
		const auto e = Col("e", "enum('a','b')");
		TEST_ASSERT(ok(e, "a") && !ok(e, "c") && !ok(e, "A"));
		const auto st = hs::content::changes::ColumnFromSchema("s", "set", "set('x','y')", "NO", std::string("latin1"),
			std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, "");
		TEST_ASSERT(ok(st, "") && ok(st, "x") && ok(st, "x,y") && !ok(st, "x,z"));
		// dates and times
		TEST_ASSERT(ok(Col("d", "date"), "2026-12-12") && !ok(Col("d", "date"), "2026-1-2"));
		const auto dt = Col("d", "datetime");
		TEST_ASSERT(ok(dt, "2026-12-12 10:00:00") && ok(dt, "2026-12-12") && ok(dt, "2026-12-12 10:00:00.123") && !ok(dt, "2026-12-12T10:00:00"));
		TEST_ASSERT(ok(Col("t", "time"), "838:59:59") && ok(Col("t", "time"), "-01:00:00") && !ok(Col("t", "time"), "1:2"));
		TEST_ASSERT(ok(Col("y", "year"), "2026") && !ok(Col("y", "year"), "20x6"));
	}

	void InstallColumnsTest()
	{
		using namespace hs::content::changes;
		std::string e;
		// a table without a primary key, or a key that cannot be written, is not editable
		TEST_ASSERT(!InstallColumns("tasks", {Col("id", "int(11)")}, {}, e));
		TEST_ASSERT(!Table("tasks").loaded);
		TEST_ASSERT(!InstallColumns("tasks", {Col("id", "int(11)", false, std::nullopt, "VIRTUAL GENERATED")}, {"id"}, e));
		TEST_ASSERT(!InstallColumns("quest_scripts", {Col("path", "varchar(255)")}, {"path"}, e)); // not from_schema
		TEST_ASSERT(!InstallColumns("no_such_table", {Col("id", "int(11)")}, {"id"}, e));
		// written and hashed: the writable columns in name order; the rest server-maintained
		TEST_ASSERT(InstallColumns("tasks", {
			Col("title", "varchar(100)", false, std::string("''")), Col("id", "int(11) unsigned"),
			Col("blob_data", "blob", true), Col("touched", "timestamp", false, std::nullopt, "on update current_timestamp()"),
			Col("double_id", "int(11)", false, std::nullopt, "STORED GENERATED"),
		}, {"id"}, e));
		const auto& t = Table("tasks");
		TEST_ASSERT(t.loaded && t.key == std::vector<std::string>({"id"}));
		TEST_ASSERT(t.columns == std::vector<std::string>({"blob_data", "id", "title"}));
		TEST_ASSERT(t.server_maintained == std::set<std::string>({"double_id", "touched"}));
		TEST_ASSERT(t.binary == std::vector<std::string>({"blob_data"}) && t.nullable == std::set<std::string>({"blob_data"}));
		TEST_ASSERT(t.info.size() == 5 && t.label == "title");
		// a stored row's server-maintained columns are not hashed
		RowValues stored{{"id", std::string("1")}, {"title", std::string("x")}, {"blob_data", std::nullopt}, {"touched", std::string("2026-01-01 00:00:00")}};
		auto      later       = stored;
		later["touched"]      = std::string("2026-12-12 00:00:00");
		TEST_ASSERT(CanonicalJson(stored, t.server_maintained) == CanonicalJson(later, t.server_maintained));
		// SQL from the installed columns: blobs read with LENGTH(), only descriptor columns written
		const hs::content::changes::Escape esc = &ContentChangesTest::Esc;
		TEST_ASSERT_EQUALS(
			SelectSql(t, {{"id", std::string("7")}}, esc, false),
			std::string("SELECT LENGTH(`blob_data`), `blob_data`, `id`, `title` FROM `tasks` WHERE `id` = '7'")
		);
		RowValues row{{"id", std::string("7")}, {"title", std::string("a'b")}, {"blob_data", std::nullopt}, {"touched", std::string("x")}};
		TEST_ASSERT_EQUALS(
			InsertSql(t, row, {}, esc),
			std::string("INSERT INTO `tasks` (`blob_data`, `id`, `title`) VALUES (NULL, '7', 'a\\'b')")
		);
		// a reference whose column the schema lacks is dropped
		TEST_ASSERT(InstallColumns("task_activities", {Col("activityid", "int(11)"), Col("description", "text")}, {"activityid"}, e));
		TEST_ASSERT(Table("task_activities").refs.empty());
		TEST_ASSERT(InstallColumns("task_activities", {Col("taskid", "int(11) unsigned"), Col("activityid", "int(11)")}, {"taskid", "activityid"}, e));
		TEST_ASSERT_EQUALS(Table("task_activities").refs.size(), static_cast<size_t>(1));
		TEST_ASSERT(Table("task_activities").key == std::vector<std::string>({"taskid", "activityid"}));
		TEST_ASSERT_EQUALS(
			CountSql("lootdrop_entries", "item_id", "1'0", esc),
			std::string("SELECT COUNT(*) FROM (SELECT 1 FROM `lootdrop_entries` WHERE `item_id` = '1\\'0' LIMIT 1000) AS matched")
		);
		TEST_ASSERT_EQUALS(ReferencePredicateSql("item_id", "1'0", esc), std::string("`item_id` = '1\\'0'"));
		TEST_ASSERT_EQUALS(
			ReferencePredicateSql("zone_id_list", "7", esc, '|'),
			std::string("FIND_IN_SET('7', REPLACE(COALESCE(`zone_id_list`,''),'|',',')) > 0")
		);
		TEST_ASSERT_EQUALS(
			CountSql("starting_items", "zone_id_list", "7", esc, '|'),
			std::string("SELECT COUNT(*) FROM (SELECT 1 FROM `starting_items` WHERE FIND_IN_SET('7', REPLACE(COALESCE(`zone_id_list`,''),'|',',')) > 0 LIMIT 1000) AS matched")
		);
	}

	void CheckRowTest()
	{
		using namespace hs::content::changes;
		InstallLoot();
		const auto& t = Table("lootdrop_entries");
		RowValues   row{{"lootdrop_id", std::string("5")}, {"item_id", std::string("1001")}, {"chance", std::string("100")}, {"item_charges", std::string("1")}};
		TEST_ASSERT(CheckRow(t, row).empty());
		row["chance"]       = std::string("lots");
		row["item_charges"] = std::string("70000");
		auto bad            = CheckRow(t, row);
		TEST_ASSERT_EQUALS(bad.size(), static_cast<size_t>(2));
		TEST_ASSERT(bad[0] == "lootdrop_entries.chance: 'lots' is not a number");
		TEST_ASSERT(bad[1] == "lootdrop_entries.item_charges: 70000 is above 65535");
		row.erase("chance");
		TEST_ASSERT(CheckRow(t, row).size() == 2 && CheckRow(t, row)[0] == "lootdrop_entries.chance: missing");
		// quest_scripts has no column types to check
		TEST_ASSERT(CheckRow(Scripts(), {{"path", std::string("a")}}).empty());
	}

	void FillRowTest()
	{
		using namespace hs::content::changes;
		InstallLoot();
		const auto& t = Table("lootdrop_entries");
		RowValues   out;
		std::string e;
		// an insert takes the defaults of what it leaves out; the key comes from the key
		TEST_ASSERT(FillRow(t, {{"chance", std::string("100")}}, std::nullopt, true, out, e));
		TEST_ASSERT(out["chance"] == std::optional<std::string>("100") && out["item_charges"] == std::optional<std::string>("1"));
		TEST_ASSERT(!out.count("lootdrop_id"));
		RowValues key{{"lootdrop_id", std::string("5")}, {"item_id", std::string("1001")}}, row;
		TEST_ASSERT(RowFromRequest(t, key, out, row, e));
		TEST_ASSERT(row.size() == 4 && row["item_id"] == std::optional<std::string>("1001"));
		// a column with no default must be given
		TEST_ASSERT(!FillRow(Table("npc_types"), {{"id", std::string("9")}}, std::nullopt, true, out, e));
		TEST_ASSERT(e.find("npc_types.name has no default") != std::string::npos);
		// DEFAULT NULL fills null
		TEST_ASSERT(FillRow(Table("spawn2"), {}, std::nullopt, true, out, e) && out.count("zone") && !out["zone"]);
		// an update takes the rest from the row now
		RowValues now{{"lootdrop_id", std::string("5")}, {"item_id", std::string("1001")}, {"chance", std::string("10")}, {"item_charges", std::string("3")}};
		TEST_ASSERT(FillRow(t, {{"chance", std::string("100")}}, now, false, out, e));
		TEST_ASSERT(out["chance"] == std::optional<std::string>("100") && out["item_charges"] == std::optional<std::string>("3") && out.size() == 4);
		// names it does not know are left for RowFromRequest to refuse
		TEST_ASSERT(FillRow(t, {{"evil", std::string("1")}}, now, false, out, e));
		TEST_ASSERT(!RowFromRequest(t, key, out, row, e));
		// a partial rebase (slice M8) fills from the row now, not the draft's old copy: the other side's
		// item_charges 3 is kept, where the draft still holds the old base's 1
		RowValues drafted{{"lootdrop_id", std::string("5")}, {"item_id", std::string("1001")}, {"chance", std::string("50")}, {"item_charges", std::string("1")}};
		TEST_ASSERT(FillRow(t, {{"chance", std::string("50")}}, PartialFillFrom(drafted, now, true), false, out, e));
		TEST_ASSERT(out["chance"] == std::optional<std::string>("50") && out["item_charges"] == std::optional<std::string>("3"));
		TEST_ASSERT(FillRow(t, {{"chance", std::string("60")}}, PartialFillFrom(drafted, now, false), false, out, e));
		TEST_ASSERT(out["chance"] == std::optional<std::string>("60") && out["item_charges"] == std::optional<std::string>("1"));
	}

	void ReferencesTest()
	{
		using namespace hs::content::changes;
		InstallLoot();
		// the database the counts come from: (table, column, value) -> rows
		std::map<std::tuple<std::string, std::string, std::string>, uint64_t> db{
			{{"lootdrop", "id", "5"}, 1}, {{"items", "id", "1001"}, 1}, {{"loottable", "id", "7"}, 1},
		};
		const CountRows count = [&](const std::string& t, const std::string& c, const std::string& v, char) -> std::optional<uint64_t> {
			const auto it = db.find({t, c, v});
			return it == db.end() ? 0 : it->second;
		};
		std::vector<RowChange> rows{
			Change("lootdrop_entries", "{\"item_id\":\"1001\",\"lootdrop_id\":\"5\"}", Op::Insert, std::nullopt,
				std::string("{\"chance\":\"100\",\"item_charges\":\"1\",\"item_id\":\"1001\",\"lootdrop_id\":\"5\"}")),
		};
		auto checks = ReferencesOf(rows);
		TEST_ASSERT_EQUALS(checks.size(), static_cast<size_t>(2));
		TEST_ASSERT(checks[0].table == "lootdrop" && checks[0].value == "5" && !checks[0].orphan);
		TEST_ASSERT(checks[1].table == "items" && checks[1].column == "id" && checks[1].value == "1001");
		TEST_ASSERT(CheckReferences(rows, count).errors.empty());
		// an item that does not exist is an error
		rows[0].new_row = "{\"chance\":\"100\",\"item_charges\":\"1\",\"item_id\":\"999999\",\"lootdrop_id\":\"5\"}";
		auto r = CheckReferences(rows, count);
		TEST_ASSERT(r.ok && r.errors.size() == 1 && r.errors[0].find("names items id 999999, which does not exist") != std::string::npos);
		// unless the same change set inserts it: the counts are read after the writes
		db[{"items", "id", "999999"}] = 1;
		TEST_ASSERT(CheckReferences(rows, count).errors.empty());
		// 0 names nothing where the descriptor says so (npc_types.loottable_id), and a value already missing
		// before an update only warns
		std::vector<RowChange> npc{
			Change("npc_types", "{\"id\":\"9\"}", Op::Update,
				std::string("{\"armortint_id\":\"0\",\"id\":\"9\",\"loottable_id\":\"44\",\"name\":\"a\"}"),
				std::string("{\"armortint_id\":\"0\",\"id\":\"9\",\"loottable_id\":\"44\",\"name\":\"b\"}")),
		};
		r = CheckReferences(npc, count);
		TEST_ASSERT(r.errors.empty() && r.warnings.size() == 1 && r.warnings[0].find("did before this change too") != std::string::npos);
		npc[0].new_row = "{\"armortint_id\":\"0\",\"id\":\"9\",\"loottable_id\":\"45\",\"name\":\"b\"}";
		TEST_ASSERT_EQUALS(CheckReferences(npc, count).errors.size(), static_cast<size_t>(1));
		npc[0].new_row = "{\"armortint_id\":\"0\",\"id\":\"9\",\"loottable_id\":\"0\",\"name\":\"b\"}";
		TEST_ASSERT(ReferencesOf(npc).empty());
		// an unchanged broken reference (a warning) does not stand in for a new one naming the same missing target
		std::vector<RowChange> both{
			Change("merchantlist", "{\"merchantid\":\"1\",\"slot\":\"1\"}", Op::Update,
				std::string("{\"item\":\"999\",\"merchantid\":\"1\",\"slot\":\"1\"}"),
				std::string("{\"item\":\"999\",\"merchantid\":\"1\",\"slot\":\"1\"}")),
			Change("lootdrop_entries", "{\"item_id\":\"999\",\"lootdrop_id\":\"5\"}", Op::Insert, std::nullopt,
				std::string("{\"chance\":\"100\",\"item_charges\":\"1\",\"item_id\":\"999\",\"lootdrop_id\":\"5\"}")),
		};
		r = CheckReferences(both, count);
		TEST_ASSERT_EQUALS(r.warnings.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(r.errors.size(), static_cast<size_t>(1));
		TEST_ASSERT(r.errors[0].find("lootdrop_entries") != std::string::npos);
		// and the other order too
		std::swap(both[0], both[1]);
		r = CheckReferences(both, count);
		TEST_ASSERT(r.warnings.size() == 1 && r.errors.size() == 1);
		// a failed count fails the check (never passes it)
		const CountRows broken = [](const std::string&, const std::string&, const std::string&, char) -> std::optional<uint64_t> { return std::nullopt; };
		r = CheckReferences(rows, broken);
		TEST_ASSERT(!r.ok && !r.errors.empty());
	}

	// Zone rows are editable, apply at boot, and versions share their zone number.
	void ZoneRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("zone", {
			Col("id", "int(10) unsigned"), Col("zoneidnumber", "int(11)"), Col("short_name", "varchar(32)"),
			Col("version", "tinyint(3) unsigned"), Col("min_level", "tinyint(3) unsigned"),
			Col("max_level", "tinyint(3) unsigned"),
		}, {"id"}, error));
		const auto* zone = FindTable("zone");
		TEST_ASSERT(zone && zone->editable && zone->live == Live::ZoneBoot && zone->zone_column == "short_name");
		RowValues row{{"id", "1"}, {"zoneidnumber", "10"}, {"short_name", "alpha"}, {"version", "0"},
			{"min_level", "0"}, {"max_level", "255"}};
		TEST_ASSERT(CheckRow(*zone, row).empty());
		for (const auto& [column, value] : std::vector<std::pair<std::string, std::string>>{
			{"zoneidnumber", "0"}, {"version", "256"}, {"short_name", ""}, {"short_name", "a b"},
			{"max_level", "-1"},
		}) {
			auto bad = row;
			bad[column] = value;
			TEST_ASSERT(!CheckRow(*zone, bad).empty());
		}
		row["min_level"] = "50";
		row["max_level"] = "10";
		TEST_ASSERT(!CheckRow(*zone, row).empty());

		TEST_ASSERT(InstallColumns("grid", {
			Col("id", "int(10)"), Col("zoneid", "int(10)"), Col("type", "int(10)"), Col("type2", "int(10)"),
		}, {"zoneid", "id"}, error));
		const std::vector<RowChange> rows{Change("zone", "{\"id\":\"2\"}", Op::Delete,
			std::string("{\"id\":\"2\",\"short_name\":\"alpha\",\"zoneidnumber\":\"10\"}"), std::nullopt)};
		uint64_t zones_left = 1;
		const CountRows count = [&](const std::string& table, const std::string&, const std::string&,
		                            char) -> std::optional<uint64_t> {
			return table == "zone" ? zones_left : 3;
		};
		TEST_ASSERT(CheckReferences(rows, count).errors.empty());
		zones_left = 0;
		TEST_ASSERT(!CheckReferences(rows, count).errors.empty());
	}

	void OrphansTest()
	{
		using namespace hs::content::changes;
		InstallLoot();
		std::map<std::tuple<std::string, std::string, std::string>, uint64_t> db{
			{{"loottable_entries", "lootdrop_id", "5"}, 2}, {{"lootdrop_entries", "lootdrop_id", "5"}, 1},
		};
		const CountRows count = [&](const std::string& t, const std::string& c, const std::string& v, char) -> std::optional<uint64_t> {
			const auto it = db.find({t, c, v});
			return it == db.end() ? 0 : it->second;
		};
		std::vector<RowChange> rows{
			Change("lootdrop", "{\"id\":\"5\"}", Op::Delete, std::string("{\"id\":\"5\",\"name\":\"x\"}"), std::nullopt),
		};
		const auto orphans = OrphansOf(rows);
		TEST_ASSERT_EQUALS(orphans.size(), static_cast<size_t>(2));
		TEST_ASSERT(orphans[0].orphan && orphans[0].table == "loottable_entries" && orphans[0].column == "lootdrop_id" && orphans[0].value == "5");
		TEST_ASSERT(orphans[1].table == "lootdrop_entries");
		auto r = CheckReferences(rows, count);
		TEST_ASSERT_EQUALS(r.errors.size(), static_cast<size_t>(2));
		TEST_ASSERT(r.errors[0].find("2 loottable_entries rows still name it") != std::string::npos);
		// the same change set removing them too (counted after its writes): nothing left
		db.clear();
		TEST_ASSERT(CheckReferences(rows, count).errors.empty());
		// an NPC type still named by a spawn entry
		db[{"spawnentry", "npcID", "9"}] = 1;
		std::vector<RowChange> npc{Change("npc_types", "{\"id\":\"9\"}", Op::Delete, std::string("{\"id\":\"9\",\"name\":\"a\"}"), std::nullopt)};
		r = CheckReferences(npc, count);
		TEST_ASSERT(r.errors.size() == 1 && r.errors[0].find("spawnentry row still names it (npcID = 9)") != std::string::npos);
		// inserts and updates leave nothing orphaned
		TEST_ASSERT(OrphansOf({Change("lootdrop", "{\"id\":\"5\"}", Op::Update, std::string("{\"id\":\"5\"}"), std::string("{\"id\":\"5\"}"))}).empty());
	}

	void ContentEffectsTest()
	{
		using namespace hs::content::changes;
		InstallLoot();
		std::vector<RowChange> rows{
			Change("npc_types", "{\"id\":\"9\"}", Op::Update, std::string("{\"id\":\"9\",\"name\":\"a\"}"), std::string("{\"id\":\"9\",\"name\":\"b\"}")),
			Change("lootdrop_entries", "{\"item_id\":\"1\",\"lootdrop_id\":\"5\"}", Op::Insert, std::nullopt, std::string("{}")),
			Change("merchantlist", "{\"merchantid\":\"3\",\"slot\":\"1\"}", Op::Delete, std::string("{}"), std::nullopt),
			Change("spawnentry", "{\"npcID\":\"9\",\"spawngroupID\":\"12\"}", Op::Insert, std::nullopt, std::string("{\"npcID\":\"9\",\"spawngroupID\":\"12\"}")),
			Change("spawngroup", "{\"id\":\"13\"}", Op::Update, std::string("{\"id\":\"13\"}"), std::string("{\"id\":\"13\"}")),
			Change("spawn2", "{\"id\":\"100\"}", Op::Update, std::string("{\"id\":\"100\",\"zone\":\"qeynos2\"}"), std::string("{\"id\":\"100\",\"zone\":\"qeynos\"}")),
			Change("spells_new", "{\"id\":\"3\"}", Op::Update, std::string("{\"id\":\"3\"}"), std::string("{\"id\":\"3\"}")),
			Change("npc_types_tint", "{\"id\":\"4\"}", Op::Update, std::string("{\"id\":\"4\"}"), std::string("{\"id\":\"4\"}")),
		};
		auto e = EffectsOf(rows, false);
		TEST_ASSERT(e.npc_types == std::set<uint32_t>({9}));
		TEST_ASSERT(e.spawn_groups == std::set<uint32_t>({12, 13}));
		TEST_ASSERT(e.reload_mask == ((1ull << ServerReload::Loot) | (1ull << ServerReload::Merchants)));
		TEST_ASSERT(e.repop_zones.empty() && !e.quests);
		TEST_ASSERT(TintIdsOf(rows) == std::set<uint32_t>({4}));
		TEST_ASSERT(SpawnGroupIdsOf(rows) == std::set<uint32_t>({12, 13}));
		TEST_ASSERT(SpawnZonesOf(rows) == std::vector<std::string>({"qeynos2", "qeynos"}));
		// with a repop: the spawn points' zones (before and after) and the resolved ones, each once; resolved tint
		// NPC types join the invalidated ones
		EffectOptions o;
		o.repop          = true;
		o.more_zones     = {"qeynos", "freportn"};
		o.more_npc_types = {77};
		e                = EffectsOf(rows, o);
		TEST_ASSERT(e.repop_zones == std::vector<std::string>({"qeynos2", "qeynos", "freportn"}));
		TEST_ASSERT(e.npc_types == std::set<uint32_t>({9, 77}));
		// and the content.published request carries them, as a repop
		const auto j = hs::control::protocol::PublishedJson(e);
		TEST_ASSERT(j["spawns"] == "repop" && j["spawn_zones"].size() == 3 && j["reloads"].size() == 2);
		// a journaled row alone reloads nothing (the adopt carries it)
		e = EffectsOf({rows[6]}, false);
		TEST_ASSERT(e.npc_types.empty() && e.spawn_groups.empty() && !e.reload_mask && !e.quests);
	}

	void ContentWriteOrderTest()
	{
		using namespace hs::content::changes;
		std::vector<RowChange> rows{
			Change("lootdrop_entries", "{\"item_id\":\"1\",\"lootdrop_id\":\"5\"}", Op::Insert, std::nullopt, std::string("{}")),
			Change("lootdrop", "{\"id\":\"5\"}", Op::Insert, std::nullopt, std::string("{}")),
			Change("spawnentry", "{\"npcID\":\"9\",\"spawngroupID\":\"1\"}", Op::Delete, std::string("{}"), std::nullopt),
			Change("npc_types", "{\"id\":\"9\"}", Op::Delete, std::string("{}"), std::nullopt),
			Change("npc_types", "{\"id\":\"10\"}", Op::Insert, std::nullopt, std::string("{}")),
		};
		const auto order = WriteOrder(rows);
		// deletes first, children (spawnentry) before parents (npc_types); then inserts, parents first
		TEST_ASSERT(order[0] == &rows[2] && order[1] == &rows[3]);
		TEST_ASSERT(order[2] == &rows[1] && order[3] == &rows[0] && order[4] == &rows[4]);
	}

	void ContentRevertTest()
	{
		using namespace hs::content::changes;
		// a published set of content rows: each revert row puts back the before value, based on the after value
		const std::string v1 = "{\"id\":\"3\",\"name\":\"Summon Corpse\"}";
		const std::string v2 = "{\"id\":\"3\",\"name\":\"Control Test Spell\"}";
		const std::string ld = "{\"chance\":\"100\",\"item_charges\":\"1\",\"item_id\":\"1001\",\"lootdrop_id\":\"5\"}";
		std::vector<RowChange> published{
			Change("spells_new", "{\"id\":\"3\"}", Op::Update, v1, v2),
			Change("lootdrop_entries", "{\"item_id\":\"1001\",\"lootdrop_id\":\"5\"}", Op::Insert, std::nullopt, ld),
			Change("lootdrop", "{\"id\":\"6\"}", Op::Delete, std::string("{\"id\":\"6\",\"name\":\"old\"}"), std::nullopt),
		};
		std::vector<RowChange> revert;
		for (const auto& p : published) {
			revert.push_back(RevertOf(p));
		}
		TEST_ASSERT(revert[0].op == Op::Update && revert[0].new_row == std::optional<std::string>(v1) && revert[0].base_hash == std::optional<std::string>(CanonicalHash(v2)));
		TEST_ASSERT(revert[1].op == Op::Delete && revert[1].base_row == std::optional<std::string>(ld) && !revert[1].new_row);
		TEST_ASSERT(revert[2].op == Op::Insert && !revert[2].base_hash && revert[2].new_row == std::optional<std::string>("{\"id\":\"6\",\"name\":\"old\"}"));
		// each revert row is clean against the state the publish left
		TEST_ASSERT(CheckBase(revert[0], CanonicalHash(v2)) == Conflict::None);
		TEST_ASSERT(CheckBase(revert[1], CanonicalHash(ld)) == Conflict::None);
		TEST_ASSERT(CheckBase(revert[2], std::nullopt) == Conflict::None);
		// and conflicts, row by row, once someone changed a row since
		TEST_ASSERT(CheckBase(revert[0], CanonicalHash(v1)) == Conflict::Changed);
		// the revert writes children's deletes before parents' inserts
		const auto order = WriteOrder(revert);
		TEST_ASSERT(order[0] == &revert[1]);
		// the revert's effects reload what the publish did
		InstallLoot();
		TEST_ASSERT(EffectsOf(revert, false).reload_mask == EffectsOf(published, false).reload_mask);
	}

	void FloatHashStableTest()
	{
		using namespace hs::content::changes;
		InstallLoot();
		const auto& t = Table("lootdrop_entries");
		// two reads of the same stored row (the text protocol prints a FLOAT the same way each time) hash the same
		std::vector<const char*> fields{"100", "3", "1001", "5"};
		const auto               a = RowFromSelect(t, fields);
		const auto               b = RowFromSelect(t, fields);
		TEST_ASSERT(a.at("chance") == std::optional<std::string>("100") && a.at("lootdrop_id") == std::optional<std::string>("5"));
		TEST_ASSERT(CanonicalHash(CanonicalJson(a, t.server_maintained)) == CanonicalHash(CanonicalJson(b, t.server_maintained)));
		// a value written as 100.0 reads back as 100: the drafted text and the stored text differ, which is why the
		// publish keeps what it reads back as the published row (a revert based on the drafted text would conflict)
		auto drafted      = a;
		drafted["chance"] = std::string("100.0");
		TEST_ASSERT(CheckValue(*t.Column("chance"), drafted["chance"]).empty());
		TEST_ASSERT(CanonicalHash(CanonicalJson(drafted, t.server_maintained)) != CanonicalHash(CanonicalJson(a, t.server_maintained)));
		RowChange published;
		published.op      = Op::Update;
		published.new_row = CanonicalJson(a, t.server_maintained); // as read back
		TEST_ASSERT(CheckBase(RevertOf(published), CanonicalHash(CanonicalJson(b, t.server_maintained))) == Conflict::None);
	}

	void DocumentDescriptorTest()
	{
		using namespace hs::content::changes;
		std::string e;
		// a document descriptor needs every hook, a key and a free name
		TableInfo incomplete;
		incomplete.name     = "test_doc_incomplete";
		incomplete.key      = {"name"};
		incomplete.document = std::make_shared<DocumentHooks>();
		TEST_ASSERT(!RegisterTable(incomplete, e));
		TableInfo taken;
		taken.name = "npc_types";
		TEST_ASSERT(!RegisterTable(taken, e));

		// a store of documents the hooks read and write
		static std::map<std::string, std::string> store;
		static std::vector<std::string>           calls;
		store = {{"tillin", "{\"a\":1}"}};
		calls.clear();
		auto hooks       = std::make_shared<DocumentHooks>();
		hooks->read      = [](DBcore&, const RowValues& key, bool for_update, std::optional<std::string>& doc, std::string&) {
			calls.push_back(for_update ? "read for update" : "read");
			const auto it = store.find(*key.at("name"));
			doc           = it == store.end() ? std::nullopt : std::optional<std::string>(it->second);
			return true;
		};
		hooks->canonical = [](const RowValues&, const std::string& given, std::string& canonical, std::string& error) {
			if (given.empty() || given[0] != '{') {
				error = "not a document";
				return false;
			}
			canonical = given;
			return true;
		};
		hooks->write = [](DBcore&, const RowValues& key, const std::string& doc, bool insert, std::string&) {
			calls.push_back(insert ? "insert" : "update");
			store[*key.at("name")] = doc;
			return true;
		};
		hooks->remove = [](DBcore&, const RowValues& key, std::string&) {
			calls.push_back("remove");
			store.erase(*key.at("name"));
			return true;
		};
		if (!FindTable("test_doc")) {
			TableInfo doc;
			doc.name     = "test_doc";
			doc.section  = "quests";
			doc.key      = {"name"};
			doc.order    = 50;
			doc.document = hooks;
			TEST_ASSERT(RegisterTable(doc, e));
		}
		const auto& t = Table("test_doc");
		TEST_ASSERT(t.IsDocument() && t.live == Live::Document && t.loaded && !t.from_schema);
		TEST_ASSERT(t.columns == std::vector<std::string>({"document", "name"}));

		DBcore db; // never touched by these hooks
		bool   ok = false;
		auto   cur = ReadCurrent(db, t, {{"name", std::string("tillin")}}, true, ok, e);
		TEST_ASSERT(ok && cur.canonical == std::optional<std::string>("{\"a\":1}") && cur.hash == std::optional<std::string>(CanonicalHash("{\"a\":1}")));
		TEST_ASSERT(cur.row && cur.row->at("document") == std::optional<std::string>("{\"a\":1}"));
		TEST_ASSERT(!ReadCurrent(db, t, {{"name", std::string("nobody")}}, false, ok, e).row && ok);

		// writes go through the hooks: insert, update, remove
		RowChange c = Change("test_doc", "{\"name\":\"bob\"}", Op::Insert, std::nullopt, std::string("{\"b\":2}"));
		TEST_ASSERT(WriteChange(db, t, c, {}, e) && store["bob"] == "{\"b\":2}");
		c = Change("test_doc", "{\"name\":\"tillin\"}", Op::Update, std::string("{\"a\":1}"), std::string("{\"a\":3}"));
		TEST_ASSERT(WriteChange(db, t, c, {}, e) && store["tillin"] == "{\"a\":3}");
		// its revert puts the document back, based on the new one
		auto r = RevertOf(c);
		TEST_ASSERT(CheckBase(r, ReadCurrent(db, t, {{"name", std::string("tillin")}}, true, ok, e).hash) == Conflict::None);
		TEST_ASSERT(WriteChange(db, t, r, {}, e) && store["tillin"] == "{\"a\":1}");
		c = Change("test_doc", "{\"name\":\"bob\"}", Op::Delete, std::string("{\"b\":2}"), std::nullopt);
		TEST_ASSERT(WriteChange(db, t, c, {}, e) && !store.count("bob"));
		TEST_ASSERT(calls == std::vector<std::string>({"read for update", "read", "insert", "update", "read for update", "update", "remove"}));
		// a document row names no references and reloads nothing of its own (its domain handler journals it)
		TEST_ASSERT(ReferencesOf({c}).empty());
		const auto eff = EffectsOf({c}, false);
		TEST_ASSERT(eff.npc_types.empty() && !eff.reload_mask && !eff.quests);
	}

	void NormalizeKeyTest()
	{
		using namespace hs::content::changes;
		InstallLoot();
		// an integer key in plain decimal: "03", "+3" and "3" are one row
		for (const char* given : {"03", "+3", "3", "0003"}) {
			RowValues key{{"id", std::string(given)}};
			NormalizeKey(Table("npc_types"), key, std::nullopt);
			TEST_ASSERT_EQUALS(KeyJson(key), std::string("{\"id\":\"3\"}"));
		}
		RowValues zero{{"id", std::string("-000")}};
		NormalizeKey(Table("npc_types"), zero, std::nullopt);
		TEST_ASSERT_EQUALS(*zero["id"], std::string("0"));
		RowValues negative{{"id", std::string("-07")}};
		NormalizeKey(Table("npc_types"), negative, std::nullopt);
		TEST_ASSERT_EQUALS(*negative["id"], std::string("-7"));
		// not an integer: left for CheckRow
		RowValues bad{{"id", std::string("3x")}};
		NormalizeKey(Table("npc_types"), bad, std::nullopt);
		TEST_ASSERT_EQUALS(*bad["id"], std::string("3x"));
		// the row as read: its stored key text (a case-insensitive collation's match)
		RowValues text{{"merchantid", std::string("01")}, {"slot", std::string("2")}};
		NormalizeKey(Table("merchantlist"), text, RowValues{{"merchantid", std::string("1")}, {"slot", std::string("2")}, {"item", std::string("5")}});
		TEST_ASSERT_EQUALS(KeyJson(text), std::string("{\"merchantid\":\"1\",\"slot\":\"2\"}"));
	}

	void JournalKeysTest()
	{
		using namespace hs::content::changes;
		namespace hc = hs::content;
		InstallLoot();
		std::string e;
		TEST_ASSERT(InstallColumns("hs_fellowship_kits", {Col("kit_id", "int(10) unsigned"), Col("name", "varchar(64)")}, {"kit_id"}, e));
		TEST_ASSERT_EQUALS(static_cast<int>(Table("spells_new").journal_domain), static_cast<int>(hc::kDomainSpells));
		TEST_ASSERT_EQUALS(static_cast<int>(Table("items").journal_domain), static_cast<int>(hc::kDomainItems));
		TEST_ASSERT_EQUALS(static_cast<int>(Table("hs_fellowship_kit_categories").journal_domain), static_cast<int>(hc::kDomainKitCategories));
		TEST_ASSERT_EQUALS(static_cast<int>(Table("hs_fellowship_kits").journal_domain), static_cast<int>(hc::kDomainKits));
		TEST_ASSERT(InstallColumns("skill_caps", {Col("id", "int unsigned"), Col("skill_id", "tinyint unsigned"),
			Col("class_id", "tinyint unsigned"), Col("level", "tinyint unsigned"), Col("cap", "int unsigned"),
			Col("class_", "tinyint unsigned")}, {"id"}, e));
		TEST_ASSERT(Table("skill_caps").key == std::vector<std::string>({"id"}) && Table("skill_caps").journal_grouped);
		const RowValues valid_cap{{"id", "9"}, {"skill_id", "4"}, {"class_id", "2"}, {"level", "1"}, {"cap", "65535"}, {"class_", "2"}};
		TEST_ASSERT(CheckRow(Table("skill_caps"), valid_cap).empty());
		auto invalid_cap = valid_cap;
		invalid_cap["class_"] = "1";
		TEST_ASSERT(!CheckRow(Table("skill_caps"), invalid_cap).empty());
		invalid_cap = valid_cap;
		invalid_cap["cap"] = "65536";
		TEST_ASSERT(!CheckRow(Table("skill_caps"), invalid_cap).empty());
		TEST_ASSERT_EQUALS(static_cast<int>(Table("loottable").journal_domain), 0);
		std::vector<RowChange> rows{
			Change("spells_new", "{\"id\":\"3\"}", Op::Update, std::string("{\"id\":\"3\",\"name\":\"a\"}"),
				std::string("{\"id\":\"3\",\"name\":\"b\"}")),
			Change("items", "{\"id\":\"1001\"}", Op::Delete, std::string("{\"Name\":\"x\",\"id\":\"1001\"}"), std::nullopt),
			Change("hs_fellowship_kits", "{\"kit_id\":\"12\"}", Op::Insert, std::nullopt,
				std::string("{\"kit_id\":\"12\",\"name\":\"k\"}")),
			Change("loottable", "{\"id\":\"7\"}", Op::Insert, std::nullopt, std::string("{\"id\":\"7\",\"name\":\"l\"}")),
			Change("skill_caps", "{\"id\":\"9\"}", Op::Update,
				std::string("{\"class_id\":\"1\",\"id\":\"9\",\"skill_id\":\"4\"}"),
				std::string("{\"class_id\":\"2\",\"id\":\"9\",\"skill_id\":\"4\"}")),
			Change("skill_caps", "{\"id\":\"10\"}", Op::Delete,
				std::string("{\"class_id\":\"3\",\"id\":\"10\",\"skill_id\":\"0\"}"), std::nullopt),
			Change("skill_caps", "{\"id\":\"11\"}", Op::Insert, std::nullopt,
				std::string("{\"class_id\":\"4\",\"id\":\"11\",\"skill_id\":\"2\"}")),
		};
		const auto own = JournalKeysOf(rows);
		// grouped skill caps name old and new class:skill rows on a move, old on delete and new on insert
		TEST_ASSERT_EQUALS(own.size(), static_cast<size_t>(7));
		TEST_ASSERT(own.count({hc::kDomainSpells, "3"}));
		TEST_ASSERT(own.count({hc::kDomainItems, "1001"}));
		TEST_ASSERT(own.count({hc::kDomainKits, "12"}));
		TEST_ASSERT(own.count({hc::kDomainSkillCaps, "1:4"}));
		TEST_ASSERT(own.count({hc::kDomainSkillCaps, "2:4"}));
		TEST_ASSERT(own.count({hc::kDomainSkillCaps, "3:0"}));
		TEST_ASSERT(own.count({hc::kDomainSkillCaps, "4:2"}));
		TEST_ASSERT(GroupedJournalKeysOf(rows).count({hc::kDomainSkillCaps, "1:4"}));
		TEST_ASSERT(GroupedJournalKeysOf(rows).count({hc::kDomainSkillCaps, "2:4"}));
		TEST_ASSERT(GroupedJournalKeysOf(rows).count({hc::kDomainSkillCaps, "3:0"}));
		TEST_ASSERT(GroupedJournalKeysOf(rows).count({hc::kDomainSkillCaps, "4:2"}));
		TEST_ASSERT(!own.count({hc::kDomainSpells, "4"}));
	}
	// AA change sets (slice M6b, now that content-registry.md R5 serves AAs): the four tables are editable and
	// journaled as domains 18-21; a rank's effects and prerequisites are one journal row per rank (grouped, checked
	// against the journal before the publish's writes); ranks are written before the abilities naming them and the
	// effects and prerequisites after; an effect or prerequisite must name a rank (and a prerequisite an ability), and
	// a rank deleted while its effects stay is an orphan. CheckAa judges the rest in the publish's RunApply
	// (content_aa_test.h AaPublishTest).
	void AaChangeSetTest()
	{
		using namespace hs::content::changes;
		namespace hc = hs::content;
		std::string e;
		TEST_ASSERT(InstallColumns("aa_ability", {Col("id", "int(10) unsigned"), Col("name", "text"),
			Col("first_rank_id", "int(11)", false, std::string("-1")), Col("enabled", "tinyint(3) unsigned", false, std::string("1"))}, {"id"}, e));
		TEST_ASSERT(InstallColumns("aa_ranks", {Col("id", "int(10) unsigned"), Col("cost", "int(11)", false, std::string("1")),
			Col("spell", "int(11)", false, std::string("-1")), Col("next_id", "int(11)", false, std::string("-1"))}, {"id"}, e));
		TEST_ASSERT(InstallColumns("aa_rank_effects", {Col("rank_id", "int(10) unsigned"), Col("slot", "int(10) unsigned", false, std::string("1")),
			Col("effect_id", "int(11)", false, std::string("0")), Col("base1", "int(11)", false, std::string("0"))}, {"rank_id", "slot"}, e));
		TEST_ASSERT(InstallColumns("aa_rank_prereqs", {Col("rank_id", "int(10) unsigned"), Col("aa_id", "int(11)"),
			Col("points", "int(11)", false, std::string("0"))}, {"rank_id", "aa_id"}, e));

		TEST_ASSERT_EQUALS(static_cast<int>(Table("aa_ability").journal_domain), static_cast<int>(hc::kDomainAaAbility));
		TEST_ASSERT_EQUALS(static_cast<int>(Table("aa_ranks").journal_domain), static_cast<int>(hc::kDomainAaRank));
		TEST_ASSERT_EQUALS(static_cast<int>(Table("aa_rank_effects").journal_domain), static_cast<int>(hc::kDomainAaRankEffect));
		TEST_ASSERT_EQUALS(static_cast<int>(Table("aa_rank_prereqs").journal_domain), static_cast<int>(hc::kDomainAaRankPrereq));
		TEST_ASSERT(!Table("aa_ranks").journal_grouped && Table("aa_rank_effects").journal_grouped && Table("aa_rank_prereqs").journal_grouped);

		const auto cost = Change("aa_ranks", "{\"id\":\"101\"}", Op::Update,
			std::string("{\"cost\":\"3\",\"id\":\"101\",\"next_id\":\"-1\",\"spell\":\"-1\"}"),
			std::string("{\"cost\":\"4\",\"id\":\"101\",\"next_id\":\"-1\",\"spell\":\"-1\"}"));
		const auto effect = Change("aa_rank_effects", "{\"rank_id\":\"100\",\"slot\":\"2\"}", Op::Insert, std::nullopt,
			std::string("{\"base1\":\"5\",\"effect_id\":\"69\",\"rank_id\":\"100\",\"slot\":\"2\"}"));
		const auto prereq = Change("aa_rank_prereqs", "{\"aa_id\":\"8\",\"rank_id\":\"101\"}", Op::Update,
			std::string("{\"aa_id\":\"8\",\"points\":\"1\",\"rank_id\":\"101\"}"),
			std::string("{\"aa_id\":\"8\",\"points\":\"2\",\"rank_id\":\"101\"}"));
		const auto ability = Change("aa_ability", "{\"id\":\"9\"}", Op::Insert, std::nullopt,
			std::string("{\"enabled\":\"1\",\"first_rank_id\":\"300\",\"id\":\"9\",\"name\":\"New\"}"));
		const auto rank = Change("aa_ranks", "{\"id\":\"300\"}", Op::Insert, std::nullopt,
			std::string("{\"cost\":\"1\",\"id\":\"300\",\"next_id\":\"-1\",\"spell\":\"-1\"}"));

		// their journal keys: a rank's effects and prerequisites by rank_id; the grouped ones listed apart
		using Keys = std::set<std::pair<uint8_t, std::string>>;
		const auto own = JournalKeysOf({cost, effect, prereq, ability});
		TEST_ASSERT(own == (Keys{{hc::kDomainAaRank, "101"}, {hc::kDomainAaRankEffect, "100"}, {hc::kDomainAaRankPrereq, "101"}, {hc::kDomainAaAbility, "9"}}));
		TEST_ASSERT(GroupedJournalKeysOf({cost, effect, prereq, ability}) == (Keys{{hc::kDomainAaRankEffect, "100"}, {hc::kDomainAaRankPrereq, "101"}}));

		// the publish's own/direct split (SplitOwnKeys, DirectKeysOf): rank 100's effects edited by SQL since the last
		// publish (its source hash is not the journal's), rank 101's prerequisites not; only grouped keys are checked
		using Key = std::pair<uint8_t, std::string>;
		const std::map<Key, uint64_t> source{{{hc::kDomainAaRankEffect, "100"}, 0x1111}, {{hc::kDomainAaRankPrereq, "101"}, 0x2222}};
		const std::map<Key, uint64_t> journal{{{hc::kDomainAaRankEffect, "100"}, 0x9999}, {{hc::kDomainAaRankPrereq, "101"}, 0x2222}};
		std::vector<Key> asked;
		const auto check = [&](const Key& k, bool& matches) {
			asked.push_back(k);
			const auto j = journal.find(k);
			const auto src = source.find(k);
			matches = SourceMatchesJournal(src == source.end() ? std::nullopt : std::optional<uint64_t>(src->second),
				j != journal.end(), false, j == journal.end() ? 0 : j->second);
			return true;
		};
		OwnKeys split;
		TEST_ASSERT(SplitOwnKeys({cost, effect, prereq, ability}, check, split));
		TEST_ASSERT(asked == (std::vector<Key>{{hc::kDomainAaRankEffect, "100"}, {hc::kDomainAaRankPrereq, "101"}}));
		TEST_ASSERT(split.direct_grouped == (std::vector<Key>{{hc::kDomainAaRankEffect, "100"}}));
		TEST_ASSERT(split.own == (Keys{{hc::kDomainAaRank, "101"}, {hc::kDomainAaRankPrereq, "101"}, {hc::kDomainAaAbility, "9"}}));
		// what the journal took: the change set's keys, rank 100's effects, and an ability edited by SQL (direct)
		const std::vector<hc::RowKey> journaled{{hc::kDomainAaAbility, "9"}, {hc::kDomainAaAbility, "12"},
			{hc::kDomainAaRank, "101"}, {hc::kDomainAaRankEffect, "100"}, {hc::kDomainAaRankPrereq, "101"}};
		TEST_ASSERT(DirectKeysOf(journaled, split.own) == (std::vector<Key>{{hc::kDomainAaAbility, "12"}, {hc::kDomainAaRankEffect, "100"}}));
		// a clean source: every key its own, only the SQL-edited ability direct
		OwnKeys clean;
		TEST_ASSERT(SplitOwnKeys({cost, effect, prereq, ability}, [](const Key&, bool& matches) { matches = true; return true; }, clean));
		TEST_ASSERT(clean.direct_grouped.empty() && clean.own == own);
		TEST_ASSERT(DirectKeysOf(journaled, clean.own) == (std::vector<Key>{{hc::kDomainAaAbility, "12"}}));
		// no grouped rows: nothing asked
		asked.clear();
		TEST_ASSERT(SplitOwnKeys({cost, ability}, check, split) && asked.empty() && split.direct_grouped.empty());

		// a new ability with its rank and effect: the rank first, the ability, then the effect
		const std::vector<RowChange> inserts{effect, ability, rank};
		const auto                   order = WriteOrder(inserts); // pointers into inserts
		TEST_ASSERT_EQUALS(order.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(order[0]->table, std::string("aa_ranks"));
		TEST_ASSERT_EQUALS(order[1]->table, std::string("aa_ability"));
		TEST_ASSERT_EQUALS(order[2]->table, std::string("aa_rank_effects"));

		// references: an effect names a rank; a prerequisite a rank and an ability
		std::map<std::tuple<std::string, std::string, std::string>, uint64_t> have{
			{{"aa_ranks", "id", "100"}, 1}, {{"aa_ranks", "id", "101"}, 1}, {{"aa_ability", "id", "8"}, 1},
		};
		const CountRows count = [&](const std::string& t, const std::string& c, const std::string& v, char) -> std::optional<uint64_t> {
			const auto it = have.find({t, c, v});
			return it == have.end() ? 0 : it->second;
		};
		TEST_ASSERT(CheckReferences({cost, effect, prereq}, count).errors.empty());
		const auto stray = Change("aa_rank_effects", "{\"rank_id\":\"555\",\"slot\":\"1\"}", Op::Insert, std::nullopt,
			std::string("{\"base1\":\"5\",\"effect_id\":\"69\",\"rank_id\":\"555\",\"slot\":\"1\"}"));
		auto refs = CheckReferences({stray}, count);
		TEST_ASSERT_EQUALS(refs.errors.size(), static_cast<size_t>(1));
		TEST_ASSERT(refs.errors.front().find("aa_ranks") != std::string::npos);
		// a rank deleted while an effect still names it: an orphan
		have[{"aa_rank_effects", "rank_id", "300"}] = 1;
		const auto gone = Change("aa_ranks", "{\"id\":\"300\"}", Op::Delete,
			std::string("{\"cost\":\"1\",\"id\":\"300\",\"next_id\":\"-1\",\"spell\":\"-1\"}"), std::nullopt);
		refs = CheckReferences({gone}, count);
		TEST_ASSERT(!refs.errors.empty());

		// the column checks: an unsigned rank id
		RowValues bad{{"rank_id", std::string("-1")}, {"slot", std::string("1")}, {"effect_id", std::string("0")}, {"base1", std::string("0")}};
		TEST_ASSERT(!CheckRow(Table("aa_rank_effects"), bad).empty());
		// AA edits are journaled (Live::Feed): no reload effects, the adopt carries them
		const auto fx = EffectsOf({cost, effect}, false);
		TEST_ASSERT(fx.reload_mask == 0 && fx.npc_types.empty() && !fx.quests);
	}

	void GlobalLootRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("global_loot", {
			Col("id", "int(11)"), Col("description", "varchar(255)"), Col("loottable_id", "int(11)"),
			Col("enabled", "tinyint(4)"), Col("min_level", "int(11)"), Col("max_level", "int(11)"),
			Col("rare", "tinyint(4)"), Col("raid", "tinyint(4)"), Col("race", "varchar(255)"),
			Col("class", "varchar(255)"), Col("bodytype", "varchar(255)"), Col("zone", "varchar(255)"),
			Col("hot_zone", "tinyint(4)"), Col("min_expansion", "tinyint(4)"), Col("max_expansion", "tinyint(4)"),
			Col("content_flags", "varchar(100)"), Col("content_flags_disabled", "varchar(100)"),
		}, {"id"}, error));
		const auto& t = Table("global_loot");
		TEST_ASSERT(t.editable && t.live == Live::ZoneBoot && t.refs.size() == 1);
		TEST_ASSERT(t.refs.front().column == "loottable_id" && t.refs.front().table == "loottable" &&
			!t.refs.front().zero_is_none);

		RowValues row{
			{"id", "1"}, {"description", "rare beetles"}, {"loottable_id", "7"}, {"enabled", "1"},
			{"min_level", "10"}, {"max_level", "50"}, {"rare", "1"}, {"raid", "0"},
			{"race", "1|2"}, {"class", "1|16"}, {"bodytype", "1|3"}, {"zone", "12|13"},
			{"hot_zone", "0"}, {"min_expansion", "-1"}, {"max_expansion", "-1"},
			{"content_flags", std::string()}, {"content_flags_disabled", std::string()},
		};
		TEST_ASSERT(CheckRow(t, row).empty());
		const auto change = Change("global_loot", "{\"id\":\"1\"}", Op::Insert, std::nullopt,
			CanonicalJson(row));
		const CountRows count = [](const std::string& table, const std::string& column,
			const std::string& value, char) -> std::optional<uint64_t> {
			return table == "loottable" && column == "id" && value == "7" ? 1 : 0;
		};
		TEST_ASSERT(CheckReferences({change}, count).errors.empty());
		TEST_ASSERT(!CheckReferences({change}, [](const std::string&, const std::string&,
			const std::string&, char) -> std::optional<uint64_t> { return 0; }).errors.empty());

		// An empty filter applies everywhere; an enabled=0 row is valid and remains inspectable.
		row["race"] = "";
		row["class"] = "";
		row["bodytype"] = "";
		row["zone"] = "";
		row["enabled"] = "0";
		TEST_ASSERT(CheckRow(t, row).empty());
		row["zone"] = "0";
		TEST_ASSERT(CheckRow(t, row).empty());

		for (const auto& [key, value] : std::vector<std::pair<std::string, std::string>>{
			{"id", "0"}, {"loottable_id", "0"}, {"enabled", "2"}, {"rare", "2"}, {"raid", "-1"},
			{"hot_zone", "2"}, {"min_level", "256"}, {"max_level", "256"},
			{"min_level", "51"}, {"max_level", "9"},
			{"race", "1|"}, {"race", "1|1"}, {"race", "01"}, {"race", "0"}, {"race", "65536"},
			{"class", "1||2"}, {"class", "1|1"}, {"class", "256"},
			{"bodytype", "1|256"}, {"bodytype", "1|01"},
			{"zone", "12|12"}, {"zone", "2147483648"},
		}) {
			auto bad = row;
			bad[key] = value;
			TEST_ASSERT(!CheckRow(t, bad).empty());
		}
	}

	void StartingItemsRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("starting_items", {
			Col("id", "int(10) unsigned"), Col("class_list", "text", true), Col("race_list", "text", true),
			Col("deity_list", "text", true), Col("zone_id_list", "text", true), Col("item_id", "int(10) unsigned"),
			Col("item_charges", "tinyint(3) unsigned"), Col("augment_one", "int(10) unsigned"),
			Col("augment_two", "int(10) unsigned"), Col("augment_three", "int(10) unsigned"),
			Col("augment_four", "int(10) unsigned"), Col("augment_five", "int(10) unsigned"),
			Col("augment_six", "int(10) unsigned"), Col("status", "int(10)"), Col("inventory_slot", "int(10)"),
			Col("min_expansion", "tinyint(4)"), Col("max_expansion", "tinyint(4)"),
			Col("content_flags", "varchar(100)", true), Col("content_flags_disabled", "varchar(100)", true),
		}, {"id"}, error));
		TEST_ASSERT(InstallColumns("items", {Col("id", "int(10) unsigned")}, {"id"}, error));
		TEST_ASSERT(InstallColumns("zone", {Col("id", "int(10) unsigned"), Col("zoneidnumber", "smallint(5) unsigned")}, {"id"}, error));
		const auto& t = Table("starting_items");
		TEST_ASSERT(t.editable && t.live == Live::OnDemand && t.refs.size() == 8);
		RowValues row{
			{"id", "1"}, {"class_list", "1|16"}, {"race_list", "1|2"}, {"deity_list", "0"},
			{"zone_id_list", "7|8"}, {"item_id", "1001"}, {"item_charges", "1"}, {"augment_one", "0"},
			{"augment_two", "0"}, {"augment_three", "0"}, {"augment_four", "0"}, {"augment_five", "0"},
			{"augment_six", "0"}, {"status", "0"}, {"inventory_slot", "-1"}, {"min_expansion", "-1"},
			{"max_expansion", "-1"}, {"content_flags", std::string()}, {"content_flags_disabled", std::string()},
		};
		TEST_ASSERT(CheckRow(t, row).empty());
		for (const auto& [key, value] : std::vector<std::pair<std::string, std::string>>{
			{"id", "0"}, {"item_id", "0"}, {"item_charges", "256"}, {"class_list", "0|1"},
			{"class_list", "1||2"}, {"class_list", "01"}, {"class_list", "1|1"},
			{"class_list", "255"}, {"race_list", "0|1"}, {"race_list", "65535"}, {"deity_list", "1|01"},
			{"zone_id_list", "7|7"}, {"zone_id_list", "7|"},
		}) {
			auto bad = row;
			bad[key] = value;
			TEST_ASSERT(!CheckRow(t, bad).empty());
		}
		auto bad_expansion = row;
		bad_expansion["min_expansion"] = "5";
		bad_expansion["max_expansion"] = "4";
		TEST_ASSERT(!CheckRow(t, bad_expansion).empty());

		const auto change = Change("starting_items", "{\"id\":\"1\"}", Op::Insert, std::nullopt,
			CanonicalJson(row));
		std::set<std::string> checked;
		const CountRows count = [&](const std::string& table, const std::string& column,
			const std::string& value, char separator) -> std::optional<uint64_t> {
			checked.insert(table + "." + column + ":" + value);
			return table == "items" && column == "id" && value >= "1001" && value <= "1006" ? 1 :
				table == "zone" && column == "zoneidnumber" && (value == "7" || value == "8") && separator == '\0' ? 1 : 0;
		};
		TEST_ASSERT(CheckReferences({change}, count).errors.empty());
		TEST_ASSERT(checked.count("zone.zoneidnumber:7") && checked.count("zone.zoneidnumber:8"));
		TEST_ASSERT(!checked.count("zone.zoneidnumber:0"));

		checked.clear();
		auto augmented = row;
		const std::vector<std::string> augment_columns{
			"augment_one", "augment_two", "augment_three", "augment_four", "augment_five", "augment_six"
		};
		for (size_t i = 0; i < augment_columns.size(); ++i) {
			augmented[augment_columns[i]] = std::to_string(1001 + i);
		}
		const auto augmented_change = Change("starting_items", "{\"id\":\"1\"}", Op::Insert, std::nullopt,
			CanonicalJson(augmented));
		TEST_ASSERT(CheckReferences({augmented_change}, count).errors.empty());
		for (size_t i = 0; i < augment_columns.size(); ++i) {
			TEST_ASSERT(checked.count("items.id:" + std::to_string(1001 + i)));
		}

		const auto deleted_zone = Change("zone", "{\"zoneidnumber\":\"7\"}", Op::Delete,
			std::string("{\"zoneidnumber\":\"7\"}"), std::nullopt);
		const auto orphans = OrphansOf({deleted_zone});
		TEST_ASSERT(orphans.size() == 1 && orphans.front().table == "starting_items" &&
			orphans.front().column == "zone_id_list" && orphans.front().value == "7" &&
			orphans.front().list_separator == '|');
		const CountRows in_use = [](const std::string& table, const std::string& column,
			const std::string& value, char separator) -> std::optional<uint64_t> {
			return table == "starting_items" && column == "zone_id_list" && value == "7" && separator == '|' ? 1 : 0;
		};
		TEST_ASSERT(!CheckReferences({deleted_zone}, in_use).errors.empty());
	}

	void GridRowsTest()
	{
		using namespace hs::content::changes;
		std::string error;
		TEST_ASSERT(InstallColumns("zone", {
			Col("id", "int(10) unsigned"), Col("zoneidnumber", "int(11)"), Col("short_name", "varchar(32)"),
		}, {"id"}, error));
		const std::vector<ColumnInfo> grid_cols{
			Col("id", "int(10)"), Col("zoneid", "int(10)"), Col("type", "int(10)", false, std::string("0")),
			Col("type2", "int(10)", false, std::string("0")),
		};
		const std::vector<ColumnInfo> entry_cols{
			Col("gridid", "int(10)"), Col("zoneid", "int(10)"), Col("number", "int(10)"),
			Col("x", "float", false, std::string("0")), Col("y", "float", false, std::string("0")),
			Col("z", "float", false, std::string("0")), Col("heading", "float", false, std::string("0")),
			Col("pause", "int(10)", false, std::string("0")), Col("centerpoint", "tinyint(4)", false, std::string("0")),
		};
		// partial primary keys are rejected at schema install
		TEST_ASSERT(!InstallColumns("grid", grid_cols, {"id"}, error));
		TEST_ASSERT(!InstallColumns("grid", grid_cols, {"zoneid"}, error));
		TEST_ASSERT(!InstallColumns("grid_entries", entry_cols, {"zoneid", "gridid"}, error));
		TEST_ASSERT(!InstallColumns("grid_entries", entry_cols, {"gridid", "number"}, error));
		TEST_ASSERT(InstallColumns("grid", grid_cols, {"zoneid", "id"}, error));
		TEST_ASSERT(InstallColumns("grid_entries", entry_cols, {"zoneid", "gridid", "number"}, error));

		const auto& grid = Table("grid");
		const auto& entries = Table("grid_entries");
		TEST_ASSERT(grid.loaded && grid.editable && grid.refs.size() == 1);
		TEST_ASSERT(entries.loaded && entries.editable && entries.refs.size() == 2);

		// partial request keys are rejected; integer keys normalize cleanly
		RowValues key;
		TEST_ASSERT(!KeyValues(grid, {{"id", std::string("5")}}, key, error));
		TEST_ASSERT(!KeyValues(grid, {{"zoneid", std::string("10")}}, key, error));
		TEST_ASSERT(!KeyValues(grid, {{"zoneid", std::string("10")}, {"id", std::string("")}}, key, error));
		TEST_ASSERT(KeyValues(grid, {{"zoneid", std::string("010")}, {"id", std::string("+05")}}, key, error));
		NormalizeKey(grid, key, std::nullopt);
		TEST_ASSERT_EQUALS(KeyJson(key), std::string("{\"id\":\"5\",\"zoneid\":\"10\"}"));

		TEST_ASSERT(!KeyValues(entries, {{"zoneid", std::string("10")}, {"gridid", std::string("5")}}, key, error));
		TEST_ASSERT(!KeyValues(entries, {{"zoneid", std::string("10")}, {"gridid", std::string("5")}, {"number", std::nullopt}}, key, error));
		TEST_ASSERT(KeyValues(entries, {{"zoneid", std::string("10")}, {"gridid", std::string("5")}, {"number", std::string("0")}}, key, error));
		TEST_ASSERT_EQUALS(KeyJson(key), std::string("{\"gridid\":\"5\",\"number\":\"0\",\"zoneid\":\"10\"}"));

		// value bounds
		RowValues valid_grid{{"id", "5"}, {"zoneid", "10"}, {"type", "0"}, {"type2", "0"}};
		TEST_ASSERT(CheckRow(grid, valid_grid).empty());
		valid_grid["type"] = "9";
		valid_grid["type2"] = "2";
		TEST_ASSERT(CheckRow(grid, valid_grid).empty());
		for (const auto& [col, val] : std::vector<std::pair<std::string, std::string>>{
			{"id", "0"}, {"id", "-1"}, {"zoneid", "0"}, {"zoneid", "-5"},
			{"type", "-1"}, {"type", "10"}, {"type2", "-1"}, {"type2", "3"},
		}) {
			auto bad = valid_grid;
			bad[col] = val;
			TEST_ASSERT(!CheckRow(grid, bad).empty());
		}

		RowValues valid_entry{
			{"gridid", "5"}, {"zoneid", "10"}, {"number", "0"},
			{"x", "12.5"}, {"y", "-3.25"}, {"z", "0"}, {"heading", "-1"}, {"pause", "-1"}, {"centerpoint", "0"},
		};
		TEST_ASSERT(CheckRow(entries, valid_entry).empty());
		valid_entry["heading"] = "512";
		valid_entry["pause"] = "2147483";
		valid_entry["centerpoint"] = "1";
		TEST_ASSERT(CheckRow(entries, valid_entry).empty());
		for (const auto& [col, val] : std::vector<std::pair<std::string, std::string>>{
			{"zoneid", "0"}, {"gridid", "0"}, {"number", "-1"},
			{"pause", "-2"}, {"pause", "2147484"}, {"centerpoint", "-1"}, {"centerpoint", "2"},
			{"heading", "-1.5"}, {"heading", "512.5"},
		}) {
			auto bad = valid_entry;
			bad[col] = val;
			TEST_ASSERT(!CheckRow(entries, bad).empty());
		}

		// composite and spawn2.pathgrid SQL predicates
		const hs::content::changes::Escape esc = &ContentChangesTest::Esc;
		TEST_ASSERT_EQUALS(
			ReferencePredicateSql(std::vector<std::string>{"zoneid", "id"}, std::vector<std::string>{"10", "5'1"}, esc),
			std::string("`zoneid` = '10' AND `id` = '5\\'1'")
		);
		TEST_ASSERT(ReferencePredicateSql(std::vector<std::string>{}, std::vector<std::string>{}, esc).empty());
		TEST_ASSERT(ReferencePredicateSql(std::vector<std::string>{"zoneid"}, std::vector<std::string>{"10", "5"}, esc).empty());
		TEST_ASSERT_EQUALS(
			CountSql("grid", std::vector<std::string>{"zoneid", "id"}, std::vector<std::string>{"10", "5"}, esc),
			std::string("SELECT COUNT(*) FROM (SELECT 1 FROM `grid` WHERE `zoneid` = '10' AND `id` = '5' LIMIT 1000) AS matched")
		);
		TEST_ASSERT(CountSql("grid", std::vector<std::string>{"zoneid"}, std::vector<std::string>{"10", "5"}, esc).empty());
		TEST_ASSERT_EQUALS(
			GridSpawnCountSql("10", "5", esc),
			std::string(
				"SELECT COUNT(*) FROM (SELECT 1 FROM `spawn2` s WHERE s.`pathgrid` = '5' AND EXISTS "
				"(SELECT 1 FROM `zone` z WHERE z.`zoneidnumber` = '10' AND LOWER(z.`short_name`) = LOWER(s.`zone`)) LIMIT 1000) AS matched"
			)
		);
		TEST_ASSERT(GridSpawnCountSql("", "5", esc).empty());
		TEST_ASSERT(GridSpawnCountSql("10", "", esc).empty());

		// composite reference and orphan validation (zone-scoped)
		std::map<std::tuple<std::string, std::string, std::string>, uint64_t> single_db{
			{{"zone", "zoneidnumber", "10"}, 1}, {{"zone", "zoneidnumber", "20"}, 1},
		};
		std::map<std::tuple<std::string, std::vector<std::string>, std::vector<std::string>>, uint64_t> comp_db{
			{{"grid", {"zoneid", "id"}, {"20", "5"}}, 1}, // grid 5 exists in zone 20, NOT zone 10
		};
		const CountRows count_single = [&](const std::string& t, const std::string& c, const std::string& v, char) -> std::optional<uint64_t> {
			const auto it = single_db.find({t, c, v});
			return it == single_db.end() ? 0 : it->second;
		};
		const CountCompositeRows count_comp = [&](const std::string& t, const std::vector<std::string>& cols,
			const std::vector<std::string>& vals) -> std::optional<uint64_t> {
			const auto it = comp_db.find({t, cols, vals});
			return it == comp_db.end() ? 0 : it->second;
		};

		const auto grid_ins = Change("grid", "{\"id\":\"5\",\"zoneid\":\"10\"}", Op::Insert, std::nullopt,
			CanonicalJson(valid_grid));
		const auto entry_ins = Change("grid_entries", "{\"gridid\":\"5\",\"number\":\"0\",\"zoneid\":\"10\"}", Op::Insert, std::nullopt,
			CanonicalJson(valid_entry));

		// grid 5 in zone 20 must not satisfy grid_entries in zone 10
		auto res = CheckReferences({entry_ins}, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.size() == 1);
		TEST_ASSERT(res.errors[0].find("names grid (zoneid, id) (10, 5), which does not exist") != std::string::npos);

		// calling the single-column overload without a composite counter fails closed
		res = CheckReferences({entry_ins}, count_single);
		TEST_ASSERT(!res.ok && !res.errors.empty());

		// grid created in the same change set: WriteOrder inserts grid before grid_entries, post-write count sees it
		const std::vector<RowChange> batch{entry_ins, grid_ins};
		const auto insert_order = WriteOrder(batch);
		TEST_ASSERT(insert_order.size() == 2 && insert_order[0] == &batch[1] && insert_order[1] == &batch[0]);
		comp_db[{"grid", {"zoneid", "id"}, {"10", "5"}}] = 1;
		res = CheckReferences(batch, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.empty() && res.warnings.empty());

		// partial composite key in a write is refused (never silently skipped)
		const auto partial_entry = Change("grid_entries", "{\"gridid\":\"\",\"number\":\"0\",\"zoneid\":\"10\"}", Op::Insert, std::nullopt,
			std::string("{\"gridid\":\"\",\"number\":\"0\",\"zoneid\":\"10\"}"));
		res = CheckReferences({partial_entry}, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.size() == 1 && res.errors[0].find("partial reference") != std::string::npos);

		// unchanged missing composite reference on update warns; changing zoneid to a missing target errors
		comp_db.erase({"grid", {"zoneid", "id"}, {"10", "5"}});
		const auto entry_upd_same = Change("grid_entries", "{\"gridid\":\"5\",\"number\":\"0\",\"zoneid\":\"10\"}", Op::Update,
			CanonicalJson(valid_entry), CanonicalJson(valid_entry));
		res = CheckReferences({entry_upd_same}, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.empty() && res.warnings.size() == 1 &&
			res.warnings[0].find("did before this change too") != std::string::npos);
		auto moved = valid_entry;
		moved["zoneid"] = "10";
		auto before_other = valid_entry;
		before_other["zoneid"] = "20";
		const auto entry_upd_moved = Change("grid_entries", "{\"gridid\":\"5\",\"number\":\"0\",\"zoneid\":\"10\"}", Op::Update,
			CanonicalJson(before_other), CanonicalJson(moved));
		res = CheckReferences({entry_upd_moved}, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.size() == 1 && res.warnings.empty());

		// deleting grid (10, 5): entries in zone 20 do not block it; entries in zone 10 do
		const auto grid_del = Change("grid", "{\"id\":\"5\",\"zoneid\":\"10\"}", Op::Delete,
			CanonicalJson(valid_grid), std::nullopt);
		comp_db[{"grid_entries", {"zoneid", "gridid"}, {"20", "5"}}] = 3;
		res = CheckReferences({grid_del}, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.empty());

		comp_db[{"grid_entries", {"zoneid", "gridid"}, {"10", "5"}}] = 2;
		res = CheckReferences({grid_del}, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.size() == 1 &&
			res.errors[0].find("2 grid_entries rows still name it (zoneid = 10, gridid = 5)") != std::string::npos);

		// deleting grid with an incomplete base_row is refused
		const auto partial_del = Change("grid", "{\"id\":\"5\",\"zoneid\":\"10\"}", Op::Delete,
			std::string("{\"zoneid\":\"10\"}"), std::nullopt);
		res = CheckReferences({partial_del}, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.size() == 1 && res.errors[0].find("incomplete") != std::string::npos);

		// reverting the insert batch deletes grid_entries before grid; reverting that deletes->inserts grid before grid_entries
		std::vector<RowChange> revert_batch{RevertOf(grid_ins), RevertOf(entry_ins)};
		TEST_ASSERT(revert_batch[0].op == Op::Delete && revert_batch[1].op == Op::Delete);
		const auto revert_order = WriteOrder(revert_batch);
		TEST_ASSERT(revert_order.size() == 2 && revert_order[0] == &revert_batch[1] && revert_order[1] == &revert_batch[0]);
		comp_db.erase({"grid_entries", {"zoneid", "gridid"}, {"10", "5"}});
		res = CheckReferences(revert_batch, count_single, count_comp);
		TEST_ASSERT(res.ok && res.errors.empty());

		std::vector<RowChange> reinsert_batch{RevertOf(revert_batch[1]), RevertOf(revert_batch[0])};
		TEST_ASSERT(reinsert_batch[0].op == Op::Insert && reinsert_batch[1].op == Op::Insert);
		const auto reinsert_order = WriteOrder(reinsert_batch);
		TEST_ASSERT(reinsert_order.size() == 2 && reinsert_order[0] == &reinsert_batch[1] && reinsert_order[1] == &reinsert_batch[0]);
	}
};
