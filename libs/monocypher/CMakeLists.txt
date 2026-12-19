# Monocypher 4.0.2 (BSD-2-Clause or CC0, LICENCE.md): Ed25519 with SHA-512 (RFC 8032), the signatures of
# Hailstone add-on manifests (common/hailstone/ed25519.h). The same release the client builds.
add_library(monocypher STATIC monocypher.c monocypher-ed25519.c)
target_include_directories(monocypher SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(monocypher PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
target_compile_options(monocypher PRIVATE -w)
