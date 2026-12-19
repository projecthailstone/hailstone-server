set(ucs_sources
	chatchannel.cpp
	clientlist.cpp
	database.cpp
	ucs.cpp
	ucsconfig.cpp
	worldserver.cpp
)

set(ucs_headers
	chatchannel.h
	clientlist.h
	database.h
	ucsconfig.h
	worldserver.h
)

add_executable(ucs ${ucs_sources} ${ucs_headers})

install(TARGETS ucs RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)

add_definitions(-DUCS)

target_link_libraries(ucs common)

set(EXECUTABLE_OUTPUT_PATH ${PROJECT_BINARY_DIR}/bin)
set_property(TARGET ucs PROPERTY FOLDER executables/servers)

# hailstorm (W5-9, docs/server/world-ha.md 10): the chat check's headless chat client (a test tool)
add_executable(hs-ucs-probe probe/hs_ucs_probe.cpp)
target_link_libraries(hs-ucs-probe common)
install(TARGETS hs-ucs-probe RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)
set_property(TARGET hs-ucs-probe PROPERTY FOLDER executables/tools)
