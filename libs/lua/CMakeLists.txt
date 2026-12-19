cmake_minimum_required(VERSION 3.20.0)

# Lua 5.5.1, the same copy Hailstone uses (hailstone-client third_party/lua, MIT, with its two changes: the time check
# in long pattern matches and the assignable for-loop variable). Kept in step with utils/scripts/sync_lua.sh.
file(GLOB lua_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.c)
add_library(lua STATIC ${lua_sources})
set_target_properties(lua PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
target_include_directories(lua PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(NOT MSVC)
	target_compile_options(lua PRIVATE -w)
endif()
target_compile_definitions(lua PRIVATE $<$<PLATFORM_ID:Linux>:LUA_USE_LINUX> $<$<PLATFORM_ID:Darwin>:LUA_USE_MACOSX>)
if(UNIX)
	target_link_libraries(lua PUBLIC m ${CMAKE_DL_LIBS})
endif()

set_property(TARGET lua PROPERTY FOLDER contrib)
