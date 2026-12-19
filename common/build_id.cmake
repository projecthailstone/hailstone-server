# Writes common/hs_build.h with the build id every Hailstorm binary carries (HS_BUILD_ID; hot-patch-ops.md 3.3):
# world's build string, hs-control's GET health and its GUI manifest check, the startup log line of every process
# and release.json. Run at every build (the hs_build_id target in common/CMakeLists.txt); the header is rewritten only
# when the id changes, so only common/hs_build_id.cpp and hs-control's main.cpp recompile.
#   cmake -DSRC=<source dir> -DOUT=<header> [-DBUILD_ID=<id>] -P build_id.cmake
# The id is BUILD_ID if given (a release passes the full 40-character commit), else $HAILSTORM_BUILD_ID, else the
# short git sha (12, with "-dirty" for local edits), else "unknown" (a worktree built in a container that cannot see
# its git directory).
if(NOT BUILD_ID)
	set(BUILD_ID "$ENV{HAILSTORM_BUILD_ID}")
endif()
if(NOT BUILD_ID)
	execute_process(
		COMMAND git -C "${SRC}" rev-parse --short=12 HEAD
		OUTPUT_VARIABLE sha OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE rc
	)
	if(rc EQUAL 0 AND sha)
		execute_process(
			COMMAND git -C "${SRC}" status --porcelain --untracked-files=no --ignore-submodules=all
			OUTPUT_VARIABLE dirty OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET
		)
		if(dirty)
			set(sha "${sha}-dirty")
		endif()
		set(BUILD_ID "${sha}")
	endif()
endif()
if(NOT BUILD_ID)
	set(BUILD_ID "unknown")
endif()
string(REGEX REPLACE "[^A-Za-z0-9._+-]" "_" BUILD_ID "${BUILD_ID}")
set(text "#pragma once\n#define HS_BUILD_ID \"${BUILD_ID}\"\n")
set(old "")
if(EXISTS "${OUT}")
	file(READ "${OUT}" old)
endif()
if(NOT "${old}" STREQUAL "${text}")
	file(WRITE "${OUT}" "${text}")
endif()
