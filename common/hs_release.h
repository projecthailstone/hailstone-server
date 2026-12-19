#pragma once

// Releases (docs/server/hot-patch-ops.md section 3, slice D5-1): a release is a folder releases/<sha40>/ that is
// never changed once made, holding bin/, assets/patches/, assets/opcodes/, web/, tools/, debug/, release.json,
// SHA256SUMS and SHA256SUMS.sig. This file has what the binaries and the release tool share:
//
// - the version numbers release.json carries that have no home elsewhere yet (servertalk, control API, node
//   protocol), and release.json itself, made from the constants in the code, never typed by hand;
// - finding the release a running binary was started from, so it reads its own opcode and patch files;
// - SHA256SUMS over a release folder, and its Ed25519 signature (SHA256SUMS.sig) with the server release key.
//
// The signature file uses the client's hailstone_sign records: the key's line and the signature's line, both hex,
//     key <Ed25519 public key, 64 hex digits>
//     signature <Ed25519 signature over every byte of SHA256SUMS, 128 hex digits>
// and the secret key file is hailstone_sign's too (128 hex digits: Monocypher's 64-byte secret key). The server
// release key is its own key, never the client's update key or an add-on key.

#include "common/hailstone/ed25519.h"
#include "common/json/json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace hs::release {

constexpr int kReleaseFormat = 1; // release.json "format" (step5-plan.md 1.5)
// The servertalk version window (step5-plan.md 1.5): copies of SERVERTALK_VERSION and SERVERTALK_MIN_PEER in
// common/servertalk.h, which the hello enforces (D5-2a); hs_release.cpp asserts they are equal.
constexpr int kServertalkVersion = 3;
constexpr int kServertalkMinPeer = 1;
constexpr int kControlApi        = 1; // hs-control's /api/v1/ (hs-control/http/router.h kApiPrefix)
constexpr int kNodeProtocol      = 1; // the hs-node link (hot-patch-ops.md 6.3, D5-4a)

constexpr std::string_view kManifestFile  = "release.json";
constexpr std::string_view kSumsFile      = "SHA256SUMS";
constexpr std::string_view kSignatureFile = "SHA256SUMS.sig";

// A release folder's name: the full 40-character commit in lower-case hex, or "<sha40>-dev-<stamp>" for a dev release
// (a worktree's build, hs-release --dev), where the stamp is letters, digits and dashes.
bool IsReleaseName(std::string_view name);

// The release an executable at `exe` belongs to: exe's folder is "bin", the folder above it has a release name and a
// release.json. nullopt for any other place (a build folder, an install).
std::optional<std::filesystem::path> ReleaseRootOf(const std::filesystem::path& exe);

// This process's release (from /proc/self/exe, resolved once), or nullopt.
const std::optional<std::filesystem::path>& ThisRelease();

// The release.json fields that come from constants in the code: format, build_id, servertalk, content_build_hash,
// segment_format, hailstone, db, control_api, node_protocol.
nlohmann::json ConstantFields();

// What the release tool adds at build time.
struct ManifestInputs {
	std::string                        sha;        // the commit, 40 hex
	std::string                        built_at;   // ISO 8601, UTC
	bool                               dev = false;
	nlohmann::json                     submodules = nlohmann::json::object(); // path -> sha, from git ls-tree
	nlohmann::json                     vcpkg      = nlohmann::json::object(); // {manifest_hash, installed}
	nlohmann::json                     zone_state = nlohmann::json::object(); // zone --state-caps; {} until S5 has it
	int                                since_custom = -1; // the parent release's db.custom_newest; -1: no parent
	int                                since_server = -1; // the parent's db.server; -1: upstream entries not listed
	int                                since_bots   = -1; // the parent's db.bots; -1: bots entries not listed
	std::map<std::string, std::string> binaries;    // bin/<name> -> sha256 hex
};

// release.json: ConstantFields() plus the inputs. "migrations" lists, each {"set", "version", "phase"}: the upstream
// ("server") and "bots" entries newer than since_server and since_bots (none when -1), offline unless marked expand
// (owner answer 4.36), then the custom entries newer than since_custom (all of them without a parent) with their own
// phase (D5-3a).
nlohmann::json BuildManifest(const ManifestInputs& in);

// Whether `manifest` is a release.json this build reads: an object of format kReleaseFormat with every field of
// 3.2 of the right type and a 40-hex sha.
bool CheckManifest(const nlohmann::json& manifest, std::string* error);

// SHA-256, lower-case hex.
std::string Sha256Hex(std::string_view data);
std::optional<std::string> Sha256File(const std::filesystem::path& path, std::string* error);

// SHA256SUMS of a release folder: "<sha256 hex>  <relative path>\n" for every regular file under `root` but
// SHA256SUMS and SHA256SUMS.sig, sorted by path (sha256sum -c reads it). Symbolic links and other special files are
// refused: a release holds plain files only.
std::optional<std::string> MakeSums(const std::filesystem::path& root, std::string* error);
std::optional<std::map<std::string, std::string>> ParseSums(std::string_view text, std::string* error);

// Whether the files under `root` are exactly the ones SHA256SUMS lists, with those sums. A missing debug/ folder is
// allowed (retention prunes debug info before the release); every other file must be there, and no unlisted file
// may be.
bool VerifySums(const std::filesystem::path& root, std::string_view sums, std::string* error);

// Keys in hailstone_sign's files (surrounding whitespace ignored).
std::optional<hailstone::Ed25519SecretKey> ParseSecretKey(std::string_view text);
std::optional<hailstone::Ed25519PublicKey> ParsePublicKey(std::string_view text);
hailstone::Ed25519PublicKey PublicOf(const hailstone::Ed25519SecretKey& secret);

// SHA256SUMS.sig's text for `sums`, and whether `signature_text` is `key`'s over `sums`.
std::string SignatureText(const hailstone::Ed25519SecretKey& secret, std::string_view sums);
bool CheckSignature(const hailstone::Ed25519PublicKey& key, std::string_view sums, std::string_view signature_text,
                    std::string* error);

// The whole check a supervisor makes before it runs a release: the signature over SHA256SUMS verifies against `key`,
// every file matches it, release.json passes CheckManifest and names the commit the folder is named for (a dev
// release's folder is "<sha>-dev-<stamp>" and its release.json says dev). check_folder_name false skips the name
// (a "<name>.partial" folder being finished).
bool VerifyRelease(const std::filesystem::path& root, const hailstone::Ed25519PublicKey& key, std::string* error,
                   bool check_folder_name = true);

} // namespace hs::release
