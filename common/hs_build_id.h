#pragma once

// The build id every Hailstorm binary carries (hot-patch-ops.md 3.3, slice D5-1): a release's full 40-character
// commit, else HAILSTORM_BUILD_ID, else the short git sha with "-dirty" for local edits (common/build_id.cmake).
// Only common/hs_build_id.cpp includes the generated header, so a new id recompiles one file.

namespace hs {

const char* BuildId();

} // namespace hs
