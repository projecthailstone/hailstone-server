add_subdirectory(cppunit)

set(tests_sources
	main.cpp
	../zone/aa_build.cpp
	../zone/lua_bit.cpp
	../zone/lua_compat.cpp
	../zone/lua_regex.cpp
	../zone/quest_data.cpp
	../zone/event_bus.cpp
	../zone/event_names.cpp
	../zone/addon_sandbox.cpp
	../zone/addon_sql.cpp
	../zone/zone_thread.cpp
	../zone/zone_thread_runner.cpp
	../zone/zone_host.cpp
	../zone/zone_host_cluster.cpp
	../zone/raycast_mesh.cpp
	../zone/zone_state_lua_capture.cpp
)

set(tests_headers
	addon_test.h
	achievements_test.h
	atobool_test.h
	boot_phase_timer_test.h
	boot_settings_test.h
	buffered_stream_test.h
	host_resume_test.h
	relayed_stream_test.h
	client_policy_test.h
	content_aa_test.h
	content_apply_test.h
	content_changes_test.h
	policy_changes_test.h
	content_feed_test.h
	content_build_test.h
	content_registry_test.h
	content_validate_test.h
	content_segments_test.h
	item_refresh_test.h
	retired_spells_test.h
	buff_spell_lint_test.h
	death_exp_test.h
	lua_client_api_test.h
	content_history_test.h
	content_export_test.h
	data_verification_test.h
	db_roles_test.h
	db_unit_test.h
	dbcore_thread_test.h
	db_unit_fence_test.h
	world_clears_test.h
	db_unit_poison_test.h
	save_policy_test.h
	world_container_test.h
	script_store_test.h
	secret_packets_test.h
	server_management_test.h
	barter_protocol_test.h
	quest_data_store_test.h
	quest_data_edit_test.h
	event_bus_test.h
	fellowship_kits_test.h
	fixed_memory_test.h
	fixed_memory_variable_test.h
	group_invite_test.h
	guild_invite_test.h
	hailstone_settings_test.h
	hailstone_resume_test.h
	hailstone_resume_attach_test.h
	hailstone_resume_hello_test.h
	hailstone_resume_move_test.h
	hailstone_resume_metrics_test.h
	hailstone_resume_offer_test.h
	hailstone_resync_test.h
	hailstone_select_message_test.h
	quest_npcs_test.h
	zone_links_test.h
	hextoi_32_64_test.h
	hs_audit_test.h
	hs_control_auth_test.h
	hs_counters_test.h
	hs_cluster_protocol_test.h
	hs_ucs_relay_test.h
	hs_host_protocol_test.h
	zone_host_list_test.h
	placement_test.h
	host_roll_test.h
	reload_generation_test.h
	zone_host_cluster_test.h
	hs_process_events_test.h
	zonelist_owner_test.h
	character_lease_test.h
	ground_items_test.h
	zone_effects_test.h
	zone_owner_test.h
	zone_takeover_test.h
	crash_ladder_test.h
	zone_move_test.h
	db_timeouts_test.h
	database_update_test.h
	engine_ddl_test.h
	db_grants_test.h
	content_reads_test.h
	event_summary_test.h
	hs_control_http_test.h
	hs_control_protocol_test.h
	hs_control_quest_data_test.h
	hs_control_routes_test.h
	hs_control_ws_test.h
	hs_content_invalidate_test.h
	ipc_mutex_test.h
	lua_runtime_test.h
	memory_mapped_file_test.h
	perl_regex_test.h
	quest_check_test.h
	release_manifest_test.h
	servertalk_hello_test.h
	quest_git_test.h
	quest_test_runner_test.h
	quest_data_compile_test.h
	quest_data_engine_test.h
	quest_data_zone_test.h
	quest_data_convert_test.h
	string_util_test.h
	skills_util_test.h
	task_state_test.h
	thread_safety_test.h
	zone_thread_test.h
	zone_watchdog_test.h
	zone_host_test.h
	zone_memory_test.h
	find_path_cull_test.h
	event_loop_teardown_test.h
	zone_state_format_test.h
	zone_state_delta_test.h
	zone_state_zone_test.h
	zone_state_timer_test.h
	zone_state_clock_lint_test.h
	zone_state_npc_core_test.h
	zone_state_generation_lint_test.h
	zone_state_systems_test.h
	zone_state_quest_timer_test.h
	zone_state_lua_test.h
	zone_state_encounter_test.h
	zone_state_globals_test.h
	zone_state_npc_ai_test.h
	zone_state_companion_test.h
	zone_state_corpse_test.h
	zone_state_player_test.h
	zone_state_client_members_test.h
	hs_named_lock_test.h
	hs_node_test.h
	deploy_plan_test.h
	deploy_resume_test.h
	hs_control_backups_test.h
	hs_cutover_test.h
	leader_check_test.h
	rules_any_thread_test.h
	host_shared_test.h
	dbcore_session_test.h
	world_leader_test.h
	world_restart_steps_test.h
)

# the zone's built-in Lua (zone/lua/*.lua) as headers, as zone/CMakeLists.txt makes them, for the engine tests
foreach(lua_module hs_perl hs_quest_data)
	if(lua_module STREQUAL "hs_perl")
		set(lua_const kHsPerlLua)
	else()
		set(lua_const kHsQuestDataLua)
	endif()
	add_custom_command(
		OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/${lua_module}_lua.h
		COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_SOURCE_DIR}/zone/lua/${lua_module}.lua
			-DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/${lua_module}_lua.h -DNAME=${lua_const} -P ${CMAKE_SOURCE_DIR}/zone/lua/embed.cmake
		DEPENDS ${CMAKE_SOURCE_DIR}/zone/lua/${lua_module}.lua ${CMAKE_SOURCE_DIR}/zone/lua/embed.cmake
	)
	list(APPEND tests_headers ${CMAKE_CURRENT_BINARY_DIR}/generated/${lua_module}_lua.h)
endforeach()

add_executable(tests ${tests_sources} ${tests_headers})
target_include_directories(tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)

if(MSVC)
	target_link_options(tests PRIVATE /STACK:8388608)
endif()

target_link_libraries(tests hs_control_lib hs_node_lib common cppunit lua luabind)
# hs_node_test and leader_check_test run the hs-node binary beside the tests binary (its re-exec and watchdog
# self-tests, leader-check without a DB)
if(TARGET hs-node)
	add_dependencies(tests hs-node)
endif()
target_compile_definitions(tests PRIVATE LUA_EQEMU HS_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures" HS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

# A focused zone-host suite for builds where compiling the monolithic tests/main.cpp is too memory intensive.
add_executable(zone_host_cluster_test
	zone_host_cluster_test_main.cpp
	../zone/zone_thread.cpp
	../zone/zone_thread_runner.cpp
	../zone/zone_host.cpp
	../zone/zone_host_cluster.cpp
)
target_link_libraries(zone_host_cluster_test common cppunit)
target_compile_definitions(zone_host_cluster_test PRIVATE HS_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures" HS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

# Focused protocol and World boot-retry coverage for the per-run boot identity.
add_executable(zone_host_boot_token_test zone_host_boot_token_test_main.cpp)
target_link_libraries(zone_host_boot_token_test common cppunit)

# Keep the protocol suite independently buildable when the monolithic runner's dependency scan is stale or expensive.
add_executable(hs_control_protocol_test hs_control_protocol_test_main.cpp)
target_link_libraries(hs_control_protocol_test common cppunit)

add_executable(hs_control_routes_test hs_control_routes_test_main.cpp)
target_link_libraries(hs_control_routes_test hs_control_lib common cppunit)
target_compile_definitions(hs_control_routes_test PRIVATE HS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

add_executable(crash_webhook_destination_test crash_webhook_destination_test_main.cpp crash_webhook_destination_test.h)
target_link_libraries(crash_webhook_destination_test hs_control_lib common cppunit)

add_executable(hs_control_ws_test hs_control_ws_test_main.cpp)
target_link_libraries(hs_control_ws_test hs_control_lib common cppunit)
target_compile_definitions(hs_control_ws_test PRIVATE HS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

add_executable(live_command_limits_test live_command_limits_test.cpp)
target_link_libraries(live_command_limits_test common)

add_executable(inventory_lore_test inventory_lore_test.cpp)
target_link_libraries(inventory_lore_test common)

install(TARGETS tests RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)

# The S5-8 refusal report over a quest folder (docs/server/zone-state.md 16.7; utils/zone_state/lua_refusal_report.py)
add_executable(zone_state_lua_report zone_state_lua_report.cpp ../zone/zone_state_lua_capture.cpp
	${CMAKE_CURRENT_BINARY_DIR}/generated/hs_perl_lua.h ${CMAKE_CURRENT_BINARY_DIR}/generated/hs_quest_data_lua.h)
target_include_directories(zone_state_lua_report PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(zone_state_lua_report common lua)

if(MSVC)
	set_target_properties(tests PROPERTIES LINK_FLAGS_RELEASE "/OPT:REF /OPT:ICF")
	target_link_libraries(tests "Ws2_32.lib")
endif()

if(MINGW)
	target_link_libraries(tests "WS2_32")
endif()

if(UNIX)
	target_link_libraries(tests "${CMAKE_DL_LIBS}")
	target_link_libraries(tests "z")
	target_link_libraries(tests "m")
	if(NOT DARWIN)
		target_link_libraries(tests "rt")
	endif()
	target_link_libraries(tests "pthread")
	add_definitions(-fPIC)
endif()

set(EXECUTABLE_OUTPUT_PATH ${PROJECT_BINARY_DIR}/bin)
set_property(TARGET tests PROPERTY FOLDER executables/tests)

# Scheduler tests use a simulated clock and a disposable process, never a live cluster.
foreach(check stack_key mercenary_copy restart_calendar restarts restart_api definitions_api world_lock_api player_inspect_api live_positions_delta node_summary host_metrics source_status)
	add_executable(${check}_test ${check}_test.cpp)
	target_link_libraries(${check}_test hs_control_lib hs_node_lib common)
	add_dependencies(tests ${check}_test)
endforeach()

# Explicitly built and run against an empty, isolated fixture only.
add_executable(definitions_db_test EXCLUDE_FROM_ALL definitions_db_test.cpp event_etl_db_test.cpp flag_references_db_test.cpp)
target_link_libraries(definitions_db_test hs_control_lib hs_node_lib common)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_executable(node_links_mixed_protocol_test node_links_mixed_protocol_test.cpp)
	target_link_libraries(node_links_mixed_protocol_test hs_control_lib common)
	add_dependencies(tests node_links_mixed_protocol_test)

	add_executable(crash_report_test crash_report_test.cpp)
	target_link_libraries(crash_report_test common)
	add_dependencies(tests crash_report_test)

	add_executable(crash_alert_watcher_test crash_alert_watcher_test.cpp)
	target_link_libraries(crash_alert_watcher_test hs_control_lib common)
	target_link_options(crash_alert_watcher_test PRIVATE -Wl,--wrap=posix_spawnp)
	add_dependencies(tests crash_alert_watcher_test)

	add_executable(stack_transport_test stack_transport_test.cpp)
	target_link_libraries(stack_transport_test common)
	add_dependencies(tests stack_transport_test)

	add_executable(source_builder_test source_builder_test.cpp)
	target_link_libraries(source_builder_test hs_control_lib hs_node_lib common)
	add_dependencies(tests source_builder_test)

	if(UNIX)
		add_executable(backup_export_test backup_export_test.cpp)
		target_link_libraries(backup_export_test hs_control_lib common)
		add_dependencies(tests backup_export_test)
	endif()
endif()

add_executable(raycast_mesh_export_test raycast_mesh_export_test.cpp ../zone/raycast_mesh.cpp)
target_link_libraries(raycast_mesh_export_test common)
