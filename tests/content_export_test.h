#pragma once

// Slice R8 of the content registry (docs/server/content-registry.md section 12): the git export and import of the
// journaled content tables. No database: content:export and content:import run against MemTables, tables in memory
// with a transaction (a copy put back on rollback); the export after an apply runs against MemHistory. Files go to a
// temp folder; GitArgvTest runs the real git when the machine has one.

#include "common/content_export.h"
#include "common/content_feed.h"
#include "common/content_git.h"
#include "common/content_history.h"
#include "cppunit/cpptest.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

class ContentExportTest : public Test::Suite {
public:
	ContentExportTest()
	{
		TEST_ADD(ContentExportTest::ExportFormatTest);
		TEST_ADD(ContentExportTest::ExportPathTest);
		TEST_ADD(ContentExportTest::ImportTest);
		TEST_ADD(ContentExportTest::ImportPathsTest);
		TEST_ADD(ContentExportTest::HistoryExportTest);
		TEST_ADD(ContentExportTest::GitArgvTest);
	}

private:
	using HistoryRow   = hs::content::HistoryRow;
	using HistoryValue = hs::content::HistoryValue;
	using RowVec         = std::vector<HistoryRow>;

	struct TempDir {
		std::filesystem::path path;
		TempDir()
		{
			static int n = 0;
			path = std::filesystem::temp_directory_path() /
				("hs_content_export_test_" + std::to_string(::getpid()) + "_" + std::to_string(++n));
			std::filesystem::remove_all(path);
			std::filesystem::create_directories(path);
		}
		~TempDir()
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
		std::string Dir() const { return path.string(); }
		void Put(const std::string& rel, const std::string& body) const
		{
			const auto p = path / rel;
			std::filesystem::create_directories(p.parent_path());
			std::ofstream f(p, std::ios::binary | std::ios::trunc);
			f << body;
		}
		std::string Get(const std::string& rel) const
		{
			std::string text;
			hs::content::ReadTextFile((path / rel).string(), text);
			return text;
		}
		bool Has(const std::string& rel) const { return std::filesystem::exists(path / rel); }
	};

	// The content tables in memory. Keys are the journal's ("a:b"); a table with fed columns (zone) is written the
	// way RestoreHistoryRow writes it: the fed columns of the rows still there, whole rows for the others.
	struct MemTables : hs::content::ContentTables {
		std::map<std::string, std::map<std::string, RowVec>> data;
		std::map<std::string, std::map<std::string, RowVec>> saved;
		std::set<std::string>                              missing;
		bool                                               held_elsewhere = false;
		bool                                               fail_audit     = false;
		bool                                               in_txn         = false;
		bool                                               locked         = false;
		int                                                audits         = 0;
		int                                                commits        = 0;
		int                                                rollbacks      = 0;
		hs::content::ImportReport                          audited;

		bool Exists(const hs::content::ExportTable& t, bool& exists, std::string&) override
		{
			exists = !missing.count(t.table);
			return true;
		}
		bool Keys(const hs::content::ExportTable& t, std::vector<std::string>& keys, std::string&) override
		{
			keys.clear();
			for (const auto& [k, _] : data[t.table]) {
				keys.push_back(k);
			}
			return true;
		}
		bool Rows_(const hs::content::ExportTable& t, const std::vector<std::string>& keys, std::map<std::string, RowVec>& out)
		{
			for (const auto& k : keys) {
				const auto it = data[t.table].find(k);
				if (it != data[t.table].end()) {
					out[k] = it->second;
				}
			}
			return true;
		}
		bool Rows(
			const hs::content::ExportTable& t, const std::vector<std::string>& keys, std::map<std::string, RowVec>& out,
			std::string&) override
		{
			return Rows_(t, keys, out);
		}
		bool Write(const hs::content::ExportTable& t, const std::string& key, const RowVec* rows, std::string&) override
		{
			auto& table = data[t.table];
			if (!rows) {
				table.erase(key);
				return true;
			}
			const auto have = table.find(key);
			if (t.fed.empty() || have == table.end()) {
				table[key] = *rows;
				return true;
			}
			RowVec next;
			for (const auto& row : *rows) {
				const auto* id = hs::content::FindHistoryValue(row, t.row_id);
				bool        found = false;
				for (auto old : have->second) {
					const auto* oid = hs::content::FindHistoryValue(old, t.row_id);
					if (oid && id && *oid == *id) {
						for (auto& [c, v] : old) {
							for (const auto& f : t.fed) {
								if (c == f) {
									v = *hs::content::FindHistoryValue(row, f);
								}
							}
						}
						next.push_back(old);
						found = true;
					}
				}
				if (!found) {
					next.push_back(row);
				}
			}
			table[key] = next;
			return true;
		}
		bool Meta(uint64& set_id, uint32& version, std::string&) override
		{
			set_id  = 0xabcdef0123456789ull;
			version = 7;
			return true;
		}
		bool BeginRead(std::string&) override { return true; }
		void EndRead() override {}
		int  Lock(std::string&) override
		{
			if (held_elsewhere) {
				return 0;
			}
			locked = true;
			return 1;
		}
		void Unlock() override { locked = false; }
		bool Begin(std::string&) override
		{
			saved  = data;
			in_txn = true;
			return true;
		}
		bool Commit(std::string&) override
		{
			in_txn = false;
			++commits;
			return true;
		}
		void Rollback() override
		{
			data   = saved;
			in_txn = false;
			++rollbacks;
		}
		bool Audit(const hs::content::ImportReport& report, std::string& error) override
		{
			if (fail_audit) {
				error = "no audit table";
				return false;
			}
			++audits;
			audited = report;
			return in_txn && locked;
		}
	};

	struct MemHistory : hs::content::HistorySource {
		uint32                                       floor = 1;
		std::vector<hs::content::HistoryEntry>       entries;
		std::vector<hs::content::VersionNote>        notes;
		bool Floor(uint32& f, std::string&) override
		{
			f = floor;
			return true;
		}
		bool Entries(
			uint32 above, uint32 upto, const std::function<bool(const hs::content::HistoryEntry&)>& each,
			std::string&) override
		{
			std::map<hs::content::RowKey, hs::content::HistoryEntry> newest;
			for (const auto& e : entries) {
				if (e.version <= above || e.version > upto || e.domain == hs::content::kDomainQuests) {
					continue;
				}
				auto& slot = newest[e.Key()];
				if (slot.version <= e.version) {
					slot = e;
				}
			}
			for (const auto& [_, e] : newest) {
				if (!each(e)) {
					return false;
				}
			}
			return true;
		}
		bool Versions(uint32 above, uint32 upto, std::vector<hs::content::VersionNote>& out, std::string&) override
		{
			out.clear();
			for (const auto& v : notes) {
				if (v.version > above && v.version <= upto) {
					out.push_back(v);
				}
			}
			return true;
		}
	};

	static HistoryRow Row(std::initializer_list<std::pair<const char*, HistoryValue>> cells)
	{
		HistoryRow r;
		for (const auto& [c, v] : cells) {
			r.emplace_back(c, v);
		}
		return r;
	}

	static const hs::content::ExportTable& Table(const char* name) { return *hs::content::FindExportTable(name); }

	// A small content database: two items (one with a newline, a tab, a backslash and a NULL), a spell, a skill cap
	// key of two rows, a zone (fed and unfed columns), two policy keys, a db_str row.
	static void Seed(MemTables& m)
	{
		m.data["items"]["1001"] = {Row({{"id", "1001"}, {"Name", "Cloth Cap"}, {"lore", "line one\nline\ttwo \\ end"}, {"charmfile", std::nullopt}})};
		m.data["items"]["20345"] = {Row({{"id", "20345"}, {"Name", "\\N"}, {"lore", ""}, {"charmfile", "x"}})};
		m.data["spells_new"]["44994"] = {Row({{"id", "44994"}, {"name", "Test Spell"}})};
		m.data["skill_caps"]["1:0"] = {
			Row({{"id", "10"}, {"class_id", "1"}, {"skill_id", "0"}, {"level", "1"}, {"cap", "5"}}),
			Row({{"id", "11"}, {"class_id", "1"}, {"skill_id", "0"}, {"level", "2"}, {"cap", "10"}}),
		};
		m.data["zone"]["2"] = {Row({{"id", "2"}, {"zoneidnumber", "2"}, {"short_name", "qeynos2"}, {"long_name", "North Qeynos"}, {"expansion", "0"}, {"safe_x", "1.5"}})};
		m.data["hs_client_policy"]["qol:npc_level"] = {Row({{"section", "qol"}, {"name", "npc_level"}, {"value", "1"}, {"note", ""}})};
		m.data["hs_client_policy"]["ui:odd name/x"] = {Row({{"section", "ui"}, {"name", "odd name/x"}, {"value", "a = b"}, {"note", ""}})};
		m.data["db_str"]["1:2"] = {Row({{"id", "2"}, {"type", "1"}, {"value", "text"}})};
	}

	void ExportFormatTest()
	{
		using namespace hs::content;
		// escaping: \n \r \t \\ ; NULL is \N and the text "\N" is not NULL
		TEST_ASSERT_EQUALS(ExportValue(std::string("a\nb\tc\\d\re")), std::string("a\\nb\\tc\\\\d\\re"));
		TEST_ASSERT_EQUALS(ExportValue(std::nullopt), std::string("\\N"));
		TEST_ASSERT_EQUALS(ExportValue(std::string("\\N")), std::string("\\\\N"));
		TEST_ASSERT_EQUALS(ExportValue(std::string("")), std::string(""));
		HistoryValue v;
		std::string  error;
		TEST_ASSERT(ParseExportValue("\\N", v, error) && !v);
		TEST_ASSERT(ParseExportValue("\\\\N", v, error) && v && *v == "\\N");
		TEST_ASSERT(ParseExportValue("a\\nb\\tc\\\\d\\re", v, error) && *v == "a\nb\tc\\d\re");
		TEST_ASSERT(!ParseExportValue("a\\xb", v, error));
		TEST_ASSERT(!ParseExportValue("ends\\", v, error));

		// one row: a line per column in the row's order, every byte back as it was
		const auto one = Row({{"id", "1001"}, {"Name", "Cloth Cap"}, {"lore", "x\ny = z"}, {"charmfile", std::nullopt}, {"blank", ""}});
		const auto text = FormatExport({one});
		TEST_ASSERT_EQUALS(text, std::string("id = 1001\nName = Cloth Cap\nlore = x\\ny = z\ncharmfile = \\N\nblank = \n"));
		RowVec back;
		TEST_ASSERT(ParseExport(text, back, error));
		TEST_ASSERT(back.size() == 1 && back[0] == one);

		// multi-row keys: one block per row, a blank line between
		const RowVec two = {Row({{"level", "1"}, {"cap", "5"}}), Row({{"level", "2"}, {"cap", "10"}})};
		const auto text2 = FormatExport(two);
		TEST_ASSERT_EQUALS(text2, std::string("level = 1\ncap = 5\n\nlevel = 2\ncap = 10\n"));
		TEST_ASSERT(ParseExport(text2, back, error) && back == two);
		// CRLF from a Windows checkout, no final newline, an editor's trimmed "x =": read the same
		TEST_ASSERT(ParseExport("level = 1\r\ncap = 5\r\n\r\nlevel = 2\r\ncap = 10", back, error) && back == two);
		TEST_ASSERT(ParseExport("a =\nb = 1\n", back, error) && back.size() == 1 && back[0][0].second == std::string(""));

		// malformed: refused with the line
		TEST_ASSERT(!ParseExport("", back, error));
		TEST_ASSERT(!ParseExport("id 1001\n", back, error) && error.find("line 1") != std::string::npos);
		TEST_ASSERT(!ParseExport("id = 1\nid = 2\n", back, error) && error.find("twice") != std::string::npos);
		TEST_ASSERT(!ParseExport("id = 1\nlore = \\q\n", back, error) && error.find("line 2") != std::string::npos);

		// CONTENT_VERSION
		uint64 set = 0;
		uint32 version = 0;
		TEST_ASSERT(ParseContentVersion(ContentVersionText(0x0123456789abcdefull, 42), set, version));
		TEST_ASSERT(set == 0x0123456789abcdefull && version == 42);
		TEST_ASSERT(!ParseContentVersion("set zz\nversion 1\n", set, version));
		// content:export's mark: the files are the tables as they were, not the version
		bool from_tables = true;
		TEST_ASSERT(ParseContentVersion(ContentVersionText(7, 3), set, version, &from_tables) && !from_tables);
		TEST_ASSERT(ParseContentVersion(ContentVersionText(7, 3, true), set, version, &from_tables) && from_tables);
		TEST_ASSERT(set == 7 && version == 3);
		TEST_ASSERT(ParseContentVersion(ContentVersionText(7, 3, true), set, version)); // older readers: still a version
	}

	void ExportPathTest()
	{
		using namespace hs::content;
		std::string path;
		std::string error;
		bool        round_trips = true; // every path reads back as its table and key
		const auto  path_of = [&](const char* table, const std::string& key) -> std::string {
			const auto& t = Table(table);
			path.clear();
			if (!ExportPath(t, KeyParts(t, key), path, error)) {
				round_trips = false;
				return {};
			}
			const ExportTable*       back = nullptr;
			std::vector<std::string> parts;
			if (ParseExportPath(path, back, parts, error) != 1 || back != &t || JoinKey(parts) != key) {
				round_trips = false;
			}
			return path;
		};
		TEST_ASSERT_EQUALS(path_of("items", "1001"), std::string("items/0001/1001.txt"));
		TEST_ASSERT_EQUALS(path_of("items", "7"), std::string("items/0000/7.txt"));
		TEST_ASSERT_EQUALS(path_of("items", "1040000"), std::string("items/1040/1040000.txt"));
		TEST_ASSERT_EQUALS(path_of("spells_new", "44994"), std::string("spells/44/44994.txt"));
		TEST_ASSERT_EQUALS(path_of("damageshieldtypes", "2001"), std::string("damageshieldtypes/2001.txt"));
		TEST_ASSERT_EQUALS(path_of("aa_ability", "15"), std::string("aa_ability/15.txt"));
		TEST_ASSERT_EQUALS(path_of("aa_ranks", "16"), std::string("aa_ranks/16.txt"));
		TEST_ASSERT_EQUALS(path_of("aa_rank_effects", "16"), std::string("aa_rank_effects/16.txt"));
		TEST_ASSERT_EQUALS(path_of("aa_rank_prereqs", "16"), std::string("aa_rank_prereqs/16.txt"));
		TEST_ASSERT_EQUALS(path_of("db_str", "1:2"), std::string("db_str/1/2.txt"));
		TEST_ASSERT_EQUALS(path_of("base_data", "5:3"), std::string("base_data/5-3.txt"));
		TEST_ASSERT_EQUALS(path_of("skill_caps", "1:0"), std::string("skill_caps/1-0.txt"));
		TEST_ASSERT_EQUALS(path_of("zone", "2"), std::string("zone/2.txt"));
		TEST_ASSERT_EQUALS(path_of("hs_client_policy", "qol:npc_level"), std::string("hs_client_policy/qol/npc_level.txt"));
		TEST_ASSERT_EQUALS(path_of("hs_fellowship_kit_categories", "1"), std::string("hs_fellowship_kit_categories/1.txt"));
		TEST_ASSERT_EQUALS(path_of("hs_fellowship_kits", "3"), std::string("hs_fellowship_kits/3.txt"));
		// bytes a file name must not hold are %XX; a leading '.' too; an empty part is "%"
		TEST_ASSERT_EQUALS(path_of("hs_client_policy", "ui:odd name/x"), std::string("hs_client_policy/ui/odd%20name%2Fx.txt"));
		TEST_ASSERT_EQUALS(path_of("hs_client_policy", "ui:.hidden"), std::string("hs_client_policy/ui/%2Ehidden.txt"));
		TEST_ASSERT_EQUALS(path_of("hs_client_policy", "ui:"), std::string("hs_client_policy/ui/%.txt"));
		// a dashed name keeps a '-' of its own parts apart
		TEST_ASSERT_EQUALS(path_of("base_data", "-1:3"), std::string("base_data/%2D1-3.txt"));
		TEST_ASSERT(round_trips);
		// the shard of an id that is not a number: refused
		TEST_ASSERT(!ExportPath(Table("items"), {"abc"}, path, error));

		const ExportTable*       t = nullptr;
		std::vector<std::string> parts;
		// not content: nothing to do with it
		TEST_ASSERT(ParseExportPath("CONTENT_VERSION", t, parts, error) == 0);
		TEST_ASSERT(ParseExportPath("README.md", t, parts, error) == 0);
		TEST_ASSERT(ParseExportPath(".git/HEAD", t, parts, error) == 0);
		TEST_ASSERT(ParseExportPath("items/.gitkeep", t, parts, error) == 0);
		// malformed inside a table folder
		TEST_ASSERT(ParseExportPath("items/0002/1001.txt", t, parts, error) == -1); // the wrong shard
		TEST_ASSERT(ParseExportPath("items/0001/1001.json", t, parts, error) == -1);
		TEST_ASSERT(ParseExportPath("items/1001.txt", t, parts, error) == -1);
		TEST_ASSERT(ParseExportPath("items/0001/01001.txt", t, parts, error) == -1);
		TEST_ASSERT(ParseExportPath("base_data/53.txt", t, parts, error) == -1);
		TEST_ASSERT(ParseExportPath("zone/2/3.txt", t, parts, error) == -1);
		TEST_ASSERT(ParseExportPath("hs_client_policy/ui/bad%zz.txt", t, parts, error) == -1);
	}

	void ImportTest()
	{
		using namespace hs::content;
		std::string error;

		// export: a file per key, CONTENT_VERSION; tables the database lacks are named, not exported
		MemTables source;
		Seed(source);
		source.missing = {"aa_ability", "aa_ranks", "aa_rank_effects", "aa_rank_prereqs"};
		TempDir   dir;
		ExportReport report;
		TEST_ASSERT(RunExport(source, dir.Dir(), report, error));
		TEST_ASSERT(report.version == 7 && report.set_id == 0xabcdef0123456789ull);
		TEST_ASSERT(report.Total().added == 8);
		TEST_ASSERT(report.missing.size() == 4);
		TEST_ASSERT(dir.Has("items/0001/1001.txt"));
		TEST_ASSERT(dir.Has("items/0020/20345.txt"));
		TEST_ASSERT(dir.Has("skill_caps/1-0.txt"));
		TEST_ASSERT(dir.Has("hs_client_policy/ui/odd%20name%2Fx.txt"));
		TEST_ASSERT_EQUALS(dir.Get("skill_caps/1-0.txt"), FormatExport(source.data["skill_caps"]["1:0"]));
		TEST_ASSERT(dir.Get("CONTENT_VERSION") == ContentVersionText(0xabcdef0123456789ull, 7, true));
		// written beside its place under a dot name, renamed over it: nothing left behind
		TEST_ASSERT(!dir.Has("items/0001/1001.txt.tmp") && !dir.Has("items/0001/.1001.txt.tmp"));

		// a second export of the same tables writes nothing; one after a key is gone removes its file
		TEST_ASSERT(RunExport(source, dir.Dir(), report, error));
		TEST_ASSERT(report.Total().Moved() == 0 && report.Total().same == 8);
		source.data["items"].erase("20345");
		TEST_ASSERT(RunExport(source, dir.Dir(), report, error));
		TEST_ASSERT(report.tables["items"].removed == 1 && !dir.Has("items/0020/20345.txt"));
		TEST_ASSERT(dir.Has("items/0001/1001.txt"));
		TEST_ASSERT(std::filesystem::is_directory(dir.path / "items")); // the table folder stays for git add
		source.data["items"]["20345"] = {Row({{"id", "20345"}, {"Name", "\\N"}, {"lore", ""}, {"charmfile", "x"}})};
		TEST_ASSERT(RunExport(source, dir.Dir(), report, error));

		// a temporary file a crash left (a dot name) is no content file: import and the next export pass it over
		dir.Put("items/0001/.1001.txt.tmp", "garbage");

		// a folder round trip into empty tables gives the same rows, in one transaction, with its audit row
		MemTables target;
		target.missing = source.missing;
		ImportReport imported;
		TEST_ASSERT(RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(target.data["items"] == source.data["items"]);
		TEST_ASSERT(target.data["spells_new"] == source.data["spells_new"]);
		TEST_ASSERT(target.data["skill_caps"] == source.data["skill_caps"]);
		TEST_ASSERT(target.data["zone"] == source.data["zone"]);
		TEST_ASSERT(target.data["hs_client_policy"] == source.data["hs_client_policy"]);
		TEST_ASSERT(target.data["db_str"] == source.data["db_str"]);
		TEST_ASSERT(imported.Total().added == 8 && imported.files == 8);
		TEST_ASSERT(target.commits == 1 && target.audits == 1 && target.audited.who == "tester" && !target.locked);
		TEST_ASSERT(ImportAuditAfter(target.audited).find("\"added\":8") != std::string::npos);
		TEST_ASSERT(ImportAuditMessage(target.audited).find("8 added") != std::string::npos);

		// the same folder again: every key unchanged (an apply then reports "unchanged")
		TEST_ASSERT(RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(imported.Total().Moved() == 0 && imported.Total().same == 8);

		// a zone row's unfed columns are not content: an edit of them alone changes nothing; a fed one does, and only
		// the fed columns are written (as a rollback writes a zone back)
		target.data["zone"]["2"][0][5].second = std::string("99");
		TEST_ASSERT(RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(imported.tables["zone"].same == 1);
		dir.Put("zone/2.txt", "id = 2\nzoneidnumber = 2\nshort_name = qeynos2\nlong_name = Qeynos North\nexpansion = 0\nsafe_x = 1.5\n");
		TEST_ASSERT(RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(imported.tables["zone"].changed == 1);
		TEST_ASSERT(*hs::content::FindHistoryValue(target.data["zone"]["2"][0], "long_name") == std::string("Qeynos North"));
		TEST_ASSERT(*hs::content::FindHistoryValue(target.data["zone"]["2"][0], "safe_x") == std::string("99"));

		// a key the folder lacks is removed; one it adds is inserted
		dir.Put("items/0005/5555.txt", "id = 5555\nName = New\n");
		std::filesystem::remove(dir.path / "spells/44/44994.txt");
		TEST_ASSERT(RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(imported.tables["items"].added == 1 && imported.tables["spells_new"].removed == 1);
		TEST_ASSERT(target.data["items"].count("5555") && !target.data["spells_new"].count("44994"));

		// every table's folder is there even when the table is empty (.gitkeep); a table whose folder the export does
		// not have at all (a database without that table) is left as it is
		TEST_ASSERT(dir.Has("hs_fellowship_kits/.gitkeep"));
		std::filesystem::rename(dir.path / "db_str", dir.path / ".db_str_aside");
		TEST_ASSERT(RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(target.data["db_str"].count("1:2") && imported.absent.size() == 1 && imported.absent[0] == "db_str");
		std::filesystem::rename(dir.path / ".db_str_aside", dir.path / "db_str");

		// a bad file changes nothing: every file is read before the transaction
		auto before = target.data;
		const int commits = target.commits;
		dir.Put("items/0001/1001.txt", "id = 1001\nName = Changed\n");
		dir.Put("items/0006/6666.txt", "id = 6666\nName = \\q\n"); // a bad escape
		TEST_ASSERT(!RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(error.find("6666.txt") != std::string::npos);
		TEST_ASSERT(target.data == before && target.commits == commits);
		std::filesystem::remove(dir.path / "items/0006/6666.txt");
		// a file whose key is not its path's
		dir.Put("items/0006/6666.txt", "id = 6667\nName = x\n");
		TEST_ASSERT(!RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(error.find("6667") != std::string::npos && target.data == before);
		std::filesystem::remove(dir.path / "items/0006/6666.txt");
		// a stray file in a table folder, a file of a table this database lacks
		dir.Put("items/notes.md", "hello");
		TEST_ASSERT(!RunImport(target, dir.Dir(), {}, "tester", imported, error) && target.data == before);
		std::filesystem::remove(dir.path / "items/notes.md");
		dir.Put("aa_ability/15.txt", "id = 15\n");
		TEST_ASSERT(!RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(error.find("aa_ability") != std::string::npos && target.data == before);
		std::filesystem::remove_all(dir.path / "aa_ability");
		// the audit row cannot be written: rolled back
		target.fail_audit = true;
		TEST_ASSERT(!RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(target.data == before && target.rollbacks > 0);
		target.fail_audit = false;
		// the publish lock is held (an apply, a publish): refused, nothing read into the tables
		target.held_elsewhere = true;
		TEST_ASSERT(!RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(error == kBeingPublished && target.data == before);
		target.held_elsewhere = false;
		TEST_ASSERT(RunImport(target, dir.Dir(), {}, "tester", imported, error));
		TEST_ASSERT(*hs::content::FindHistoryValue(target.data["items"]["1001"][0], "Name") == std::string("Changed"));
	}

	void ImportPathsTest()
	{
		using namespace hs::content;
		std::string error;
		MemTables   source;
		Seed(source);
		TempDir      dir;
		ExportReport report;
		TEST_ASSERT(RunExport(source, dir.Dir(), report, error));

		// the test world's change: item 1001 renamed, item 20345 deleted, spell 44994 renamed; live meanwhile has its
		// own edit of the skill cap and of item 1001's lore... only the named paths move
		MemTables live = source;
		live.data["skill_caps"]["1:0"][1][4].second = std::string("12");
		dir.Put("items/0001/1001.txt", FormatExport({Row({{"id", "1001"}, {"Name", "Cap of Tests"}, {"lore", "x"}, {"charmfile", std::nullopt}})}));
		std::filesystem::remove(dir.path / "items/0020/20345.txt");
		dir.Put("spells/44/44994.txt", "id = 44994\nname = Renamed\n");
		dir.Put("zone/2.txt", "broken");

		ImportReport imported;
		TEST_ASSERT(RunImport(live, dir.Dir(), {"items/0001/1001.txt", (dir.path / "items/0020/20345.txt").string()}, "tester", imported, error));
		TEST_ASSERT(imported.tables["items"].changed == 1 && imported.tables["items"].removed == 1);
		TEST_ASSERT(*FindHistoryValue(live.data["items"]["1001"][0], "Name") == std::string("Cap of Tests"));
		TEST_ASSERT(!live.data["items"].count("20345"));
		TEST_ASSERT(*FindHistoryValue(live.data["spells_new"]["44994"][0], "name") == std::string("Test Spell")); // not named
		TEST_ASSERT(live.data["skill_caps"]["1:0"][1][4].second == std::string("12"));                            // kept
		TEST_ASSERT(imported.keys.size() == 2);

		// a folder path: every key under it (the broken zone file is outside it)
		TEST_ASSERT(RunImport(live, dir.Dir(), {"spells"}, "tester", imported, error));
		TEST_ASSERT(*FindHistoryValue(live.data["spells_new"]["44994"][0], "name") == std::string("Renamed"));
		// the broken file in scope refuses
		TEST_ASSERT(!RunImport(live, dir.Dir(), {"zone/2.txt"}, "tester", imported, error));

		// paths outside the folder, or naming nothing a folder can hold
		ImportScope scope;
		TEST_ASSERT(!ImportScopeOf(dir.Dir(), {"../elsewhere"}, scope, error));
		TEST_ASSERT(!ImportScopeOf(dir.Dir(), {"/tmp/x.txt"}, scope, error));
		TEST_ASSERT(!ImportScopeOf(dir.Dir(), {"README.md"}, scope, error));
		TEST_ASSERT(!ImportScopeOf(dir.Dir(), {"items/0001/1001.json"}, scope, error));
		TEST_ASSERT(ImportScopeOf(dir.Dir(), {"items/0009/9999.txt"}, scope, error)); // gone: removes the key
		TEST_ASSERT(scope.Has("items/0009/9999.txt") && !scope.Has("items/0001/1001.txt"));
		TEST_ASSERT(scope.Touches("items") && !scope.Touches("spells"));
		TEST_ASSERT(ImportScopeOf(dir.Dir(), {"."}, scope, error) && scope.all);
	}

	void HistoryExportTest()
	{
		using namespace hs::content;
		std::string         error;
		TempDir             dir;
		MemHistory          history;
		HistoryExportResult result;
		const uint64        set = 0x1111222233334444ull;

		const auto entry = [](uint8 domain, const std::string& key, uint32 version, uint8 op, const RowVec& rows, bool multi) {
			HistoryEntry e;
			e.domain   = domain;
			e.key      = key;
			e.version  = version;
			e.op       = op;
			e.has_data = op == kHistoryUpsert || !rows.empty();
			e.data     = rows.empty() && op != kHistoryUpsert ? std::string() : HistoryJson(rows, multi);
			return e;
		};
		const RowVec item1     = {Row({{"id", "1001"}, {"Name", "Cloth Cap"}})};
		const RowVec item2     = {Row({{"id", "1002"}, {"Name", "Boots"}})};
		const RowVec policy_v1 = {Row({{"section", "qol"}, {"name", "a"}, {"value", "1"}}), Row({{"section", "qol"}, {"name", "b"}, {"value", "2"}})};
		// version 1: the baseline (every key), with quest data that is not exported here
		history.entries = {
			entry(kDomainItems, "1001", 1, kHistoryUpsert, item1, false),
			entry(kDomainItems, "1002", 1, kHistoryUpsert, item2, false),
			entry(kDomainPolicy, "1", 1, kHistoryUpsert, policy_v1, true),
			entry(kDomainQuests, "tillin", 1, kHistoryUpsert, {Row({{"x", "y"}})}, false),
		};
		history.notes = {{1, "boot", "", 2}};

		// no history yet: nothing done, said why
		history.floor = 0;
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set, 1, result, error));
		TEST_ASSERT(!result.done && !dir.Has("CONTENT_VERSION"));
		history.floor = 1;

		// a folder without CONTENT_VERSION gets every key
		dir.Put("items/0009/9999.txt", "id = 9999\n"); // a key history does not have: removed by the full export
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set, 1, result, error));
		TEST_ASSERT(result.done && result.full);
		TEST_ASSERT_EQUALS(dir.Get("items/0001/1001.txt"), FormatExport(item1));
		TEST_ASSERT(dir.Has("hs_client_policy/qol/a.txt") && dir.Has("hs_client_policy/qol/b.txt"));
		TEST_ASSERT(!dir.Has("items/0009/9999.txt"));
		TEST_ASSERT(!dir.Has("quest_data"));
		TEST_ASSERT(dir.Get("CONTENT_VERSION") == ContentVersionText(set, 1));

		// version 2: item 1001 renamed, item 1002 retired, a policy key removed (the table's rows as history holds them)
		const RowVec item1b    = {Row({{"id", "1001"}, {"Name", "Cap of \"Tests\""}})};
		const RowVec policy_v2 = {Row({{"section", "qol"}, {"name", "a"}, {"value", "3"}})};
		history.entries.push_back(entry(kDomainItems, "1001", 2, kHistoryUpsert, item1b, false));
		history.entries.push_back(entry(kDomainItems, "1002", 2, kHistoryDelete, {}, false));
		history.entries.push_back(entry(kDomainPolicyServer, "1", 2, kHistoryUpsert, policy_v2, true));
		history.notes.push_back({2, "Gm (Tester)", "rename the cap", 1});
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set, 2, result, error));
		TEST_ASSERT(result.done && !result.full && result.from_version == 1);
		TEST_ASSERT_EQUALS(dir.Get("items/0001/1001.txt"), FormatExport(item1b));
		TEST_ASSERT(!dir.Has("items/0001/1002.txt"));
		TEST_ASSERT(dir.Get("hs_client_policy/qol/a.txt").find("value = 3") != std::string::npos);
		TEST_ASSERT(!dir.Has("hs_client_policy/qol/b.txt"));
		TEST_ASSERT(result.counts.changed == 2 && result.counts.removed == 2);
		TEST_ASSERT_EQUALS(ExportCommitMessage(2, result.versions), std::string("content v2: rename the cap (Gm (Tester))\n"));

		// already there: nothing written, the version's note still (a commit that failed before is made now)
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set, 2, result, error));
		TEST_ASSERT(result.done && result.already && result.counts.Moved() == 0);
		TEST_ASSERT_EQUALS(ExportCommitMessage(2, result.versions), std::string("content v2: rename the cap (Gm (Tester))\n"));

		// content:export wrote the folder from the tables, an unapplied edit included, under version 2: the next
		// export from history rebuilds every key, so the edit that was never applied does not stay
		dir.Put("items/0001/1001.txt", "id = 1001\nName = never applied\n");
		dir.Put("CONTENT_VERSION", ContentVersionText(set, 2, true));
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set, 2, result, error));
		TEST_ASSERT(result.done && result.full && !result.already);
		TEST_ASSERT_EQUALS(dir.Get("items/0001/1001.txt"), FormatExport(item1b));
		TEST_ASSERT(dir.Get("CONTENT_VERSION") == ContentVersionText(set, 2));
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set, 2, result, error) && result.already);

		// two versions at once (an adopt of a publish after an apply): one commit naming both, newest first
		history.entries.push_back(entry(kDomainItems, "1003", 3, kHistoryUpsert, {Row({{"id", "1003"}})}, false));
		history.entries.push_back(entry(kDomainItems, "1003", 4, kHistoryUpsert, {Row({{"id", "1003"}, {"Name", "x"}})}, false));
		history.notes.push_back({3, "console", "", 1});
		history.notes.push_back({4, "hs-control:admin", "change set 9", 6});
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set, 4, result, error));
		TEST_ASSERT(!result.full && dir.Get("items/0001/1003.txt").find("Name = x") != std::string::npos);
		TEST_ASSERT_EQUALS(
			ExportCommitMessage(4, result.versions),
			std::string("content v4: change set 9 (hs-control:admin)\n\nv4: change set 9 (hs-control:admin)\nv3 (console)\n")
		);

		// another set (a new first apply): every key again
		TEST_ASSERT(ExportHistory(history, dir.Dir(), set + 1, 4, result, error));
		TEST_ASSERT(result.full);
		TEST_ASSERT(dir.Get("CONTENT_VERSION") == ContentVersionText(set + 1, 4));

		// the export folder must not be in the quests repository
		TempDir repo;
		std::filesystem::create_directories(repo.path / ".git");
		std::filesystem::create_directories(repo.path / "quests");
		TEST_ASSERT(InQuestsRepository((repo.path / "content").string(), (repo.path / "quests").string()));
		TEST_ASSERT(InQuestsRepository((repo.path / "quests" / "content").string(), (repo.path / "quests").string()));
		std::filesystem::create_directories(repo.path / "content" / ".git");
		TEST_ASSERT(!InQuestsRepository((repo.path / "content").string(), (repo.path / "quests").string()));
		TEST_ASSERT_EQUALS(std::filesystem::path(ExportDirOf("", "/srv/server/quests")).generic_string(), std::string("/srv/server/content"));
		TEST_ASSERT_EQUALS(std::filesystem::path(ExportDirOf("", "/srv/server/quests/")).generic_string(), std::string("/srv/server/content"));
		TEST_ASSERT_EQUALS(ExportDirOf("/data/content", "/srv/server/quests"), std::string("/data/content"));
	}

	void GitArgvTest()
	{
		using namespace hs::content;
		const std::string note    = "it's \"quoted\"; rm -rf / ; $(touch PWNED) `touch PWNED2` \\ $HOME";
		const std::string message = ExportCommitMessage(5, {{5, "Gm (O'Brien)", note, 1}});

		// the message is never an argument: it goes to git's standard input. The whole folder is staged, the
		// writer's temporary files left out
		const auto argv = CommitArgv("/srv/content", false);
		const std::vector<std::string> add = {"git", "-C", "/srv/content", "add", "-A", "--", ".", ":(exclude,glob)**/.*.tmp"};
		TEST_ASSERT(argv.add == add);
		TEST_ASSERT(argv.commit.size() >= 4);
		TEST_ASSERT(argv.commit[argv.commit.size() - 2] == "-F" && argv.commit.back() == "-");
		for (const auto& a : argv.commit) {
			TEST_ASSERT(a.find("PWNED") == std::string::npos);
		}
		TEST_ASSERT(CommitArgv("/srv/content", true).commit.size() == 7);

#ifndef _WIN32
		TempDir     dir;
		std::string out;
		std::string error;
		// standard input reaches the child byte for byte, through no shell
		TEST_ASSERT(RunArgv({"cat"}, message, out, error) == 0);
		TEST_ASSERT(out == message);
		TEST_ASSERT(RunArgv({"hs-no-such-program-here"}, "", out, error) == 127);
		{
			// a world started with stdin, stdout and stderr closed: the descriptors made for the child may be 0, 1
			// or 2, and the child must still get its input and give its output
			std::fflush(stdout);
			std::fflush(stderr);
			const int saved[3] = {dup(0), dup(1), dup(2)};
			close(0);
			close(1);
			close(2);
			const int rc = RunArgv({"cat"}, message, out, error);
			for (int fd = 0; fd < 3; ++fd) {
				dup2(saved[fd], fd);
				close(saved[fd]);
			}
			TEST_ASSERT(rc == 0);
			TEST_ASSERT(out == message);
		}

		if (RunArgv({"git", "--version"}, "", out, error) != 0) {
			return; // no git on this machine: the argv checks above stand
		}
		TEST_ASSERT(RunArgv({"git", "-C", dir.Dir(), "init", "-q"}, "", out, error) == 0);
		dir.Put("items/0001/1001.txt", "id = 1001\n");
		dir.Put("CONTENT_VERSION", ContentVersionText(1, 5));
		GitCommitResult git;
		TEST_ASSERT(GitCommit(dir.Dir(), message, git, error));
		TEST_ASSERT(git.committed);
		TEST_ASSERT(RunArgv({"git", "-C", dir.Dir(), "log", "-1", "--format=%B"}, "", out, error) == 0);
		TEST_ASSERT(out.find(message.substr(0, message.size() - 1)) == 0);
		TEST_ASSERT(out.find("$(touch PWNED)") != std::string::npos);
		TEST_ASSERT(!std::filesystem::exists(dir.path / "PWNED") && !std::filesystem::exists("PWNED"));
		TEST_ASSERT(!std::filesystem::exists(dir.path / "PWNED2") && !std::filesystem::exists("PWNED2"));
		// nothing changed since: no commit
		TEST_ASSERT(GitCommit(dir.Dir(), message, git, error));
		TEST_ASSERT(git.nothing && !git.committed);
		// a removal is committed too
		std::filesystem::remove(dir.path / "items/0001/1001.txt");
		TEST_ASSERT(GitCommit(dir.Dir(), "content v6\n", git, error));
		TEST_ASSERT(git.committed);
		TEST_ASSERT(RunArgv({"git", "-C", dir.Dir(), "ls-files"}, "", out, error) == 0);
		TEST_ASSERT(out == "CONTENT_VERSION\n");

		// export, git init, export --commit: the second export writes nothing (every file the same), and the
		// commit still holds every table's files; the tree is clean after it
		{
			TempDir   repo;
			MemTables tables;
			Seed(tables);
			ExportReport report;
			TEST_ASSERT(RunExport(tables, repo.Dir(), report, error));
			TEST_ASSERT(RunArgv({"git", "-C", repo.Dir(), "init", "-q"}, "", out, error) == 0);
			TEST_ASSERT(RunExport(tables, repo.Dir(), report, error) && report.Total().Moved() == 0);
			repo.Put("items/0001/.1001.txt.tmp", "left by a crash"); // never committed
			TEST_ASSERT(GitCommit(repo.Dir(), "content v7: content:export\n", git, error) && git.committed);
			TEST_ASSERT(RunArgv({"git", "-C", repo.Dir(), "ls-files"}, "", out, error) == 0);
			TEST_ASSERT(out.find("items/0001/1001.txt\n") != std::string::npos);
			TEST_ASSERT(out.find("skill_caps/1-0.txt\n") != std::string::npos);
			TEST_ASSERT(out.find("hs_client_policy/") != std::string::npos);
			TEST_ASSERT(out.find("CONTENT_VERSION\n") != std::string::npos);
			TEST_ASSERT(out.find(".tmp") == std::string::npos);
			std::filesystem::remove(repo.path / "items/0001/.1001.txt.tmp");
			TEST_ASSERT(RunArgv({"git", "-C", repo.Dir(), "status", "--porcelain"}, "", out, error) == 0);
			TEST_ASSERT(out.empty());

			// a commit that fails (a stale index lock) is made by the next one, whatever that one wrote
			tables.data["items"]["1001"] = {Row({{"id", "1001"}, {"Name", "Changed"}})};
			TEST_ASSERT(RunExport(tables, repo.Dir(), report, error));
			repo.Put(".git/index.lock", "");
			TEST_ASSERT(!GitCommit(repo.Dir(), "content v8\n", git, error));
			std::filesystem::remove(repo.path / ".git/index.lock");
			error.clear();
			TEST_ASSERT(GitCommit(repo.Dir(), "content v9\n", git, error) && git.committed);
			TEST_ASSERT(RunArgv({"git", "-C", repo.Dir(), "status", "--porcelain"}, "", out, error) == 0);
			TEST_ASSERT(out.empty());
		}
#endif
	}
};
