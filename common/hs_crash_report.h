#pragma once

#include <string>
#include <string_view>

namespace hs::crash {

/// Read one bounded crash report under server_dir/logs/crashes, named by a validated 128-bit launch ID.
/// Rejects path components, symlinked log directories, symlinks/reparse points, non-regular files and read errors.
/// Returns false when the file is missing or unsafe; reports truncation at the byte limit.
bool ReadCrashReport(std::string_view server_dir, std::string_view id, std::string& text, bool& truncated) noexcept;

} // namespace hs::crash
