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

#include "common/hs_lease.h"
#include <optional>

#include "common/json/json.h"
#include "common/linked_list.h"
#include "common/path_manager.h"

#include "fmt/format.h"
#include <fstream>

struct LoginConfig {
	std::string LoginHost;
	std::string LoginAccount;
	std::string LoginPassword;
	uint16 LoginPort;
	bool LoginLegacy;
};

class EQEmuConfig
{
	public:
		virtual std::string GetByName(const std::string &var_name) const;

		// From <world/>
		std::string ShortName;
		std::string LongName;
		std::string WorldAddress;
		std::string LocalAddress;
		std::string LoginHost;
		std::string LoginAccount;
		std::string LoginPassword;
		uint16 LoginPort;
		bool LoginLegacy;
		uint32 LoginCount;
		LinkedList<LoginConfig*> loginlist;
		bool Locked;
		uint16 WorldTCPPort;
		std::string WorldIP;
		uint16 TelnetTCPPort;
		std::string TelnetIP;
		bool TelnetEnabled;
		int32 MaxClients;
		bool WorldHTTPEnabled;
		uint16 WorldHTTPPort;
		std::string WorldHTTPMimeFile;
		std::string SharedKey;
		bool DisableConfigChecks;

		// From <database/>
		std::string DatabaseHost;
		std::string DatabaseUsername;
		std::string DatabasePassword;
		std::string DatabaseDB;
		std::string DatabaseRuntimeSchema;
		std::string QuestSource; // hailstorm.json quests.source: "files" keeps quests on disk even when the content DB has them
		// hailstorm.json content.export_dir: the content export's own git repository (content:export, Content:AutoExport;
		// docs/server/content-registry.md 12). Empty: "content" beside the quests folder.
		std::string ContentExportDir;
		// hailstorm.json control.secret_key_file (hs-control's key, default hs-control/secret.key): the zones read
		// resume.key beside it (docs/server/client-resume.md 5.3, slice C5-3). Relative to the server folder.
		std::string ControlSecretKeyFile = "hs-control/secret.key";
		// hailstorm.json testing.content_apply_hold_ms: test only, 0 (off) unless set. World's apply worker holds every
		// apply this long (hs::content::Applier::SetTestHold) so a live test can overlap one (login_during_apply.sh).
		int64_t TestContentApplyHoldMs = 0;
		// hailstorm.json world.leader: the world leader lock's settings, as written (hs::world_leader::ParseConfig reads
		// them; docs/server/world-ha.md 2.3, slice W5-1b). Null when the block is missing.
		Json::Value HailstormWorldLeader;
		// hailstorm.json database.content_reads: content_db's reads through a content-only user or a replica (zones;
		// docs/server/hot-patch-ops.md 12.7, slice D5-13; common/database/content_reads.h). Null when missing.
		Json::Value HailstormContentReads;
		// hailstorm.json zone_host.defaults: the zone watchdog's stuck_alert_seconds, stuck_abort_seconds and
		// stuck_db_abort_seconds (hs::watchdog::ParseSettings; zone-hosts.md 4.7, slice H5-4c). Null when missing.
		Json::Value HailstormZoneHostDefaults;
		Json::Value HailstormZoneHosts; // zone_host.hosts (zone-hosts.md 7.3, H5-5a)
		// hailstorm.json cluster: holder heartbeat, lease liveness and zone-in wait (world-ha.md 2.3, slice W5-4a)
		hs::lease::Settings ClusterLease;
		std::string DatabaseLogsSchema;
		uint16 DatabasePort;

		// From <content_database/>
		std::string ContentDbHost;
		std::string ContentDbUsername;
		std::string ContentDbPassword;
		std::string ContentDbName;
		uint16      ContentDbPort;

		// From <qsdatabase> // QueryServ
		std::string QSDatabaseHost;
		std::string QSDatabaseUsername;
		std::string QSDatabasePassword;
		std::string QSDatabaseDB;
		uint16      QSDatabasePort;
		std::string QSHost;
		int         QSPort;

		// From <files/>
		std::string SpellsFile;
		std::string OpCodesFile;
		std::string MailOpCodesFile;
		std::string PluginPlFile;

		// From <directories/>
		std::string MapDir;
		std::string QuestDir;
		std::string PluginDir;
		std::string LuaModuleDir;
		std::string PatchDir;
		std::string OpcodeDir;
		std::string SharedMemDir;
		std::string LogDir;

		// From <launcher/>
		std::string LogPrefix;
		std::string LogSuffix;
		std::string ZoneExe;
		uint32 RestartWait;
		uint32 TerminateWait;
		uint32 InitialBootWait;
		uint32 ZoneBootInterval;

		// From <zones/>
		uint16 ZonePortLow;
		uint16 ZonePortHigh;
		uint8 DefaultStatus;

		bool auto_database_updates;
		// hailstorm.json database.migrate_at_boot (hot-patch-ops.md 5.2, slice D5-3a): whether world runs pending
		// migrations at boot. Unset: server.auto_database_updates, so an upstream config behaves as before. The
		// "database is behind" refusal is not gated by either: every server process makes it.
		std::optional<bool> MigrateAtBootSetting;
		bool MigrateAtBoot() const { return MigrateAtBootSetting.value_or(auto_database_updates); }
		// hailstorm.json deploy.migration_batch_rows: rows per transaction of a batched data migration (default 5000)
		int DeployMigrationBatchRows = 5000;
		// hailstorm.json reload.history (hot-patch-ops.md 9.2, slice D5-8): the reload generations world keeps in the runtime
		// table hs_reload_generations (16 to 100,000; anything else keeps 256)
		int ReloadHistory = 256;

		const std::string &GetUCSHost() const;
		uint16 GetUCSPort() const;

		std::vector<std::string> GetQuestDirectories() const
		{
			return m_quest_directories;
		}

		std::vector<std::string> GetPluginsDirectories() const
		{
			return m_plugin_directories;
		}

		std::vector<std::string> GetLuaModuleDirectories() const
		{
			return m_lua_module_directories;
		}


//	uint16 DynamicCount;

//	map<string,uint16> StaticZones;

	protected:

		std::string m_ucs_host;
		uint16      m_ucs_port;

		static EQEmuConfig *_config;
		Json::Value _root;
		static std::string ConfigFile;

		std::vector<std::string> m_quest_directories = {};
		std::vector<std::string> m_plugin_directories = {};
		std::vector<std::string> m_lua_module_directories = {};

	protected:
		void parse_config();
		// hailstorm.json beside eqemu_config.json: Hailstorm's own settings, in a file Spire does not rewrite
		// (it drops keys it does not know from eqemu_config.json). Its values win over eqemu_config.json's.
		void parse_hailstorm_config(const std::string& dir);

		EQEmuConfig()
		{

		}

	public:
		virtual ~EQEmuConfig() {}

		// Produce a const singleton
		static const EQEmuConfig *get()
		{
			LoadConfig();
			return (_config);
		}

		// Load the config
		static bool LoadConfig(const std::string& path = "")
		{
			if (_config != nullptr) {
				return true;
			}
			_config = new EQEmuConfig;

			return parseFile(path);
		}

		// Load config file and parse data
		static bool parseFile(const std::string& file_path = ".")
		{
			if (_config == nullptr) {
				return LoadConfig(file_path);
			}

			std::string file = fmt::format(
				"{}/{}",
				(file_path.empty() ? PathManager::Instance()->GetServerPath() : file_path),
				EQEmuConfig::ConfigFile
			);

			std::ifstream fconfig(file, std::ifstream::binary);

			try {
				fconfig >> _config->_root;
				_config->parse_config();
			}
			catch (std::exception &) {
				return false;
			}
			_config->parse_hailstorm_config(file_path.empty() ? PathManager::Instance()->GetServerPath() : file_path);
			return true;
		}

		void Dump() const;
		void CheckUcsConfigConversion();
};
