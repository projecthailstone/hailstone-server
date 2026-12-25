cmake_minimum_required(VERSION 3.20.0)

set(CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake/" ${CMAKE_MODULE_PATH})

if(NOT CMAKE_TOOLCHAIN_FILE)
	if(DEFINED ENV{VCPKG_ROOT})
		message(STATUS "Using vcpkg from VCPKG_ROOT")
		set(CMAKE_TOOLCHAIN_FILE
			"$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
			CACHE FILEPATH "Vcpkg toolchain file"
		)
	else()
		message(STATUS "Using vcpkg submodule")
		set(CMAKE_TOOLCHAIN_FILE
			"${CMAKE_CURRENT_SOURCE_DIR}/submodules/vcpkg/scripts/buildsystems/vcpkg.cmake"
			CACHE FILEPATH "Vcpkg toolchain file"
		)
	endif()
endif()

# Uncomment to generate just the standard Debug and Release configurations
#set(CMAKE_BUILD_TYPE "Debug")
#set(CMAKE_CONFIGURATION_TYPES "Debug;Release" CACHE STRING "" FORCE)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(dummy "${CMAKE_C_COMPILER}")

project(hailstone-server
	VERSION 24.10.3
	LANGUAGES C CXX
)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

#explicitly set CMP0167 for Find Boost
if(POLICY CMP0167)
	cmake_policy(SET CMP0167 NEW)
endif()

option(EQEMU_BUILD_PCH "Build with precompiled headers" ON)

include_directories("${CMAKE_CURRENT_SOURCE_DIR}")

if(MSVC)
	# Always build with debug symbols
	add_compile_options("$<$<CONFIG:RELEASE>:/Zi>")
	add_link_options("$<$<CONFIG:RELEASE>:/DEBUG /OPT:REF /OPT:ICF>")

	add_compile_options(/bigobj /MP)
	add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN CRASH_LOGGING)

	option(EQEMU_MSVC_DEBUG_CRT "Use the debug CRT on MSVC debug builds" OFF)
	if(EQEMU_MSVC_DEBUG_CRT)
		add_compile_definitions(_CRT_DBG_MAP_ALLOC)
	endif()
else()
	add_compile_options("$<$<CONFIG:RELEASE>:-g>")

	add_compile_definitions(HAS_UNION_SEMUN)

	# hailstorm (zone-hosts.md H5-2): a sanitizer build, in a build directory of its own:
	# -DEQEMU_SANITIZE=thread (TSan; utils/scripts/hs_tsan_tests.sh) or address (ASan + UBSan).
	set(EQEMU_SANITIZE "" CACHE STRING "Build with a sanitizer: thread or address (empty: none)")
	if(EQEMU_SANITIZE STREQUAL "thread")
		add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
		add_link_options(-fsanitize=thread)
	elseif(EQEMU_SANITIZE STREQUAL "address")
		add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
		add_link_options(-fsanitize=address,undefined)
	elseif(NOT EQEMU_SANITIZE STREQUAL "")
		message(FATAL_ERROR "EQEMU_SANITIZE must be thread, address or empty, not ${EQEMU_SANITIZE}")
	endif()
endif()

#FreeBSD support
if(UNIX)
	if(CMAKE_SYSTEM_NAME MATCHES "FreeBSD")
		add_compile_definitions(FREEBSD)
		add_compile_definitions(_GLIBCXX_USE_C99)
		set(FREEBSD TRUE)
	endif()
	if(CMAKE_SYSTEM_NAME MATCHES "Darwin")
		add_compile_definitions(DARWIN)
		set(DARWIN TRUE)
	endif()
endif()

find_package(Boost REQUIRED COMPONENTS dynamic_bitset foreach tuple CONFIG REQUIRED)
find_package(cereal CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(unofficial-libmariadb CONFIG REQUIRED)
find_package(libuv CONFIG REQUIRED)
find_package(ICU REQUIRED COMPONENTS uc)
find_package(OpenSSL REQUIRED)
find_package(recastnavigation CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(unofficial-sodium CONFIG REQUIRED)

message(STATUS "**************************************************")
message(STATUS "* Library Detection                              *")
message(STATUS "**************************************************")

if(MARIADB_FOUND)
	message(STATUS "* MariaDB:                                 FOUND *")
else()
	message(STATUS "* MariaDB:                               MISSING *")
endif()

if(ZLIB_FOUND)
	message(STATUS "* ZLIB:                                    FOUND *")
else()
	message(STATUS "* ZLIB:                                  MISSING *")
endif()

message(STATUS "* Lua 5.5.1:                    BUNDLED (libs/lua) *")

if(OpenSSL_FOUND)
	message(STATUS "* OpenSSL:                                 FOUND *")
else()
	message(STATUS "* OpenSSL:                               MISSING *")
endif()

message(STATUS "**************************************************")

#options
option(EQEMU_BUILD_SERVER "Build the game server." ON)
option(EQEMU_BUILD_LOGIN "Build the login server." ON)
option(EQEMU_BUILD_TESTS "Build utility tests." OFF)
option(EQEMU_BUILD_CLIENT_FILES "Build Client Import/Export Data Programs." ON)

message(STATUS "")
message(STATUS "**************************************************")
message(STATUS "* Library Usage                                  *")
message(STATUS "**************************************************")
message(STATUS "* Database:                              MariaDB *")
message(STATUS "* TLS:                                   OpenSSL *")
message(STATUS "* Lua:                                 Lua 5.5 *")
message(STATUS "* zlib:                                     ZLIB *")
message(STATUS "**************************************************")


option(EQEMU_BUILD_LUA "Build Lua parser." ON)

if(EQEMU_BUILD_SERVER OR EQEMU_BUILD_LOGIN OR EQEMU_BUILD_TESTS OR EQEMU_BUILD_CLIENT_FILES)
	add_subdirectory(common)
	add_subdirectory(libs)
else()
	message(FATAL_ERROR "No targets were selected to build, we must build at least one target.")
endif()

if(EQEMU_BUILD_SERVER)
	add_subdirectory(shared_memory)
	add_subdirectory(world)
	add_subdirectory(hs-control)
	add_subdirectory(hsctl)
	add_subdirectory(hs-node)
	add_subdirectory(zone)
	add_subdirectory(utils/quests/runner)
	add_subdirectory(utils/release)
	add_subdirectory(ucs)
	add_subdirectory(queryserv)
endif()

if(EQEMU_BUILD_LOGIN)
	add_subdirectory(loginserver)
endif()

if(EQEMU_BUILD_TESTS)
	add_subdirectory(tests)
endif()

if(EQEMU_BUILD_CLIENT_FILES)
	add_subdirectory(client_files)
endif()
