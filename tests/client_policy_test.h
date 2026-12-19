#pragma once

// The Hailstone client policy (common/hailstone/client_policy.h, client_policy_store.h; docs/server/
// hailstone-native.md section 1, slice N8a): every fixture in tests/fixtures/policy/ gives its .expect, the example
// round-trips, the client form's order and bytes, server keys, the size limit, versions, and domain 6's rows and
// handler; the server keys (slice N8b): RenderServer, ParseServer, ParseBuild, the logout rule and the zone's
// journal check; [login] addresses (world-ha.md section 9, slice W5-8).

#include "common/content_domains.h"
#include "common/content_feed.h"
#include "common/database.h"
#include "common/database/database_update.h"
#include "common/hailstone/client_policy.h"
#include "common/hailstone/client_policy_store.h"
#include "cppunit/cpptest.h"
#include "fmt/format.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef HS_TEST_FIXTURES
#define HS_TEST_FIXTURES "tests/fixtures"
#endif

class ClientPolicyTest : public Test::Suite {
public:
	ClientPolicyTest()
	{
		TEST_ADD(ClientPolicyTest::FixturesTest);
		TEST_ADD(ClientPolicyTest::ExampleRoundTripTest);
		TEST_ADD(ClientPolicyTest::RenderTest);
		TEST_ADD(ClientPolicyTest::ValidateTest);
		TEST_ADD(ClientPolicyTest::LimitTest);
		TEST_ADD(ClientPolicyTest::VersionTest);
		TEST_ADD(ClientPolicyTest::ParseCfgTest);
		TEST_ADD(ClientPolicyTest::JsonTest);
		TEST_ADD(ClientPolicyTest::DomainTest);
		TEST_ADD(ClientPolicyTest::RenderServerTest);
		TEST_ADD(ClientPolicyTest::ParseBuildTest);
		TEST_ADD(ClientPolicyTest::LogoutTest);
		TEST_ADD(ClientPolicyTest::ZoneServerPolicyTest);
		TEST_ADD(ClientPolicyTest::AuditEntryTest);
		TEST_ADD(ClientPolicyTest::MigrationGapTest);
		TEST_ADD(ClientPolicyTest::LoginAddressesTest);
	}

private:
	using Entries = std::vector<hs::policy::Entry>;

	static std::string Dir() { return std::string(HS_TEST_FIXTURES) + "/policy"; }

	static bool ReadFile(const std::filesystem::path& p, std::string& out)
	{
		std::ifstream in(p, std::ios::binary);
		if (!in) {
			return false;
		}
		std::ostringstream s;
		s << in.rdbuf();
		out = s.str();
		return true;
	}

	// "qol.npc_level: ..." -> "qol.npc_level"
	static std::set<std::string> Keys(const std::vector<std::string>& messages)
	{
		std::set<std::string> keys;
		for (const auto& m : messages) {
			keys.insert(m.substr(0, m.find(": ")));
		}
		return keys;
	}

	static std::string Show(const std::set<std::string>& s)
	{
		std::string out;
		for (const auto& x : s) {
			out += (out.empty() ? "" : ", ") + x;
		}
		return out.empty() ? "(none)" : out;
	}

	void FixturesTest()
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		TEST_ASSERT(fs::is_directory(Dir(), ec));
		size_t cases = 0;
		for (const auto& f : fs::directory_iterator(Dir(), ec)) {
			if (f.path().extension() != ".cfg") {
				continue;
			}
			++cases;
			const auto name = f.path().stem().string();
			std::string cfg, expect;
			TEST_ASSERT(ReadFile(f.path(), cfg));
			auto expect_path = f.path();
			expect_path.replace_extension(".expect");
			if (!ReadFile(expect_path, expect)) {
				std::cerr << "policy fixture " << name << ": no .expect\n";
				TEST_ASSERT(false);
				continue;
			}

			// the verdict lines, then "--- client" and the rendering
			std::set<std::string> want_errors, want_warnings;
			bool                  want_ok = false, want_parse_error = false, has_render = false;
			std::string           want_render;
			const std::string     marker = "--- client\n";
			auto                  at     = expect.find(marker);
			std::string           head   = at == std::string::npos ? expect : expect.substr(0, at);
			if (at != std::string::npos) {
				has_render  = true;
				want_render = expect.substr(at + marker.size());
			}
			std::istringstream lines(head);
			std::string        line;
			while (std::getline(lines, line)) {
				if (line == "ok") {
					want_ok = true;
				}
				else if (line == "parse-error") {
					want_parse_error = true;
				}
				else if (line.rfind("error ", 0) == 0) {
					want_errors.insert(line.substr(6));
				}
				else if (line.rfind("warn ", 0) == 0) {
					want_warnings.insert(line.substr(5));
				}
				else if (!line.empty()) {
					std::cerr << "policy fixture " << name << ": bad verdict line [" << line << "]\n";
					TEST_ASSERT(false);
				}
			}

			Entries     entries;
			std::string error;
			const bool  parsed = hs::policy::ParseCfg(cfg, entries, error);
			if (want_parse_error) {
				if (parsed) {
					std::cerr << "policy fixture " << name << ": parsed, expected a parse error\n";
				}
				TEST_ASSERT(!parsed);
				continue;
			}
			if (!parsed) {
				std::cerr << "policy fixture " << name << ": parse error " << error << "\n";
				TEST_ASSERT(false);
				continue;
			}
			hs::policy::Report report;
			const bool         valid    = hs::policy::Validate(entries, report);
			const auto         errors   = Keys(report.errors);
			const auto         warnings = Keys(report.warnings);
			if (errors != want_errors || warnings != want_warnings || valid != want_errors.empty()) {
				std::cerr << "policy fixture " << name << ": errors " << Show(errors) << " (want " << Show(want_errors)
					<< "), warnings " << Show(warnings) << " (want " << Show(want_warnings) << ")\n";
				for (const auto& e : report.errors) {
					std::cerr << "  " << e << "\n";
				}
			}
			TEST_ASSERT(errors == want_errors);
			TEST_ASSERT(warnings == want_warnings);
			TEST_ASSERT_EQUALS(valid, want_errors.empty());
			if (want_ok) {
				TEST_ASSERT(want_errors.empty() && want_warnings.empty());
			}
			TEST_ASSERT_EQUALS(has_render, valid);
			if (has_render) {
				const auto got = hs::policy::RenderForClient(entries);
				if (got != want_render) {
					std::cerr << "policy fixture " << name << ": rendering\n" << got << "--- want\n" << want_render;
				}
				TEST_ASSERT(got == want_render);
				// the rendering is a policy file itself, and reads back to the same client form
				Entries again;
				TEST_ASSERT(hs::policy::ParseCfg(got, again, error));
				TEST_ASSERT(hs::policy::RenderForClient(again) == got);
			}
		}
		TEST_ASSERT(cases >= 20);
	}

	void ExampleRoundTripTest()
	{
		std::string text;
		TEST_ASSERT(ReadFile(Dir() + "/hailstone.cfg.example", text));
		Entries     entries;
		std::string error;
		TEST_ASSERT(hs::policy::ParseCfg(text, entries, error));
		TEST_ASSERT(entries.size() >= 20);
		const auto all = hs::policy::RenderAll(entries);
		Entries    again;
		TEST_ASSERT(hs::policy::ParseCfg(all, again, error));
		TEST_ASSERT(hs::policy::RenderAll(again) == all);
		std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
			return std::tie(a.section, a.name) < std::tie(b.section, b.name);
		});
		std::sort(again.begin(), again.end(), [](const auto& a, const auto& b) {
			return std::tie(a.section, a.name) < std::tie(b.section, b.name);
		});
		TEST_ASSERT(entries == again);

		// the example sets [client] deny, which the fed policy refuses; without it, it is valid and warns of nothing
		hs::policy::Report report;
		TEST_ASSERT(!hs::policy::Validate(entries, report));
		TEST_ASSERT_EQUALS(report.errors.size(), static_cast<size_t>(1));
		TEST_ASSERT(report.errors[0].rfind("client.deny: ", 0) == 0);
		entries.erase(std::remove_if(entries.begin(), entries.end(), [](const auto& e) {
			return e.section == "client" && e.name == "deny";
		}), entries.end());
		report = {};
		TEST_ASSERT(hs::policy::Validate(entries, report));
		TEST_ASSERT(report.warnings.empty());

		// sections in the example's order
		const auto client = hs::policy::RenderForClient(entries);
		size_t     last   = 0;
		for (const char* s : {"[scripts]", "[plugins]", "[assets]", "[socials]", "[abilities]", "[camping]", "[map]",
			 "[movement]", "[qol]"}) {
			const auto at = client.find(s);
			TEST_ASSERT(at != std::string::npos && at >= last);
			last = at;
		}
		TEST_ASSERT(client.find("[client]") == std::string::npos); // nothing left in it
	}

	void RenderTest()
	{
		const Entries entries = {
			{"qol", "npc_level", "off"},
			{"client", "min_build", "0.9.0"},
			{"camping", "client_fast_camp", "on"},
			{"myscript", "b", "2"},
			{"addons", "enforce", "off"},
			{"myscript", "a", "1"},
			{"abc", "z", "x"},
			{"web", "allow", "example.com"},
			{"management", "min_status", "100"},
		};
		const auto client = hs::policy::RenderForClient(entries);
		TEST_ASSERT_EQUALS(
			client,
			std::string("[camping]\nclient_fast_camp = on\n\n[qol]\nnpc_level = off\n\n[management]\nmin_status = 100\n\n"
				"[addons]\nenforce = off\n\n[web]\nallow = example.com\n\n[abc]\nz = x\n\n[myscript]\na = 1\nb = 2\n")
		);
		const auto all = hs::policy::RenderAll(entries);
		TEST_ASSERT(all.rfind("[client]\nmin_build = 0.9.0\n\n[camping]", 0) == 0);
		TEST_ASSERT(all.substr(std::string("[client]\nmin_build = 0.9.0\n\n").size()) == client);

		// byte-stable whatever the input order
		Entries reversed(entries.rbegin(), entries.rend());
		TEST_ASSERT(hs::policy::RenderForClient(reversed) == client);

		// only server keys: an empty client form
		TEST_ASSERT(hs::policy::RenderForClient({{"client", "min_build", "1.0.0"}}).empty());
		TEST_ASSERT(hs::policy::RenderForClient({}).empty());
		TEST_ASSERT(hs::policy::ServerKey("client", "min_build"));
		TEST_ASSERT(!hs::policy::ServerKey("camping", "client_fast_camp")); // in both forms (N8b)
	}

	void ValidateTest()
	{
		auto one = [](const std::string& s, const std::string& n, const std::string& v, hs::policy::Report& r) {
			r = {};
			return hs::policy::Validate({{s, n, v}}, r);
		};
		hs::policy::Report r;
		TEST_ASSERT(one("qol", "npc_level", "off", r) && r.warnings.empty());
		TEST_ASSERT(one("qol", "npc_level", "Yes", r));
		TEST_ASSERT(!one("qol", "npc_level", "maybe", r));
		TEST_ASSERT(r.errors[0].find("qol.npc_level: ") == 0);
		TEST_ASSERT(!one("client", "deny", "off", r)); // even off: use min_build
		TEST_ASSERT(r.errors[0].find("min_build") != std::string::npos);
		TEST_ASSERT(one("client", "min_build", "v1.2.3-rc.1+build.5", r));
		TEST_ASSERT(!one("client", "min_build", "1.2", r));
		TEST_ASSERT(one("qol", "npc_lvl", "off", r) && r.warnings.size() == 1);
		TEST_ASSERT(r.warnings[0].find("qol.npc_lvl: ") == 0);
		TEST_ASSERT(one("myscript", "anything", "goes here", r) && r.warnings.empty());
		TEST_ASSERT(!one("myscript", "x", "a ; b", r)); // the client would cut it
		TEST_ASSERT(!one("myscript", "x", "a\nb", r));
		TEST_ASSERT(!one("myscript", "x", " padded", r));
		TEST_ASSERT(!one("myscript", "x", std::string("a\x01", 2), r));
		TEST_ASSERT(!one("My", "x", "1", r));
		TEST_ASSERT(!one(std::string(33, 's'), "x", "1", r));
		TEST_ASSERT(one(std::string(32, 's'), std::string(48, 'n'), "1", r));
		TEST_ASSERT(!one("s", std::string(49, 'n'), "1", r));
		TEST_ASSERT(!one("s", "x", std::string(8193, 'v'), r));
		TEST_ASSERT(one("s", "x", std::string(8192, 'v'), r));
		TEST_ASSERT(one("management", "min_status", "32767", r));
		TEST_ASSERT(!one("management", "min_status", "0", r));
		TEST_ASSERT(one("socials", "caps", "read, target,ACTIONS", r));
		TEST_ASSERT(one("socials", "caps", "", r));
		TEST_ASSERT(!one("socials", "mode", "half", r));
		TEST_ASSERT(one("addons", "required", "", r));
		TEST_ASSERT(!one("addons", "allow", "owner/repo,", r));
		TEST_ASSERT(!one("addons", "allow", "--bad/repo", r));
		TEST_ASSERT(one("addons", "allow", "owner/repo.git, https://github.com/o/r/tree/main/sub", r));
		TEST_ASSERT(!one("addons", "allow", "https://gitlab.com/o/r", r));
		TEST_ASSERT(!one("addons", "allow", "https://github.com/o/r/issues", r));
		TEST_ASSERT(one("addons", "suggest", "https://github.com/o/r/releases/tag/v1.0", r));
		TEST_ASSERT(one("commands", "blocked_message", "Plain text", r));
		TEST_ASSERT(!one("commands", "blocked_message", "Plain; text", r));
		TEST_ASSERT(one("commands", "blocked_message", "'Quoted; #text'", r));
		TEST_ASSERT(!one("commands", "blocked_message", "\"Unclosed", r));
		TEST_ASSERT(one("commands", "blocked_message", "\"Caf\xc3\xa9\"", r));
		TEST_ASSERT(!one("commands", "blocked_message", "\"Bad \xc3\"", r));
		TEST_ASSERT(one("tlos", "addon_allow", "owner/repo:Me", r));
		TEST_ASSERT(!one("tlos", "addon_allow", "https://github.com/owner/repo:Me", r));
		TEST_ASSERT(!one("tlos", "allow", "-Me", r));
		TEST_ASSERT(one("commands", "gm", "::200", r)); // the emote alias ':' needs a status
		TEST_ASSERT(!one("commands", "gm", "/nav", r));
		TEST_ASSERT(!one("commands", "allow", "/", r));
		TEST_ASSERT(!one("web", "allow", "bad/host", r));

		// a key set twice (the table's key forbids it; a list of entries may hold it)
		r = {};
		TEST_ASSERT(!hs::policy::Validate({{"map", "vanilla", "on"}, {"map", "vanilla", "off"}}, r));
		TEST_ASSERT(r.errors[0].find("map.vanilla: set twice") == 0);

		// every error is named; Validate goes on after one
		r = {};
		TEST_ASSERT(!hs::policy::Validate({{"qol", "npc_level", "x"}, {"map", "vanilla", "y"}, {"qol", "zz", "1"}}, r));
		TEST_ASSERT_EQUALS(r.errors.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(r.warnings.size(), static_cast<size_t>(1));
	}

	void LimitTest()
	{
		// 16 KiB of client form at most; server keys do not count
		Entries entries;
		for (int i = 0; i < 2; ++i) {
			entries.push_back({"big", "k" + std::to_string(i), std::string(8000, 'v')});
		}
		hs::policy::Report r;
		TEST_ASSERT(hs::policy::Validate(entries, r));
		TEST_ASSERT(hs::policy::RenderForClient(entries).size() <= hs::policy::kMaxClientBytes);
		entries.push_back({"big", "k2", std::string(400, 'v')});
		r = {};
		TEST_ASSERT(!hs::policy::Validate(entries, r));
		TEST_ASSERT(r.errors.size() == 1 && r.errors[0].find("policy: ") == 0);
	}

	void VersionTest()
	{
		hs::policy::Version v;
		TEST_ASSERT(hs::policy::ParseVersion("0.9.0-beta", v));
		TEST_ASSERT(v.major == 0 && v.minor == 9 && v.patch == 0 && v.pre.size() == 1 && v.pre[0] == "beta");
		TEST_ASSERT(hs::policy::ParseVersion("V1.2.3+meta.1", v) && v.pre.empty() && v.patch == 3);
		TEST_ASSERT(hs::policy::ParseVersion("4294967295.0.0", v));
		TEST_ASSERT(!hs::policy::ParseVersion("4294967296.0.0", v));
		TEST_ASSERT(!hs::policy::ParseVersion("01.0.0", v));
		TEST_ASSERT(!hs::policy::ParseVersion("1.0", v));
		TEST_ASSERT(!hs::policy::ParseVersion("1.0.0.0", v));
		TEST_ASSERT(!hs::policy::ParseVersion("1.0.0-", v));
		TEST_ASSERT(!hs::policy::ParseVersion("1.0.0-beta..1", v));
		TEST_ASSERT(!hs::policy::ParseVersion("1.0.0-01", v));
		TEST_ASSERT(!hs::policy::ParseVersion("1.0.0+", v));
		TEST_ASSERT(!hs::policy::ParseVersion("0.9.0-beta (f6a07d7)", v)); // a build string is N8b's ParseBuild
		TEST_ASSERT(!hs::policy::ParseVersion("garbage", v));

		auto cmp = [](const char* a, const char* b) {
			hs::policy::Version x, y;
			hs::policy::ParseVersion(a, x);
			hs::policy::ParseVersion(b, y);
			return hs::policy::CompareVersions(x, y);
		};
		TEST_ASSERT(cmp("0.9.0-beta", "0.9.0") < 0); // a pre-release is below its release
		TEST_ASSERT(cmp("0.9.0", "0.9.0-beta") > 0);
		TEST_ASSERT(cmp("1.0.0-alpha", "1.0.0-alpha.1") < 0);
		TEST_ASSERT(cmp("1.0.0-alpha.1", "1.0.0-alpha.beta") < 0);
		TEST_ASSERT(cmp("1.0.0-beta.2", "1.0.0-beta.11") < 0);
		TEST_ASSERT(cmp("1.0.0-rc.1", "1.0.0") < 0);
		TEST_ASSERT(cmp("1.10.0", "1.9.9") > 0);
		TEST_ASSERT(cmp("1.0.0+a", "1.0.0+b") == 0);
	}

	void ParseCfgTest()
	{
		Entries     e;
		std::string error;
		TEST_ASSERT(hs::policy::ParseCfg("\xef\xbb\xbf[Map]\r\nVanilla = ON ; comment\r\n", e, error));
		TEST_ASSERT(e.size() == 1 && e[0] == (hs::policy::Entry{"map", "vanilla", "ON"}));
		TEST_ASSERT(hs::policy::ParseCfg("", e, error) && e.empty());
		TEST_ASSERT(hs::policy::ParseCfg("[s]\nempty =\n", e, error) && e.size() == 1 && e[0].value.empty());
		TEST_ASSERT(!hs::policy::ParseCfg("[]\nx = 1\n", e, error));
		TEST_ASSERT(!hs::policy::ParseCfg("[s]\n= 1\n", e, error));
		TEST_ASSERT(error.find("line 2") == 0);
		// an unchanged out on failure
		e = {{"a", "b", "c"}};
		TEST_ASSERT(!hs::policy::ParseCfg("[s]\nx\n", e, error));
		TEST_ASSERT(e.size() == 1);
		// the quoted message: the last quote that only a comment follows
		TEST_ASSERT(hs::policy::ParseCfg("[commands]\nblocked_message = 'a ' b' # c\n", e, error));
		TEST_ASSERT_EQUALS(e[0].value, std::string("'a ' b'"));
		// another key's quotes are text, cut at a comment like any value
		TEST_ASSERT(hs::policy::ParseCfg("[s]\nx = \"a;b\"\n", e, error));
		TEST_ASSERT_EQUALS(e[0].value, std::string("\"a"));
	}

	void JsonTest()
	{
		TEST_ASSERT_EQUALS(hs::policy::ToJson({}), std::string("[]"));
		TEST_ASSERT_EQUALS(
			hs::policy::ToJson({{"qol", "npc_level", "off"}, {"map", "vanilla", "say \"hi\"\\\x01"}}),
			std::string("[{\"section\":\"map\",\"name\":\"vanilla\",\"value\":\"say \\\"hi\\\"\\\\\\u0001\"},"
				"{\"section\":\"qol\",\"name\":\"npc_level\",\"value\":\"off\"}]")
		);
	}

	// the hs_audit row of a policy:import (management.md "The audit log"; slice M3 moved it off the interim file)
	void AuditEntryTest()
	{
		hs::policy::AuditRecord r;
		r.by          = "policy:import (ops)";
		r.message     = "policy:import a\"b.cfg: 1 added";
		r.before_json = "";
		r.after_json  = hs::policy::ToJson({{"qol", "npc_level", "off"}});
		const auto e = hs::policy::AuditEntryOf(r);
		TEST_ASSERT_EQUALS(e.action, std::string("policy.import"));
		TEST_ASSERT_EQUALS(e.source, std::string("cli-local"));
		TEST_ASSERT_EQUALS(e.result, std::string("ok"));
		TEST_ASSERT_EQUALS(e.admin_name, std::string("policy:import (ops)"));
		TEST_ASSERT(!e.admin_id.has_value());
		TEST_ASSERT_EQUALS(e.target_type, std::string("hs_client_policy"));
		TEST_ASSERT_EQUALS(e.message, std::string("policy:import a\"b.cfg: 1 added"));
		TEST_ASSERT(e.before.has_value() && *e.before == "[]");
		TEST_ASSERT(e.after.has_value() && *e.after == "[{\"section\":\"qol\",\"name\":\"npc_level\",\"value\":\"off\"}]");
		TEST_ASSERT_EQUALS(hs::policy::JsonQuote("a\nb"), std::string("\"a\\nb\""));
	}

	// the custom migration track never runs past a version the build has no entry for (14 missing, 15 present)
	void MigrationGapTest()
	{
		std::vector<ManifestEntry> entries;
		for (int v : {1, 2, 3, 13, 15}) {
			ManifestEntry e{};
			e.version = v;
			entries.push_back(e);
		}
		TEST_ASSERT_EQUALS(DatabaseUpdate::FirstMissingVersion(entries, 0, 3), 0);
		TEST_ASSERT_EQUALS(DatabaseUpdate::FirstMissingVersion(entries, 0, 15), 4);
		TEST_ASSERT_EQUALS(DatabaseUpdate::FirstMissingVersion(entries, 12, 15), 14);
		TEST_ASSERT_EQUALS(DatabaseUpdate::FirstMissingVersion(entries, 13, 13), 0);
		TEST_ASSERT_EQUALS(DatabaseUpdate::FirstMissingVersion(entries, 14, 15), 0);
		TEST_ASSERT_EQUALS(DatabaseUpdate::FirstMissingVersion(entries, 15, 13), 0);
	}

	void DomainTest()
	{
		namespace c = hs::content;

		// one row, key 1, the client form; none for an empty client form (the journal makes it a tombstone)
		c::Rows rows;
		hs::policy::ClientRows({{"map", "vanilla", "on"}, {"client", "min_build", "1.0.0"}}, rows);
		TEST_ASSERT_EQUALS(rows.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(static_cast<int>(rows[0].domain), static_cast<int>(c::kDomainPolicy));
		TEST_ASSERT_EQUALS(rows[0].key, std::string("1"));
		TEST_ASSERT_EQUALS(rows[0].payload, std::string("[map]\nvanilla = on\n"));
		std::string error;
		TEST_ASSERT(c::Validate(rows[0], error)); // the feed's own row checks (a fed key is digits)
		c::Rows none;
		hs::policy::ClientRows({{"client", "min_build", "1.0.0"}}, none);
		TEST_ASSERT(none.empty());

		// the handler: registered as domain 6, with read, validate and status; history and restore since R6 (the whole
		// table, shared with domain 24)
		const auto h = hs::policy::ClientDomainHandler();
		TEST_ASSERT_EQUALS(static_cast<int>(h.domain), 6);
		TEST_ASSERT(h.read && h.validate && h.status && !h.write && h.restore && h.history && h.payload);
		TEST_ASSERT_EQUALS(static_cast<int>(h.group), static_cast<int>(c::kDomainPolicyServer));
		{
			// the history row is the whole table; its payload is what the read renders
			const std::string table = R"([{"section":"map","name":"vanilla","value":"on"}])";
			std::string       payload;
			TEST_ASSERT(h.payload(table, payload, error));
			c::Rows rendered;
			hs::policy::ClientRows({{"map", "vanilla", "on"}}, rendered);
			TEST_ASSERT_EQUALS(rendered.size(), static_cast<size_t>(1));
			TEST_ASSERT_EQUALS(payload, rendered.front().payload);
		}
		TEST_ASSERT(hs::policy::RegisterDomains(&error));
		TEST_ASSERT(c::FindDomainHandler(c::kDomainPolicy) != nullptr);
		TEST_ASSERT(c::FindDomainHandler(c::kDomainPolicyServer) != nullptr); // N8b: registered with it

		// what the read judged is what validate reports: errors refuse, warnings pass through
		Database   db; // never connected: validate does not use it
		c::State   journal, next;
		c::Changes changes;
		{
			c::Rows read;
			hs::policy::Prepare({{"qol", "npc_level", "maybe"}, {"qol", "npc_lvl", "off"}}, read);
			c::ApplyContext ctx{db, journal, next, changes, 1, {}, {}};
			TEST_ASSERT(!c::ValidateHandlers(ctx));
			TEST_ASSERT_EQUALS(ctx.errors.size(), static_cast<size_t>(1));
			TEST_ASSERT(ctx.errors[0].find("client policy: qol.npc_level: ") == 0);
			TEST_ASSERT_EQUALS(ctx.warnings.size(), static_cast<size_t>(1));
			TEST_ASSERT(ctx.warnings[0].find("client policy: qol.npc_lvl: ") == 0);
		}
		{
			c::Rows read;
			hs::policy::Prepare({{"qol", "npc_level", "off"}}, read);
			TEST_ASSERT_EQUALS(read.size(), static_cast<size_t>(1));
			c::ApplyContext ctx{db, journal, next, changes, 1, {}, {}};
			TEST_ASSERT(c::ValidateHandlers(ctx));
			TEST_ASSERT(ctx.errors.empty() && ctx.warnings.empty());
		}
		c::UnregisterDomainHandler(c::kDomainPolicy);
		c::UnregisterDomainHandler(c::kDomainPolicyServer);
		TEST_ASSERT(c::FindDomainHandler(c::kDomainPolicy) == nullptr);
	}

	// domain 24's payload: the server keys only, in a fixed order, booleans as on/off
	void RenderServerTest()
	{
		using hs::policy::RenderServer;
		const Entries entries = {
			{"qol", "npc_level", "off"},
			{"camping", "client_fast_camp", "Yes"},
			{"map", "vanilla", "on"},
			{"client", "min_build", "0.9.0-beta"},
		};
		const std::string expected = "client.min_build = 0.9.0-beta\ncamping.client_fast_camp = on\n";
		TEST_ASSERT_EQUALS(RenderServer(entries), expected);
		TEST_ASSERT_EQUALS(RenderServer(Entries(entries.rbegin(), entries.rend())), expected); // byte-stable
		TEST_ASSERT_EQUALS(RenderServer({{"camping", "client_fast_camp", "0"}}), std::string("camping.client_fast_camp = off\n"));
		TEST_ASSERT_EQUALS(RenderServer({{"client", "min_build", "1.0.0"}}), std::string("client.min_build = 1.0.0\n"));
		TEST_ASSERT(RenderServer({{"qol", "npc_level", "off"}}).empty());
		TEST_ASSERT(RenderServer({}).empty());
		// a value that is not a boolean is written as it is, for the strict parse to refuse
		TEST_ASSERT_EQUALS(RenderServer({{"camping", "client_fast_camp", "maybe"}}), std::string("camping.client_fast_camp = maybe\n"));

		// read back
		hs::policy::ServerPolicy p;
		std::string              error;
		TEST_ASSERT(hs::policy::ParseServer(expected, p, error));
		TEST_ASSERT(p.min_build.has_value() && p.client_fast_camp);
		TEST_ASSERT_EQUALS(hs::policy::Describe(p), std::string("min_build 0.9.0-beta, client_fast_camp on"));
		TEST_ASSERT(hs::policy::ParseServer(expected) == p);
		TEST_ASSERT(hs::policy::ParseServer("", p, error));
		TEST_ASSERT(!p.min_build && p.client_fast_camp);
		TEST_ASSERT(hs::policy::ParseServer("") == hs::policy::ServerPolicy{});
		TEST_ASSERT_EQUALS(hs::policy::Describe(p), std::string("no min_build, client_fast_camp on"));
		TEST_ASSERT(hs::policy::ParseServer("camping.client_fast_camp = off\n", p, error) && !p.client_fast_camp);

		// strict: each refused, the defaults when lenient
		for (const char* bad : {"camping.client_fast_camp = maybe\n", "client.min_build = 1.0\n", "client.min_build = 1.0.0",
			"qol.npc_level = off\n", "client.min_build=1.0.0\n",
			"camping.client_fast_camp = on\nclient.min_build = 1.0.0\n", // out of order
			"client.min_build = 1.0.0\nclient.min_build = 2.0.0\n"}) {
			error.clear();
			TEST_ASSERT(!hs::policy::ParseServer(bad, p, error));
			TEST_ASSERT(error.find("server policy: ") == 0);
		}
		TEST_ASSERT(hs::policy::ParseServer("camping.client_fast_camp = maybe\nclient.min_build = x\n") == hs::policy::ServerPolicy{});
	}

	void ParseBuildTest()
	{
		hs::policy::Version v;
		TEST_ASSERT(hs::policy::ParseBuild("0.9.0-beta (f6a07d7)", v));
		TEST_ASSERT(v.major == 0 && v.minor == 9 && v.patch == 0 && v.pre.size() == 1 && v.pre[0] == "beta");
		TEST_ASSERT(hs::policy::ParseBuild("0.9.0-beta (f6a07d7-dirty)", v) && v.pre[0] == "beta");
		TEST_ASSERT(hs::policy::ParseBuild("0.9.0", v) && v.pre.empty() && v.minor == 9);
		TEST_ASSERT(hs::policy::ParseBuild("1.2.3 (abc)", v) && v.major == 1 && v.patch == 3);
		TEST_ASSERT(!hs::policy::ParseBuild("", v));
		TEST_ASSERT(!hs::policy::ParseBuild("garbage", v));
		TEST_ASSERT(!hs::policy::ParseBuild("(f6a07d7) 0.9.0", v));
		TEST_ASSERT(!hs::policy::ParseBuild("0.9 (f6a07d7)", v));

		// admission: unset admits anything; set needs a readable build at or above it, a pre-release below its release
		hs::policy::ServerPolicy none;
		TEST_ASSERT(hs::policy::BuildAdmitted(none, ""));
		TEST_ASSERT(hs::policy::BuildAdmitted(none, "garbage"));
		auto p = hs::policy::ParseServer("client.min_build = 0.9.0\n");
		TEST_ASSERT(p.min_build.has_value());
		TEST_ASSERT(hs::policy::BuildAdmitted(p, "0.9.0 (f6a07d7)"));
		TEST_ASSERT(hs::policy::BuildAdmitted(p, "0.10.0-alpha (f6a07d7)"));
		TEST_ASSERT(!hs::policy::BuildAdmitted(p, "0.9.0-beta (f6a07d7)"));
		TEST_ASSERT(!hs::policy::BuildAdmitted(p, "0.8.9 (f6a07d7)"));
		TEST_ASSERT(!hs::policy::BuildAdmitted(p, ""));
		TEST_ASSERT(!hs::policy::BuildAdmitted(p, "garbage"));
		auto high = hs::policy::ParseServer("client.min_build = 99.0.0\n");
		TEST_ASSERT(!hs::policy::BuildAdmitted(high, "0.9.0-beta (f6a07d7)"));
	}

	void LogoutTest()
	{
		using hs::policy::LogoutAllowed;
		using hs::policy::LogoutFacts;
		const hs::policy::ServerPolicy on;
		const auto off = hs::policy::ParseServer("camping.client_fast_camp = off\n");

		LogoutFacts f;
		TEST_ASSERT(!LogoutAllowed(on, f)); // no camp at all: linkdead
		f.camping = true;
		TEST_ASSERT(LogoutAllowed(on, f)); // fast camp out of combat
		TEST_ASSERT(!LogoutAllowed(off, f)); // not with fast camp off
		f.in_combat = true;
		TEST_ASSERT(!LogoutAllowed(on, f)); // in combat
		f.camp_finished = true;
		TEST_ASSERT(LogoutAllowed(on, f)); // the 29 s camp finished, even in combat
		TEST_ASSERT(LogoutAllowed(off, f));
		LogoutFacts gm;
		gm.gm        = true;
		gm.in_combat = true;
		TEST_ASSERT(LogoutAllowed(off, gm)); // a GM always

		// a full camp the zone has not finished yet (OP_Camp arrived late, or the loop is slow): within the grace it
		// counts as finished, in combat and with fast camp off too; before it, it is an early logout
		LogoutFacts late;
		late.camping           = true;
		late.in_combat         = true;
		late.camp_remaining_ms = hs::policy::kCampFinishGraceMs;
		TEST_ASSERT(LogoutAllowed(off, late));
		late.camp_remaining_ms = 0;
		TEST_ASSERT(LogoutAllowed(off, late));
		late.camp_remaining_ms = hs::policy::kCampFinishGraceMs + 1;
		TEST_ASSERT(!LogoutAllowed(off, late));
		TEST_ASSERT(!LogoutAllowed(on, late)); // in combat: no fast camp either
		late.camping           = false; // no camp running (a disabled timer reads 0xFFFFFFFF; never mind the value)
		late.camp_remaining_ms = 0;
		TEST_ASSERT(!LogoutAllowed(off, late));
	}

	// a zone takes the server keys only when its own rendering matches the journal's domain-24 row
	void ZoneServerPolicyTest()
	{
		using hs::policy::ZonePolicyMode;
		const std::string rendered = "client.min_build = 1.0.0\ncamping.client_fast_camp = off\n";

		hs::policy::ZonePolicyInput in;
		in.journal_read    = true;
		in.table_read      = true;
		in.rendered        = rendered;
		in.journal.present = true;
		in.journal.version = 4;
		in.journal.hash    = hs::content::Hash(rendered);
		in.told_version    = 5;

		// a match: taken and clean, in either mode
		for (auto mode : {ZonePolicyMode::Boot, ZonePolicyMode::AfterApply}) {
			in.mode     = mode;
			const auto r = hs::policy::ResolveZoneServerPolicy(in);
			TEST_ASSERT(r.took && r.clean);
			TEST_ASSERT(r.policy.min_build.has_value() && !r.policy.client_fast_camp);
		}
		in.told_version = 0; // not told yet: any version
		TEST_ASSERT(hs::policy::ResolveZoneServerPolicy(in).clean);

		// an edit since the apply: at boot the defaults (as world's Restore withholds it), after an apply kept
		auto edited     = in;
		edited.rendered = "client.min_build = 2.0.0\n";
		edited.mode     = ZonePolicyMode::Boot;
		auto r          = hs::policy::ResolveZoneServerPolicy(edited);
		TEST_ASSERT(r.took && !r.clean && r.policy == hs::policy::ServerPolicy{});
		edited.mode = ZonePolicyMode::AfterApply;
		r           = hs::policy::ResolveZoneServerPolicy(edited);
		TEST_ASSERT(!r.took && !r.clean);
		TEST_ASSERT(r.message.find("differ") != std::string::npos);

		// a journal ahead of what world told: not yet
		auto ahead         = in;
		ahead.told_version = 3;
		ahead.mode         = ZonePolicyMode::AfterApply;
		TEST_ASSERT(!hs::policy::ResolveZoneServerPolicy(ahead).took);

		// no row, or a tombstone, with nothing rendered: the defaults, clean
		hs::policy::ZonePolicyInput empty;
		empty.journal_read = empty.table_read = true;
		r = hs::policy::ResolveZoneServerPolicy(empty);
		TEST_ASSERT(r.took && r.clean && r.policy == hs::policy::ServerPolicy{});
		empty.journal         = {true, 2, 0, true};
		empty.told_version    = 2;
		TEST_ASSERT(hs::policy::ResolveZoneServerPolicy(empty).clean);
		// a tombstone (or no row) while the table now holds server keys: not applied yet
		empty.rendered = rendered;
		r              = hs::policy::ResolveZoneServerPolicy(empty);
		TEST_ASSERT(r.took && !r.clean && r.policy == hs::policy::ServerPolicy{});
		// a live row while the table holds none: the keys were removed and not applied
		auto removed     = in;
		removed.rendered = "";
		removed.mode     = ZonePolicyMode::AfterApply;
		TEST_ASSERT(!hs::policy::ResolveZoneServerPolicy(removed).took);

		// a read that failed is a mismatch
		auto failed         = in;
		failed.journal_read = false;
		failed.mode         = ZonePolicyMode::AfterApply;
		TEST_ASSERT(!hs::policy::ResolveZoneServerPolicy(failed).took);
		failed.mode = ZonePolicyMode::Boot;
		r           = hs::policy::ResolveZoneServerPolicy(failed);
		TEST_ASSERT(r.took && !r.clean && r.policy == hs::policy::ServerPolicy{});
	}

	// [login] addresses (world-ha.md section 9, slice W5-8): the list, its limits, its place in the client form.
	void LoginAddressesTest()
	{
		using hs::policy::LoginAddress;
		std::vector<LoginAddress> got;
		std::string               why;
		const auto parse = [&](std::string_view v) { return hs::policy::ParseLoginAddresses(v, got, why); };

		TEST_ASSERT(parse(""));
		TEST_ASSERT(got.empty());
		TEST_ASSERT(parse("login.example.com:5999"));
		TEST_ASSERT(got == (std::vector<LoginAddress>{{"login.example.com", 5999}}));
		TEST_ASSERT(parse("192.0.2.10:5999,192.0.2.10:5997 , [fd00::1]:1, [::ffff:10.0.0.1]:65535, a_b.lan:2"));
		TEST_ASSERT(got == (std::vector<LoginAddress>{
			{"192.0.2.10", 5999}, {"192.0.2.10", 5997}, {"fd00::1", 1}, {"::ffff:10.0.0.1", 65535}, {"a_b.lan", 2}}));
		// the same host on two ports is two servers
		TEST_ASSERT(parse("h:1, h:2"));
		TEST_ASSERT_EQUALS(got.size(), static_cast<size_t>(2));

		// eight at most
		std::string eight, nine;
		for (int i = 1; i <= 9; ++i) {
			(i <= 8 ? eight : nine) += fmt::format("{}h{}:5999", i == 1 || i == 9 ? "" : ", ", i);
		}
		nine = eight + ", " + nine;
		TEST_ASSERT(parse(eight));
		TEST_ASSERT_EQUALS(got.size(), hs::policy::kMaxLoginAddresses);
		TEST_ASSERT(!parse(nine));
		TEST_ASSERT(got.empty());
		TEST_ASSERT(why.find("more than 8") != std::string::npos);

		// refused: each names its entry
		for (const char* bad : {"login.example.com", "h:0", "h:65536", "h:05999", "h:", ":5999", "h:59x9", "h:-1",
				 "h:5999,", ", h:5999", "h:1,,h:2", "fd00::1:5999", "[fd00::1]5999", "[fd00::1]", "[zz::1]:1",
				 "[1]:1", "bad/host:1", "-h:1", "h-:1", "a..b:1", ".a:1", "a.:1", "300.1.1.1:1", "1.2.3:1",
				 "01.2.3.4:1", "h:1, H:1", "h :1", "h: 1"}) {
			if (parse(bad)) {
				std::cerr << "login addresses: accepted [" << bad << "]\n";
			}
			TEST_ASSERT(!parse(bad));
			TEST_ASSERT(got.empty());
			TEST_ASSERT(why.rfind("entry ", 0) == 0 || why.find("more than") != std::string::npos);
		}
		// IPv6 by RFC 4291's text form, compared by value
		for (const char* good : {"[::]:1", "[::1]:1", "[1:2:3:4:5:6:7:8]:1", "[1::8]:1", "[1:2:3:4:5:6:7::]:1",
				 "[::2:3:4:5:6:7:8]:1", "[::ffff:1.2.3.4]:1", "[1:2:3:4:5:6:1.2.3.4]:1", "[FD00::aBc]:1"}) {
			if (!parse(good)) {
				std::cerr << "login addresses: refused [" << good << "]: " << why << "\n";
			}
			TEST_ASSERT(parse(good));
		}
		for (const char* bad : {"[:::::]:1", "[1:2:3:4:5:6:7:8:9]:1", "[::1.2]:1", "[fd00:::1]:1", "[1:2:3:4:5:6:7]:1",
				 "[1::2::3]:1", "[:1::2]:1", "[1::2:]:1", "[12345::1]:1", "[1.2.3.4::1]:1", "[::1.2.3.4.5]:1",
				 "[1:2:3:4:5:6:7:1.2.3.4]:1", "[::1:]:1", "[]:1", "[fd00::1]:5999, [fd00:0::1]:5999",
				 "[FD00::1]:1, [fd00:0:0:0:0:0:0:1]:1", "1.2.3.4:1, [::ffff:1.2.3.4]:1"}) {
			if (parse(bad)) {
				std::cerr << "login addresses: accepted [" << bad << "]\n";
			}
			TEST_ASSERT(!parse(bad));
		}
		TEST_ASSERT(!parse("[fd00::1]:5999, [fd00:0::1]:5999"));
		TEST_ASSERT(why.rfind("entry 2 (\"[fd00:0::1]:5999\"): listed twice", 0) == 0);
		TEST_ASSERT(parse("[fd00::1]:5999, [fd00::1]:5997")); // the same address on two ports is two servers

		TEST_ASSERT(!parse("good:1, bad:0"));
		TEST_ASSERT(why.rfind("entry 2 (\"bad:0\"): ", 0) == 0);
		TEST_ASSERT(!parse(std::string(64, 'a') + ".lan:1")); // a label is at most 63
		TEST_ASSERT(parse(std::string(63, 'a') + ".lan:1"));

		// in the policy: a known key of a known section, judged by the list's rules
		TEST_ASSERT(hs::policy::KnownSection("login"));
		TEST_ASSERT_EQUALS(std::string(hs::policy::KeyKind("login", "addresses")), std::string("login_addresses"));
		TEST_ASSERT(!hs::policy::ServerKey("login", "addresses")); // the client reads it
		hs::policy::Report r;
		TEST_ASSERT(hs::policy::Validate({{"login", "addresses", "a.lan:5999, b.lan:5997"}}, r));
		TEST_ASSERT(r.errors.empty() && r.warnings.empty());
		TEST_ASSERT(hs::policy::Validate({{"login", "addresses", ""}}, r));
		r = {};
		TEST_ASSERT(!hs::policy::Validate({{"login", "addresses", "a.lan:5999, a.lan:5999"}}, r));
		TEST_ASSERT_EQUALS(r.errors.size(), static_cast<size_t>(1));
		TEST_ASSERT(r.errors[0].rfind("login.addresses: entry 2 (\"a.lan:5999\"): listed twice", 0) == 0);
		r = {};
		TEST_ASSERT(hs::policy::Validate({{"login", "other", "x"}}, r));
		TEST_ASSERT_EQUALS(r.warnings.size(), static_cast<size_t>(1)); // an unknown key of a known section warns
		r = {};
		TEST_ASSERT(!hs::policy::Validate({{"login", "addresses", "a.lan:5999; b.lan:5997"}}, r)); // a comment

		// rendered last, after [web], and in the client form
		const auto client = hs::policy::RenderForClient(
			{{"login", "addresses", "a.lan:5999"}, {"web", "allow", "example.com"}, {"zz", "k", "v"}, {"qol", "npc_level", "on"}}
		);
		TEST_ASSERT_EQUALS(
			client,
			std::string("[qol]\nnpc_level = on\n\n[web]\nallow = example.com\n\n[login]\naddresses = a.lan:5999\n\n[zz]\nk = v\n")
		);
		TEST_ASSERT(hs::policy::RenderServer({{"login", "addresses", "a.lan:5999"}}).empty());
		const auto& order = hs::policy::KnownSections();
		TEST_ASSERT(order.back() == "login");
		TEST_ASSERT(order[order.size() - 2] == "web");
	}
};
