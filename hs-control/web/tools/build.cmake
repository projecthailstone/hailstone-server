# Builds hs-control's web GUI offline (docs/server/management.md, "Web GUI"; slice M7).
#   cmake -DSRC=<hs-control/web> -DWORK=<build dir> -DOUT=<bin/hs-control-web> -DNPM=<npm> -DNODE=<node> -P build.cmake
# The sources are copied to WORK (node_modules never lands in the source tree); the packages come from vendor/
# through a private npm cache, with --offline: the build never reaches the npm registry. Then svelte-check, the
# unit tests (vitest) and vite build into OUT. manifest.cmake writes OUT/manifest.json afterwards.
cmake_minimum_required(VERSION 3.20)

function(run)
	execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE rc)
	if(NOT rc EQUAL 0)
		string(REPLACE ";" " " text "${ARGN}")
		message(FATAL_ERROR "hs-control web GUI: '${text}' failed (${rc})")
	endif()
endfunction()

execute_process(COMMAND "${NODE}" --version OUTPUT_VARIABLE node_version OUTPUT_STRIP_TRAILING_WHITESPACE)
string(REGEX MATCH "^v([0-9]+)\\.([0-9]+)" _ "${node_version}")
if(CMAKE_MATCH_1 LESS 22 OR (CMAKE_MATCH_1 EQUAL 22 AND CMAKE_MATCH_2 LESS 12))
	message(FATAL_ERROR "hs-control web GUI: Node.js ${node_version} is too old (22.12 or newer; -DHAILSTORM_BUILD_ADMIN_GUI=OFF skips the GUI)")
endif()

# npm's own scripts start with `#!/usr/bin/env node`: the node found is the one they get
get_filename_component(node_dir "${NODE}" DIRECTORY)
set(ENV{PATH} "${node_dir}:$ENV{PATH}")

file(MAKE_DIRECTORY "${WORK}")
file(REMOVE_RECURSE "${WORK}/src")
foreach(f package.json package-lock.json .npmrc tsconfig.json vite.config.ts svelte.config.js index.html)
	file(COPY "${SRC}/${f}" DESTINATION "${WORK}")
endforeach()
file(COPY "${SRC}/tools/quest-api.mjs" "${SRC}/tools/quest-api.d.mts" DESTINATION "${WORK}/tools")
set(ENV{HS_LUA_ZONE_DIR} "${SRC}/../../zone")
file(COPY "${SRC}/tools/operator-guide.mjs" "${SRC}/tools/operator-guide.d.mts" DESTINATION "${WORK}/tools")
set(ENV{HS_OPERATOR_MANUAL} "${SRC}/../../docs/server/management.md")
file(COPY "${SRC}/tools/server-dir.mjs" "${SRC}/tools/server-dir.d.mts" DESTINATION "${WORK}/tools")
set(ENV{HS_SERVER_DIR} "${SRC}/../..")
file(COPY "${SRC}/src" DESTINATION "${WORK}")

# npm ci only when the lock changed (or node_modules is missing)
file(SHA256 "${SRC}/package-lock.json" lock_hash)
set(installed "")
if(EXISTS "${WORK}/node_modules/.hs-lock")
	file(READ "${WORK}/node_modules/.hs-lock" installed)
endif()
if(NOT installed STREQUAL lock_hash)
	file(REMOVE_RECURSE "${WORK}/npm-cache")
	# checks every vendored tarball against the lock's integrity, then fills the cache from them
	run("${NODE}" "${SRC}/tools/vendor.mjs" cache "${WORK}/npm-cache")
	run("${NPM}" ci --offline --cache "${WORK}/npm-cache" --ignore-scripts --no-audit --no-fund --loglevel=warn)
	file(WRITE "${WORK}/node_modules/.hs-lock" "${lock_hash}")
endif()

run("${NPM}" run --silent check)
run("${NPM}" run --silent test)
run("${NPM}" exec --offline -- vite build --outDir "${OUT}" --emptyOutDir --logLevel warn)
file(TOUCH "${WORK}/built.stamp")
