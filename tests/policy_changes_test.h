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

// Client policy change sets (docs/server/management.md "Client policy", slice M6b): the hs_client_policy
// descriptor (key section and name, updated_by written by the publish, the journal rows a key moves), the policy after
// a change set's rows (EntriesAfter, Judge: what GET policy shows), and the publish's judgement through the domain
// handler in RunApply (kind publish): an unknown key of a known section is published with a warning, a bad value of
// a known key and a client form over 16,384 bytes are refused.

#include "common/content_apply.h"
#include "common/content_changes.h"
#include "common/content_domains.h"
#include "common/content_feed.h"
#include "common/database.h"
#include "common/hailstone/client_policy_changes.h"
#include "common/hailstone/client_policy_store.h"
#include "cppunit/cpptest.h"

#include <optional>
#include <set>
#include <string>
#include <vector>

class PolicyChangesTest : public Test::Suite {
public:
	PolicyChangesTest()
	{
		TEST_ADD(PolicyChangesTest::DescriptorTest);
		TEST_ADD(PolicyChangesTest::JournalKeysTest);
		TEST_ADD(PolicyChangesTest::EntriesAfterTest);
		TEST_ADD(PolicyChangesTest::PublishUnknownKeyWarnsTest);
		TEST_ADD(PolicyChangesTest::PublishBadValueRefusedTest);
		TEST_ADD(PolicyChangesTest::PublishOverSizeRefusedTest);
		TEST_ADD(PolicyChangesTest::DirectEditSplitTest);
	}

private:
	using RowValues = hs::content::changes::RowValues;
	using Entries   = std::vector<hs::policy::Entry>;

	static constexpr uint64 kSet = 0x5a5a00001234cc66ull;

	static hs::content::changes::ColumnInfo Col(
		const std::string& name, const std::string& type, bool nullable = false,
		std::optional<std::string> def = std::nullopt, const std::string& extra = "")
	{
		const auto paren = type.find('(');
		auto       data  = type.substr(0, paren);
		const auto space = data.find(' ');
		if (space != std::string::npos) {
			data = data.substr(0, space);
		}
		std::optional<std::string> len;
		if (paren != std::string::npos && (data == "varchar" || data == "char")) {
			len = type.substr(paren + 1, type.find(')') - paren - 1);
		}
		if (data == "text") {
			len = "65535";
		}
		const bool text = data == "varchar" || data == "char" || data == "text";
		return hs::content::changes::ColumnFromSchema(
			name, data, type, nullable ? "YES" : "NO", text ? std::optional<std::string>("utf8mb4") : std::nullopt, len,
			std::nullopt, std::nullopt, std::nullopt, def, extra
		);
	}

	// custom migration 15's columns
	void InstallPolicy()
	{
		std::string e;
		TEST_ASSERT_MSG(hs::content::changes::InstallColumns("hs_client_policy", {
			Col("section", "varchar(32)"), Col("name", "varchar(48)"), Col("value", "text"),
			Col("note", "varchar(255)", false, std::string("''")),
			Col("updated_at", "timestamp", false, std::string("current_timestamp()"), "on update current_timestamp()"),
			Col("updated_by", "varchar(64)", false, std::string("''")),
		}, {"section", "name"}, e), e.c_str());
	}

	static const hs::content::changes::TableInfo& Policy()
	{
		return *hs::content::changes::FindTable("hs_client_policy");
	}

	static std::string Key(const std::string& section, const std::string& name)
	{
		return hs::content::changes::KeyJson(RowValues{{"section", section}, {"name", name}});
	}

	static std::string RowOf(const std::string& section, const std::string& name, const std::string& value)
	{
		return hs::content::changes::CanonicalJson(
			RowValues{{"section", section}, {"name", name}, {"value", value}, {"note", std::string()}}
		);
	}

	static hs::content::changes::RowChange Put(
		const std::string& section, const std::string& name, const std::string& value, bool insert,
		const std::string& before = "")
	{
		using namespace hs::content::changes;
		RowChange c;
		c.table   = "hs_client_policy";
		c.key     = Key(section, name);
		c.op      = insert ? Op::Insert : Op::Update;
		c.new_row = RowOf(section, name, value);
		if (!insert) {
			c.base_row  = RowOf(section, name, before);
			c.base_hash = CanonicalHash(*c.base_row);
		}
		return c;
	}

	// A content database in memory for RunApply: the journal and the policy's rows as the domain handlers read them
	// (Prepare: domain 6's judgement and rows, ServerRows: domain 24). A rollback drops the journal's writes.
	class PolicyStore : public hs::content::ApplyStore {
	public:
		hs::content::State journal;
		hs::content::Rows  source;

		Database& Db() override { return m_db; }
		bool EnsureTables(std::string&) override { return true; }
		bool BeginRead(std::string&) override { return true; }
		void EndRead() override {}
		bool ReadJournal(hs::content::State& j, std::string&) override
		{
			j = journal;
			return true;
		}
		bool ReadSource(hs::content::Rows& rows, std::string&) override
		{
			rows = source;
			return true;
		}
		bool Begin(std::string&) override
		{
			m_saved = journal;
			return true;
		}
		bool Commit(std::string&) override { return true; }
		void Rollback() override { journal = m_saved; }
		bool WriteJournalBody(const hs::content::State& next, const hs::content::Changes& changes, std::string&, hs::content::ApplyContext*) override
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
			return true;
		}
		bool MarkResend(const std::vector<hs::content::RowKey>&, std::string&) override { return true; }
		int  Lock(uint32, std::string&) override { return 1; }
		void Unlock() override {}

		// the table as the publish's transaction sees it after the change set's writes
		void Table(const Entries& entries)
		{
			source.clear();
			hs::policy::Prepare(entries, source); // domain 6: its judgement and its row
			hs::policy::ServerRows(entries, source);
		}

	private:
		Database           m_db; // never connected
		hs::content::State m_saved;
	};

	static hs::content::ApplyInput Publish()
	{
		hs::content::ApplyInput in;
		in.kind        = hs::content::ApplyKind::Publish;
		in.who         = "hs-control:tester";
		in.note        = "change set #1: policy";
		in.force_bump  = true;
		in.feed_loaded = true;
		in.new_set_id  = kSet;
		return in;
	}

	static bool Mentions(const std::vector<std::string>& lines, const std::string& text)
	{
		for (const auto& l : lines) {
			if (l.find(text) != std::string::npos) {
				return true;
			}
		}
		return false;
	}

	// A published policy to start from: a first publish of the stock keys.
	static Entries Stock()
	{
		return {{"map", "vanilla", "on"}, {"qol", "npc_level", "off"}, {"client", "min_build", "1.0.0"}};
	}

	void Start(PolicyStore& store)
	{
		std::string error;
		TEST_ASSERT(hs::policy::RegisterDomains(&error));
		store.Table(Stock());
		auto first = hs::content::RunApply(store, Publish());
		TEST_ASSERT_MSG(first.ok, first.message.c_str());
		TEST_ASSERT(store.journal.rows.count({hs::content::kDomainPolicy, "1"}));
		TEST_ASSERT(store.journal.rows.count({hs::content::kDomainPolicyServer, "1"}));
	}

	static void Stop()
	{
		hs::content::UnregisterDomainHandler(hs::content::kDomainPolicy);
		hs::content::UnregisterDomainHandler(hs::content::kDomainPolicyServer);
	}

	// ---- tests ----

	void DescriptorTest()
	{
		using namespace hs::content::changes;
		InstallPolicy();
		const auto& t = Policy();
		TEST_ASSERT(t.loaded && t.editable && t.from_schema);
		TEST_ASSERT_EQUALS(t.section, std::string("policy"));
		TEST_ASSERT(t.live == Live::Feed);
		TEST_ASSERT(t.key == (std::vector<std::string>{"section", "name"}));
		// updated_at (ON UPDATE) and updated_by are the server's: never hashed, never taken from a request
		TEST_ASSERT(t.server_maintained.count("updated_at") && t.server_maintained.count("updated_by"));
		TEST_ASSERT(t.columns == (std::vector<std::string>{"name", "note", "section", "value"}));
		TEST_ASSERT_EQUALS(t.updated_by_column, std::string("updated_by"));
		// installing again (a restart) keeps the declared server-maintained column
		InstallPolicy();
		TEST_ASSERT(Policy().server_maintained.count("updated_by"));

		// the column checks then the policy's: a bad value of a known key is refused at the put
		const auto row = [](const std::string& s, const std::string& n, const std::string& v) {
			return RowValues{{"section", s}, {"name", n}, {"value", v}, {"note", std::string()}};
		};
		TEST_ASSERT(CheckRow(t, row("qol", "npc_level", "on")).empty());
		const auto bad = CheckRow(t, row("qol", "npc_level", "maybe"));
		TEST_ASSERT_EQUALS(bad.size(), static_cast<size_t>(1));
		TEST_ASSERT(bad.front().find("client policy: qol.npc_level") != std::string::npos);
		TEST_ASSERT(!CheckRow(t, row("QOL", "npc_level", "on")).empty()); // names are lower case
		TEST_ASSERT(!CheckRow(t, row("qol", "npc_level", "on ; x")).empty());
		// an unknown key of a known section: no error, a warning
		TEST_ASSERT(CheckRow(t, row("qol", "npc_glow", "on")).empty());
		std::vector<std::string> errors, warnings;
		t.check_row(row("qol", "npc_glow", "on"), errors, warnings);
		TEST_ASSERT(errors.empty() && warnings.size() == 1);
		TEST_ASSERT(warnings.front().find("qol.npc_glow") != std::string::npos);
		// a section of the server's own: kept, no warning
		errors.clear();
		warnings.clear();
		t.check_row(row("myserver", "motd_color", "red"), errors, warnings);
		TEST_ASSERT(errors.empty() && warnings.empty());

		// the publish writes updated_by beside the row (a server-maintained column a request cannot name)
		const hs::content::changes::Escape esc = [](const std::string& s) { return s; };
		const auto   sql = InsertSql(t, row("qol", "npc_level", "on"), {{"updated_by", "'hs-control:ann'"}}, esc);
		TEST_ASSERT(sql.find("`updated_by`") != std::string::npos && sql.find("'hs-control:ann'") != std::string::npos);
		RowValues from_request;
		std::string error;
		TEST_ASSERT(!RowFromRequest(t, RowValues{{"section", std::string("qol")}, {"name", std::string("npc_level")}},
			RowValues{{"section", std::string("qol")}, {"name", std::string("npc_level")}, {"value", std::string("on")},
				{"note", std::string()}, {"updated_by", std::string("me")}}, from_request, error));
	}

	void JournalKeysTest()
	{
		using namespace hs::content::changes;
		namespace hc = hs::content;
		InstallPolicy();
		using Keys = std::set<std::pair<uint8_t, std::string>>;
		// a client key moves the client form (6); min_build only the server form (24); fast camp both
		TEST_ASSERT(JournalKeysOf({Put("qol", "npc_level", "on", false, "off")}) == (Keys{{hc::kDomainPolicy, "1"}}));
		TEST_ASSERT(JournalKeysOf({Put("client", "min_build", "2.0.0", false, "1.0.0")}) == (Keys{{hc::kDomainPolicyServer, "1"}}));
		TEST_ASSERT(JournalKeysOf({Put("camping", "client_fast_camp", "off", true)}) ==
			(Keys{{hc::kDomainPolicy, "1"}, {hc::kDomainPolicyServer, "1"}}));
		TEST_ASSERT(JournalKeysOf({Put("myserver", "motd_color", "red", true)}) == (Keys{{hc::kDomainPolicy, "1"}}));
		// one journal row over many keys: grouped, so the publish checks it against the journal first
		TEST_ASSERT(Policy().journal_grouped);
		TEST_ASSERT(GroupedJournalKeysOf({Put("qol", "npc_level", "on", false, "off")}) == (Keys{{hc::kDomainPolicy, "1"}}));
		// spells_new is not grouped: its key is its own row
		RowChange spell;
		spell.table   = "spells_new";
		spell.key     = "{\"id\":\"3\"}";
		spell.op      = Op::Update;
		spell.new_row = "{\"id\":\"3\",\"name\":\"b\"}";
		TEST_ASSERT(GroupedJournalKeysOf({spell}).empty());

		// the source against the journal: a live row with the same hash, or nothing on both sides, matches
		TEST_ASSERT(SourceMatchesJournal(std::optional<uint64_t>(7), true, false, 7));
		TEST_ASSERT(!SourceMatchesJournal(std::optional<uint64_t>(7), true, false, 8));
		TEST_ASSERT(!SourceMatchesJournal(std::optional<uint64_t>(7), false, false, 0)); // never journaled
		TEST_ASSERT(!SourceMatchesJournal(std::optional<uint64_t>(7), true, true, 7));   // a tombstone
		TEST_ASSERT(SourceMatchesJournal(std::nullopt, false, false, 0));
		TEST_ASSERT(SourceMatchesJournal(std::nullopt, true, true, 7));
		TEST_ASSERT(!SourceMatchesJournal(std::nullopt, true, false, 7));
	}

	// What GET policy shows: the table with the change set's rows on top, judged and rendered.
	void EntriesAfterTest()
	{
		using namespace hs::content::changes;
		const Entries table = Stock();
		RowChange del;
		del.table    = "hs_client_policy";
		del.key      = Key("map", "vanilla");
		del.op       = Op::Delete;
		del.base_row = RowOf("map", "vanilla", "on");
		RowChange other; // another table's row: skipped
		other.table   = "spells_new";
		other.key     = "{\"id\":\"3\"}";
		other.op      = Op::Update;
		other.new_row = "{\"id\":\"3\",\"name\":\"b\"}";
		Entries     after;
		std::string error;
		TEST_ASSERT(hs::policy::EntriesAfter(table, {Put("qol", "npc_level", "on", false, "off"), Put("qol", "map_npcs", "on", true), del, other}, after, error));
		TEST_ASSERT_EQUALS(after.size(), static_cast<size_t>(3));
		const auto j = hs::policy::Judge(after);
		TEST_ASSERT(j.ok && j.report.warnings.empty());
		TEST_ASSERT_EQUALS(j.client, std::string("[qol]\nmap_npcs = on\nnpc_level = on\n"));
		TEST_ASSERT_EQUALS(j.server, std::string("client.min_build = 1.0.0\n"));
		const auto before = hs::policy::Judge(table);
		TEST_ASSERT(before.client.find("[map]\nvanilla = on\n") != std::string::npos);

		// a row that cannot be read back
		RowChange broken = Put("qol", "npc_level", "on", true);
		broken.new_row   = "{\"section\":\"qol\"}";
		TEST_ASSERT(!hs::policy::EntriesAfter(table, {broken}, after, error));
		TEST_ASSERT(error.find("no value") != std::string::npos);
	}

	// An unknown but well-formed key of a known section is published, with a warning (hailstone-native.md: a key a
	// newer client understands can be set first).
	void PublishUnknownKeyWarnsTest()
	{
		PolicyStore store;
		Start(store);
		Entries     after;
		std::string error;
		TEST_ASSERT(hs::policy::EntriesAfter(Stock(), {Put("qol", "npc_glow", "on", true)}, after, error));
		const auto preview = hs::policy::Judge(after);
		TEST_ASSERT(preview.ok && Mentions(preview.report.warnings, "qol.npc_glow"));

		const auto version = store.journal.version;
		store.Table(after);
		auto out = hs::content::RunApply(store, Publish());
		TEST_ASSERT_MSG(out.ok, out.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, version + 1);
		TEST_ASSERT(Mentions(out.warnings, "client policy: qol.npc_glow"));
		// the client form moved; the server form did not
		TEST_ASSERT(out.changes.domains & hs::content::DomainBit(hs::content::kDomainPolicy));
		TEST_ASSERT(!(out.changes.domains & hs::content::DomainBit(hs::content::kDomainPolicyServer)));
		TEST_ASSERT(out.next.rows.at({hs::content::kDomainPolicy, "1"}).payload.find("npc_glow = on") != std::string::npos);
		Stop();
	}

	// A bad value of a known key is refused: nothing journaled.
	void PublishBadValueRefusedTest()
	{
		PolicyStore store;
		Start(store);
		Entries     after;
		std::string error;
		TEST_ASSERT(hs::policy::EntriesAfter(Stock(), {Put("qol", "npc_level", "sometimes", false, "off")}, after, error));
		const auto preview = hs::policy::Judge(after);
		TEST_ASSERT(!preview.ok && Mentions(preview.report.errors, "qol.npc_level"));

		const auto journal = store.journal;
		store.Table(after);
		auto out = hs::content::RunApply(store, Publish());
		TEST_ASSERT(!out.ok);
		TEST_ASSERT(Mentions(out.problems, "client policy: qol.npc_level"));
		TEST_ASSERT_EQUALS(store.journal.version, journal.version);
		TEST_ASSERT_EQUALS(store.journal.rows.size(), journal.rows.size());

		// a bad min_build too (domain 24's key, judged by domain 6's handler over the whole table)
		TEST_ASSERT(hs::policy::EntriesAfter(Stock(), {Put("client", "min_build", "1.0", false, "1.0.0")}, after, error));
		store.Table(after);
		out = hs::content::RunApply(store, Publish());
		TEST_ASSERT(!out.ok);
		TEST_ASSERT(Mentions(out.problems, "client.min_build"));
		TEST_ASSERT_EQUALS(store.journal.version, journal.version);
		Stop();
	}

	// A client form over 16,384 bytes is refused, though every value alone is valid.
	void PublishOverSizeRefusedTest()
	{
		PolicyStore store;
		Start(store);
		std::vector<hs::content::changes::RowChange> rows;
		for (int i = 0; i < 3; ++i) {
			// keys of the server's own section, 6,000 bytes each: valid alone (under 8,192), 18 KiB together
			rows.push_back(Put("myserver", "blob_" + std::to_string(i), std::string(6000, 'a' + i), true));
		}
		Entries     after;
		std::string error;
		TEST_ASSERT(hs::policy::EntriesAfter(Stock(), rows, after, error));
		const auto preview = hs::policy::Judge(after);
		TEST_ASSERT(!preview.ok);
		TEST_ASSERT(preview.client.size() > hs::policy::kMaxClientBytes);
		TEST_ASSERT(Mentions(preview.report.errors, "policy: the client form has"));
		for (const auto& r : rows) {
			hs::content::changes::RowValues row;
			TEST_ASSERT(hs::content::changes::ParseCanonical(*r.new_row, row));
			TEST_ASSERT(hs::content::changes::CheckRow(Policy(), row).empty()); // each row passes its put
		}

		const auto version = store.journal.version;
		store.Table(after);
		auto out = hs::content::RunApply(store, Publish());
		TEST_ASSERT(!out.ok);
		TEST_ASSERT(Mentions(out.problems, "more than 16384"));
		TEST_ASSERT_EQUALS(store.journal.version, version);

		// two of them fit
		rows.pop_back();
		TEST_ASSERT(hs::policy::EntriesAfter(Stock(), rows, after, error));
		store.Table(after);
		out = hs::content::RunApply(store, Publish());
		TEST_ASSERT_MSG(out.ok, out.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, version + 1);
		Stop();
	}

	// The publish's own/direct split over the policy's grouped key (hs-control's publish: SplitOwnKeys with
	// GroupedKeyMatches, then DirectKeysOf over what RunApply journaled): the table's source hash (SourceHashOf, what
	// SourceHash reads) is the journal's hash of the same rows, so a clean change set claims its key; a sibling key
	// edited outside change sets makes the key a direct edit the approval sees (direct_edit_keys, direct_edits_hash).
	void DirectEditSplitTest()
	{
		using namespace hs::content::changes;
		namespace hc = hs::content;
		using Key    = std::pair<uint8_t, std::string>;
		InstallPolicy();
		PolicyStore store;
		Start(store);

		// the source hash of a table is the journal's hash of the rows it published, for both forms
		const auto& j6  = store.journal.rows.at({hc::kDomainPolicy, "1"});
		const auto& j24 = store.journal.rows.at({hc::kDomainPolicyServer, "1"});
		TEST_ASSERT(hs::policy::SourceHashOf(Stock(), hc::kDomainPolicy) == std::optional<uint64>(j6.hash));
		TEST_ASSERT(hs::policy::SourceHashOf(Stock(), hc::kDomainPolicyServer) == std::optional<uint64>(j24.hash));
		TEST_ASSERT(!hs::policy::SourceHashOf({}, hc::kDomainPolicy));
		TEST_ASSERT(!hs::policy::SourceHashOf({{"qol", "npc_level", "on"}}, hc::kDomainPolicyServer)); // no server key
		TEST_ASSERT(!hs::policy::SourceHashOf(Stock(), hc::kDomainSpells));

		const std::vector<RowChange> rows{Put("qol", "npc_level", "on", false, "off")};
		// GroupedKeyMatches over a table as it stands before the publish's writes, against the journal
		const auto checker = [&](const Entries& table) {
			return [&store, table](const Key& k, bool& matches) {
				const auto it      = store.journal.rows.find({k.first, k.second});
				const bool present = it != store.journal.rows.end();
				matches = SourceMatchesJournal(hs::policy::SourceHashOf(table, k.first), present,
					present && it->second.deleted, present ? it->second.hash : 0);
				return true;
			};
		};
		// the publish: the table after the change set's writes, through RunApply (rolled back: each case from Start)
		// (no TEST_ASSERT in here: it returns from the lambda; a failed publish gives a key no case expects)
		const auto publish = [&](const Entries& before, const OwnKeys& split) -> std::vector<hc::RowKey> {
			Entries     after;
			std::string error;
			if (!hs::policy::EntriesAfter(before, rows, after, error)) {
				return {{0, "EntriesAfter: " + error}};
			}
			const auto journal = store.journal;
			store.Table(after);
			auto out      = hc::RunApply(store, Publish());
			store.journal = journal;
			if (!out.ok) {
				return {{0, "RunApply: " + out.message}};
			}
			return DirectKeysOf(out.changes.keys, split.own);
		};

		// a clean change set: its key is its own, nothing direct
		OwnKeys clean;
		TEST_ASSERT(SplitOwnKeys(rows, checker(Stock()), clean));
		TEST_ASSERT(clean.direct_grouped.empty());
		TEST_ASSERT(clean.own.count({hc::kDomainPolicy, "1"}));
		TEST_ASSERT(publish(Stock(), clean).empty());

		// map.vanilla turned off by SQL since the last publish: the change set's key carries that edit
		Entries edited = Stock();
		edited[0].value = "off";
		OwnKeys dirty;
		TEST_ASSERT(SplitOwnKeys(rows, checker(edited), dirty));
		TEST_ASSERT(dirty.direct_grouped == (std::vector<Key>{{hc::kDomainPolicy, "1"}}));
		TEST_ASSERT(!dirty.own.count({hc::kDomainPolicy, "1"}));
		const auto direct = publish(edited, dirty);
		TEST_ASSERT(direct == (std::vector<hc::RowKey>{{hc::kDomainPolicy, "1"}}));
		TEST_ASSERT(DirectEditsHash({{hc::kDomainPolicy, "1", 1, false}}) != DirectEditsHash({}));

		// a server-only key edited by SQL: the client key stays the change set's, domain 24 is not its key at all
		Entries server_edit = Stock();
		server_edit[2].value = "1.1.0";
		OwnKeys mixed;
		TEST_ASSERT(SplitOwnKeys(rows, checker(server_edit), mixed));
		TEST_ASSERT(mixed.direct_grouped.empty());
		TEST_ASSERT(publish(server_edit, mixed) == (std::vector<hc::RowKey>{{hc::kDomainPolicyServer, "1"}}));

		// a source that cannot be read stops the split
		OwnKeys failed;
		TEST_ASSERT(!SplitOwnKeys(rows, [](const Key&, bool&) { return false; }, failed));
		Stop();
	}
};
