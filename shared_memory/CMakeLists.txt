# Retired: world builds items and spells at boot (docs/server/content-registry.md, section 7.4). The program only
# prints a notice and exits 0, for launchers that still run it.
set(shared_memory_sources
	main.cpp
)

add_executable(shared_memory ${shared_memory_sources})
hs_embed_build_id(shared_memory)

install(TARGETS shared_memory RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)

set(EXECUTABLE_OUTPUT_PATH ${PROJECT_BINARY_DIR}/bin)
set_property(TARGET shared_memory PROPERTY FOLDER executables/servers)
