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
#include "world_boot.h"

#include "common/content/world_content_service.h"
#include "common/content_audit.h"
#include "common/fellowship_kit_domains.h"
#include "common/hailstone/client_policy_store.h"
#include "common/hs_audit.h"
#include "common/hs_counters.h"
#include "common/quest_data_domain.h"
#include "common/content_build.h"
#include "common/content_registry.h"
#include "common/content_validate.h"
#include "common/database/database_update.h"
#include "common/database/db_grants.h"
#include "common/database/migration_runner.h"
#include "common/hs_release.h"
#include "common/data_bucket.h"
#include "common/database/db_roles.h"
#include "common/emu_constants.h"
#include "common/eqemu_logsys.h"
#include "common/http/httplib.h"
#include "common/http/uri.h"
#include "common/ip_util.h"
#include "common/net/dns.h"
#include "common/path_manager.h"
#include "common/repositories/character_expedition_lockouts_repository.h"
#include "common/repositories/character_task_timers_repository.h"
#include "common/repositories/zone_state_spawns_repository.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "common/zone_store.h"
#include "world/adventure_manager.h"
#include "world/dynamic_zone_manager.h"
#include "world/login_server_list.h"
#include "world/shared_task_manager.h"
#include "world/ucs.h"
#include "world/wguild_mgr.h"
#include "world/world_config.h"
#include "world/world_content_feed.h"
#include "world/world_event_scheduler.h"
#include "world/world_server_cli.h"
#include "world/world_warm.h"
#include "world/worlddb.h"
#include "world/zonelist.h"
#include "world/zoneserver.h"

#include <chrono>
#include <filesystem>

extern WorldConfig Config;

void WorldBoot::RegisterContentDomains()
{
	// Domains beyond the feed's built-in five take part through their handlers (common/content_domains.h).
	if (std::string error; !hs::content::RegisterFellowshipKitDomains(&error)) {
		LogError("Content feed: the fellowship kit domains could not be registered: {}", error);
	}
	if (std::string error; !hs::policy::RegisterDomains(&error)) {
		LogError("Content domain 6 (client policy) not registered: {}", error);
	}
	// Quest data (domain 22, docs/server/quest-data.md section 5): its tables first, outside any transaction.
	// The handler is registered even when they cannot be made: without it an apply would journal every quest as
	// removed; with it a missing table fails the apply's read (a database error), and the feed keeps its version.
	if (std::string error; !hs::quests::data::EnsureQuestDataTables(content_db, error)) {
		LogError("Content domain 22 (quest data): its tables could not be made: content applies fail until they can: {}", error);
	}
	if (std::string error; !hs::quests::data::RegisterQuestDataDomain(&error)) {
		LogError("Content domain 22 (quest data) not registered: {}", error);
	}
	// Every version an apply writes gets its audit row (docs/server/management.md "The audit log", slice M3):
	// common/hs_audit through the registry's audit sink, in the journal's transaction. The table is made here, before
	// the first apply (CREATE TABLE would commit the journal's transaction). If it cannot be made, applies fail
	// with "the audit row could not be written" rather than go unaudited.
	if (std::string error; !hs::audit::EnsureTable(content_db, &error)) {
		LogError("The audit log [{}] could not be made: content applies will fail until it can: {}", hs::audit::kTable, error);
	}
	hs::content::SetAuditSink(hs::content::HsAuditSink());
}

void WorldBoot::CheckLogsGrants()
{
	// The logs grants are a snapshot of kLogs when utils/db/d5_9_grants.sh last ran (hot-patch-ops.md 12.6, 12.9). A
	// build that adds a logs table can make it (CREATE on the schema), but MariaDB gives its creator no privileges on
	// it: say so at boot rather than on the first refused write.
	const auto*        c      = EQEmuConfig::get();
	const std::string& schema = hs::db::Schema(hs::db::Role::Logs);
	if (!hs::db::Split() || schema.empty() || schema == c->DatabaseDB) {
		return;
	}
	namespace g = hs::db::grants;
	g::Privileges p;
	if (std::string error; !g::ReadPrivileges(database, schema, &p, &error)) {
		LogWarning("Logs grants: cannot read the game user's privileges: {}", error);
		return;
	}
	const auto r = g::CheckGame(p);
	if (!r.missing_tables.empty()) {
		LogError("Logs grants: the game user [{}] cannot use [{}] in [{}]: writes there fail until an administrator "
		         "runs utils/db/d5_9_grants.sh again (hot-patch-ops.md 12.9)",
		         c->DatabaseUsername, Strings::Join(r.missing_tables, ", "), schema);
	}
	if (!r.audit_protected) {
		LogWarning("Logs grants: [{}] is not append-only for the game user [{}] (utils/db/d5_9_grants.sh not run yet; "
		           "hot-patch-ops.md 12.6)", g::kAuditTable, c->DatabaseUsername);
	}
	for (const auto& problem : r.problems) {
		LogInfo("Logs grants: {}", problem);
	}
	if (r.problems.empty()) {
		LogInfo("Logs grants: ok (audit log append-only, every logs table usable)");
	}
}

// docs/server/content-registry.md, section 7.4, "Boot, from slice 3c": the boot apply runs first and the registry
// serves the segments of the version it serves (WorldContentFeed::Boot). What world does at boot, for the CLI.
bool WorldBoot::BuildContentRegistry()
{
	RegisterContentDomains();
	if (std::string error; !WorldContentFeed::Boot(error)) {
		LogError("Content registry: {}", error);
		return false;
	}
	return true;
}

void WorldBoot::GMSayHookCallBackProcessWorld(uint16 log_category, const char *func, std::string message)
{
	// we don't want to loop up with chat messages
	if (message.find("OP_SpecialMesg") != std::string::npos) {
		return;
	}

	// Cut messages down to 4000 max to prevent client crash
	if (!message.empty()) {
		message = message.substr(0, 4000);
	}

	// Replace Occurrences of % or MessageStatus will crash
	Strings::FindReplace(message, std::string("%"), std::string("."));

	if (message.find('\n') != std::string::npos) {
		auto message_split = Strings::Split(message, '\n');

		for (size_t iter = 0; iter < message_split.size(); ++iter) {
			ZSList::Instance()->SendEmoteMessage(
				0,
				0,
				AccountStatus::QuestTroupe,
				EQEmuLogSys::Instance()->GetGMSayColorFromCategory(log_category),
				fmt::format(
					" {}{}",
					(iter == 0 ? " ---" : ""),
					message_split[iter]
				).c_str()
			);
		}

		return;
	}

	ZSList::Instance()->SendEmoteMessage(
		0,
		0,
		AccountStatus::QuestTroupe,
		EQEmuLogSys::Instance()->GetGMSayColorFromCategory(log_category),
		"%s",
		fmt::format("[{}] [{}] {}", Logs::LogCategoryName[log_category], func, message).c_str()
	);
}

bool WorldBoot::HandleCommandInput(int argc, char **argv)
{
	// command handler
	if (argc > 1) {
		EQEmuLogSys::Instance()->SilenceConsoleLogging();
		PathManager::Instance()->Init();
		WorldConfig::LoadConfig();
		LoadDatabaseConnections();
		RuleManager::Instance()->LoadRules(&database, "default", false);
		EQEmuLogSys::Instance()->EnableConsoleLogging();
		WorldserverCLI::CommandHandler(argc, argv);
	}

	// database version
	uint32 database_version      = CURRENT_BINARY_DATABASE_VERSION;
	uint32 bots_database_version = RuleB(Bots, Enabled) ? CURRENT_BINARY_BOTS_DATABASE_VERSION : 0;
	if (argc >= 2) {
		if (strcasecmp(argv[1], "db_version") == 0) {
			std::cout << "Binary Database Version: " << database_version << " : " << bots_database_version << std::endl;
			return true;
		}
	}

	// check if we ran a valid command, this whole CLI handler needs to be improved at a later time
	std::string arg1 = argc >= 2 ? argv[1] : "";
	if (argc >= 2 && !Strings::Contains(arg1, ":")) {
		std::cout << "Invalid command, use --help to see available commands" << std::endl;
		return true;
	}

	return false;
}

bool WorldBoot::LoadServerConfig()
{
	LogInfo("Loading server configuration");
	if (!WorldConfig::LoadConfig()) {
		LogError("Loading server configuration failed");
		return false;
	}

	return true;
}


bool WorldBoot::LoadDatabaseConnections()
{
	const auto c = EQEmuConfig::get();

	LogInfo(
		"Connecting to MySQL [{}]@[{}]:[{}]",
		c->DatabaseUsername.c_str(),
		c->DatabaseHost.c_str(),
		c->DatabasePort
	);

	// hailstorm (W5-1b, world-ha.md 3.3, 13): 10 s read and write timeouts, so a hung DB is a failed query rather than
	// a main thread blocked for ever. Liveness only: the leader fence never relies on them. The boot's migrations run
	// on a connection of their own without them (DatabaseLoadRoutines), since a long ALTER may take more than 10 s.
	database.SetOptions(DBcoreOptions::WorldMain());
	if (!database.Connect(
		c->DatabaseHost.c_str(),
		c->DatabaseUsername.c_str(),
		c->DatabasePassword.c_str(),
		c->DatabaseDB.c_str(),
		c->DatabasePort
	)) {
		LogError("Cannot continue without a database connection");

		return false;
	}

	// Multi-tenancy - content database
	if (!c->ContentDbHost.empty()) {
		if (!content_db.Connect(
			c->ContentDbHost.c_str(),
			c->ContentDbUsername.c_str(),
			c->ContentDbPassword.c_str(),
			c->ContentDbName.c_str(),
			c->ContentDbPort,
			"content"
		)) {
			LogError("Cannot continue without a content database connection");
			return false;
		}
	}
	else {
		content_db.SetMySQL(database);

		// when database and content_db share the same underlying mysql connection
		// it needs to be protected by a shared mutex otherwise we produce concurrency issues
		// when database actions are occurring in different threads
		std::shared_ptr<DBcore::Mutex> sharedMutex = std::make_shared<DBcore::Mutex>();
		database.SetMutex(sharedMutex);
		content_db.SetMutex(sharedMutex);
	}

	// A split server (common/database/db_roles.h): each runtime and logs table must be in its schema.
	if (hs::db::Split()) {
		for (const auto role : {hs::db::Role::Runtime, hs::db::Role::Logs}) {
			const std::string& schema = hs::db::Schema(role);
			if (schema.empty()) continue;
			for (const auto& t : hs::db::RoleTables(role)) {
				auto r = database.QueryDatabase(fmt::format(
					"SELECT table_schema FROM information_schema.tables WHERE table_name = '{}' AND table_schema IN ('{}', '{}')",
					t, Strings::Escape(schema), Strings::Escape(c->DatabaseDB)));
				bool in_schema = false, in_player = false;
				for (auto row : r) {
					if (row[0] && schema == row[0]) in_schema = true;
					if (row[0] && c->DatabaseDB == row[0]) in_player = true;
				}
				if (in_player && !in_schema) {
					LogError("[{}] is still in [{}], not [{}]: run `world database:split`", t, c->DatabaseDB, schema);
				}
			}
		}
		LogInfo("Databases split: runtime [{}] logs [{}]", hs::db::Schema(hs::db::Role::Runtime),
		        hs::db::Schema(hs::db::Role::Logs));
	}

	// data buckets split by scope (docs/server/databases.md): global, zone and NPC buckets are runtime state
	// (hot-patch-ops.md 5.4: without the table every bucket read and write would fail, so world does not start)
	if (!DataBucket::PrepareTables(database)) {
		LogError("Cannot continue without runtime_data_buckets");
		return false;
	}

	return true;
}

int get_file_size(const std::string &filename) // path to file
{
	FILE *p_file = NULL;
	p_file = fopen(filename.c_str(), "rb");
	fseek(p_file, 0, SEEK_END);
	int size = ftell(p_file);
	fclose(p_file);
	return size;
}

void WorldBoot::RegisterLoginservers()
{
	const auto c = EQEmuConfig::get();

	if (c->LoginCount == 0) {
		if (c->LoginHost.length()) {
			LoginServerList::Instance()->Add(
				c->LoginHost.c_str(),
				c->LoginPort,
				c->LoginAccount.c_str(),
				c->LoginPassword.c_str(),
				c->LoginLegacy
			);
			LogInfo("Added loginserver [{}]:[{}]", c->LoginHost.c_str(), c->LoginPort);
		}
	}
	else {
		LinkedList<LoginConfig *>         loginlist = c->loginlist;
		LinkedListIterator<LoginConfig *> iterator(loginlist);
		iterator.Reset();
		while (iterator.MoreElements()) {
			if (iterator.GetData()->LoginHost.length()) {
				LoginServerList::Instance()->Add(
					iterator.GetData()->LoginHost.c_str(),
					iterator.GetData()->LoginPort,
					iterator.GetData()->LoginAccount.c_str(),
					iterator.GetData()->LoginPassword.c_str(),
					iterator.GetData()->LoginLegacy
				);

				LogInfo(
					"Added loginserver [{}]:[{}]",
					iterator.GetData()->LoginHost.c_str(),
					iterator.GetData()->LoginPort
				);
			}
			iterator.Advance();
		}
	}
}

bool WorldBoot::DatabaseLoadRoutines(int argc, char **argv)
{
	// logging system init
	auto logging = EQEmuLogSys::Instance()->SetDatabase(&database)
		->SetLogPath(PathManager::Instance()->GetLogPath())
		->LoadLogDatabaseSettings();

	EQEmuLogSys::Instance()->SetDiscordHandler(&WorldBoot::DiscordWebhookMessageHandler);

	const auto c = EQEmuConfig::get();
	// hailstorm (docs/server/hot-patch-ops.md 5.2, slice D5-3a): migrating at boot is hailstorm.json's
	// database.migrate_at_boot (default: server.auto_database_updates). From a release (the cluster layout) world runs
	// only expand entries at boot; a stand-alone server runs them all, as stock.
	auto *rules = RuleManager::Instance();
	rules->LoadRules(&database, "default", false);
	if (c->MigrateAtBoot()) {
		LogInfo("Checking Database Conversions");

		if (!RuleB(Bots, Enabled) && database.DoesTableExist("bot_data")) {
			LogInfo("Bot tables found but rule not enabled, enabling");
			rules->SetRule("Bots:Enabled", "true", &database, true, true);
		}

		// hailstorm (W5-1b): the migrations get a connection without the main connection's 10 s timeouts. With no
		// separate content DB, content_db shares the main handle (and its timeouts), so the migration connection serves
		// both.
		Database migrate_db;
		const bool own = migrate_db.Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB,
			c->DatabasePort, "migrations");
		Database* player_db  = own ? &migrate_db : &database;
		Database* content_mg = c->ContentDbHost.empty() ? player_db : static_cast<Database*>(&content_db);

		DatabaseUpdate::RunOptions o;
		o.cluster = hs::release::ThisRelease().has_value();
		if (o.cluster) {
			o.phases = hs::migrations::Bit(MigrationPhase::Expand);
		}
		DatabaseUpdate update{};
		update.SetDatabase(player_db)
			->SetContentDatabase(content_mg)
			->RunUpdates(o);
	}
	else {
		LogInfo("Not migrating at boot (hailstorm.json database.migrate_at_boot is false)");
	}
	// always on, whatever the settings: a build never runs on a database behind it
	if (DatabaseUpdate::RefuseWhenBehind(database, "world")) {
		return false;
	}

	if (RuleB(Logging, WorldGMSayLogging)) {
		logging->SetGMSayHandler(&WorldBoot::GMSayHookCallBackProcessWorld);
	}

	logging->StartFileLogs();

	LogInfo("Loading variables");
	database.LoadVariables();

	guild_mgr.SetDatabase(&database)->SetContentDatabase(&content_db);

	LogInfo("Purging expired data buckets");
	database.PurgeAllDeletedDataBuckets();

	LogInfo("Loading zones");

	ZoneStore::Instance()->LoadZones(content_db);

	if (ZoneStore::Instance()->GetZones().empty()) {
		LogError("Failed to load zones data, check your schema for possible errors");
		return 1;
	}

	// hailstorm (W5-2, docs/server/world-ha.md 4.4 step 2): raise the group id counter past every group and raid
	// id still in the tables before they are cleared, and make any hs_counters row that is missing.
	{
		hs::counters::DbStore counters(database);
		if (!counters.Seed()) {
			LogError("hs_counters: seeding the counters failed; group ids are taken from the counter as it stands");
		}
	}

	// hailstorm (W5-4b, docs/server/world-ha.md 4.1, 4.3): a warm boot keeps the groups, raids, guild online flags,
	// bazaar listings and merchant stock of a running cluster; what belongs to characters who are not online is
	// cleared later, at the end of the resync wait (world/world_warm.cpp). A cold boot clears as before.
	const bool warm = WorldWarm::DecideAtBoot();
	if (!warm) {
		LogInfo("Clearing groups");
		database.ClearGroup();
		LogInfo("Clearing raids");
		database.ClearRaid();
		database.ClearRaidDetails();
		database.ClearRaidLeader();
		LogInfo("Clearing guild online status");
		database.ClearGuildOnlineStatus();
	}
	LogInfo("Clearing inventory snapshots");
	database.ClearInvSnapshots();
	if (!warm) {
		LogInfo("Clearing trader table details");
		database.ClearTraderDetails();
		database.ClearBuyerDetails();
		LogInfo("Clearing buyer table details");
	}

	if (RuleB(Bots, Enabled)) {
		LogInfo("Clearing [bot_pet_buffs] table of stale entries");
		database.QueryDatabase(
			"DELETE FROM bot_pet_buffs WHERE NOT EXISTS (SELECT * FROM bot_pets WHERE bot_pets.pets_index = bot_pet_buffs.pets_index)"
		);
	}

	guild_mgr.LoadGuilds();
	guild_mgr.LoadTributes();

	//rules:
	{
		if (!RuleManager::Instance()->UpdateOrphanedRules(&database)) {
			LogInfo("Failed to process 'Orphaned Rules' update operation.");
		}

		if (!RuleManager::Instance()->UpdateInjectedRules(&database, "default")) {
			LogInfo("Failed to process 'Injected Rules' for ruleset 'default' update operation.");
		}

		std::string tmp;
		if (database.GetVariable("RuleSet", tmp)) {
			LogInfo("Loading rule set [{}]", tmp.c_str());

			if (!RuleManager::Instance()->LoadRules(&database, tmp, false)) {
				LogInfo("Failed to load ruleset [{}], falling back to defaults", tmp.c_str());
			}
		}
		else {

			if (!RuleManager::Instance()->LoadRules(&database, "default", false)) {
				LogInfo("No rule set configured, using default rules");
			}
		}

		if (!RuleManager::Instance()->RestoreRuleNotes(&database)) {
			LogInfo("Failed to process 'Restore Rule Notes' update operation.");
		}
	}

	EQ::InitializeDynamicLookups();

	if (RuleB(World, ClearTempMerchantlist) && WorldWarm::ClearMerchantTemp()) { // W5-4b: cold, or no zone was running
		LogInfo("Clearing temporary merchant lists");
		database.ClearMerchantTemp();
	}

	LogInfo("Loading EQ time of day");
	TimeOfDay_Struct eqTime{};
	time_t           realtime;
	eqTime = database.LoadTime(realtime);
	ZSList::Instance()->worldclock.SetCurrentEQTimeOfDay(eqTime, realtime);

	LogInfo("Deleted [{}] stale player corpses from database", database.DeleteStalePlayerCorpses());

	LogInfo("Loading adventures");
	if (!AdventureManager::Instance()->LoadAdventureTemplates()) {
		LogInfo("Unable to load adventure templates");
	}

	if (!AdventureManager::Instance()->LoadAdventureEntries()) {
		LogInfo("Unable to load adventure templates");
	}

	AdventureManager::Instance()->LoadLeaderboardInfo();

	LogInfo("Purging expired dynamic zones and members");
	dynamic_zone_manager.PurgeExpiredDynamicZones();

	LogInfo("Purging expired character expedition lockouts");
	CharacterExpeditionLockoutsRepository::DeleteWhere(database, "expire_time <= NOW()");

	LogInfo("Purging expired character task timers");
	CharacterTaskTimersRepository::DeleteWhere(database, "expire_time <= NOW()");

	LogInfo("Purging expired instances");
	database.PurgeExpiredInstances();

	LogInfo("Loading dynamic zones");
	dynamic_zone_manager.LoadTemplates();
	dynamic_zone_manager.CacheAllFromDatabase();

	LogInfo("Loading char create info");
	content_db.LoadCharacterCreateAllocations();
	content_db.LoadCharacterCreateCombos();

	LogInfo("Initializing [EventScheduler]");
	WorldEventScheduler::Instance()->SetDatabase(&database)->LoadScheduledEvents();

	LogInfo("Initializing [WorldContentService]");
	WorldContentService::Instance()->SetDatabase(&database)
		->SetContentDatabase(&content_db)
		->SetExpansionContext()
		->ReloadContentFlags();

	LogInfo("Initializing [SharedTaskManager]");
	SharedTaskManager::Instance()->SetDatabase(&database)
		->SetContentDatabase(&content_db)
		->LoadTaskData()
		->LoadSharedTaskState();

	LogInfo("Purging expired shared tasks");
	SharedTaskManager::Instance()->PurgeExpiredSharedTasks();

	LogInfo("Cleaning up instance corpses");
	database.CleanupInstanceCorpses();

	return true;
}

void WorldBoot::CheckForPossibleConfigurationIssues()
{
	const auto c = EQEmuConfig::get();

	if (c->DisableConfigChecks) {
		LogInfo("Configuration checking [disabled]");
		return;
	}

	const std::string   local_address  = IpUtil::GetLocalIPAddress();
	const std::string   public_address = IpUtil::GetPublicIPAddress();
	const std::string   config_file    = "eqemu_config.json";
	const std::ifstream is_in_docker("/.dockerenv");

	if (local_address.empty() && public_address.empty()) {
		LogInfo("Configuration check, probes failed for local and public address, returning");
		return;
	}

	LogInfo("Checking for possible configuration issues");
	LogInfo("To disable configuration checks, set [server.disable_config_checks] to [true] in [{}]", config_file);

	std::string config_address = c->WorldAddress;
	if (!IpUtil::IsIPAddress(config_address)) {
		config_address = EQ::Net::DNSLookupSync(c->WorldAddress, 9000);
		LogInfo(
			"World config address using DNS [{}] resolves to [{}]",
			c->WorldAddress,
			config_address
		);
	}

	std::cout << std::endl;

	// lan detection
	if (local_address != public_address
		&& IpUtil::IsIpInPrivateRfc1918(local_address)
		&& local_address != c->LocalAddress
		&& !is_in_docker
		) {
		LogWarning("# LAN detection (Configuration)");
		LogWarning("");
		LogWarning("You appear to be on a LAN and your localaddress may not be properly set!");
		LogWarning("This can prevent local clients from properly connecting to your server");
		LogWarning("");
		LogWarning("Docs [https://docs.eqemu.io/server/installation/configure-your-eqemu_config/#world]");
		LogWarning("");
		LogWarning("Config file [{}] path [server.world] variable [localaddress]", config_file);
		LogWarning("");
		LogWarning("Local address (eqemu_config) value [{}] detected value [{}]", c->LocalAddress, local_address);
		std::cout << std::endl;
	}

	// docker configuration
	if (
		(
			(c->LocalAddress.empty() && config_address.empty()) ||
			(config_address != public_address)
		)
		&& is_in_docker
		) {
		LogWarning("# Docker Configuration (Configuration)");
		LogWarning("");
		LogWarning("You appear to running EQEmu in a docker container");
		LogWarning("In order for networking to work properly you will need to properly configure your server");
		LogWarning("");
		LogWarning(
			"If your Docker host is on a [LAN] or behind a NAT / Firewall, your [localaddress] variable under [server.world] will need to");
		LogWarning(
			"be set to your LAN address on the host, not the container address. [address] will need to be your public address");
		LogWarning("");
		LogWarning(
			"If your Docker host is directly on the [public internet], your [localaddress] variable under [server.world] can be set to [127.0.0.1]."
		);
		LogWarning("");
		LogWarning("[address] will need to be your public address");
		LogWarning("");
		LogWarning("Docs [https://docs.eqemu.io/server/installation/configure-your-eqemu_config/#world]");
		LogWarning("");
		LogWarning("Config file [{}] path [server.world] variable(s) [localaddress] [address]", config_file);
		LogWarning("");
		LogWarning("Local address (eqemu_config) value [{}] detected value [{}]", c->LocalAddress, local_address);
		LogWarning(
			"Public address (eqemu_config) value [{}] detected value [{}]",
			config_address,
			public_address
		);
		std::cout << std::endl;
	}

	// docker LAN not set
	if (c->LocalAddress.empty() && is_in_docker) {
		LogWarning("# Docker LAN (Configuration)");
		LogWarning("");
		LogWarning("You appear to running EQEmu in a docker container");
		LogWarning(
			"Your local address does not appear to be set, this may not be an issue if your deployment is not on a LAN"
		);
		LogWarning("");
		LogWarning(
			"If your Docker host is on a [LAN] or behind a NAT / Firewall, your [localaddress] variable under [server.world] will need to");
		LogWarning(
			"be set to your LAN address on the host, not the container address. [address] will need to be your public address");
		LogWarning("");
		LogWarning(
			"If your Docker host is directly on the [public internet], your [localaddress] variable under [server.world] can be set to [127.0.0.1]."
		);
		LogWarning("");
		LogWarning("[address] will need to be your public address");
		LogWarning("");
		LogWarning("Docs [https://docs.eqemu.io/server/installation/configure-your-eqemu_config/#world]");
		LogWarning("");
		LogWarning("Config file [{}] path [server.world] variable(s) [localaddress] [address]", config_file);
		LogWarning("");
		LogWarning("Local address (eqemu_config) value [{}] detected value [{}]", c->LocalAddress, local_address);
		LogWarning(
			"Public address (eqemu_config) value [{}] detected value [{}]",
			config_address,
			public_address
		);
		std::cout << std::endl;
	}

	// public address different from configuration
	if (!config_address.empty() && public_address != config_address) {
		LogWarning("# Public address (Configuration)");
		LogWarning("");
		LogWarning("Your configured public address appears to be different from what's detected!");
		LogWarning("");
		LogWarning("Docs [https://docs.eqemu.io/server/installation/configure-your-eqemu_config/#world]");
		LogWarning("");
		LogWarning("Config file [{}] path [server.world] variable [address]", config_file);
		LogWarning("");
		LogWarning(
			"Public address (eqemu_config) value [{}] detected value [{}]",
			config_address,
			public_address
		);
		std::cout << std::endl;
	}

	// public address set to meta-address
	if (config_address == "0.0.0.0") {
		LogWarning("# Public meta-address (Configuration)");
		LogWarning("");
		LogWarning("Your configured public address is set to a meta-address (0.0.0.0) (all-interfaces)");
		LogWarning(
			"The meta-address may not work properly and it is recommended you configure your public address explicitly");
		LogWarning("");
		LogWarning("Docs [https://docs.eqemu.io/server/installation/configure-your-eqemu_config/#world]");
		LogWarning("");
		LogWarning("Config file [{}] path [server.world] variable [address]", config_file);
		LogWarning("");
		LogWarning(
			"Public address (eqemu_config) value [{}] detected value [{}]",
			config_address,
			public_address
		);
		std::cout << std::endl;
	}

	// local address set to meta-address
	if (c->LocalAddress == "0.0.0.0") {
		LogWarning("# Local meta-address (Configuration)");
		LogWarning("");
		LogWarning("Your configured local address is set to a meta-address (0.0.0.0) (all-interfaces)");
		LogWarning(
			"The meta-address may not work properly and it is recommended you configure your local address explicitly"
		);
		LogWarning("");
		LogWarning("Docs [https://docs.eqemu.io/server/installation/configure-your-eqemu_config/#world]");
		LogWarning("");
		LogWarning("Config file [{}] path [server.world] variable [localaddress]", config_file);
		LogWarning("");
		LogWarning("Local address (eqemu_config) value [{}] detected value [{}]", c->LocalAddress, local_address);
		std::cout << std::endl;
	}

	// ucs (public)
	if (
		(!config_address.empty() && c->GetUCSHost() != config_address)
		) {
		LogWarning("# UCS Address Mailhost (Configuration)");
		LogWarning("");
		LogWarning(
			"UCS (Universal Chat Service) mail or chat appears to use a different address from your main world address"
		);
		LogWarning("This can result in a chat service that doesn't network properly");
		LogWarning("");
		LogWarning("Docs [https://docs.eqemu.io/server/installation/configure-your-eqemu_config/#mailserver]");
		LogWarning("");
		LogWarning(
			"[server.world.address] value [{}] [server.ucs.host] [{}]",
			config_address,
			c->GetUCSHost()
		);
		std::cout << std::endl;
	}
}

void WorldBoot::Shutdown()
{
}

void WorldBoot::SendDiscordMessage(int webhook_id, const std::string &message)
{
	if (UCSConnection::Instance()->IsConnected()) {
		auto pack = new ServerPacket(ServerOP_DiscordWebhookMessage, sizeof(DiscordWebhookMessage_Struct) + 1);
		auto *q   = (DiscordWebhookMessage_Struct *) pack->pBuffer;

		strn0cpy(q->message, message.c_str(), 2000);
		q->webhook_id = webhook_id;

		UCSConnection::Instance()->SendPacket(pack);

		safe_delete(pack);
	}
}

