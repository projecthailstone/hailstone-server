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

// The quests git export and history (hs-control/quests/git, docs/server/management.md "Git export and history",
// slice M4c): the commit message and author, the history parser on recorded `git log` output, the layout rule
// against the content export (R8), the export's SQL and row keys, and in a temporary repository: commits by the
// server with the creator as author, history and one version with its diff, and the export itself (ExportWith with a
// recorded snapshot in place of the database): git_commit recorded, an export failure retried at the next publish,
// changes made outside publishes committed apart as "import", and a repository hs-control did not make left alone
// until it is adopted.

#include "cppunit/cpptest.h"
#include "hs-control/quests/git.h"

#include "fmt/format.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

class QuestGitTest : public Test::Suite {
public:
	QuestGitTest()
	{
		TEST_ADD(QuestGitTest::AuthorTest);
		TEST_ADD(QuestGitTest::CommitMessageTest);
		TEST_ADD(QuestGitTest::RetryMessageTest);
		TEST_ADD(QuestGitTest::ImportMessageTest);
		TEST_ADD(QuestGitTest::ParseLogTest);
		TEST_ADD(QuestGitTest::ArgumentsTest);
		TEST_ADD(QuestGitTest::LayoutTest);
		TEST_ADD(QuestGitTest::NotARepositoryTest);
		TEST_ADD(QuestGitTest::CommitAndHistoryTest);
		TEST_ADD(QuestGitTest::FailureRetriedTest);
		TEST_ADD(QuestGitTest::EnclosingRepositoryTest);
		TEST_ADD(QuestGitTest::QueriesTest);
		TEST_ADD(QuestGitTest::ExportInitialTest);
		TEST_ADD(QuestGitTest::ExportImportApartTest);
		TEST_ADD(QuestGitTest::ExportRetriedTest);
		TEST_ADD(QuestGitTest::ExportAdoptTest);
	}

	~QuestGitTest() override
	{
		for (const auto& d : m_dirs) {
			std::error_code ec;
			std::filesystem::remove_all(d, ec);
		}
	}

private:
	using SetRef = hs::control::quests::git::SetRef;

	std::vector<std::string> m_dirs;

	std::string TempDir()
	{
		static std::mt19937_64 rng{std::random_device{}()};
		auto dir = std::filesystem::temp_directory_path() / fmt::format("hs_quest_git_test_{:x}", rng());
		std::filesystem::create_directories(dir);
		m_dirs.push_back(dir.string());
		return dir.string();
	}

	static bool HaveGit()
	{
		static const bool have = hs::control::quests::git::Run("/", {"--version"}, 10000, 4096).ok();
		return have;
	}

	static SetRef Set(uint64_t id, const std::string& title, uint32_t version, const std::string& by = "alice",
		uint32_t by_id = 7)
	{
		SetRef s;
		s.id            = id;
		s.title         = title;
		s.version       = version;
		s.created_by    = by;
		s.created_by_id = by_id;
		s.published_by  = by;
		return s;
	}

	static std::string Git(const std::string& dir, const std::vector<std::string>& args)
	{
		return hs::control::quests::git::Run(dir, args).out;
	}

	void AuthorTest()
	{
		namespace g = hs::control::quests::git;
		TEST_ASSERT_EQUALS(g::Author("alice", 7), std::string("alice <admin-7@hs-control>"));
		// git refuses < > and newlines in an ident
		TEST_ASSERT_EQUALS(g::Author("ev<il>\nname", 3), std::string("evilname <admin-3@hs-control>"));
		TEST_ASSERT_EQUALS(g::Author("", 12), std::string("admin-12 <admin-12@hs-control>"));
		TEST_ASSERT_EQUALS(g::Author(" <> ", 5), std::string("admin-5 <admin-5@hs-control>"));
	}

	void CommitMessageTest()
	{
		namespace g = hs::control::quests::git;
		auto s       = Set(42, "Guard fixes", 118, "bob", 9);
		s.published_by = "carol";
		s.reviewed_by  = "carol";
		const auto c = g::CommitFor({s});
		TEST_ASSERT_EQUALS(c.author, std::string("bob <admin-9@hs-control>"));
		TEST_ASSERT_EQUALS(
			c.message, std::string("change set #42: Guard fixes\n\nContent version 118\nPublished by carol, approved by carol")
		);
		// a title cannot break the subject line
		const auto t = g::CommitFor({Set(1, "two\nlines\there", 2)});
		TEST_ASSERT(t.message.rfind("change set #1: two lines here\n\n", 0) == 0);
	}

	void RetryMessageTest()
	{
		namespace g = hs::control::quests::git;
		const auto c = g::CommitFor({Set(40, "first", 116, "dan", 2), Set(41, "second", 117), Set(43, "third", 119, "erin", 4)});
		// the newest names the commit and its author; the earlier ones are listed
		TEST_ASSERT(c.message.rfind("change set #43: third\n\nContent version 119", 0) == 0);
		TEST_ASSERT_EQUALS(c.author, std::string("erin <admin-4@hs-control>"));
		TEST_ASSERT(c.message.find("published earlier, not committed until now") != std::string::npos);
		TEST_ASSERT(c.message.find("\nchange set #40: first (content version 116)") != std::string::npos);
		TEST_ASSERT(c.message.find("\nchange set #41: second (content version 117)") != std::string::npos);
		TEST_ASSERT(c.message.find("#43: third (content") == std::string::npos);
	}

	void ImportMessageTest()
	{
		namespace g = hs::control::quests::git;
		const auto c = g::CommitFor({});
		TEST_ASSERT(c.message.rfind("import: ", 0) == 0);
		TEST_ASSERT_EQUALS(c.author, std::string("Hailstone Server <hailstone-server@localhost>"));
	}

	void ParseLogTest()
	{
		namespace g = hs::control::quests::git;
		// recorded from `git log --format=%H%x00%an%x00%aI%x00%s`
		std::string out;
		out += std::string("0123456789abcdef0123456789abcdef01234567") + '\0' + "bob" + '\0' + "2026-12-12T10:00:00+00:00" + '\0' +
		       "change set #42: Guard fixes\n";
		out += std::string("89abcdef0123456789abcdef0123456789abcdef") + '\0' + "Hailstone Server" + '\0' +
		       "2026-12-11T09:00:00+00:00" + '\0' + "import: quest_scripts changed outside hs-control publishes\n";
		out += "garbage line\n";
		out += std::string("short") + '\0' + "x" + '\0' + "y" + '\0' + "z\n";
		out += std::string("fedcba9876543210fedcba9876543210fedcba98") + '\0' + "al" + '\0' + "2026-12-10T08:00:00+00:00" + '\0' +
		       "change set #12x: not a number\n";
		const auto e = g::ParseLog(out);
		TEST_ASSERT_EQUALS(e.size(), size_t(3));
		TEST_ASSERT_EQUALS(e[0].sha, std::string("0123456789abcdef0123456789abcdef01234567"));
		TEST_ASSERT_EQUALS(e[0].author, std::string("bob"));
		TEST_ASSERT_EQUALS(e[0].date, std::string("2026-12-12T10:00:00+00:00"));
		TEST_ASSERT_EQUALS(e[0].subject, std::string("change set #42: Guard fixes"));
		TEST_ASSERT_EQUALS(e[0].changeset, uint64_t(42));
		TEST_ASSERT_EQUALS(e[1].changeset, uint64_t(0));
		TEST_ASSERT_EQUALS(e[1].author, std::string("Hailstone Server"));
		TEST_ASSERT_EQUALS(e[2].changeset, uint64_t(0));
		TEST_ASSERT(g::ParseLog("").empty());
	}

	void ArgumentsTest()
	{
		namespace g = hs::control::quests::git;
		TEST_ASSERT(g::ValidSha("abcd"));
		TEST_ASSERT(g::ValidSha("0123456789abcdef0123456789abcdef01234567"));
		TEST_ASSERT(!g::ValidSha("abc"));
		TEST_ASSERT(!g::ValidSha("HEAD"));
		TEST_ASSERT(!g::ValidSha("--output=x"));
		TEST_ASSERT(!g::ValidSha("0123456789abcdef0123456789abcdef012345678"));
		TEST_ASSERT(g::ValidPath("qeynos2/Guard_Bob.lua"));
		TEST_ASSERT(!g::ValidPath("-rf"));
		TEST_ASSERT(!g::ValidPath("../etc/passwd"));
		TEST_ASSERT(!g::ValidPath(".git/config"));
		TEST_ASSERT(!g::ValidPath("/abs.lua"));
		TEST_ASSERT(!g::ValidPath(""));
	}

	void LayoutTest()
	{
		namespace g = hs::control::quests::git;
		TEST_ASSERT_EQUALS(g::LayoutProblem("/srv/server/quests", "/srv/server/content"), std::string());
		TEST_ASSERT_EQUALS(g::LayoutProblem("/srv/server/quests", "/srv/server/quests2"), std::string());
		TEST_ASSERT_EQUALS(g::LayoutProblem("/srv/server/quests", ""), std::string());
		TEST_ASSERT(!g::LayoutProblem("/srv/server/quests", "/srv/server/quests").empty());
		TEST_ASSERT(!g::LayoutProblem("/srv/server/quests/", "/srv/server/quests").empty());
		TEST_ASSERT(!g::LayoutProblem("/srv/server/quests", "/srv/server/quests/content").empty());
		TEST_ASSERT(!g::LayoutProblem("/srv/server/quests", "/srv/server/quests/./a/../content").empty());
		TEST_ASSERT(!g::LayoutProblem("/srv/server/content/quests", "/srv/server/content").empty());
		TEST_ASSERT_EQUALS(std::filesystem::path(g::DefaultContentDir("/srv/server/quests")).generic_string(), std::string("/srv/server/content"));
		TEST_ASSERT_EQUALS(std::filesystem::path(g::DefaultContentDir("/srv/server/quests/")).generic_string(), std::string("/srv/server/content"));
		TEST_ASSERT_EQUALS(g::LayoutProblem("/srv/server/quests", g::DefaultContentDir("/srv/server/quests")), std::string());
	}

	void NotARepositoryTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		const auto dir = TempDir();
		g::Repo    repo(dir);
		TEST_ASSERT(!repo.IsRepository());
		const auto h = repo.HistoryOf("a/b.lua", 10);
		TEST_ASSERT(!h.repository);
		TEST_ASSERT(h.reason.find("not a git repository") != std::string::npos);
		hs::quests::ScriptStore::Folder f;
		f.scripts["a/b.lua"] = "x";
		const auto c         = repo.CommitFolder(f, g::CommitFor({Set(1, "t", 1)}));
		TEST_ASSERT(!c.ok);
		// nothing written into a folder that is not a repository
		TEST_ASSERT(!std::filesystem::exists(std::filesystem::path(dir) / "a" / "b.lua"));
		// a layout refusal: exports refused, the folder untouched
		g::Repo    off(dir, "the content export folder is inside the quests folder");
		std::string error;
		TEST_ASSERT(!off.Init(error));
		TEST_ASSERT(!std::filesystem::exists(std::filesystem::path(dir) / ".git"));
	}

	void CommitAndHistoryTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		const auto  dir = TempDir();
		g::Repo     repo(dir);
		std::string error;
		TEST_ASSERT(repo.Init(error));
		TEST_ASSERT(repo.IsRepository());
		TEST_ASSERT(repo.Head().empty());
		TEST_ASSERT(repo.HistoryOf("qeynos2/Guard_Bob.lua", 10).entries.empty());

		hs::quests::ScriptStore::Folder f;
		f.scripts["qeynos2/Guard_Bob.lua"] = "-- v1\n";
		f.scripts["global/global_player.lua"] = "-- player\n";
		const auto a = repo.CommitFolder(f, g::CommitFor({Set(42, "probe v1", 118, "bob", 9)}));
		TEST_ASSERT(a.ok);
		TEST_ASSERT(!a.nothing);
		TEST_ASSERT_EQUALS(a.sha.size(), size_t(40));

		// author: the change set's creator; committer: the server
		TEST_ASSERT_EQUALS(
			Git(dir, {"log", "-1", "--format=%an <%ae>|%cn <%ce>|%s"}),
			std::string("bob <admin-9@hs-control>|Hailstone Server <hailstone-server@localhost>|change set #42: probe v1\n")
		);
		TEST_ASSERT_EQUALS(Git(dir, {"log", "-1", "--format=%b"}), std::string("Content version 118\nPublished by bob\n\n"));

		f.scripts["qeynos2/Guard_Bob.lua"] = "-- v2\n";
		f.scripts.erase("global/global_player.lua");
		const auto b = repo.CommitFolder(f, g::CommitFor({Set(43, "probe v2", 119)}));
		TEST_ASSERT(b.ok);
		TEST_ASSERT(!std::filesystem::exists(std::filesystem::path(dir) / "global" / "global_player.lua"));

		// the same folder again: nothing to commit, HEAD
		const auto same = repo.CommitFolder(f, g::CommitFor({Set(44, "no change", 120)}));
		TEST_ASSERT(same.ok);
		TEST_ASSERT(same.nothing);
		TEST_ASSERT_EQUALS(same.sha, b.sha);

		const auto h = repo.HistoryOf("qeynos2/Guard_Bob.lua", 10);
		TEST_ASSERT(h.repository);
		TEST_ASSERT_EQUALS(h.entries.size(), size_t(2));
		TEST_ASSERT_EQUALS(h.entries[0].sha, b.sha);
		TEST_ASSERT_EQUALS(h.entries[0].changeset, uint64_t(43));
		TEST_ASSERT_EQUALS(h.entries[1].changeset, uint64_t(42));
		TEST_ASSERT_EQUALS(h.entries[1].author, std::string("bob"));
		TEST_ASSERT_EQUALS(repo.HistoryOf("global/global_player.lua", 10).entries.size(), size_t(2));
		TEST_ASSERT_EQUALS(repo.HistoryOf("qeynos2/Guard_Bob.lua", 1).entries.size(), size_t(1));

		// one version: the file as it was, and what the commit changed
		const auto v1 = repo.At(a.sha.substr(0, 10), "qeynos2/Guard_Bob.lua");
		TEST_ASSERT(v1.found);
		TEST_ASSERT_EQUALS(v1.entry.sha, a.sha);
		TEST_ASSERT(v1.body.has_value());
		TEST_ASSERT_EQUALS(*v1.body, std::string("-- v1\n"));
		TEST_ASSERT(v1.diff.find("+-- v1") != std::string::npos);
		const auto v2 = repo.At(b.sha, "qeynos2/Guard_Bob.lua");
		TEST_ASSERT(v2.diff.find("--- a/qeynos2/Guard_Bob.lua") != std::string::npos);
		TEST_ASSERT(v2.diff.find("+-- v2") != std::string::npos);
		// removed in b: no body
		const auto gone = repo.At(b.sha, "global/global_player.lua");
		TEST_ASSERT(gone.found);
		TEST_ASSERT(!gone.body.has_value());
		TEST_ASSERT(gone.diff.find("deleted file") != std::string::npos);
		// an unknown commit
		TEST_ASSERT(!repo.At("deadbeef", "qeynos2/Guard_Bob.lua").found);
	}

	void FailureRetriedTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		const auto  dir = TempDir();
		g::Repo     repo(dir);
		std::string error;
		TEST_ASSERT(repo.Init(error));
		hs::quests::ScriptStore::Folder f;
		f.scripts["qeynos2/a.lua"] = "-- a1\n";
		TEST_ASSERT(repo.CommitFolder(f, g::CommitFor({Set(1, "one", 10)})).ok);

		// set 2's export fails (git's index is locked by someone else): no commit, the caller keeps it waiting
		const auto lock = std::filesystem::path(dir) / ".git" / "index.lock";
		std::ofstream(lock.string()) << "";
		f.scripts["qeynos2/a.lua"] = "-- a2\n";
		const auto failed = repo.CommitFolder(f, g::CommitFor({Set(2, "two", 11)}));
		TEST_ASSERT(!failed.ok);
		TEST_ASSERT(failed.error.find("git add") != std::string::npos);
		TEST_ASSERT_EQUALS(repo.HistoryOf("qeynos2/a.lua", 10).entries.size(), size_t(1));
		std::filesystem::remove(lock);

		// the next publish (set 3) exports everything again and commits both waiting sets in one commit
		f.scripts["qeynos2/a.lua"] = "-- a3\n";
		f.scripts["qeynos2/b.lua"] = "-- b3\n";
		const auto retried = repo.CommitFolder(f, g::CommitFor({Set(2, "two", 11), Set(3, "three", 12)}));
		TEST_ASSERT(retried.ok);
		const auto h = repo.HistoryOf("qeynos2/a.lua", 10);
		TEST_ASSERT_EQUALS(h.entries.size(), size_t(2));
		TEST_ASSERT_EQUALS(h.entries[0].changeset, uint64_t(3));
		const auto msg = Git(dir, {"log", "-1", "--format=%B"});
		TEST_ASSERT(msg.find("change set #2: two (content version 11)") != std::string::npos);
		const auto v = repo.At(retried.sha, "qeynos2/a.lua");
		TEST_ASSERT(v.body && *v.body == "-- a3\n");
		// the working tree is clean: everything is in the commit
		TEST_ASSERT_EQUALS(Git(dir, {"status", "--porcelain"}), std::string());
	}

	void EnclosingRepositoryTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		// a quests folder inside another repository is not a repository of its own: nothing is committed there
		const auto  outer = TempDir();
		std::string error;
		g::Repo     outer_repo(outer);
		TEST_ASSERT(outer_repo.Init(error));
		const auto inner = (std::filesystem::path(outer) / "quests").string();
		std::filesystem::create_directories(inner);
		g::Repo repo(inner);
		TEST_ASSERT(!repo.IsRepository());
		hs::quests::ScriptStore::Folder f;
		f.scripts["a.lua"] = "x";
		TEST_ASSERT(!repo.CommitFolder(f, g::CommitFor({})).ok);
		TEST_ASSERT(outer_repo.Head().empty());
		// quests:git-init makes it one of its own
		TEST_ASSERT(repo.Init(error));
		TEST_ASSERT(repo.IsRepository());
		TEST_ASSERT(repo.CommitFolder(f, g::CommitFor({})).ok);
		TEST_ASSERT(outer_repo.Head().empty());
	}
	// ---- The export (ExportWith), with a recorded snapshot for the database ----

	struct Fake {
		hs::control::quests::git::Snapshot             snap;
		bool                                           fail_read = false;
		std::vector<std::pair<std::vector<uint64_t>, std::string>> recorded;
		int                                            reads = 0;

		hs::control::quests::git::ExportSource Source()
		{
			hs::control::quests::git::ExportSource src;
			src.read = [this](hs::control::quests::git::Snapshot& out, std::string& error) {
				++reads;
				if (fail_read) {
					error = "the snapshot failed";
					return false;
				}
				out = snap;
				return true;
			};
			src.record = [this](const std::vector<uint64_t>& ids, const std::string& sha, std::string&) {
				recorded.emplace_back(ids, sha);
				return true;
			};
			return src;
		}
	};

	void QueriesTest()
	{
		namespace g = hs::control::quests::git;
		const auto w = g::WaitingSetsQuery();
		TEST_ASSERT(w.find("FROM hs_change_sets s WHERE s.state = 'published' AND s.git_commit IS NULL") != std::string::npos);
		TEST_ASSERT(w.find("r.changeset_id = s.id AND r.table_name = 'quest_scripts'") != std::string::npos);
		TEST_ASSERT(w.find("ORDER BY s.id") != std::string::npos);
		TEST_ASSERT_EQUALS(
			g::SetPathsQuery({4, 9}),
			std::string("SELECT DISTINCT row_key FROM hs_change_set_rows WHERE table_name = 'quest_scripts' AND changeset_id IN (4,9)")
		);
		const std::string sha = "0123456789abcdef0123456789abcdef01234567";
		TEST_ASSERT_EQUALS(
			g::RecordQuery({4, 9}, sha),
			"UPDATE hs_change_sets SET git_commit = '" + sha + "' WHERE git_commit IS NULL AND id IN (4,9)"
		);
		TEST_ASSERT(g::PathOfRowKey(R"({"path":"qeynos2/Guard_Bob.lua"})") == std::optional<std::string>("qeynos2/Guard_Bob.lua"));
		TEST_ASSERT(!g::PathOfRowKey(R"({"path":"../x.lua"})"));
		TEST_ASSERT(!g::PathOfRowKey(R"({"path":7})"));
		TEST_ASSERT(!g::PathOfRowKey(R"({"id":7})"));
		TEST_ASSERT(!g::PathOfRowKey("not json"));
	}

	void ExportInitialTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		const auto dir = TempDir();
		g::Repo    repo(dir);
		Fake       db;
		db.snap.sets                            = {Set(5, "before the repository", 30)};
		db.snap.set_paths                       = {"qeynos2/a.lua"};
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a\n";

		// not a repository: a publish's export reads and writes nothing
		auto o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(!o.ok);
		TEST_ASSERT(o.skipped);
		TEST_ASSERT_EQUALS(db.reads, 0);
		TEST_ASSERT(!std::filesystem::exists(std::filesystem::path(dir) / "qeynos2"));

		// quests:git-init: one commit by the server, the waiting set recorded on it, the repository adopted
		o = g::ExportWith(repo, db.Source(), g::ExportMode::Initial);
		TEST_ASSERT(o.ok);
		TEST_ASSERT(repo.Adopted());
		TEST_ASSERT_EQUALS(o.sha.size(), size_t(40));
		TEST_ASSERT_EQUALS(db.recorded.size(), size_t(1));
		TEST_ASSERT(db.recorded[0].first == std::vector<uint64_t>{5});
		TEST_ASSERT_EQUALS(db.recorded[0].second, o.sha);
		TEST_ASSERT_EQUALS(
			Git(dir, {"log", "-1", "--format=%an|%s"}), std::string("Hailstone Server|Initial export of quest_scripts\n")
		);
		TEST_ASSERT(Git(dir, {"log", "-1", "--format=%b"}).find("1 change set published before") != std::string::npos);

		// an empty table still gets its initial commit
		const auto empty = TempDir();
		g::Repo    e(empty);
		Fake       none;
		o = g::ExportWith(e, none.Source(), g::ExportMode::Initial);
		TEST_ASSERT(o.ok);
		TEST_ASSERT_EQUALS(o.sha.size(), size_t(40));
		TEST_ASSERT(none.recorded.empty());
	}

	void ExportImportApartTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		const auto dir = TempDir();
		g::Repo    repo(dir);
		Fake       db;
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a1\n";
		db.snap.folder.scripts["qeynos2/x.lua"] = "-- x1\n";
		TEST_ASSERT(g::ExportWith(repo, db.Source(), g::ExportMode::Initial).ok);

		// a quests:import changed x and added y; then change set #12 changed a and published
		db.snap.folder.scripts["qeynos2/x.lua"] = "-- x2 (imported)\n";
		db.snap.folder.scripts["qeynos2/y.lua"] = "-- y (imported)\n";
		db.snap.folder.data["somequest"]        = "{}";
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a2\n";
		db.snap.sets                            = {Set(12, "fix a", 40, "bob", 9)};
		db.snap.set_paths                       = {"qeynos2/a.lua"};
		const auto o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(o.ok);
		TEST_ASSERT_EQUALS(o.import_sha.size(), size_t(40));
		TEST_ASSERT(o.import_sha != o.sha);
		// the import commit: by the server, without the change set's path
		TEST_ASSERT_EQUALS(Git(dir, {"log", "-1", "--format=%an|%s", o.import_sha}).substr(0, 25), std::string("Hailstone Server|import: "));
		TEST_ASSERT_EQUALS(
			Git(dir, {"show", "--format=", "--name-only", o.import_sha}),
			std::string("qeynos2/x.lua\nqeynos2/y.lua\nquest_data/somequest.json\n")
		);
		// the change set's commit: by its creator, only its path, and the one recorded
		TEST_ASSERT_EQUALS(Git(dir, {"log", "-1", "--format=%an|%s", o.sha}), std::string("bob|change set #12: fix a\n"));
		TEST_ASSERT_EQUALS(Git(dir, {"show", "--format=", "--name-only", o.sha}), std::string("qeynos2/a.lua\n"));
		TEST_ASSERT_EQUALS(db.recorded.size(), size_t(1));
		TEST_ASSERT_EQUALS(db.recorded[0].second, o.sha);
		TEST_ASSERT_EQUALS(repo.HistoryOf("qeynos2/x.lua", 10).entries[0].changeset, uint64_t(0));
		TEST_ASSERT_EQUALS(repo.HistoryOf("qeynos2/a.lua", 10).entries[0].changeset, uint64_t(12));
		TEST_ASSERT_EQUALS(Git(dir, {"status", "--porcelain"}), std::string());

		// a set deleting a script while the import added another: the deletion is the set's
		db.snap.folder.scripts.erase("qeynos2/a.lua");
		db.snap.folder.scripts["qeynos2/z.lua"] = "-- z\n";
		db.snap.sets                            = {Set(13, "drop a", 41)};
		db.snap.set_paths                       = {"qeynos2/a.lua"};
		const auto d = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(d.ok);
		TEST_ASSERT_EQUALS(Git(dir, {"show", "--format=", "--name-only", d.import_sha}), std::string("qeynos2/z.lua\n"));
		TEST_ASSERT_EQUALS(Git(dir, {"show", "--format=", "--name-only", d.sha}), std::string("qeynos2/a.lua\n"));

		// only outside changes, no set waiting: one import commit, nothing recorded
		db.recorded.clear();
		db.snap.sets.clear();
		db.snap.set_paths.clear();
		db.snap.folder.scripts["qeynos2/z.lua"] = "-- z2\n";
		const auto i = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(i.ok);
		TEST_ASSERT(i.committed);
		TEST_ASSERT_EQUALS(i.import_sha.size(), size_t(40)); // the one commit, HEAD
		TEST_ASSERT_EQUALS(i.sha, i.import_sha);
		TEST_ASSERT(Git(dir, {"log", "-1", "--format=%s"}).rfind("import: ", 0) == 0);
		TEST_ASSERT(db.recorded.empty());

		// nothing changed at all: no commit
		const auto head = repo.Head();
		const auto n    = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(n.ok);
		TEST_ASSERT(!n.committed);
		TEST_ASSERT_EQUALS(repo.Head(), head);
	}

	void ExportRetriedTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		const auto dir = TempDir();
		g::Repo    repo(dir);
		Fake       db;
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a1\n";
		TEST_ASSERT(g::ExportWith(repo, db.Source(), g::ExportMode::Initial).ok);
		db.recorded.clear();

		// a database read that fails: nothing written, nothing recorded
		db.fail_read = true;
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a2\n";
		auto o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(!o.ok);
		TEST_ASSERT(!o.skipped);
		TEST_ASSERT_EQUALS(Git(dir, {"status", "--porcelain"}), std::string());
		db.fail_read = false;

		// set 2's export fails (git's index is locked): nothing recorded, it stays waiting
		const auto lock = std::filesystem::path(dir) / ".git" / "index.lock";
		std::ofstream(lock.string()) << "";
		db.snap.sets      = {Set(2, "two", 11)};
		db.snap.set_paths = {"qeynos2/a.lua"};
		o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(!o.ok);
		TEST_ASSERT(db.recorded.empty());
		std::filesystem::remove(lock);

		// set 3's publish: both waiting sets in one commit, both recorded on it, the message naming set 2
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a3\n";
		db.snap.folder.scripts["qeynos2/b.lua"] = "-- b3\n";
		db.snap.sets                            = {Set(2, "two", 11), Set(3, "three", 12)};
		db.snap.set_paths                       = {"qeynos2/a.lua", "qeynos2/b.lua"};
		o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(o.ok);
		TEST_ASSERT(o.import_sha.empty());
		TEST_ASSERT_EQUALS(db.recorded.size(), size_t(1));
		TEST_ASSERT((db.recorded[0].first == std::vector<uint64_t>{2, 3}));
		TEST_ASSERT_EQUALS(db.recorded[0].second, o.sha);
		TEST_ASSERT_EQUALS(repo.Head(), o.sha);
		const auto msg = Git(dir, {"log", "-1", "--format=%B"});
		TEST_ASSERT(msg.rfind("change set #3: three", 0) == 0);
		TEST_ASSERT(msg.find("change set #2: two (content version 11)") != std::string::npos);

		// a set whose change is already committed (world's quests:export --commit got there first): HEAD recorded
		db.recorded.clear();
		db.snap.sets = {Set(4, "already there", 13)};
		o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(o.ok);
		TEST_ASSERT(!o.committed);
		TEST_ASSERT_EQUALS(db.recorded.size(), size_t(1));
		TEST_ASSERT_EQUALS(db.recorded[0].second, repo.Head());

		// the same with an import made alongside: the set gets the commit before the import, which holds its path
		db.recorded.clear();
		const auto had = repo.Head();
		db.snap.sets   = {Set(5, "also already there", 14)};
		db.snap.folder.scripts["qeynos2/c.lua"] = "-- c (imported)\n";
		o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(o.ok);
		TEST_ASSERT_EQUALS(o.import_sha, repo.Head());
		TEST_ASSERT_EQUALS(db.recorded.size(), size_t(1));
		TEST_ASSERT_EQUALS(db.recorded[0].second, had);
	}

	void ExportAdoptTest()
	{
		namespace g = hs::control::quests::git;
		if (!HaveGit()) {
			std::printf("  (git is not installed: skipped)\n");
			return;
		}
		// a clone of someone's quests repository: a commit hs-control did not make, a file the table does not have
		const auto  dir = TempDir();
		g::Repo     repo(dir);
		std::string error;
		TEST_ASSERT(repo.Init(error));
		hs::quests::ScriptStore::Folder theirs;
		theirs.scripts["upstream/keep.lua"] = "-- theirs\n";
		const auto upstream                 = repo.CommitFolder(theirs, g::CommitFor({}));
		TEST_ASSERT(upstream.ok);
		TEST_ASSERT(!repo.Adopted());

		Fake db;
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a\n";
		db.snap.sets                            = {Set(7, "old", 20)};
		db.snap.set_paths                       = {"qeynos2/a.lua"};
		// a publish (or hs-control's start) leaves it alone: not read, not written, nothing recorded
		auto o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(!o.ok);
		TEST_ASSERT(o.skipped);
		TEST_ASSERT_EQUALS(db.reads, 0);
		TEST_ASSERT_EQUALS(repo.Head(), upstream.sha);
		TEST_ASSERT(std::filesystem::exists(std::filesystem::path(dir) / "upstream" / "keep.lua"));
		TEST_ASSERT(!std::filesystem::exists(std::filesystem::path(dir) / "qeynos2"));
		// its history is still read
		TEST_ASSERT_EQUALS(repo.HistoryOf("upstream/keep.lua", 10).entries.size(), size_t(1));
		// CommitExport refuses it too
		TEST_ASSERT(!repo.CommitExport(db.snap.folder, {}, g::CommitFor({}), g::CommitFor({}), g::ExportMode::Normal).ok);
		TEST_ASSERT_EQUALS(repo.Head(), upstream.sha);

		// quests:git-init --adopt: one commit by the server (not under change set #7), recorded, the marker set
		o = g::ExportWith(repo, db.Source(), g::ExportMode::Adopt);
		TEST_ASSERT(o.ok);
		TEST_ASSERT(repo.Adopted());
		TEST_ASSERT_EQUALS(Git(dir, {"config", "--local", "--get", g::kAdoptKey}), std::string("true\n"));
		TEST_ASSERT(Git(dir, {"log", "-1", "--format=%an|%s"}).rfind("Hailstone Server|hs-control adopts this repository", 0) == 0);
		TEST_ASSERT_EQUALS(db.recorded.size(), size_t(1));
		TEST_ASSERT_EQUALS(db.recorded[0].second, o.sha);
		TEST_ASSERT_EQUALS(repo.HistoryOf("qeynos2/a.lua", 10).entries[0].changeset, uint64_t(0));

		// from then on publishes commit there
		db.snap.folder.scripts["qeynos2/a.lua"] = "-- a2\n";
		db.snap.sets                            = {Set(8, "new", 21)};
		o = g::ExportWith(repo, db.Source(), g::ExportMode::Normal);
		TEST_ASSERT(o.ok);
		TEST_ASSERT_EQUALS(repo.HistoryOf("qeynos2/a.lua", 10).entries[0].changeset, uint64_t(8));
	}
};
