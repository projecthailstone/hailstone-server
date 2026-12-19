cmake_minimum_required(VERSION 3.20.0)

# The quest test runner's Lua host (docs/server/quest-tests.md): the zone's Lua and its 5.1 compatibility, and the
# quest data compiler (docs/server/quest-data.md section 8); runner.lua mocks the server.
add_executable(quest_runner_lua
	main.cpp
	${CMAKE_SOURCE_DIR}/zone/lua_compat.cpp
	${CMAKE_SOURCE_DIR}/zone/lua_bit.cpp
	${CMAKE_SOURCE_DIR}/zone/lua_regex.cpp
	${CMAKE_SOURCE_DIR}/common/perl_regex.cpp
	${CMAKE_SOURCE_DIR}/common/quest_data_compile.cpp
	${CMAKE_SOURCE_DIR}/common/quest_data_kinds.cpp
	${CMAKE_SOURCE_DIR}/common/json/jsoncpp.cpp
)
target_compile_definitions(quest_runner_lua PRIVATE LUA_EQEMU)
target_include_directories(quest_runner_lua PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(quest_runner_lua PRIVATE lua)
hs_embed_build_id(quest_runner_lua)
set_target_properties(quest_runner_lua PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# The runner as hs-control's test jobs run it (docs/server/management.md slice 5): quest_runner_lua in bin/ and
# these files in tools/quest-runner/ beside it, in the build folder (the test server's bin/ is the build's) and in an
# install. runner.lua finds the zone's hs_perl and hs_quest_data in lua/ beside it.
set(quest_runner_files qtest.py runner.lua mock_state.json constants.lua)
set(quest_runner_dir ${CMAKE_BINARY_DIR}/tools/quest-runner)
set(quest_runner_outputs)
foreach(f ${quest_runner_files})
	add_custom_command(
		OUTPUT ${quest_runner_dir}/${f}
		COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/${f} ${quest_runner_dir}/${f}
		DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${f}
	)
	list(APPEND quest_runner_outputs ${quest_runner_dir}/${f})
endforeach()
foreach(f hs_perl.lua hs_quest_data.lua)
	add_custom_command(
		OUTPUT ${quest_runner_dir}/lua/${f}
		COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/zone/lua/${f} ${quest_runner_dir}/lua/${f}
		DEPENDS ${CMAKE_SOURCE_DIR}/zone/lua/${f}
	)
	list(APPEND quest_runner_outputs ${quest_runner_dir}/lua/${f})
endforeach()
add_custom_target(quest_runner_files ALL DEPENDS ${quest_runner_outputs})
add_dependencies(quest_runner_lua quest_runner_files)

install(TARGETS quest_runner_lua RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)
install(FILES runner.lua mock_state.json constants.lua DESTINATION ${CMAKE_INSTALL_PREFIX}/tools/quest-runner)
install(PROGRAMS qtest.py DESTINATION ${CMAKE_INSTALL_PREFIX}/tools/quest-runner)
install(FILES ${CMAKE_SOURCE_DIR}/zone/lua/hs_perl.lua ${CMAKE_SOURCE_DIR}/zone/lua/hs_quest_data.lua
	DESTINATION ${CMAKE_INSTALL_PREFIX}/tools/quest-runner/lua)

# Prints the zone's Lua constant tables (Class, Skill, MT, Zone, ...) as Lua: run it to refresh constants.lua when they
# change (docs/server/quest-tests.md).
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
	file(GLOB lua_binding_sources ${CMAKE_SOURCE_DIR}/zone/lua_*.cpp)
	add_custom_command(
		OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/dump_lua_constants.cpp
		COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/utils/quests/tools/gen_lua_constants.py
			${lua_binding_sources} > ${CMAKE_CURRENT_BINARY_DIR}/dump_lua_constants.cpp
		DEPENDS ${lua_binding_sources} ${CMAKE_SOURCE_DIR}/utils/quests/tools/gen_lua_constants.py
	)
	add_executable(quest_runner_constants EXCLUDE_FROM_ALL ${CMAKE_CURRENT_BINARY_DIR}/dump_lua_constants.cpp)
	target_include_directories(quest_runner_constants PRIVATE ${CMAKE_SOURCE_DIR})
	target_link_libraries(quest_runner_constants PRIVATE common)
	set_target_properties(quest_runner_constants PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()
