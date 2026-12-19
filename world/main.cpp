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
#include "common/content/world_content_service.h"
#include "common/crash.h"
#include "common/eq_packet.h"
#include "common/eq_stream_ident.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/client_policy_store.h"
#include "common/eqtime.h"
#include "common/event/event_loop.h"
#include "common/events/player_event_logs.h"
#include "common/fellowship_kit_domains.h"
#include "common/quest_data_domain.h"
#include "common/guilds.h"
#include "common/ip_util.h"
#include "common/misc.h"
#include "common/net/eqstream.h"
#include "common/patches/patches.h"
#include "common/path_manager.h"
#include "common/platform.h"
#include "common/repositories/character_expedition_lockouts_repository.h"
#include "common/repositories/character_task_timers_repository.h"
#include "common/repositories/petitions_repository.h"
#include "common/rulesys.h"
#include "common/skill_caps.h"
#include "common/timer.h"
#include "common/version.h"
#include "world/achievement_state_update_manager.h"
#include "world/adventure_manager.h"
#include "world/client.h"
#include "world/cliententry.h"
#include "world/clientlist.h"
#include "world/console.h"
#include "world/dynamic_zone_manager.h"
#include "world/lfplist.h"
#include "world/login_server.h"
#include "world/queryserv.h"
#include "world/shared_task_manager.h"
#include "world/trophy_tribute.h"
#include "world/ucs.h"
#include "world/web_interface.h"
#include "world/wguild_mgr.h"
#include "world/world_boot.h"
#include "world/world_content_feed.h"
#include "world/world_control_link.h"
#include "world/world_cluster.h"
#include "world/world_leader.h"
#include "world/world_warm.h"
#include "common/database/database_update.h"
#include "common/content_audit.h"
#include "common/hs_audit.h"
#include "common/hs_ground_items.h"
#include "common/hs_zone_effects.h"
#include "common/hs_world_handover.h"
#include "common/hs_world_warm.h"
#include "common/hs_control_protocol.h"
#include "common/content_build.h"
#include "common/content_registry.h"
#include "world/world_guild_invites.h"
#include "world/world_config.h"
#include "world/world_event_scheduler.h"
#include "world/world_server_cli.h"
#include "world/worlddb.h"
#include "world/zonelist.h"
#include "world/zoneserver.h"
#include "world/zone_host_link.h"

#include "fmt/format.h"
#include <chrono>
#include <csignal>
#include <thread>
#include <cstdlib>
#include <set>
#include <tuple>
#ifdef _WINDOWS
#include <conio.h>
#endif

GroupLFPList        LFPGroupList;
volatile bool       RunLoops   = true;
uint32              numclients = 0;
uint32              numzones   = 0;
AchievementStateUpdateManager achievement_state_update_manager;
const WorldConfig   *Config;

void CatchSignal(int sig_num);

// Recover only checkouts whose owners are absent from
// the World client list on two consecutive passes.
// This also gives zones time to reconnect after a
// World restart without discarding active checkouts.
static void RecoverAbandonedPetitionCheckouts()
{
    using Checkout = std::tuple<
        uint32_t,
        uint32_t,
        std::string,
        int32_t,
        int64_t
    >;

    static std::set<Checkout> previous_candidates;
    std::set<Checkout> current_candidates;

    bool changed = false;

    const auto petitions = PetitionsRepository::GetWhere(
        database, "ischeckedout = 1"
    );

    for (const auto& petition : petitions) {
        auto* guide = petition.lastgm.empty()
            ? nullptr
            : ClientList::Instance()->FindCharacter(
                petition.lastgm.c_str()
            );

        // Preserve connected guides and guides in transit
        // between zones.
        if (guide &&
            guide->Online() >= CLE_Status::Zoning &&
            guide->Admin() >= AccountStatus::QuestTroupe) {
            continue;
        }

        const Checkout candidate = std::make_tuple(
            petition.dib,
            petition.petid,
            petition.lastgm,
            petition.checkouts,
            petition.senttime
        );

        current_candidates.insert(candidate);

        if (!previous_candidates.count(candidate)) {
            continue;
        }

        // Do not release a newer checkout created since
        // the previous observation.
        auto result = database.QueryDatabase(
            fmt::format(
                "UPDATE petitions SET ischeckedout = 0 "
                "WHERE dib = {} AND petid = {} "
                "AND ischeckedout = 1 "
                "AND BINARY lastgm = BINARY '{}' "
                "AND checkouts = {} AND senttime = {}",
                petition.dib,
                petition.petid,
                database.Escape(petition.lastgm),
                petition.checkouts,
                petition.senttime
            )
        );

        if (!result.Success()) {
            LogError(
                "Failed to recover petition [{}]",
                petition.petid
            );
            continue;
        }

        if (result.RowsAffected() == 1) {
            changed = true;

            LogInfo(
                "Recovered abandoned petition checkout [{}]",
                petition.petid
            );
        }
    }

    previous_candidates.swap(current_candidates);

    if (changed) {
        ServerPacket packet(
            ServerOP_Petition,
            sizeof(ServerPetitionUpdate_Struct)
        );

        auto* update =
            reinterpret_cast<ServerPetitionUpdate_Struct*>(
                packet.pBuffer
            );

        *update = {};
        update->status = 0;

        ZSList::Instance()->SendPacket(&packet);
    }
}

// hailstorm (W5-1b): the main connection's id goes in this world's hs_holders row, so a standby that finds this
// leader frozen can KILL it (world-ha.md 3.4).
static void UpdateMainConnectionId()
{
	auto r = database.QueryDatabase("SELECT CONNECTION_ID()");
	if (r.Success() && r.RowCount() == 1) {
		auto row = r.begin();
		if (row[0]) {
			WorldLeader::SetMainConnectionId(std::strtoull(row[0], nullptr, 10));
		}
	}
}

inline void UpdateWindowTitle(std::string new_title)
{
#ifdef _WINDOWS
	SetConsoleTitle(new_title.c_str());
#endif
}


/**
 * World process entrypoint
 *
 * @param argc
 * @param argv
 * @return
 */
int main(int argc, char **argv)
{
	RegisterExecutablePlatform(ExePlatformWorld);
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
	set_exception_handler();

	// hailstorm (W5-4b, world-ha.md 4.1): --cold-start makes this boot cold (hsctl cluster cold-start); it is taken out
	// first, as world's CLI takes any other argument as a command
	const bool cold_start_arg = hs::warm::TakeColdStartArg(argc, argv);
	WorldWarm::SetColdStartArg(cold_start_arg);

	if (WorldBoot::HandleCommandInput(argc, argv)) {
		return 0;
	}

	PathManager::Instance()->Init();

	if (!WorldBoot::LoadServerConfig()) {
		return 0;
	}

	Config = WorldConfig::get();

	LogInfo("CURRENT_VERSION [{}]", CURRENT_VERSION);

	if (signal(SIGINT, CatchSignal) == SIG_ERR) {
		LogError("Could not set signal handler");
		return 1;
	}

	if (signal(SIGTERM, CatchSignal) == SIG_ERR) {
		LogError("Could not set signal handler");
		return 1;
	}

#ifndef WIN32
	if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
		LogError("Could not set signal handler");
		return 1;
	}
#endif

	// hailstorm (W5-1b, docs/server/world-ha.md 3.2): start as a standby. Nothing below this touches shared state,
	// binds a port or connects to a login server until this world holds GET_LOCK('hs_world_leader'). Taking it adds one
	// to hs_counters.world_epoch and kills a same-machine old leader that still runs (11.2).
	// hailstorm (D5-3a with W5-1b, hot-patch-ops.md 5.2): a world that will not migrate at boot checks the database
	// before it waits to lead. Behind it, this build could never run as the leader, so it refuses now (exit 1), on a
	// read-only connection of its own, as the zone, UCS and hs-control do; it does not sit as a standby that would refuse
	// only on taking the lead. A world that migrates at boot checks after its migrations, as the leader.
	if (!EQEmuConfig::get()->MigrateAtBoot()) {
		const auto c = EQEmuConfig::get();
		Database   check_db;
		if (!check_db.Connect(c->DatabaseHost, c->DatabaseUsername, c->DatabasePassword, c->DatabaseDB, c->DatabasePort,
			"boot check")) {
			LogError("Cannot continue without a database connection");
			return 1;
		}
		if (DatabaseUpdate::RefuseWhenBehind(check_db, "world")) {
			return 1;
		}
	}

	if (!WorldLeader::Start()) {
		return 1;
	}
	switch (WorldLeader::WaitForLeadership(RunLoops)) {
		case WorldLeader::Wait::Leader:
			break;
		case WorldLeader::Wait::Stopped:
			LogInfo("Standby stopped before it led");
			WorldLeader::Stop();
			return 0;
		case WorldLeader::Wait::Refused:
			WorldLeader::Stop();
			return 1;
	}

	// 3.2 step 5: the servertalk port before any boot work, so a world that cannot get it leaves having touched
	// nothing. A killed old leader's socket may take a moment to go: retry every 500 ms for up to bind_retry_s.
	{
		const auto& leader = WorldLeader::Settings();
		hs::world_leader::SteadyClock clock;
		const bool free = hs::world_leader::WaitForPort(
			[] { return IpUtil::IsPortInUse(Config->WorldIP, Config->WorldTCPPort); }, clock,
			[](uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); },
			leader.bind_retry_every_ms, leader.bind_retry_s * 1000);
		if (!free) {
			LogError("World port [{}] still in use after [{}] s", Config->WorldTCPPort, leader.bind_retry_s);
			WorldLeader::Fail(fmt::format("world port {} still in use after {} s", Config->WorldTCPPort,
				leader.bind_retry_s));
			WorldLeader::Stop(); // fence off: release the lock and stop the threads before the static destructors
			return 1;            // as before this slice
		}
	}

	WorldBoot::RegisterLoginservers();
	// no database connection, or (hot-patch-ops.md 5.4) an engine table world needs at once is not there
	if (!WorldBoot::LoadDatabaseConnections()) {
		WorldLeader::Stop();
		return 1;
	}
	UpdateMainConnectionId();

	// The content registry (docs/server/content-registry.md, section 7.4): from here on no zone starts on the last
	// boot's "current"; zones wait until this boot's apply has picked (or built) the segments it serves
	// (WorldContentFeed::Boot). After the lock (W5-1b): a standby must not withdraw the leader's version.
	// hailstorm (D5-5, hot-patch-ops.md 4.5 point 5, R-W3): a leader that takes over a running cluster withdraws
	// nothing, as its running and starting zones depend on current.<hash>: after a planned handover (the old leader's
	// hs_counters mark) or by a warm takeover (cluster.warm_boot, zone hosts live). --cold-start and a pending
	// cold-start request from hs-control always withdraw. After the DB connection, which these reads need (nothing
	// between the lock and here touches the registry).
	{
		namespace wh = hs::world_handover;
		wh::BootFacts f;
		auto take   = database.QueryDatabase(wh::TakeSql());
		f.took_mark = take.Success() && take.RowsAffected() > 0;
		if (!take.Success() || !f.took_mark) {
			database.QueryDatabase(wh::ClearSql()); // an older mark is never taken later
		}
		f.cold_arg       = cold_start_arg;
		f.warm_boot_flag = WorldWarm::Enabled();
		const auto count = [](const std::string& sql) -> std::optional<uint64_t> {
			auto r = database.QueryDatabase(sql);
			if (!r.Success() || r.RowCount() != 1) {
				return std::nullopt;
			}
			auto row = r.begin();
			return row[0] ? std::strtoull(row[0], nullptr, 10) : 0;
		};
		const auto pending = count(wh::ColdRequestPendingSql(hs::warm::kColdRequestMaxAgeS));
		f.cold_pending     = pending && *pending > 0;
		if (f.warm_boot_flag) {
			f.live_zone_hosts = count(wh::LiveZoneHostsSql(EQEmuConfig::get()->ClusterLease.holder_dead_s));
		}
		const auto d = wh::DecideWithdraw(f);
		if (!d.withdraw) {
			LogInfo("Content registry: {}; the current version stays", d.reason);
		}
		else {
			LogInfo("Content registry: {}; this boot withdraws the last boot's version", d.reason);
			std::string error;
			// this layout's "current" files only (slice D5-2b): another release's, running beside this one, stays
			const auto mine = [](uint64 build) { return hs::content::LayoutReads(build); };
			if (!hs::content::WithdrawBootVersion(hs::content::Registry::Instance().Root(), mine, error)) {
				LogWarning("Content registry: could not withdraw the last boot's version: {}", error);
			}
		}
	}
	if (!WorldBoot::DatabaseLoadRoutines(argc, argv)) {
		WorldLeader::Stop(); // release the lock and stop the threads before the static destructors run
		return 1;
	}

	// timers
	Timer PurgeInstanceTimer(450000);
	PurgeInstanceTimer.Start(450000);
	Timer ZoneEffectsSweepTimer(hs::zone_effects::kSweepEverySeconds * 1000); // S5-12: hs_zone_effects
	ZoneEffectsSweepTimer.Start(hs::zone_effects::kSweepEverySeconds * 1000);
	Timer EQTimeTimer(60000); // hailstorm (W5-1b, world-ha.md 13): every 60 s, so a takeover loses at most a minute
	EQTimeTimer.Start(60000);
	Timer parcel_prune_timer(86400000);
	parcel_prune_timer.Start(86400000);
	Timer player_event_log_process(1000);
	player_event_log_process.Start(1000);

	// global loads
	ZSList::Instance()->Init();

	std::unique_ptr<EQ::Net::ConsoleServer> console;
	if (Config->TelnetEnabled) {
		LogInfo("Console (TCP) listener started on [{}:{}]", Config->TelnetIP, Config->TelnetTCPPort);
		console = std::make_unique<EQ::Net::ConsoleServer>(Config->TelnetIP, Config->TelnetTCPPort);
		RegisterConsoleFunctions(console);
	}

	WorldContentService::Instance()->SetDatabase(&database)
		->SetContentDatabase(&content_db)
		->SetExpansionContext()
		->ReloadContentFlags();

	SkillCaps::Instance()->SetContentDatabase(&content_db)->LoadSkillCaps();

	// The content feed and the registry (docs/server/content-feed.md; content-registry.md 7.4, slice R3c): edits made
	// to the content tables while the server was down take effect now, and items and spells are served from the
	// segments of the version the boot apply serves (reused when they are published already, else built). World
	// refuses to start when there are none and the tables hold changes that cannot be applied.
	WorldBoot::RegisterContentDomains();
	WorldBoot::CheckLogsGrants();
	WorldControlLink::Start();
	if (std::string error; !WorldContentFeed::Boot(error)) {
		LogError("Content registry: {}", error);
		WorldLeader::Stop();
		return 1;
	}
	// later applies (#content apply, hs-control's publishes) run on the apply worker, so logins never wait for them
	WorldContentFeed::Start();

	std::unique_ptr<EQ::Net::ServertalkServer> server_connection;
	server_connection = std::make_unique<EQ::Net::ServertalkServer>();

	EQ::Net::ServertalkServerOptions server_opts;
	server_opts.port        = Config->WorldTCPPort;
	server_opts.ipv6        = false;
	server_opts.credentials = Config->SharedKey;
	// the servertalk hello (D5-2a) is required of every peer but WebInterface, which may be a stock EQEmu tool
	server_opts.hello_optional = {"WebInterface"};

	server_connection->Listen(server_opts);
	LogInfo("Server (TCP) listener started on port [{}]", Config->WorldTCPPort);
	// hailstorm (W5-9, world-ha.md 10): after a handover or a restart the zones may reach this world before UCS does;
	// what they send for UCS waits for it (up to 10 s) instead of being dropped
	UCSConnection::Instance()->OpenHold();

	server_connection->OnConnectionIdentified(
		"Zone", [&console](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			numzones++;
			ZSList::Instance()->Add(new ZoneServer(connection, console.get()));

			LogInfo(
				"New Zone Server connection from [{}] at [{}:{}] zone_count [{}]",
				connection->Handle()->RemoteIP(),
				connection->Handle()->RemotePort(),
				connection->GetUUID(),
				numzones
			);
		}
	);

	server_connection->OnConnectionRemoved(
		"Zone", [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			numzones--;
			ZSList::Instance()->Remove(connection->GetUUID());

			LogInfo(
				"Removed Zone Server connection from [{}] total zone_count [{}]",
				connection->GetUUID(),
				numzones
			);
		}
	);

	// a zone host's own link (zone-hosts.md 6.1, H5-5c): world boots zones into it; its zones connect as "Zone"
	server_connection->OnConnectionIdentified(
		hs::hosts::kIdentity, [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo(
				"New Zone Host connection from [{}] at [{}:{}]",
				connection->Handle()->RemoteIP(),
				connection->Handle()->RemotePort(),
				connection->GetUUID()
			);
			WorldZoneHosts::Add(connection);
		}
	);

	server_connection->OnConnectionRemoved(
		hs::hosts::kIdentity, [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			WorldZoneHosts::Remove(connection);
		}
	);

	server_connection->OnConnectionIdentified(
		"QueryServ", [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo(
				"New Query Server connection from [{}] at [{}:{}]",
				connection->Handle()->RemoteIP(),
				connection->Handle()->RemotePort(),
				connection->GetUUID());

			QueryServConnection::Instance()->AddConnection(connection);
		}
	);

	server_connection->OnConnectionRemoved(
		"QueryServ", [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo(
				"Removed Query Server connection from [{}]",
				connection->GetUUID()
			);

			QueryServConnection::Instance()->RemoveConnection(connection);
		}
	);

	server_connection->OnConnectionIdentified(
		"UCS", [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo(
				"New UCS Server connection from [{}] at [{}:{}]",
				connection->Handle()->RemoteIP(),
				connection->Handle()->RemotePort(),
				connection->GetUUID()
			);

			UCSConnection::Instance()->SetConnection(connection);

			ZSList::Instance()->UpdateUCSServerAvailable();
		}
	);

	server_connection->OnConnectionRemoved(
		"UCS", [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo("Connection lost from UCS Server [{}]", connection->GetUUID());

			auto ucs_connection = UCSConnection::Instance()->GetConnection();

			if (ucs_connection && ucs_connection->GetUUID() == connection->GetUUID()) {
				LogInfo("Removing currently active UCS connection");
				UCSConnection::Instance()->SetConnection(nullptr);
				ZSList::Instance()->UpdateUCSServerAvailable(false);
			}
		}
	);

	// hs-control (docs/server/management.md, "Talking to world"): at most one; a second replaces the first
	server_connection->OnConnectionIdentified(
		hs::control::protocol::kIdentity, [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo(
				"New hs-control connection from [{}] at [{}:{}]",
				connection->Handle()->RemoteIP(),
				connection->Handle()->RemotePort(),
				connection->GetUUID()
			);
			WorldControlLink::SetConnection(connection);
		}
	);

	server_connection->OnConnectionRemoved(
		hs::control::protocol::kIdentity, [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo("Removed hs-control connection [{}]", connection->GetUUID());
			WorldControlLink::RemoveConnection(connection);
		}
	);

	server_connection->OnConnectionIdentified(
		"WebInterface", [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo(
				"New WebInterface Server connection from [{}] at [{}:{}]",
				connection->Handle()->RemoteIP(),
				connection->Handle()->RemotePort(),
				connection->GetUUID()
			);

			WebInterfaceList::Instance()->AddConnection(connection);
		}
	);

	server_connection->OnConnectionRemoved(
		"WebInterface", [](std::shared_ptr<EQ::Net::ServertalkServerConnection> connection) {
			LogInfo(
				"Removed WebInterface Server connection from [{}]",
				connection->GetUUID()
			);

			WebInterfaceList::Instance()->RemoveConnection(connection);
		}
	);

	WorldBoot::CheckForPossibleConfigurationIssues();

	EQStreamManagerInterfaceOptions opts(9000, false, false);
	opts.reliable_stream_options.resend_delay_ms     = RuleI(Network, ResendDelayBaseMS);
	opts.reliable_stream_options.resend_delay_factor = RuleR(Network, ResendDelayFactor);
	opts.reliable_stream_options.resend_delay_min    = RuleI(Network, ResendDelayMinMS);
	opts.reliable_stream_options.resend_delay_max    = RuleI(Network, ResendDelayMaxMS);
	opts.reliable_stream_options.outgoing_data_rate  = RuleR(Network, ClientDataRate);

	EQ::Net::EQStreamManager eqsm(opts);

	//register all the patches we have avaliable with the stream identifier.
	EQStreamIdentifier stream_identifier;
	RegisterAllPatches(stream_identifier);
	ZSList::Instance()->shutdowntimer = new Timer(60000);
	ZSList::Instance()->shutdowntimer->Disable();
	ZSList::Instance()->reminder = new Timer(20000);
	ZSList::Instance()->reminder->Disable();
	Timer InterserverTimer(INTERSERVER_TIMER); // does MySQL pings and auto-reconnect
	InterserverTimer.Trigger();
	uint8                              ReconnectCounter = 100;
	std::shared_ptr<EQStreamInterface> eqs;
	EQStreamInterface                  *eqsi;

	eqsm.OnNewConnection(
		[&stream_identifier](std::shared_ptr<EQ::Net::EQStream> stream) {
			stream_identifier.AddStream(stream);
			LogInfo(
				"New [EverQuest Client] connection from IP [{}:{}]",
				long2ip(stream->GetRemoteIP()),
				ntohs(stream->GetRemotePort())
			);
		}
	);

	if (PlayerEventLogs::Instance()->LoadDatabaseConnection()) {
		PlayerEventLogs::Instance()->Init();
	}

	Timer petition_recovery_timer(60000);

	auto loop_fn = [&](EQ::Timer* t) {
		// hailstorm (W5-1b, world-ha.md 3.3): a process resumed after a freeze notices the time before it does anything
		if (!WorldLeader::CheckMainLoop()) {
			return;
		}

		Timer::SetCurrentTime();

		// hailstorm (W5-3): a planned handover has begun; this process only sends what is queued and exits
		if (WorldCluster::HandingOver()) {
			return;
		}

		if (!RunLoops) {
			EQ::EventLoop::Get().Shutdown();
			return;
		}

		eqs = nullptr;

		//give the stream identifier a chance to do its work....
		stream_identifier.Process();

		//check the stream identifier for any now-identified streams
		std::string identified_patch;
		while ((eqsi = stream_identifier.PopIdentified(&identified_patch))) {
			//now that we know what patch they are running, start up their client object
			struct in_addr in {};
			in.s_addr = eqsi->GetRemoteIP();
			// hailstorm (client-resume.md 7.1, C5-4a): world registers no resume signature; should one ever be
			// identified here, it is closed before a world Client is made for it
			if (IsResumePatch(identified_patch)) {
				LogInfo(
					"Closed a resume stream [{}] from [{}]:[{}]: resume hellos go to zones, not world",
					identified_patch, inet_ntoa(in), ntohs(eqsi->GetRemotePort())
				);
				eqsi->Close();
				eqsi->ReleaseFromUse();
				delete eqsi;
				continue;
			}
			if (RuleB(World, UseBannedIPsTable)) { //Lieka: Check to see if we have the responsibility for blocking IPs.
				LogInfo("Checking inbound connection [{}] against BannedIPs table", inet_ntoa(in));
				if (!database.CheckBannedIPs(inet_ntoa(in))) { //Lieka: Check inbound IP against banned IP table.
					LogInfo("Connection [{}] PASSED banned IPs check. Processing connection", inet_ntoa(in));
					auto client = new Client(eqsi);
					// @merth: client->zoneattempt=0;
					ClientList::Instance()->Add(client);
				}
				else {
					LogInfo("Connection from [{}] failed banned IPs check. Closing connection", inet_ntoa(in));
					eqsi->Close(); //Lieka: If the inbound IP is on the banned table, close the EQStream.
				}
			}
			if (!RuleB(World, UseBannedIPsTable)) {
				LogInfo(
					"New connection from [{}]:[{}], processing connection",
					inet_ntoa(in),
					ntohs(eqsi->GetRemotePort())
				);
				auto client = new Client(eqsi);
				// @merth: client->zoneattempt=0;
				ClientList::Instance()->Add(client);
			}
		}

		WorldEventScheduler::Instance()->Process(ZSList::Instance());

		ClientList::Instance()->Process();

		if (petition_recovery_timer.Check()) {
			RecoverAbandonedPetitionCheckouts();
		}

		guild_mgr.Process();
		WorldTrophyTribute::Process(); // world/trophy_tribute.cpp
		WorldGuildInvites::Process(); // world/world_guild_invites.cpp
		WorldContentFeed::Process(); // finished content applies (world/world_content_feed.cpp)
		WorldControlLink::Process(); // zones.changed to hs-control (world/world_control_link.cpp)
		WorldCluster::Process(); // the resync wait after a takeover (world/world_cluster.cpp, W5-3)

		if (parcel_prune_timer.Check()) {
			if (RuleB(Parcel, EnableParcelMerchants) && RuleB(Parcel, EnablePruning)) {
				LogTrading(
					"Parcel Prune process running for parcels over <red>[{}] days",
					RuleI(Parcel, ParcelPruneDelay)
				);

				auto out = std::make_unique<ServerPacket>(ServerOP_ParcelPrune);
				ZSList::Instance()->SendPacketToBootedZones(out.get());

				database.PurgeCharacterParcels();
			}
		}

		if (PurgeInstanceTimer.Check()) {
			database.PurgeExpiredInstances();
			database.PurgeAllDeletedDataBuckets();
			CharacterExpeditionLockoutsRepository::DeleteWhere(database, "expire_time <= NOW()");
			CharacterTaskTimersRepository::DeleteWhere(database, "expire_time <= NOW()");
			// S5-11: dropped items decayed a day ago whose zone never loaded them again (a zone or instance that
			// does not boot, the rule turned off); a zone's own load deletes its decayed rows at once
			if (const int64 swept = hs::ground_items::DbSweep(database); swept > 0) {
				LogInfo("Swept [{}] decayed hs_ground_items row(s)", swept);
			}
		}

		// S5-12 (zone-state.md 10.1, world-ha.md R-W2): zone effects older than the crash window plus the oldest kept
		// full copy, every minute in batches until caught up (at most a quarter second of this loop); a zone prunes its
		// own rows below its backup's oldest full (S5-19)
		if (ZoneEffectsSweepTimer.Check()) {
			const uint32 keep = hs::zone_effects::SweepKeepMinutes(
				static_cast<uint32>(std::max(1, RuleI(ZoneState, CrashWindowMinutes))));
			if (const int64 swept = hs::zone_effects::DbSweep(database, keep); swept > 0) {
				LogInfo("Swept [{}] hs_zone_effects row(s) older than [{}] minutes", swept, keep);
			}
		}

		if (EQTimeTimer.Check()) {
			TimeOfDay_Struct tod{};
			ZSList::Instance()->worldclock.GetCurrentEQTimeOfDay(time(nullptr), &tod);
			if (!database.SaveTime(tod.minute, tod.hour, tod.day, tod.month, tod.year)) {
				LogEqTime("Failed to save eqtime");
			}
			else {
				LogEqTimeDetail("EQTime successfully saved - time is now year [{}] month [{}] day [{}] hour [{}] minute [{}]",
					tod.year,
					tod.month,
					tod.day,
					tod.hour - 1,
					tod.minute
				);
			}
		}

		ZSList::Instance()->Process();
		LFPGroupList.Process();
		AdventureManager::Instance()->Process();
		SharedTaskManager::Instance()->Process();
		dynamic_zone_manager.Process();
		achievement_state_update_manager.Process();

		if (!RuleB(Logging, PlayerEventsQSProcess)) {
			if (player_event_log_process.Check()) {
				PlayerEventLogs::Instance()->Process();
			}
		}

		if (InterserverTimer.Check()) {
			InterserverTimer.Start();
			database.ping();
			content_db.ping();
			UpdateMainConnectionId(); // a reconnect gives the main connection a new id (W5-1b)

			std::string window_title = fmt::format(
				"World [{}] Clients [{}]",
				Config->LongName,
				ClientList::Instance()->GetClientCount()
			);
			UpdateWindowTitle(window_title);
		}
	};

	EQ::Timer process_timer(loop_fn);
	process_timer.Start(32, true);

	EQ::EventLoop::Get().Run();

	LogInfo("World main loop completed");
	WorldContentFeed::Stop();
	LogInfo("Shutting down zone connections (if any)");
	ZSList::Instance()->KillAll();
	LogInfo("Zone (TCP) listener stopped");
	LogInfo("Signaling HTTP service to stop");
	EQEmuLogSys::Instance()->CloseFileLogs();

	WorldBoot::Shutdown();
	WorldLeader::Stop();

	return 0;
}

void CatchSignal(int sig_num)
{
	LogInfo("Caught signal [{}]", sig_num);
	RunLoops = false;
}
