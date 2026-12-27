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
#ifdef _WIN32
#include <process.h>
#endif

#include "tests/achievements_test.h"
#include "tests/addon_test.h"
#include "tests/atobool_test.h"
#include "tests/secret_packets_test.h"
#include "tests/boot_phase_timer_test.h"
#include "tests/boot_settings_test.h"
#include "tests/buffered_stream_test.h"
#include "tests/relayed_stream_test.h"
#include "tests/host_resume_test.h"
#include "tests/client_policy_test.h"
#include "tests/content_aa_test.h"
#include "tests/content_apply_test.h"
#include "tests/content_feed_test.h"
#include "tests/content_build_test.h"
#include "tests/content_registry_test.h"
#include "tests/content_validate_test.h"
#include "tests/content_segments_test.h"
#include "tests/item_refresh_test.h"
#include "tests/retired_spells_test.h"
#include "tests/buff_spell_lint_test.h"
#include "tests/death_exp_test.h"
#include "tests/lua_client_api_test.h"
#include "tests/content_history_test.h"
#include "tests/content_export_test.h"
#include "tests/data_verification_test.h"
#include "tests/fellowship_kits_test.h"
#include "tests/fixed_memory_test.h"
#include "tests/group_invite_test.h"
#include "tests/guild_invite_test.h"
#include "tests/fixed_memory_variable_test.h"
#include "tests/hailstone_settings_test.h"
#include "tests/hailstone_select_message_test.h"
#include "tests/hailstone_resume_test.h"
#include "tests/hailstone_resume_attach_test.h"
#include "tests/hailstone_resume_move_test.h"
#include "tests/hailstone_resume_metrics_test.h"
#include "tests/hailstone_resume_hello_test.h"
#include "tests/hailstone_resume_offer_test.h"
#include "tests/hailstone_resync_test.h"
#include "tests/server_management_test.h"
#include "tests/barter_protocol_test.h"
#include "tests/quest_npcs_test.h"
#include "tests/zone_links_test.h"
#include "tests/hextoi_32_64_test.h"
#include "tests/hs_audit_test.h"
#include "tests/hs_control_auth_test.h"
#include "tests/hs_control_http_test.h"
#include "tests/hs_control_protocol_test.h"
#include "tests/hs_control_quest_data_test.h"
#include "tests/hs_control_routes_test.h"
#include "tests/hs_control_ws_test.h"
#include "tests/hs_counters_test.h"
#include "tests/hs_cluster_protocol_test.h"
#include "tests/hs_ucs_relay_test.h"
#include "tests/zonelist_owner_test.h"
#include "tests/hs_host_protocol_test.h"
#include "tests/zone_host_list_test.h"
#include "tests/placement_test.h"
#include "tests/host_roll_test.h"
#include "tests/reload_generation_test.h"
#include "tests/zone_host_cluster_test.h"
#include "tests/hs_process_events_test.h"
#include "tests/character_lease_test.h"
#include "tests/database_update_test.h"
#include "tests/engine_ddl_test.h"
#include "tests/hs_content_invalidate_test.h"
#include "tests/ipc_mutex_test.h"
#include "tests/db_roles_test.h"
#include "tests/script_store_test.h"
#include "tests/quest_data_store_test.h"
#include "tests/quest_data_edit_test.h"
#include "tests/event_bus_test.h"
#include "tests/lua_runtime_test.h"
#include "tests/memory_mapped_file_test.h"
#include "tests/perl_regex_test.h"
#include "tests/content_changes_test.h"
#include "tests/policy_changes_test.h"
#include "tests/quest_check_test.h"
#include "tests/quest_git_test.h"
#include "tests/release_manifest_test.h"
#include "tests/servertalk_hello_test.h"
#include "tests/quest_test_runner_test.h"
#include "tests/quest_data_compile_test.h"
#include "tests/quest_data_engine_test.h"
#include "tests/quest_data_zone_test.h"
#include "tests/quest_data_convert_test.h"
#include "tests/skills_util_test.h"
#include "tests/string_util_test.h"
#include "tests/task_state_test.h"
#include "tests/zone_state_format_test.h"
#include "tests/zone_state_delta_test.h"
#include "tests/zone_state_zone_test.h"
#include "tests/zone_state_timer_test.h"
#include "tests/zone_state_clock_lint_test.h"
#include "tests/zone_state_npc_core_test.h"
#include "tests/zone_state_generation_lint_test.h"
#include "tests/zone_state_systems_test.h"
#include "tests/zone_state_quest_timer_test.h"
#include "tests/zone_state_lua_test.h"
#include "tests/zone_state_encounter_test.h"
#include "tests/zone_state_globals_test.h"
#include "tests/zone_state_npc_ai_test.h"
#include "tests/zone_state_companion_test.h"
#include "tests/zone_state_corpse_test.h"
#include "tests/zone_state_player_test.h"
#include "tests/zone_state_client_members_test.h"
#include "tests/hs_named_lock_test.h"
#include "tests/world_leader_test.h"
#include "tests/world_restart_steps_test.h"
#include "tests/hs_node_test.h"
#include "tests/deploy_plan_test.h"
#include "tests/deploy_resume_test.h"
#include "tests/hs_control_backups_test.h"
#include "tests/hs_cutover_test.h"
#include "tests/leader_check_test.h"
#include "tests/rules_any_thread_test.h"
#include "tests/host_shared_test.h"
#include "tests/dbcore_session_test.h"
#include "tests/dbcore_thread_test.h"
#include "tests/db_unit_test.h"
#include "tests/ground_items_test.h"
#include "tests/zone_effects_test.h"
#include "tests/zone_owner_test.h"
#include "tests/zone_takeover_test.h"
#include "tests/crash_ladder_test.h"
#include "tests/zone_move_test.h"
#include "tests/db_timeouts_test.h"
#include "tests/db_unit_fence_test.h"
#include "tests/world_clears_test.h"
#include "tests/db_unit_poison_test.h"
#include "tests/save_policy_test.h"
#include "tests/world_container_test.h"
#include "tests/thread_safety_test.h"
#include "tests/zone_thread_test.h"
#include "tests/zone_watchdog_test.h"
#include "tests/zone_host_test.h"
#include "tests/zone_memory_test.h"
#include "tests/find_path_cull_test.h"
#include "tests/db_grants_test.h"
#include "tests/content_reads_test.h"
#include "tests/event_summary_test.h"
#include "tests/event_loop_teardown_test.h"

#include "common/path_manager.h"
#include "common/platform.h"

#include <fstream>
#include <iostream>
#include <memory>

const EQEmuConfig *Config;

int main(int argc, char** argv)
{
	RegisterExecutablePlatform(ExePlatformClientImport);
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
	PathManager::Instance()->Init();

	auto ConfigLoadResult = EQEmuConfig::LoadConfig();
	Config = EQEmuConfig::get();
	try {
		std::unique_ptr<Test::Output> output(new Test::TextOutput(Test::TextOutput::Verbose));
		Test::Suite                   tests;
		tests.add(new AchievementsTest());
		tests.add(new MemoryMappedFileTest());
		tests.add(new IPCMutexTest());
		tests.add(new FixedMemoryHashTest());
		tests.add(new FixedMemoryVariableHashTest());
		tests.add(new atoboolTest());
		tests.add(new SecretPacketsTest());
		tests.add(new hextoi_32_64_Test());
		tests.add(new StringUtilTest());
		tests.add(new DataVerificationTest());
		tests.add(new SkillsUtilsTest());
		tests.add(new TaskStateTest());
		tests.add(new LuaRuntimeTest());
	tests.add(new EventBusTest());
	tests.add(new BootPhaseTimerTest());
	tests.add(new BufferedStreamTest());
	tests.add(new RelayedStreamTest());
	tests.add(new HostResumeTest());
	tests.add(new DbRolesTest());
	tests.add(new ScriptStoreTest());
	tests.add(new QuestDataStoreTest());
	tests.add(new QuestDataEditTest());
	tests.add(new ContentFeedTest());
	tests.add(new ContentApplyTest());
	tests.add(new ContentRegistryTest());
	tests.add(new FellowshipKitsTest());
	tests.add(new ContentBuildTest());
	tests.add(new ContentValidateTest());
	tests.add(new ContentSegmentsTest());
	tests.add(new ItemRefreshTest());
	tests.add(new ContentAaTest());
	tests.add(new RetiredSpellTest());
	tests.add(new BuffSpellLintTest());
	tests.add(new DeathExpTest());
	tests.add(new LuaClientApiTest());
	tests.add(new ContentHistoryTest());
	tests.add(new ContentExportTest());
	tests.add(new AddonTest());
	tests.add(new GroupInviteTest());
	tests.add(new GuildInviteTest());
	tests.add(new HailstoneSettingsTest());
	tests.add(new HailstoneResumeTest());
	tests.add(new HailstoneResumeHelloTest());
	tests.add(new HailstoneResumeAttachTest());
	tests.add(new HailstoneResumeMoveTest());
	tests.add(new HailstoneResumeMetricsTest());
	tests.add(new HailstoneResumeOfferTest());
	tests.add(new HailstoneResyncTest());
	tests.add(new HailstoneSelectMessageTest());
	tests.add(new ServerManagementTest());
	tests.add(new BarterProtocolTest());
	tests.add(new QuestNpcsTest());
	tests.add(new ZoneLinksTest());
	tests.add(new ClientPolicyTest());
	tests.add(new PerlRegexTest());
	tests.add(new QuestDataCompileTest());
	tests.add(new QuestDataEngineTest());
	tests.add(new QuestDataZoneTest());
	tests.add(new QuestDataConvertTest());
	tests.add(new HsControlHttpTest());
	tests.add(new HsControlAuthTest());
	tests.add(new HsAuditTest());
	tests.add(new HsCountersTest());
	tests.add(new HsClusterProtocolTest());
	tests.add(new HsUcsRelayTest());
	tests.add(new ZonelistOwnerTest());
	tests.add(new HsHostProtocolTest());
	tests.add(new ZoneHostListTest());
	tests.add(new PlacementTest());
	tests.add(new HostRollTest());
	tests.add(new ReloadGenerationTest());
	tests.add(new ZoneHostClusterTest());
	tests.add(new HsProcessEventsTest());
	tests.add(new CharacterLeaseTest());
	tests.add(new HsControlProtocolTest());
	tests.add(new HsControlRoutesTest());
	tests.add(new HsControlQuestDataTest());
	tests.add(new HsControlWsTest());
	tests.add(new HsContentInvalidateTest());
	tests.add(new ContentChangesTest());
	tests.add(new PolicyChangesTest());
	tests.add(new QuestCheckTest());
	tests.add(new QuestGitTest());
	tests.add(new QuestTestRunnerTest());
	tests.add(new BootSettingsTest());
	tests.add(new ZoneStateFormatTest());
	tests.add(new ZoneStateDeltaTest());
	tests.add(new ZoneStateZoneTest());
	tests.add(new ZoneStateTimerTest());
	tests.add(new ZoneStateClockLintTest());
	tests.add(new ZoneStateNpcCoreTest());
	tests.add(new ZoneStateGenerationLintTest());
	tests.add(new ZoneStateSystemsTest());
	tests.add(new ZoneStateQuestTimerTest());
	tests.add(new ZoneStateLuaTest());
	tests.add(new ZoneStateEncounterTest());
	tests.add(new ZoneStateGlobalsTest());
	tests.add(new ZoneStateNpcAiTest());
	tests.add(new ZoneStateCompanionTest());
	tests.add(new ZoneStateCorpseTest());
	tests.add(new ZoneStatePlayerTest());
	tests.add(new ZoneStateClientMembersTest());
	tests.add(new HsNamedLockTest());
	tests.add(new WorldLeaderTest());
	tests.add(new WorldRestartStepsTest());
	tests.add(new HsNodeTest());
	tests.add(new DeployPlanTest());
	tests.add(new DeployResumeTest());
	tests.add(new HsControlBackupsTest());
#ifndef _WIN32
	tests.add(new BackupScriptsTest());
#endif
	tests.add(new HsCutoverTest());
	tests.add(new LeaderCheckTest());
	tests.add(new RulesAnyThreadTest());
	tests.add(new HostSharedTest());
	if (DbcoreSessionTest::Enabled()) { // needs a database: a skipped suite is not added, so never counted as passed
		tests.add(new DbcoreSessionTest());
	}
	tests.add(new DbcoreThreadTest());
	if (DbcoreThreadLiveTest::Enabled()) { // needs a database (utils/hosts/smoke/h5_3c_db_threads.sh)
		tests.add(new DbcoreThreadLiveTest());
	}
	tests.add(new DbUnitTest());
	if (DbUnitLiveTest::Enabled()) { // needs a test schema (utils/cluster/smoke/w5_5b_db_unit.sh)
		tests.add(new DbUnitLiveTest());
	}
	tests.add(new GroundItemsTest());
	if (GroundItemsLiveTest::Enabled()) { // needs a test schema (utils/zone_state/smoke/s5_11_ground_items_db.sh)
		tests.add(new GroundItemsLiveTest());
	}
	tests.add(new ZoneEffectsTest());
	if (ZoneEffectsLiveTest::Enabled()) { // needs a test schema (utils/zone_state/smoke/s5_12_zone_effects_db.sh)
		tests.add(new ZoneEffectsLiveTest());
	}
	tests.add(new ZoneOwnerTest());
	tests.add(new ZoneTakeoverTest());
		tests.add(new crash_ladder_test::CrashLadderTest());
	tests.add(new ZoneMoveTest());
	tests.add(new DbTimeoutsTest());
	if (ZoneOwnerLiveTest::Enabled()) { // needs a test schema (utils/zone_state/smoke/s5_13_owner_db.sh)
		tests.add(new ZoneOwnerLiveTest());
	}
	tests.add(new DbUnitFenceTest());
	tests.add(new SavePolicyTest());
	tests.add(new WorldContainerTest());
	if (DbUnitFenceLiveTest::Enabled()) { // needs a test schema (utils/cluster/smoke/w5_5c_db_fence.sh)
		tests.add(new DbUnitFenceLiveTest());
	}
	tests.add(new WorldClearsTest());
	if (WorldClearsLiveTest::Enabled()) { // needs a test schema (utils/world_ha/smoke/w5_4b_db.sh)
		tests.add(new WorldClearsLiveTest());
	}
	tests.add(new DbUnitPoisonTest());
	tests.add(new ReleaseManifestTest());
	tests.add(new ThreadSafetyTest());
	tests.add(new ZoneThreadTest());
	tests.add(new ZoneWatchdogTest());
	tests.add(new ZoneHostTest());
	tests.add(new ZoneMemoryTest());
	tests.add(new FindPathCullTest());
	tests.add(new EventLoopTeardownTest());
	tests.add(new ServertalkHelloTest());
	tests.add(new DatabaseUpdateTest());
	tests.add(new EngineDdlTest());
	tests.add(new DbGrantsTest());
	tests.add(new ContentReadsTest());
	tests.add(new EventSummaryTest());
		if (argc == 2 && std::string(argv[1]) == "--list-suites") {
			for (const auto* suite : tests.children()) {
				if (!suite->name().empty()) std::cout << "suite " << suite->name() << '\n';
			}
			return 0;
		}
		if (argc == 3 && std::string(argv[1]) == "--suite") {
			bool found = false, passed = true;
			for (auto* suite : tests.children()) {
				if (suite->name() != argv[2]) continue;
				found = true;
				if (!suite->run(*output, true)) passed = false;
			}
			if (!found) {
				std::cerr << "Unknown test suite " << argv[2] << '\n';
				return 2;
			}
			return passed ? 0 : 1;
		}
		if (argc != 1) return 2;
		return tests.run(*output, true) ? 0 : 1;
	}
	catch (std::exception &ex) {
		std::cerr << "Test failure " << ex.what() << std::endl;
		return -1;
	}
	return 0;
}
