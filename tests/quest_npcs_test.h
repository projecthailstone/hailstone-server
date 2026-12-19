#pragma once

// The Find window's quest NPCs (common/hailstone/quest_npcs.h, docs/server/hailstone-native.md section 3): the
// request check, the merge and cap, the 0x1437 bytes as the client's decode_quest_npcs reads them, the paths the zone
// looks at for an NPC type's script, and the limiter.

#include "common/hailstone/quest_npcs.h"
#include "cppunit/cpptest.h"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class QuestNpcsTest : public Test::Suite {
public:
	QuestNpcsTest()
	{
		TEST_ADD(QuestNpcsTest::RequestTest);
		TEST_ADD(QuestNpcsTest::MergeTest);
		TEST_ADD(QuestNpcsTest::CapTest);
		TEST_ADD(QuestNpcsTest::EncodeTest);
		TEST_ADD(QuestNpcsTest::CandidatesTest);
		TEST_ADD(QuestNpcsTest::WindowTest);
		TEST_ADD(QuestNpcsTest::ScriptFlagsTest);
		TEST_ADD(QuestNpcsTest::FindScriptTest);
		TEST_ADD(QuestNpcsTest::DataFlagsTest);
		TEST_ADD(QuestNpcsTest::PublishedFlagsTest);
	}

private:
	void RequestTest()
	{
		const std::vector<uint8> good = {'H', 'S', 'Q', 'N', 1, 0};
		TEST_ASSERT(hs::questnpcs::ValidRequest(good.data(), good.size()));
		const std::vector<uint8> later = {'H', 'S', 'Q', 'N', 2, 0, 7}; // version not checked, longer allowed
		TEST_ASSERT(hs::questnpcs::ValidRequest(later.data(), later.size()));
		TEST_ASSERT(!hs::questnpcs::ValidRequest(good.data(), 5));
		TEST_ASSERT(!hs::questnpcs::ValidRequest(nullptr, 6));
		const std::vector<uint8> wrong = {'N', 'M', 'S', 'P', 1, 0};
		TEST_ASSERT(!hs::questnpcs::ValidRequest(wrong.data(), wrong.size()));
	}

	void MergeTest()
	{
		using hs::questnpcs::Npc;
		const auto list = hs::questnpcs::Merge({
			{"Guard_Gehnus", 2},
			{"Dranom_Ghenson", 1},
			{"a_rat", 0},          // no handlers: left out
			{"Guard_Gehnus", 1},   // same name (another NPC type): ORed
			{"", 3},               // no name: left out
			{"Hanns_Krieghor", 6}, // unknown bits dropped
			{"Dranom_Ghenson", 1},
		});
		const std::vector<Npc> want = {{"Dranom_Ghenson", 1}, {"Guard_Gehnus", 3}, {"Hanns_Krieghor", 2}};
		TEST_ASSERT(list == want);

		// names are cut to 64 bytes, and two names alike in their first 64 merge
		const std::string a(64, 'a');
		const auto cut = hs::questnpcs::Merge({{a + "x", 1}, {a + "y", 2}});
		TEST_ASSERT_EQUALS(cut.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(cut[0].name, a);
		TEST_ASSERT_EQUALS(static_cast<int>(cut[0].flags), 3);

		TEST_ASSERT(hs::questnpcs::Merge({}).empty());
	}

	void CapTest()
	{
		std::vector<std::pair<std::string, uint8>> many;
		for (int i = 0; i < 4100; ++i) {
			many.emplace_back("npc_" + std::to_string(10000 + i), 2);
		}
		many.emplace_back("npc_10000", 1); // merges into a kept name
		const auto list = hs::questnpcs::Merge(many);
		TEST_ASSERT_EQUALS(list.size(), hs::questnpcs::kMaxNpcs);
		TEST_ASSERT_EQUALS(list.front().name, std::string("npc_10000"));
		TEST_ASSERT_EQUALS(static_cast<int>(list.front().flags), 3);
		TEST_ASSERT_EQUALS(list.back().name, std::string("npc_13999")); // the first 4,000 by name
	}

	void EncodeTest()
	{
		const auto bytes = hs::questnpcs::Encode({{"Bob", 3}, {"a_b", 1}});
		const std::vector<uint8> want = {
			'H', 'S', 'Q', 'N', // magic 0x4e515348, little-endian
			1, 0,               // version
			2, 0,               // count
			3, 3, 'B', 'o', 'b',
			1, 3, 'a', '_', 'b',
		};
		TEST_ASSERT(bytes == want);

		const auto empty = hs::questnpcs::Encode({});
		TEST_ASSERT(empty == std::vector<uint8>({'H', 'S', 'Q', 'N', 1, 0, 0, 0}));

		// a name over 255 bytes is cut so its length fits the u8
		const auto big = hs::questnpcs::Encode({{std::string(300, 'z'), 2}});
		TEST_ASSERT_EQUALS(big.size(), static_cast<size_t>(8 + 2 + 255));
		TEST_ASSERT_EQUALS(static_cast<int>(big[9]), 255);
	}

	void CandidatesTest()
	{
		// QuestParserCollection::GetQIByNPCQuest's order, without the three default scripts
		const auto stems = hs::questnpcs::CandidateStems("qeynos2", 0, 2075, "Guard`s_Bob");
		const std::vector<std::string> want = {
			"qeynos2/v0/2075", "qeynos2/v0/Guard-s_Bob", "qeynos2/v0/Guard-s_Bob_2075",
			"qeynos2/2075",    "qeynos2/Guard-s_Bob",    "qeynos2/Guard-s_Bob_2075",
			"global/2075",     "global/Guard-s_Bob",     "global/Guard-s_Bob_2075",
		};
		TEST_ASSERT(stems == want);
		TEST_ASSERT_EQUALS(hs::questnpcs::CandidateStems("droga", 1, 7, "x")[0], std::string("droga/v1/7"));
	}

	void ScriptFlagsTest()
	{
		using hs::questnpcs::ScriptFlags;
		const auto stems    = hs::questnpcs::CandidateStems("qeynos2", 0, 2075, "Guard_Bob");
		const auto defaults = hs::questnpcs::DefaultStems("qeynos2", 0);
		TEST_ASSERT(defaults == (std::vector<std::string>{"qeynos2/v0/default", "qeynos2/default", "global/default"}));
		auto flags = [&](const std::vector<std::string>& dirs, const std::map<std::string, uint8>& files) {
			return static_cast<int>(ScriptFlags(dirs, stems, defaults, [&](const std::string& p) -> std::optional<uint8> {
				auto it = files.find(p);
				return it == files.end() ? std::nullopt : std::optional<uint8>(it->second);
			}));
		};
		// the first own script in order wins, even one without handlers
		TEST_ASSERT_EQUALS(flags({"A"}, {{"A/qeynos2/Guard_Bob.lua", 2}, {"A/global/2075.lua", 1}}), 2);
		TEST_ASSERT_EQUALS(flags({"A"}, {{"A/qeynos2/v0/2075.lua", 0}, {"A/qeynos2/Guard_Bob.lua", 3}}), 0);
		// a later folder's own script is found when the first has nothing
		TEST_ASSERT_EQUALS(flags({"A", "B"}, {{"B/qeynos2/Guard_Bob.lua", 2}}), 2);
		// but a default in an earlier folder is what the engine runs: not listed
		TEST_ASSERT_EQUALS(flags({"A", "B"}, {{"A/qeynos2/default.lua", 2}, {"B/qeynos2/Guard_Bob.lua", 2}}), 0);
		TEST_ASSERT_EQUALS(flags({"A", "B"}, {{"A/global/default.lua", 3}, {"B/qeynos2/v0/2075.lua", 1}}), 0);
		// an own script beats the same folder's default
		TEST_ASSERT_EQUALS(flags({"A", "B"}, {{"A/qeynos2/default.lua", 2}, {"A/global/Guard_Bob_2075.lua", 1}}), 1);
		// a default alone is not listed; nothing at all is 0
		TEST_ASSERT_EQUALS(flags({"A"}, {{"A/qeynos2/default.lua", 3}}), 0);
		TEST_ASSERT_EQUALS(flags({"A", "B"}, {}), 0);
		TEST_ASSERT_EQUALS(flags({}, {{"A/qeynos2/Guard_Bob.lua", 2}}), 0);
	}

	// the walk gives the script itself, with the quest data it names (quest-data.md 10, slice Q10)
	void FindScriptTest()
	{
		using hs::questnpcs::Script;
		const auto stems    = hs::questnpcs::CandidateStems("qeynos", 0, 1077, "Captain_Tillin");
		const auto defaults = hs::questnpcs::DefaultStems("qeynos", 0);
		auto find = [&](const std::vector<std::string>& dirs, const std::map<std::string, Script>& files) {
			return hs::questnpcs::FindScript(dirs, stems, defaults, [&](const std::string& p) -> std::optional<Script> {
				auto it = files.find(p);
				return it == files.end() ? std::nullopt : std::optional<Script>(it->second);
			});
		};
		// the stub: no handlers, the data name
		auto s = find({"A"}, {{"A/qeynos/Captain_Tillin.lua", {0, "qeynos/Captain_Tillin"}}});
		TEST_ASSERT(s.has_value());
		TEST_ASSERT_EQUALS(static_cast<int>(s->handlers), 0);
		TEST_ASSERT_EQUALS(s->data_name, std::string("qeynos/Captain_Tillin"));
		// the first in order wins, as ScriptFlags
		s = find({"A"}, {{"A/qeynos/v0/1077.lua", {2, ""}}, {"A/qeynos/Captain_Tillin.lua", {0, "x"}}});
		TEST_ASSERT(s.has_value() && s->handlers == 2 && s->data_name.empty());
		// a default found first, or nothing: none (a default naming quest data does not mark the NPC)
		TEST_ASSERT(!find({"A", "B"}, {{"A/qeynos/default.lua", {0, "qeynos/Everyone"}},
			{"B/qeynos/Captain_Tillin.lua", {0, "qeynos/Captain_Tillin"}}}).has_value());
		TEST_ASSERT(!find({"A"}, {}).has_value());
	}

	// flags = handlers | DataFlags(data_name)
	void DataFlagsTest()
	{
		using hs::questnpcs::DataFlags;
		using hs::questnpcs::Flags;
		using hs::questnpcs::Script;
		TEST_ASSERT_EQUALS(static_cast<int>(DataFlags(false, false)), 0);
		TEST_ASSERT_EQUALS(static_cast<int>(DataFlags(true, false)), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(DataFlags(false, true)), 2);
		TEST_ASSERT_EQUALS(static_cast<int>(DataFlags(true, true)), 3);

		const std::map<std::string, uint8> data = {
			{"qeynos/Captain_Tillin", DataFlags(true, true)},
			{"qeynos/Talker", DataFlags(false, true)},
			{"qeynos/Disabled", DataFlags(false, false)},
		};
		auto f = [&](uint8 handlers, const std::string& name) { return static_cast<int>(Flags({handlers, name}, data)); };
		// a stub takes the data's flags
		TEST_ASSERT_EQUALS(f(0, "qeynos/Captain_Tillin"), 3);
		TEST_ASSERT_EQUALS(f(0, "qeynos/Talker"), 2);
		// Lua handlers and data are ORed (an event_trade in Lua beside a say-only quest)
		TEST_ASSERT_EQUALS(f(1, "qeynos/Talker"), 3);
		TEST_ASSERT_EQUALS(f(2, "qeynos/Talker"), 2);
		// unpublished, deleted (absent) or disabled data gives nothing: a stub alone is dropped by Merge
		TEST_ASSERT_EQUALS(f(0, "qeynos/Not_Published"), 0);
		TEST_ASSERT_EQUALS(f(0, "qeynos/Disabled"), 0);
		TEST_ASSERT_EQUALS(f(2, "qeynos/Not_Published"), 2);
		// no data name: the handlers alone
		TEST_ASSERT_EQUALS(f(1, ""), 1);
		TEST_ASSERT_EQUALS(f(0, ""), 0);

		// end to end with Merge: the stub is listed, the unpublished one is not
		const auto list = hs::questnpcs::Merge({
			{"Captain_Tillin", Flags({0, "qeynos/Captain_Tillin"}, data)},
			{"Nobody_Yet", Flags({0, "qeynos/Not_Published"}, data)},
		});
		TEST_ASSERT_EQUALS(list.size(), static_cast<size_t>(1));
		TEST_ASSERT(list[0] == (hs::questnpcs::Npc{"Captain_Tillin", 3}));
	}

	// the zone's read of hs_quest_published (slice Q10) on a fake table: live rows only, 500 names a query, a failed
	// batch keeps what the batches before it read
	void PublishedFlagsTest()
	{
		using hs::questnpcs::PublishedFlagsRow;
		// the query: live rows of the table, names escaped
		const auto sql = hs::questnpcs::PublishedFlagsSql({"q/A", "q/B'x"}, [](const std::string& n) {
			std::string out;
			for (char c : n) {
				out += c == '\'' ? std::string("\\'") : std::string(1, c);
			}
			return out;
		});
		TEST_ASSERT_EQUALS(
			sql,
			std::string("SELECT name, has_trade, has_say FROM hs_quest_published WHERE deleted = 0 AND name IN "
			            "('q/A','q/B\\'x')")
		);

		// the table: 1201 published names, every third deleted, has_trade on even ones, has_say on all
		struct Row {
			bool deleted, trade;
		};
		std::map<std::string, Row> table;
		std::vector<std::string>   names;
		for (int i = 0; i < 1201; ++i) {
			const auto n = "q/" + std::to_string(10000 + i);
			names.push_back(n);
			table[n] = {i % 3 == 0, i % 2 == 0};
		}
		names.push_back("q/unpublished");
		std::vector<size_t> batches;
		int                 fail_at = -1;
		auto query = [&](const std::string& q, std::vector<PublishedFlagsRow>& rows) {
			if (static_cast<int>(batches.size()) == fail_at) {
				return false;
			}
			size_t in_batch = 0;
			const bool live_only = q.find("WHERE deleted = 0 AND") != std::string::npos;
			for (const auto& [name, row] : table) {
				if (q.find("'" + name + "'") == std::string::npos) {
					continue;
				}
				++in_batch;
				if (live_only && row.deleted) {
					continue;
				}
				rows.push_back({name, row.trade, true});
			}
			batches.push_back(in_batch);
			return true;
		};
		auto same = [](const std::string& n) { return n; };

		std::map<std::string, uint8> out;
		TEST_ASSERT(hs::questnpcs::PublishedDataFlags(names, same, query, out));
		// 1202 names: 500, 500, 202 (the last holds the unpublished one, absent from the table)
		TEST_ASSERT_EQUALS(batches.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(batches[0], static_cast<size_t>(500));
		TEST_ASSERT_EQUALS(batches[1], static_cast<size_t>(500));
		TEST_ASSERT_EQUALS(batches[2], static_cast<size_t>(201));
		TEST_ASSERT_EQUALS(out.size(), static_cast<size_t>(1201 - 401)); // 401 tombstones (0, 3, ..., 1200)
		TEST_ASSERT(!out.count("q/10000"));                               // deleted
		TEST_ASSERT(!out.count("q/unpublished"));
		TEST_ASSERT_EQUALS(static_cast<int>(out["q/10001"]), 2);          // say only
		TEST_ASSERT_EQUALS(static_cast<int>(out["q/10002"]), 3);          // trade and say
		TEST_ASSERT_EQUALS(static_cast<int>(out["q/11199"]), 2);          // in the third batch

		// the second batch fails: false, and the first batch's flags stay
		batches.clear();
		out.clear();
		fail_at = 1;
		TEST_ASSERT(!hs::questnpcs::PublishedDataFlags(names, same, query, out));
		TEST_ASSERT_EQUALS(batches.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(static_cast<int>(out["q/10001"]), 2);
		TEST_ASSERT(!out.count("q/10502")); // live, in the failed batch
		TEST_ASSERT(!out.count("q/11199"));

		// no names: no query
		batches.clear();
		out.clear();
		fail_at = 0;
		TEST_ASSERT(hs::questnpcs::PublishedDataFlags({}, same, query, out));
		TEST_ASSERT(out.empty());
	}

	void WindowTest()
	{
		hs::questnpcs::RequestWindow w;
		TEST_ASSERT(w.Allow(1000));
		TEST_ASSERT(w.Allow(2000));
		TEST_ASSERT(w.Allow(3000));
		TEST_ASSERT(!w.Allow(4000));
		TEST_ASSERT(w.FirstOver());
		TEST_ASSERT(!w.Allow(5000));
		TEST_ASSERT(!w.FirstOver()); // logged once a window
		TEST_ASSERT(w.Allow(11000)); // a new window 10 s after the first request
		TEST_ASSERT(w.Allow(11001));
	}
};
