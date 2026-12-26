# hs-control: the control service (docs/server/management.md).

set(hs_control_sources
	api/admins.cpp
	api/audit.cpp
	api/auth.cpp
	api/backups.cpp
	api/changesets.cpp
	api/cluster.cpp
	api/live_positions.cpp
	api/live_inspect.cpp
	api/zone_move.cpp
	api/host_roll.cpp
	api/deploys.cpp
	api/health.cpp
	api/processes.cpp
	api/placement.cpp
	api/resume.cpp
	api/operations.cpp
	api/definitions.cpp
	api/flag_references.cpp
	api/rules.cpp
	api/player_events.cpp
	api/crashes.cpp
	api/support.cpp
	api/chat.cpp
	api/storage.cpp
	api/mercenary.cpp
	api/currency.cpp
	api/quest_state.cpp
	api/configuration.cpp
	crash_webhook_destination.cpp
	api/webhooks.cpp
	api/client_files.cpp
	api/item_icons.cpp
	api/zone_map.cpp
	api/titles.cpp
	api/offline_character.cpp
	api/repair_achievements.cpp
	api/repair_character.cpp
	api/repair_delivery.cpp
	api/repair_items.cpp
	api/repair_petitions.cpp
	api/restarts.cpp
	restart_calendar.cpp
	restarts.cpp
	api/routes.cpp
	api/world.cpp
	api/world_handover.cpp
	api/ws.cpp
	audit_sealer.cpp
	backups.cpp
	backup_export.cpp
	changesets.cpp
	cold_start.cpp
	cluster.cpp
	crash_alert_watcher.cpp
	takeover.cpp
	host_roll.cpp
	content.cpp
	auth/crypto.cpp
	auth/password.cpp
	auth/roles.cpp
	auth/service.cpp
	auth/store.cpp
	auth/totp.cpp
	control_config.cpp
	delivery.cpp
	deploy_plan.cpp
	deploy_run.cpp
	deploys.cpp
	ingame.cpp
	ingame_rules.cpp
	http/router.cpp
	http/server.cpp
	http/static_files.cpp
	jobs.cpp
	host_links.cpp
	node_links.cpp
	process_events.cpp
	quest_data.cpp
	quests/git.cpp
	quests/source.cpp
	quests/lua_check.cpp
	source_builder.cpp
	quests/test_runner.cpp
	workers.cpp
	world_link.cpp
	world_restart.cpp
	ws_hub.cpp
)

set(hs_control_headers
	api/api.h
	api/common.h
	audit_sealer.h
	backups.h
	backup_export.h
	changesets.h
	cold_start.h
	cluster.h
	crash_alert_watcher.h
	takeover.h
	host_roll.h
	content.h
	auth/crypto.h
	auth/password.h
	auth/roles.h
	auth/service.h
	auth/store.h
	auth/totp.h
	control_config.h
	crash_webhook_destination.h
	delivery.h
	deploy_plan.h
	deploy_run.h
	deploys.h
	ingame.h
	ingame_rules.h
	http/router.h
	http/server.h
	http/static_files.h
	jobs.h
	host_links.h
	node_links.h
	process_events.h
	quest_data.h
	quests/git.h
	quests/source.h
	quests/lua_check.h
	source_builder.h
	quests/test_runner.h
	workers.h
	world_link.h
	world_restart.h
	ws_hub.h
)

# Everything but main.cpp, shared with the unit tests (tests/CMakeLists.txt links it).
add_library(hs_control_lib STATIC ${hs_control_sources} ${hs_control_headers})
target_link_libraries(hs_control_lib PUBLIC common lua)
set_property(TARGET hs_control_lib PROPERTY FOLDER libraries)

add_executable(hs-control main.cpp)
# the quest test runner hs-control's test jobs run (slice M5): quest_runner_lua and tools/quest-runner
add_dependencies(hs-control quest_runner_lua)
target_compile_definitions(hs-control PRIVATE
	HS_CONTROL_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
	HS_CONTROL_INSTALL_PREFIX="${CMAKE_INSTALL_PREFIX}"
)

install(TARGETS hs-control RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)
install(FILES "${PROJECT_SOURCE_DIR}/utils/control/crash_alerts.py"
	DESTINATION "${CMAKE_INSTALL_PREFIX}/utils/control")

target_link_libraries(hs-control hs_control_lib common lua)

set(EXECUTABLE_OUTPUT_PATH ${PROJECT_BINARY_DIR}/bin)
set_property(TARGET hs-control PROPERTY FOLDER executables/servers)

# The admin GUI (slice M7, docs/server/management.md "Web GUI"): `npm ci` from the vendored tarballs (offline),
# svelte-check, vitest, `vite build` into bin/hs-control-web/, then manifest.json with hs-control's build id. Needs
# Node.js 22.12 or newer (the build image has it); without npm the GUI is skipped and hs-control serves its
# "not built" page.
# Only Linux x64 glibc native npm packages are vendored for offline builds.
set(hs_gui_default OFF)
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
	set(hs_gui_default ON)
endif()
option(HAILSTORM_BUILD_ADMIN_GUI "Build hs-control's web GUI (needs Node.js and npm)" ${hs_gui_default})
if(HAILSTORM_BUILD_ADMIN_GUI)
	find_program(HS_NPM npm)
	find_program(HS_NODE node)
	if(HS_NPM AND HS_NODE)
		set(HS_WEB_SRC "${CMAKE_CURRENT_SOURCE_DIR}/web")
		set(HS_WEB_WORK "${CMAKE_CURRENT_BINARY_DIR}/web")
		set(HS_WEB_OUT "${PROJECT_BINARY_DIR}/bin/hs-control-web")
		# the sources (never node_modules/, which a developer's own `npm install` may have made in the source tree)
		file(GLOB_RECURSE HS_WEB_SOURCES CONFIGURE_DEPENDS "${HS_WEB_SRC}/src/*")
		file(GLOB HS_WEB_TOP CONFIGURE_DEPENDS
			"${HS_WEB_SRC}/index.html" "${HS_WEB_SRC}/*.json" "${HS_WEB_SRC}/*.ts" "${HS_WEB_SRC}/*.js"
			"${HS_WEB_SRC}/.npmrc" "${HS_WEB_SRC}/tools/*" "${HS_WEB_SRC}/vendor/*.tgz")
		file(GLOB HS_LUA_BINDINGS CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/zone/*.cpp"
			"${PROJECT_SOURCE_DIR}/zone/event_codes.h" "${PROJECT_SOURCE_DIR}/common/ruletypes.h")
		# headers the GUI's tests compare its tables with
		set(HS_WEB_HEADERS
			"${PROJECT_SOURCE_DIR}/common/item_data.h"
			"${PROJECT_SOURCE_DIR}/common/repositories/base/base_aa_ability_repository.h"
			"${PROJECT_SOURCE_DIR}/common/repositories/base/base_aa_rank_effects_repository.h"
			"${PROJECT_SOURCE_DIR}/common/repositories/base/base_aa_rank_prereqs_repository.h"
			"${PROJECT_SOURCE_DIR}/common/repositories/base/base_aa_ranks_repository.h"
			"${PROJECT_SOURCE_DIR}/common/repositories/base/base_items_repository.h"
			"${PROJECT_SOURCE_DIR}/common/repositories/base/base_spells_new_repository.h"
			"${PROJECT_SOURCE_DIR}/common/spdat.h"
			"${PROJECT_SOURCE_DIR}/zone/aa.h")
		set(HS_WEB_INPUTS ${HS_WEB_HEADERS} ${HS_WEB_SOURCES} ${HS_WEB_TOP} ${HS_LUA_BINDINGS} "${PROJECT_SOURCE_DIR}/docs/server/management.md" "${PROJECT_SOURCE_DIR}/docs/server/control-reference.md")
		add_custom_command(
			OUTPUT "${HS_WEB_WORK}/built.stamp"
			COMMAND ${CMAKE_COMMAND} -DSRC=${HS_WEB_SRC} -DWORK=${HS_WEB_WORK} -DOUT=${HS_WEB_OUT} -DNPM=${HS_NPM}
				-DNODE=${HS_NODE} -P ${CMAKE_CURRENT_SOURCE_DIR}/web/tools/build.cmake
			DEPENDS ${HS_WEB_INPUTS} ${CMAKE_CURRENT_SOURCE_DIR}/web/tools/build.cmake
			COMMENT "hs-control web GUI: offline npm ci, svelte-check, vitest, vite build"
			VERBATIM
		)
		# manifest.json at every build: the build id changes with every commit, the GUI's files only with its sources
		add_custom_target(hs_control_web ALL
			COMMAND ${CMAKE_COMMAND} -DOUT=${HS_WEB_OUT} -DBUILD_HEADER=${HS_BUILD_HEADER}
				-P ${CMAKE_CURRENT_SOURCE_DIR}/web/tools/manifest.cmake
			DEPENDS "${HS_WEB_WORK}/built.stamp"
			COMMENT "hs-control web GUI manifest"
			VERBATIM
		)
		add_dependencies(hs_control_web hs_build_id)
		install(DIRECTORY "${HS_WEB_OUT}/" DESTINATION ${CMAKE_INSTALL_PREFIX}/hs-control/web)
	else()
		message(WARNING "hs-control web GUI: npm or node not found, the GUI is not built (hs-control serves a 'not built' page; "
			"set -DHAILSTORM_BUILD_ADMIN_GUI=OFF to silence this)")
	endif()
endif()
