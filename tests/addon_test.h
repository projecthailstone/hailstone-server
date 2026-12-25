#pragma once

// Server add-ons' parts that need no zone: the manifest and its signature, load order, the sandbox and its limits,
// saved data, and the database guard (common/hailstone/addon_manifest.h, zone/addon_sandbox.h, zone/addon_sql.h).

#include "common/hailstone/addon_manifest.h"
#include "common/hailstone/ed25519.h"
#include "cppunit/cpptest.h"
#include "zone/addon_sandbox.h"
#include "zone/addon_sql.h"

#include "lua.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

class AddonTest : public Test::Suite {
public:
	AddonTest()
	{
		TEST_ADD(AddonTest::ManifestTest);
		TEST_ADD(AddonTest::ManifestRefusesTest);
		TEST_ADD(AddonTest::SignatureTest);
		TEST_ADD(AddonTest::LoadPlanTest);
		TEST_ADD(AddonTest::SandboxLibrariesTest);
		TEST_ADD(AddonTest::SandboxRequireTest);
		TEST_ADD(AddonTest::SandboxTimeLimitTest);
		TEST_ADD(AddonTest::SandboxMemoryLimitTest);
		TEST_ADD(AddonTest::SerializeTest);
		TEST_ADD(AddonTest::SqlTest);
	}

private:
	std::string dir_;

	void setup() override
	{
	#ifdef _WIN32
		const auto process_id = _getpid();
	#else
		const auto process_id = ::getpid();
	#endif
		dir_ = (std::filesystem::temp_directory_path() / ("hs_addon_test_" + std::to_string(process_id))).string();
		std::filesystem::create_directories(dir_ + "/lib");
		Write("main.lua", "return 1");
		Write("util.lua", "local M = {} function M.twice(x) return x * 2 end return M");
		Write("lib/deep.lua", "return { name = 'deep', arg = ... }");
		Write("loop.lua", "return require('loop')");
		std::filesystem::create_directories(dir_ + "_outside");
		std::ofstream(dir_ + "_outside/secret.lua") << "return 'secret'";
		std::error_code ec;
		std::filesystem::create_symlink(dir_ + "_outside/secret.lua", dir_ + "/escape.lua", ec);
	}

	void tear_down() override
	{
		std::error_code ec;
		std::filesystem::remove_all(dir_, ec);
		std::filesystem::remove_all(dir_ + "_outside", ec);
	}

	void Write(const std::string& rel, const std::string& text) { std::ofstream(dir_ + "/" + rel) << text; }

	// The sandbox's result of `code`, as a string, or "<error>: why".
	static std::string Eval(hs::AddonSandbox& s, const std::string& code)
	{
		std::string error;
		if (!s.RunString("return tostring(" + code + ")", "=test", 1, &error)) {
			return "<error>: " + error;
		}
		std::string out = lua_tostring(s.L(), -1);
		lua_pop(s.L(), 1);
		return out;
	}

	static std::string Run(hs::AddonSandbox& s, const std::string& code)
	{
		std::string error;
		if (!s.RunString(code, "=test", 0, &error)) {
			return "<error>: " + error;
		}
		return "ok";
	}

	static bool StartsWith(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
	static bool Contains(const std::string& s, const std::string& p) { return s.find(p) != std::string::npos; }

	void ManifestTest()
	{
		std::string error;
		auto m = hailstone::parse_server_addon_manifest(
			"hailstone-addon 1\n"
			"# a comment\n"
			"name quest-log\n"
			"kind server\n"
			"version 1.3.0\n"
			"api 1\n"
			"min_server 1.0\n"
			"main src/main.lua\n"
			"author Someone Else\n"
			"description Keeps a quest log.\n"
			"caps read, events,act db\n"
			"requires bankcore 1.2.0\n"
			"wants mapmarks owner/mapmarks\n"
			"setting greeting string Hello there\n"
			"setting max_entries int 50 How many it keeps\n"
			"setting enabled bool yes\n"
			"package any 100 0000000000000000000000000000000000000000000000000000000000000000 x.zip\n"
			"future_record anything\n",
			&error);
		TEST_ASSERT_MSG(m.has_value(), error.c_str());
		if (!m) return;
		TEST_ASSERT_EQUALS(std::string("quest-log"), m->name);
		TEST_ASSERT_EQUALS(std::string("1.3.0"), m->version_text);
		TEST_ASSERT_EQUALS(std::string("src/main.lua"), m->main);
		TEST_ASSERT_EQUALS(std::string("Someone Else"), m->author);
		TEST_ASSERT_EQUALS(4, static_cast<int>(m->caps.size()));
		TEST_ASSERT(m->HasCap("db") && m->HasCap("act") && !m->HasCap("admin"));
		TEST_ASSERT_EQUALS(2, static_cast<int>(m->dependencies.size()));
		TEST_ASSERT(m->dependencies[0].required && m->dependencies[0].min_version.has_value());
		TEST_ASSERT(!m->dependencies[1].required && !m->dependencies[1].min_version.has_value());
		TEST_ASSERT_EQUALS(3, static_cast<int>(m->settings.size()));
		TEST_ASSERT_EQUALS(std::string("Hello there"), m->Setting("greeting")->default_value);
		TEST_ASSERT_EQUALS(std::string("50"), m->Setting("max_entries")->default_value);
		TEST_ASSERT_EQUALS(std::string("How many it keeps"), m->Setting("max_entries")->description);
		TEST_ASSERT_EQUALS(std::string("true"), m->Setting("enabled")->default_value);
		TEST_ASSERT(!m->key.has_value());

		std::string normal;
		TEST_ASSERT(hailstone::addon_setting_value_ok(hailstone::AddonSettingType::Number, "2.5", &normal));
		TEST_ASSERT(!hailstone::addon_setting_value_ok(hailstone::AddonSettingType::Int, "2.5"));
		TEST_ASSERT(!hailstone::addon_setting_value_ok(hailstone::AddonSettingType::Bool, "maybe"));
	}

	void ManifestRefusesTest()
	{
		auto refuses = [](const std::string& text, const std::string& because) {
			std::string error;
			auto m = hailstone::parse_server_addon_manifest(text, &error);
			return !m && Contains(error, because);
		};
		const std::string head = "hailstone-addon 1\nname a\nversion 1\ncaps read\n";
		TEST_ASSERT(refuses(head, "no kind"));
		TEST_ASSERT(refuses(head + "kind script\n", "not a server add-on"));
		TEST_ASSERT(refuses(head + "kind server\ncaps act\n", "repeats caps"));
		TEST_ASSERT(refuses("hailstone-addon 1\nname a\nkind server\nversion 1\ncaps fly\n", "no server add-on capability"));
		TEST_ASSERT(refuses("hailstone-addon 2\n", "newer"));
		TEST_ASSERT(refuses("hailstone-addon 1\nname a/b\n", "bad name"));
		TEST_ASSERT(refuses(head + "kind server\nmain ../x.lua\n", "bad main"));
		TEST_ASSERT(refuses(head + "kind server\nrequires a\n", "names itself"));
		TEST_ASSERT(refuses(head + "kind server\nsetting x int lots\n", "bad default"));
		TEST_ASSERT(refuses(head + "kind server\nsignature " + std::string(128, '0') + "\n", "does not give its key"));
		TEST_ASSERT(refuses("hailstone-addon 1\nname a\nkind server\ncaps read\n", "no version"));
	}

	void SignatureTest()
	{
		std::array<std::uint8_t, 32> seed{};
		for (int i = 0; i < 32; ++i) seed[i] = static_cast<std::uint8_t>(i * 7 + 1);
		hailstone::Ed25519SecretKey secret{};
		hailstone::Ed25519PublicKey pub{};
		hailstone::ed25519_key_pair(seed, secret, pub);
		std::string body = "hailstone-addon 1\nname signed\nkind server\nversion 2.0.0\ncaps events\nkey " +
		                   hailstone::hex_encode(pub) + "\n";
		auto sig = hailstone::ed25519_sign(secret, body);
		std::string text = body + "signature " + hailstone::hex_encode(sig) + "\n";
		std::string error;
		auto m = hailstone::parse_server_addon_manifest(text, &error);
		TEST_ASSERT_MSG(m.has_value(), error.c_str());
		TEST_ASSERT(m && m->key.has_value() && *m->key == pub);

		std::string tampered = text;
		tampered.replace(tampered.find("2.0.0"), 5, "2.0.1");
		TEST_ASSERT(!hailstone::parse_server_addon_manifest(tampered, &error));
		TEST_ASSERT(Contains(error, "does not match"));
		TEST_ASSERT(!hailstone::parse_server_addon_manifest(text + "name extra\n", &error));
		TEST_ASSERT(Contains(error, "after its signature"));
	}

	static hailstone::ServerAddonManifest M(const std::string& name, const std::string& version,
	                                        std::vector<hailstone::AddonDependency> deps = {})
	{
		hailstone::ServerAddonManifest m;
		m.name         = name;
		m.version      = *hailstone::parse_addon_version(version);
		m.version_text = version;
		m.dependencies = std::move(deps);
		return m;
	}

	static hailstone::AddonDependency Dep(const std::string& name, bool required, const std::string& min = "")
	{
		hailstone::AddonDependency d;
		d.name     = name;
		d.required = required;
		if (!min.empty()) {
			d.min_version      = hailstone::parse_addon_version(min);
			d.min_version_text = min;
		}
		return d;
	}

	void LoadPlanTest()
	{
		auto plan = hailstone::plan_addon_load({
			M("zeta", "1.0"),
			M("app", "1.0", {Dep("core", true, "1.2"), Dep("extras", false)}),
			M("core", "1.5"),
			M("extras", "1.0", {Dep("core", true)}),
			M("old", "1.0", {Dep("core", true, "2.0")}),
			M("needs_old", "1.0", {Dep("old", true)}),
			M("lost", "1.0", {Dep("nowhere", true)}),
			M("cyc_a", "1.0", {Dep("cyc_b", true)}),
			M("cyc_b", "1.0", {Dep("cyc_a", true)}),
			M("want_a", "1.0", {Dep("want_b", false)}),
			M("want_b", "1.0", {Dep("want_a", false)}),
		});
		std::string order;
		for (const auto& n : plan.order) order += n + " ";
		TEST_ASSERT_EQUALS(std::string("core extras app zeta want_a want_b "), order);
		TEST_ASSERT(Contains(plan.refused["old"], "2.0 or later"));
		TEST_ASSERT(Contains(plan.refused["needs_old"], "cannot load"));
		TEST_ASSERT(Contains(plan.refused["lost"], "not installed"));
		TEST_ASSERT(Contains(plan.refused["cyc_a"], "cycle"));
		TEST_ASSERT(Contains(plan.refused["cyc_b"], "cycle"));
	}

	void SandboxLibrariesTest()
	{
		hs::AddonSandbox s("t", dir_, {});
		TEST_ASSERT(s.Ok());
		TEST_ASSERT_EQUALS(std::string("nil"), Eval(s, "io"));
		TEST_ASSERT_EQUALS(std::string("nil"), Eval(s, "os"));
		TEST_ASSERT_EQUALS(std::string("nil"), Eval(s, "debug"));
		TEST_ASSERT_EQUALS(std::string("nil"), Eval(s, "package"));
		TEST_ASSERT_EQUALS(std::string("nil"), Eval(s, "dofile"));
		TEST_ASSERT_EQUALS(std::string("nil"), Eval(s, "loadfile"));
		TEST_ASSERT_EQUALS(std::string("nil"), Eval(s, "string.dump"));
		TEST_ASSERT_EQUALS(std::string("6"), Eval(s, "string.len('abc') + #utf8.char(72, 105) + math.floor(1.5)"));
		TEST_ASSERT_EQUALS(std::string("7"), Eval(s, "load('return 7')()"));
		// Binary chunks are refused even when asked for.
		TEST_ASSERT(Contains(Eval(s, "select(2, load('\\27Lua', 'x', 'b'))"), "binary"));
		TEST_ASSERT(Contains(Run(s, "collectgarbage('stop')"), "not available"));
		std::string printed;
		s.SetPrint([&](const std::string& line) { printed = line; });
		Run(s, "print('a', 1, true)");
		TEST_ASSERT_EQUALS(std::string("a\t1\ttrue"), printed);
	}

	void SandboxRequireTest()
	{
		hs::AddonSandbox s("t", dir_, {});
		TEST_ASSERT_EQUALS(std::string("10"), Eval(s, "require('util').twice(5)"));
		TEST_ASSERT_EQUALS(std::string("true"), Eval(s, "require('util') == require('util')"));
		TEST_ASSERT_EQUALS(std::string("deep lib.deep"), Eval(s, "require('lib.deep').name .. ' ' .. require('lib.deep').arg"));
		TEST_ASSERT(Contains(Eval(s, "pcall(require, '../secret')"), "false"));
		TEST_ASSERT(Contains(Run(s, "require('../secret')"), "not a module name"));
		TEST_ASSERT(Contains(Run(s, "require('missing')"), "no file"));
		TEST_ASSERT(Contains(Run(s, "require('escape')"), "not in the add-on's folder"));
		TEST_ASSERT(Contains(Run(s, "require('loop')"), "requires itself"));
		std::string error;
		const bool loaded = s.RunFile("main.lua", 1, &error);
		TEST_ASSERT_MSG(loaded, error.c_str());
		if (loaded) lua_pop(s.L(), 1);
		TEST_ASSERT(!s.RunFile("../x.lua", 0, &error));
	}

	void SandboxTimeLimitTest()
	{
		hs::SandboxLimits limits;
		limits.call_ms = 30;
		hs::AddonSandbox s("slow", dir_, limits);
		TEST_ASSERT_EQUALS(std::string("ok"), Run(s, "local x = 0 for i = 1, 1000 do x = x + i end"));
		TEST_ASSERT(!s.Fatal());
		// A pcall inside does not save it.
		std::string r = Run(s, "pcall(function() while true do end end) while true do end");
		TEST_ASSERT(Contains(r, "ran longer than 30 ms"));
		TEST_ASSERT(s.Fatal());
		TEST_ASSERT(Contains(Run(s, "return 1"), "ran longer"));

		// A long pattern match is held to the time as well (the vendored Lua's match check).
		hs::AddonSandbox m("matcher", dir_, limits);
		// One find, one C call: 2^28 backtracking steps with no instruction for the count hook to see.
		std::string mr = Run(m, "local s = string.rep('a', 28) return s:find(string.rep('a?', 28) .. string.rep('a', 28))");
		TEST_ASSERT(Contains(mr, "ran longer"));
		TEST_ASSERT(m.Fatal());
	}

	void SandboxMemoryLimitTest()
	{
		hs::SandboxLimits limits;
		limits.memory_bytes = 8u << 20;
		limits.call_ms      = 10000; // the memory limit, not the time, must stop it (a loaded machine is slow)
		hs::AddonSandbox s("big", dir_, limits);
		std::string r = Run(s, "local t = {} pcall(function() for i = 1, 1e9 do t[i] = string.rep('x', 1000) .. i end end)");
		TEST_ASSERT(s.Fatal());
		TEST_ASSERT(Contains(s.FatalReason(), "memory limit"));
		TEST_ASSERT(s.MemoryUsed() <= limits.memory_bytes);
	}

	void SerializeTest()
	{
		hs::AddonSandbox s("t", dir_, {});
		lua_State* L = s.L();
		std::string error;
		TEST_ASSERT(s.RunString("return { n = 1, f = 2.5, s = 'x\\0y', b = false, list = {1, 2, 3}, [7] = 'seven', nested = { deeper = { ok = true } } }", "=t", 1, &error));
		std::string bytes;
		TEST_ASSERT(hs::SerializeValue(L, -1, bytes, &error, "state"));
		lua_pop(L, 1);
		TEST_ASSERT(hs::DeserializeValue(L, bytes, &error));
		lua_setglobal(L, "copy");
		TEST_ASSERT_EQUALS(std::string("1 2.5 3 false 3 seven true"), Eval(s, "copy.n .. ' ' .. copy.f .. ' ' .. #copy.s .. ' ' .. tostring(copy.b) .. ' ' .. #copy.list .. ' ' .. copy[7] .. ' ' .. tostring(copy.nested.deeper.ok)"));
		TEST_ASSERT_EQUALS(std::string("integer"), Eval(s, "math.type(copy.n)"));

		auto refuses = [&](const std::string& code, const std::string& because) {
			std::string e;
			if (!s.RunString("return " + code, "=t", 1, &e)) return false;
			std::string b;
			bool ok = hs::SerializeValue(L, -1, b, &e, "state");
			lua_pop(L, 1);
			return !ok && Contains(e, because);
		};
		TEST_ASSERT(refuses("{ timer = function() end }", "state.timer is a function"));
		TEST_ASSERT(refuses("{ co = coroutine.create(function() end) }", "state.co is a thread"));
		TEST_ASSERT(refuses("(function() local t = {} t.self = t return t end)()", "elsewhere"));
		TEST_ASSERT(refuses("setmetatable({}, {})", "metatable"));
		TEST_ASSERT(!hs::DeserializeValue(L, "T\x05", &error));
		TEST_ASSERT(!hs::DeserializeValue(L, bytes + "x", &error));
	}

	void SqlTest()
	{
		const std::string p = hs::AddonTablePrefix("quest-log");
		TEST_ASSERT_EQUALS(std::string("addon_quest_log_"), p);
		std::string out, why;
		TEST_ASSERT(hs::ExpandAddonTables("SELECT * FROM {entries} WHERE note = '{not}'", p, out, &why));
		TEST_ASSERT_EQUALS(std::string("SELECT * FROM addon_quest_log_entries WHERE note = '{not}'"), out);
		TEST_ASSERT(!hs::ExpandAddonTables("SELECT * FROM {Bad Name}", p, out, &why));

		auto ok = [&](const std::string& sql) {
			std::string w;
			bool r = hs::AddonSqlAllowed(sql, p, &w);
			if (!r) std::fprintf(stderr, "refused: %s (%s)\n", sql.c_str(), w.c_str());
			return r;
		};
		auto no = [&](const std::string& sql) {
			std::string w;
			return !hs::AddonSqlAllowed(sql, p, &w);
		};
		TEST_ASSERT(ok("CREATE TABLE IF NOT EXISTS addon_quest_log_entries (id INT PRIMARY KEY, note TEXT)"));
		TEST_ASSERT(ok("SELECT e.id, n.note FROM addon_quest_log_entries e JOIN addon_quest_log_notes AS n ON n.id = e.id WHERE e.id = ?"));
		TEST_ASSERT(ok("SELECT * FROM addon_quest_log_a, addon_quest_log_b b WHERE a.x = b.x"));
		TEST_ASSERT(ok("INSERT INTO addon_quest_log_entries (id, note) VALUES (?, 'it''s; fine') ON DUPLICATE KEY UPDATE note = VALUES(note);"));
		TEST_ASSERT(ok("UPDATE addon_quest_log_entries SET note = 'x' WHERE id IN (SELECT id FROM addon_quest_log_old)"));
		TEST_ASSERT(ok("DELETE FROM addon_quest_log_entries WHERE id = 3"));
		TEST_ASSERT(ok("CREATE INDEX by_note ON addon_quest_log_entries (note)"));
		TEST_ASSERT(ok("ALTER TABLE addon_quest_log_entries ADD COLUMN seen INT"));
		TEST_ASSERT(ok("DROP TABLE IF EXISTS addon_quest_log_entries"));

		TEST_ASSERT(no("SELECT * FROM character_data"));
		TEST_ASSERT(no("SELECT * FROM addon_quest_log_entries, account"));
		TEST_ASSERT(no("SELECT * FROM addon_quest_log_entries WHERE id IN (SELECT id FROM account)"));
		TEST_ASSERT(no("SELECT * FROM addon_quest_log_entries JOIN character_data c ON c.id = 1"));
		TEST_ASSERT(no("SELECT * FROM other_db.addon_quest_log_entries"));
		TEST_ASSERT(no("SELECT * FROM addon_quest_log_entries; DROP TABLE account"));
		TEST_ASSERT(no("SELECT * FROM addon_quest_log_entries -- x"));
		TEST_ASSERT(no("SELECT * FROM addon_quest_log_entries /* x */"));
		TEST_ASSERT(no("SELECT * FROM addon_other_entries"));
		TEST_ASSERT(no("SELECT * INTO OUTFILE '/tmp/x' FROM addon_quest_log_entries"));
		TEST_ASSERT(no("SELECT LOAD_FILE('/etc/passwd')"));
		TEST_ASSERT(no("SELECT * FROM information_schema.tables"));
		TEST_ASSERT(no("UPDATE account SET status = 255"));
		TEST_ASSERT(no("UPDATE addon_quest_log_a, account SET status = 255"));
		TEST_ASSERT(no("DELETE FROM addon_quest_log_a USING addon_quest_log_a, account"));
		TEST_ASSERT(no("INSERT INTO account (id) VALUES (1)"));
		TEST_ASSERT(no("REPLACE INTO `account` VALUES (1)"));
		TEST_ASSERT(no("CREATE TABLE addon_quest_log_x (id INT, FOREIGN KEY (id) REFERENCES account(id))"));
		TEST_ASSERT(no("TRUNCATE addon_quest_log_entries"));
		TEST_ASSERT(no("SET @a = 1"));
		TEST_ASSERT(no("GRANT ALL ON *.* TO x"));
		TEST_ASSERT(no("SHOW TABLES"));
		TEST_ASSERT(no("SELECT SLEEP(10)"));
		TEST_ASSERT(no("CREATE VIEW addon_quest_log_v AS SELECT * FROM account"));
		TEST_ASSERT(no("SELECT * FROM addon_quest_log_entries WHERE x = @@version"));
	}
};
