#pragma once

// Boot-time settings that live tests rely on (docs/server/content-registry.md, slice 3a, "Wave 2 loose ends"):
// the log settings survive the database backup world takes before its boot migrations (EQEmuLogSys::SaveSettings
// and RestoreSettings, used by DatabaseDumpService::DatabaseDump), and hailstorm.json's test-only
// testing.content_apply_hold_ms.

#include "common/database/db_roles.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "cppunit/cpptest.h"
#include "fmt/format.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

class BootSettingsTest : public Test::Suite {
public:
	BootSettingsTest()
	{
		TEST_ADD(BootSettingsTest::LogSettingsSurviveDefaultsTest);
		TEST_ADD(BootSettingsTest::LogSettingsGuardTest);
		TEST_ADD(BootSettingsTest::TestHoldConfigTest);
	}

private:
	// The backup's old fallback was LoadLogSettingsDefaults, which writes no file: a world that took a backup before
	// its migrations then opened no log file. Saved settings put back give the categories and the file back.
	void LogSettingsSurviveDefaultsTest()
	{
		auto *log  = EQEmuLogSys::Instance();
		const auto before = log->SaveSettings(); // whatever the test binary runs with, put back at the end

		log->LoadLogSettingsDefaults();
		TEST_ASSERT(!log->FileLogsEnabled());
		// as LoadLogDatabaseSettings leaves them for a database with Warning and Info in the file, Info at level 3
		// on the console
		log->log_settings[Logs::Warning].log_to_file = static_cast<uint8>(Logs::General);
		log->log_settings[Logs::Info].log_to_file    = static_cast<uint8>(Logs::General);
		log->log_settings[Logs::Info].log_to_console = static_cast<uint8>(Logs::Detail);
		auto from_db = log->SaveSettings();
		from_db.file_logs_enabled = true;
		log->RestoreSettings(from_db);
		TEST_ASSERT(log->FileLogsEnabled());

		// what the dump does around mysqldump
		const auto saved = log->SaveSettings();
		log->LoadLogSettingsDefaults();
		TEST_ASSERT(!log->FileLogsEnabled());
		TEST_ASSERT_EQUALS(static_cast<int>(log->log_settings[Logs::Warning].log_to_file), 0);
		log->RestoreSettings(saved);

		TEST_ASSERT(log->FileLogsEnabled());
		TEST_ASSERT_EQUALS(static_cast<int>(log->log_settings[Logs::Warning].log_to_file), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(log->log_settings[Logs::Info].log_to_file), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(log->log_settings[Logs::Info].log_to_console), static_cast<int>(Logs::Detail));

		log->RestoreSettings(before);
		TEST_ASSERT(log->FileLogsEnabled() == before.file_logs_enabled);
	}

	// The guard DatabaseDump holds: whatever happens to the settings in its scope (the defaults, as upstream's dump
	// ends, or an early return), the file and its categories come back when it goes, unless it was dismissed (a dump
	// to the console keeps the console silenced) or restored early.
	void LogSettingsGuardTest()
	{
		auto *log  = EQEmuLogSys::Instance();
		const auto before = log->SaveSettings();

		auto with_file = before;
		with_file.file_logs_enabled = true;
		with_file.settings[Logs::Warning].log_to_file = static_cast<uint8>(Logs::General);
		log->RestoreSettings(with_file);

		{
			EQEmuLogSys::SettingsGuard guard(log);
			log->LoadLogSettingsDefaults();
			TEST_ASSERT(!log->FileLogsEnabled());
		}
		TEST_ASSERT(log->FileLogsEnabled());
		TEST_ASSERT_EQUALS(static_cast<int>(log->log_settings[Logs::Warning].log_to_file), 1);

		// an early return out of the guarded scope
		auto dump = [log](bool early) {
			EQEmuLogSys::SettingsGuard guard(log);
			log->LoadLogSettingsDefaults();
			if (early) {
				return;
			}
			guard.Restore();
		};
		dump(true);
		TEST_ASSERT(log->FileLogsEnabled());
		dump(false);
		TEST_ASSERT(log->FileLogsEnabled());

		// restored early: what comes after in the scope stays
		{
			EQEmuLogSys::SettingsGuard guard(log);
			guard.Restore();
			log->log_settings[Logs::Warning].log_to_file = 0;
		}
		TEST_ASSERT_EQUALS(static_cast<int>(log->log_settings[Logs::Warning].log_to_file), 0);

		// dismissed: the settings stay as the scope left them
		log->RestoreSettings(with_file);
		{
			EQEmuLogSys::SettingsGuard guard(log);
			guard.Dismiss();
			log->LoadLogSettingsDefaults();
		}
		TEST_ASSERT(!log->FileLogsEnabled());

		log->RestoreSettings(before);
	}

	struct Config : EQEmuConfig {
		Config() = default;
		void Parse(const std::string& dir) { parse_hailstorm_config(dir); }
	};

	static void Write(const std::string& dir, const std::string& json)
	{
		std::ofstream f(dir + "/hailstorm.json", std::ios::trunc);
		f << json;
	}

	void TestHoldConfigTest()
	{
		namespace fs = std::filesystem;
		// parse_hailstorm_config configures the database roles too: put back what the test binary had
		const std::string runtime = hs::db::Schema(hs::db::Role::Runtime);
		const std::string logs    = hs::db::Schema(hs::db::Role::Logs);

		const auto dir = fs::temp_directory_path() / fmt::format("hs_boot_settings_test_{}",
			std::chrono::steady_clock::now().time_since_epoch().count());
		fs::create_directories(dir);

		{
			Config c; // no file: off
			c.Parse(dir.string());
			TEST_ASSERT(c.TestContentApplyHoldMs == 0);
		}
		{
			Write(dir.string(), R"({"quests": {"source": "files"}})");
			Config c;
			c.Parse(dir.string());
			TEST_ASSERT(c.TestContentApplyHoldMs == 0);
		}
		{
			Write(dir.string(), R"({"testing": {"content_apply_hold_ms": 15000}})");
			Config c;
			c.Parse(dir.string());
			TEST_ASSERT(c.TestContentApplyHoldMs == 15000);
		}
		{
			Write(dir.string(), R"({"testing": {"content_apply_hold_ms": -3}})");
			Config c;
			c.Parse(dir.string());
			TEST_ASSERT(c.TestContentApplyHoldMs == 0);
		}
		// above INT64_MAX: isIntegral would take them and asInt64 throw out of LoadConfig, stopping the process
		for (const char *big : {"10000000000000000000", "1e19", "18446744073709551615"}) {
			Write(dir.string(), fmt::format(R"({{"testing": {{"content_apply_hold_ms": {}}}}})", big));
			Config c;
			bool   threw = false;
			try {
				c.Parse(dir.string());
			}
			catch (...) {
				threw = true;
			}
			TEST_ASSERT(!threw);
			TEST_ASSERT(c.TestContentApplyHoldMs == 0);
		}
		{
			Write(dir.string(), R"({"testing": 5})"); // not an object: ignored
			Config c;
			c.Parse(dir.string());
			TEST_ASSERT(c.TestContentApplyHoldMs == 0);
		}
		{
			Write(dir.string(), R"({"testing": {"content_apply_hold_ms": "15000"}})"); // not a number: ignored
			Config c;
			c.Parse(dir.string());
			TEST_ASSERT(c.TestContentApplyHoldMs == 0);
		}

		fs::remove_all(dir);
		hs::db::Configure(runtime, logs);
	}
};
