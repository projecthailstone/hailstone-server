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

// hs-control's quest data editors (docs/server/management.md slice M9): the GUI's fixtures agree with the server
// (the form model's canonical documents are the server's Canonicalize, byte for byte; the schema fixture the GUI's
// tests draw forms from is quest-data:schema's), POST quest-data/check's answer (structure, compile, references), and
// a change set's quest data drafts written into a test overlay (DraftData).

#include "cppunit/cpptest.h"
#include "hs-control/quest_data.h"
#include "hs-control/quests/test_runner.h"

#include "common/content_changes.h"
#include "common/quest_data_edit.h"
#include "common/quest_data_kinds.h"
#include "common/quest_data_store.h"

#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

class HsControlQuestDataTest : public Test::Suite {
public:
	HsControlQuestDataTest()
	{
		TEST_ADD(HsControlQuestDataTest::FormModelFixturesTest);
		TEST_ADD(HsControlQuestDataTest::SchemaFixtureTest);
		TEST_ADD(HsControlQuestDataTest::CheckTest);
		TEST_ADD(HsControlQuestDataTest::CheckReferencesTest);
		TEST_ADD(HsControlQuestDataTest::DraftDataTest);
	}

private:
	static std::string Web(const std::string& rel)
	{
		std::ifstream     in(std::string(HS_SOURCE_DIR) + "/hs-control/web/src/lib/fixtures/" + rel, std::ios::binary);
		std::stringstream s;
		s << in.rdbuf();
		return s.str();
	}

	class FakeLookup : public hs::quests::data::RefLookup {
	public:
		std::set<uint32> missing;
		bool             fail = false;
		bool Existing(hs::quests::data::kinds::Ref, bool, const std::set<uint32>& ids, std::set<uint32>& out,
			std::string& error) override
		{
			if (fail) {
				error = "lookup down";
				return false;
			}
			for (auto id : ids) {
				if (!missing.count(id)) {
					out.insert(id);
				}
			}
			return true;
		}
		bool StackSizes(const std::set<uint32>& ids, std::map<uint32, int>& out, std::string&) override
		{
			for (auto id : ids) {
				out[id] = 20;
			}
			return true;
		}
		bool ReferencedNames(std::set<std::string>&, bool& known, std::string&) override
		{
			known = false;
			return true;
		}
	};

	// The GUI's form model fixtures are canonical as the server writes them (vitest checks the GUI's writer on the
	// same files): a document read and written back is byte-identical on both sides.
	void FormModelFixturesTest()
	{
		namespace qd = hs::quests::data;
		for (const char* name : {"tillin", "edge", "empty", "loose"}) {
			const auto  text = Web(std::string("quests/") + name + ".json");
			std::string out, error;
			TEST_ASSERT(!text.empty());
			TEST_ASSERT(qd::Canonicalize(text, out, error));
			if (out != text) {
				std::fprintf(stderr, "%s.json is not canonical; the server writes:\n%s\n", name, out.c_str());
			}
			TEST_ASSERT_EQUALS(out, text);
		}
		std::string out, error;
		TEST_ASSERT(qd::Canonicalize(Web("quests/loose.in.json"), out, error));
		TEST_ASSERT_EQUALS(out, Web("quests/loose.json"));
	}

	// The schema fixture the GUI's vitest draws its forms from is quest-data:schema, byte for byte, and GET
	// quest-data/schema serves the same document.
	void SchemaFixtureTest()
	{
		namespace qd = hs::quests::data;
		const auto fixture = Web("quest-schema.json");
		TEST_ASSERT_EQUALS(qd::kinds::SchemaJson(), fixture);
		const auto a = hs::control::questdata::Schema();
		TEST_ASSERT(a.ok());
		TEST_ASSERT(a.body == nlohmann::json::parse(fixture));
	}

	void CheckTest()
	{
		namespace hq = hs::control::questdata;
		namespace qd = hs::quests::data;
		// any layout: the answer carries the canonical form and its base_hash
		auto a = hq::CheckDocument(Web("quests/loose.in.json"), nullptr);
		TEST_ASSERT(a.ok());
		TEST_ASSERT(a.body["ok"].get<bool>());
		TEST_ASSERT_EQUALS(a.body["canonical"].get<std::string>(), Web("quests/loose.json"));
		TEST_ASSERT_EQUALS(a.body["base_hash"].get<std::string>(), qd::BaseHash(Web("quests/loose.json")));
		TEST_ASSERT_EQUALS(a.body["name"].get<std::string>(), std::string("test/M9_Loose"));
		TEST_ASSERT(a.body["has_say"].get<bool>() && a.body["has_trade"].get<bool>());
		TEST_ASSERT(!a.body["references"].get<bool>());
		TEST_ASSERT(a.body["compiled_bytes"].get<size_t>() > 0);

		// structure refused: no canonical form, no compile
		a = hq::CheckDocument("{\"format\": 1, \"name\": \"x\", \"bogus\": 1}", nullptr);
		TEST_ASSERT(a.ok());
		TEST_ASSERT(!a.body["ok"].get<bool>());
		TEST_ASSERT(a.body["canonical"].is_null());
		TEST_ASSERT(a.body["errors"][0].get<std::string>().find("unknown key \"bogus\"") != std::string::npos);

		// compile errors and warnings: an unknown kind, a reply over 999 bytes, a dead link, a rule that never fires
		const std::string long_reply(1000, 'a');
		const std::string doc = std::string("{\"format\": 1, \"name\": \"test/M9\", \"say\": [") +
			"{\"keywords\": [{\"text\": \"hail\"}], \"actions\": [{\"kind\": \"say\", \"form\": \"say\", \"text\": \"Hail. [gnolls] or [rats]?\"}]}," +
			"{\"keywords\": [{\"text\": \"rats\"}], \"actions\": [{\"kind\": \"say\", \"form\": \"say\", \"text\": \"" + long_reply + "\"}]}," +
			"{\"keywords\": [{\"text\": \"hail\"}], \"actions\": [{\"kind\": \"say\", \"form\": \"say\", \"text\": \"again\"}]}]," +
			"\"trade\": [{\"items\": [{\"item\": 5}], \"actions\": [{\"kind\": \"bogus_kind\"}]}]}";
		a = hq::CheckDocument(doc, nullptr);
		TEST_ASSERT(!a.body["ok"].get<bool>());
		const auto all = a.body.dump();
		TEST_ASSERT(all.find("more than 999") != std::string::npos);
		TEST_ASSERT(all.find("bogus_kind") != std::string::npos);
		TEST_ASSERT(all.find("[gnolls] matches no say rule (a dead link)") != std::string::npos);
		TEST_ASSERT(all.find("[rats] matches no say rule") == std::string::npos);
		TEST_ASSERT(all.find("say rule 3: can never fire") != std::string::npos);
		TEST_ASSERT(!a.body["canonical"].is_null()); // the structure is fine: the editor can still save it as a draft

		// too large
		TEST_ASSERT_EQUALS(hq::CheckDocument(std::string(hq::kMaxDocumentBytes + 1, ' '), nullptr).status, 413);
	}

	void CheckReferencesTest()
	{
		namespace hq = hs::control::questdata;
		FakeLookup lookup;
		auto a = hq::CheckDocument(Web("quests/tillin.json"), &lookup);
		TEST_ASSERT(a.ok());
		TEST_ASSERT(a.body["ok"].get<bool>());
		TEST_ASSERT(a.body["references"].get<bool>());

		lookup.missing = {10070};
		a = hq::CheckDocument(Web("quests/tillin.json"), &lookup);
		TEST_ASSERT(!a.body["ok"].get<bool>());
		TEST_ASSERT(a.body.dump().find("10070") != std::string::npos);

		lookup.fail = true;
		a = hq::CheckDocument(Web("quests/tillin.json"), &lookup);
		TEST_ASSERT_EQUALS(a.status, 500);
	}

	static hs::content::changes::RowChange QuestRow(const std::string& name, std::optional<std::string> doc)
	{
		namespace cc = hs::content::changes;
		cc::RowChange r;
		r.table = hs::quests::data::kQuestTable;
		r.key   = cc::CanonicalJson({{"name", name}});
		if (doc) {
			r.op      = cc::Op::Update;
			r.new_row = *doc; // a document row holds the canonical document as it is (PutRow)
		}
		else {
			r.op = cc::Op::Delete;
		}
		return r;
	}

	// A change set's quest data drafts go into the test overlay as quest_data/<name>.json (slice M9: the editor's
	// Test runs the draft); deletes remove the file; scripts and bad names are not data.
	void DraftDataTest()
	{
		namespace qt = hs::control::quests::tests;
		namespace cc = hs::content::changes;
		std::map<std::string, std::optional<std::string>> data;
		cc::RowChange script;
		script.table   = "quest_scripts";
		script.key     = cc::CanonicalJson({{"path", std::string("z/A.lua")}});
		script.op      = cc::Op::Update;
		script.new_row = cc::CanonicalJson({{"path", std::string("z/A.lua")}, {"body", std::string("-- a")}});
		// the stored form: PutRow puts the descriptor's canonical() of the request's document in new_row
		const auto  table = hs::quests::data::QuestTable();
		std::string tillin, error;
		TEST_ASSERT(table.document->canonical({{"name", std::string("qeynos/Captain_Tillin")}}, Web("quests/tillin.json"),
			tillin, error));
		TEST_ASSERT(tillin.find("\n") != std::string::npos);
		qt::DraftData({script, QuestRow("z/A", std::string("{\"format\": 1}")), QuestRow("z/Gone", std::nullopt),
			QuestRow("../evil", std::string("{}")), QuestRow("qeynos/Captain_Tillin", tillin)}, data);
		TEST_ASSERT_EQUALS(data.size(), size_t(3));
		TEST_ASSERT_EQUALS(*data["z/A"], std::string("{\"format\": 1}"));
		TEST_ASSERT(data.count("qeynos/Captain_Tillin") && data["qeynos/Captain_Tillin"]);
		TEST_ASSERT_EQUALS(*data["qeynos/Captain_Tillin"], tillin);
		TEST_ASSERT(data.count("z/Gone") && !data["z/Gone"]);
		data.erase("qeynos/Captain_Tillin");
		TEST_ASSERT_EQUALS(hs::quests::data::FileKey("z/A"), std::string("quest_data/z/A.json"));

		// written over an overlay as the job does (PutFile), and a delete removes the file
		namespace fs = std::filesystem;
		const auto root = (fs::temp_directory_path() / "hs_m9_overlay").string();
		fs::remove_all(root);
		fs::create_directories(root + "/quest_data/z");
		{
			std::ofstream(root + "/quest_data/z/Gone.json") << "{}";
		}
		for (const auto& [name, doc] : data) {
			TEST_ASSERT(qt::PutFile(root, hs::quests::data::FileKey(name), doc, error));
		}
		TEST_ASSERT(fs::exists(root + "/quest_data/z/A.json"));
		TEST_ASSERT(!fs::exists(root + "/quest_data/z/Gone.json"));
		fs::remove_all(root);
	}
};
