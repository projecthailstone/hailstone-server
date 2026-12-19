# hs-node: the process parent in every Hailstorm container (docs/server/hot-patch-ops.md 6, slice D5-4a).

set(hs_node_sources
	leader_check.cpp
	node_core.cpp
	node_link.cpp
	supervisor.cpp
)

set(hs_node_headers
	leader_check.h
	node_core.h
	node_link.h
	supervisor.h
)

# Everything but main.cpp, shared with the unit tests (tests/CMakeLists.txt links it).
add_library(hs_node_lib STATIC ${hs_node_sources} ${hs_node_headers})
target_link_libraries(hs_node_lib PUBLIC common)
set_property(TARGET hs_node_lib PROPERTY FOLDER libraries)

add_executable(hs-node main.cpp)
target_link_libraries(hs-node hs_node_lib common)

install(TARGETS hs-node RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)

set(EXECUTABLE_OUTPUT_PATH ${PROJECT_BINARY_DIR}/bin)
set_property(TARGET hs-node PROPERTY FOLDER executables/servers)
