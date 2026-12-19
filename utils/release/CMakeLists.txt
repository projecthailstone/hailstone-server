# hs-release-tool: release.json, SHA256SUMS and its Ed25519 signature, and the release key (docs/server/
# hot-patch-ops.md section 3, slice D5-1). utils/release/hs-release runs it from the build it packages, so the
# constants it writes are that build's.
add_executable(hs-release-tool hs_release_tool.cpp)
target_link_libraries(hs-release-tool common)
if(WIN32)
	target_link_libraries(hs-release-tool advapi32)
endif()
install(TARGETS hs-release-tool RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)
set_target_properties(hs-release-tool PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set_property(TARGET hs-release-tool PROPERTY FOLDER executables/tools)
