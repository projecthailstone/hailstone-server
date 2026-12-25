// common/hs_stack_key.h
#pragma once
#include <string>
#include <string_view>

namespace hs::crash {

/// Derive a crash fingerprint key from raw stack data.
/// Implemented separately; this header only declares the interface.
std::string StackKey(std::string_view data) noexcept;

/// Generate a fresh absolute path under state_dir for one child launch.
/// Filename format: stack-<128-bit random lowercase hex>.key
/// No file is created. Uses libsodium randombytes_buf / sodium_bin2hex.
std::string NewStackPath(const std::string& state_dir) noexcept;

/// Extract the unguessable 128-bit launch ID from a validated stack-key path.
/// Empty for any path that is not the exact stack-<32 lowercase hex>.key form.
std::string StackIdFromPath(const std::string& path) noexcept;

/// Validate that a persisted stack path and launch ID match and remain directly under state_dir.
bool StackPathMatchesState(const std::string& state_dir, const std::string& path, const std::string& id) noexcept;

/// Write exactly 64 lowercase hex chars to path.
/// Linux:   O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW, mode 0600
/// Windows: CREATE_NEW, file attributes not settable to restrict further
/// Fails closed on any error (no exception escapes).
void WriteStackKey(const std::string& path, std::string_view key) noexcept;

/// Read once exactly 64 lowercase hex chars from a regular file at path.
/// Rejects symlinks/FIFOs/directories/reparse points.
/// Removes the consumed file unconditionally after attempt (if it was a
/// regular file we opened). Returns empty string on any failure.
std::string TakeStackKey(const std::string& path) noexcept;

void SaveStackKey(std::string_view report) noexcept;

} // namespace hs::crash
