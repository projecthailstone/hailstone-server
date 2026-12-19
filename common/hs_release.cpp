#include "common/hs_release.h"

#include "common/content_build.h"
#include "common/content_registry.h"
#include "common/database/database_update.h"
#include "common/database/migration_runner.h"
#include "common/hailstone_protocol.h"
#include "common/hs_build_id.h"
#include "common/servertalk.h"
#include "common/version.h"

#include "fmt/format.h"
#include <sodium.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <system_error>
#include <vector>

// release.json reports the window the servertalk hello enforces (D5-2a); the two must never differ
static_assert(hs::release::kServertalkVersion == SERVERTALK_VERSION);
static_assert(hs::release::kServertalkMinPeer == SERVERTALK_MIN_PEER);

namespace fs = std::filesystem;
using json   = nlohmann::json;

namespace hs::release {

namespace {

void SetError(std::string* error, std::string text)
{
	if (error) {
		*error = std::move(text);
	}
}

bool IsLowerHex(std::string_view s)
{
	return std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string_view Trim(std::string_view s)
{
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
		s.remove_prefix(1);
	}
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
		s.remove_suffix(1);
	}
	return s;
}

std::optional<std::string> ReadFile(const fs::path& path, std::string* error)
{
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		SetError(error, fmt::format("cannot read {}", path.string()));
		return std::nullopt;
	}
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

// The path of `p` under `root`, with '/' separators.
std::string Relative(const fs::path& root, const fs::path& p)
{
	return p.lexically_relative(root).generic_string();
}

bool IsSumsOrSignature(const std::string& rel)
{
	return rel == kSumsFile || rel == kSignatureFile;
}

} // namespace

bool IsReleaseName(std::string_view name)
{
	if (name.size() < 40 || !IsLowerHex(name.substr(0, 40))) {
		return false;
	}
	if (name.size() == 40) {
		return true;
	}
	const auto rest = name.substr(40);
	if (!rest.starts_with("-dev-") || rest.size() == 5) {
		return false;
	}
	return std::all_of(rest.begin() + 5, rest.end(), [](char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
	});
}

std::optional<fs::path> ReleaseRootOf(const fs::path& exe)
{
	const auto bin = exe.parent_path();
	if (bin.filename() != "bin") {
		return std::nullopt;
	}
	const auto root = bin.parent_path();
	if (!IsReleaseName(root.filename().string())) {
		return std::nullopt;
	}
	std::error_code ec;
	if (!fs::is_regular_file(root / kManifestFile, ec)) {
		return std::nullopt;
	}
	return root;
}

const std::optional<fs::path>& ThisRelease()
{
	static const std::optional<fs::path> release = [] {
		std::error_code ec;
		const auto      exe = fs::read_symlink("/proc/self/exe", ec);
		if (ec) {
			return std::optional<fs::path>();
		}
		return ReleaseRootOf(exe);
	}();
	return release;
}

json ConstantFields()
{
	json j;
	j["format"]             = kReleaseFormat;
	j["build_id"]           = hs::BuildId();
	j["servertalk"]         = {{"version", kServertalkVersion}, {"min_peer", kServertalkMinPeer}};
	j["content_build_hash"] = fmt::format("{:016x}", hs::content::BuildHash(hs::content::ItemBuildRules{}));
	j["segment_format"]     = hs::content::kSegmentFormat;
	j["hailstone"]          = {
		{"protocol", HAILSTONE_PROTOCOL_VERSION},
		{"min_client", HAILSTONE_MIN_CLIENT_PROTOCOL},
		{"caps", HAILSTONE_CLIENT_CAPS_KNOWN},  // every bit this build can offer
		{"server_caps", HAILSTONE_SERVER_CAPS}, // the bits every world of this build sets
	};
	// custom_required_expand: the highest custom expand entry a binary needs to boot (D5-3a: CUSTOM_REQUIRED_EXPAND,
	// hot-patch-ops.md 5.2)
	j["db"] = {
		{"server", CURRENT_BINARY_DATABASE_VERSION},
		{"bots", CURRENT_BINARY_BOTS_DATABASE_VERSION},
		{"custom_newest", CUSTOM_BINARY_DATABASE_VERSION},
		{"custom_required_expand",
		 hs::migrations::RequiredExpandVersion(DatabaseUpdate::CustomEntries(), CUSTOM_REQUIRED_EXPAND)},
	};
	j["control_api"]   = kControlApi;
	j["node_protocol"] = kNodeProtocol;
	return j;
}

json BuildManifest(const ManifestInputs& in)
{
	json j          = ConstantFields();
	j["sha"]        = in.sha;
	j["built_at"]   = in.built_at;
	j["dev"]        = in.dev;
	j["submodules"] = in.submodules.is_object() ? in.submodules : json::object();
	j["vcpkg"]      = in.vcpkg.is_object() ? in.vcpkg : json::object();
	j["zone_state"] = in.zone_state.is_object() ? in.zone_state : json::object();

	// D5-3a: each entry with its phase. Upstream and bots entries newer than the parent's are listed too, as offline
	// unless reviewed and marked expand (owner answer 4.36), so the plan check refuses a hot patch carrying one.
	// Without a parent only the custom entries are listed (there is nothing to compare the upstream track with).
	json migrations = json::array();
	auto add = [&](hs::migrations::Track track, const std::vector<ManifestEntry>& entries, int since, int high) {
		std::vector<const ManifestEntry*> list;
		for (const auto& e : entries) {
			if (e.version > since && e.version <= high) {
				list.push_back(&e);
			}
		}
		std::sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->version < b->version; });
		for (const auto* e : list) {
			migrations.push_back({
				{"set", hs::migrations::TrackName(track)},
				{"version", e->version},
				{"phase", hs::migrations::PhaseName(hs::migrations::EffectivePhase(track, *e))},
			});
		}
	};
	if (in.since_server >= 0) {
		add(hs::migrations::Track::Server, DatabaseUpdate::ServerEntries(), in.since_server,
			CURRENT_BINARY_DATABASE_VERSION);
	}
	if (in.since_bots >= 0) {
		add(hs::migrations::Track::Bots, DatabaseUpdate::BotsEntries(), in.since_bots,
			CURRENT_BINARY_BOTS_DATABASE_VERSION);
	}
	add(hs::migrations::Track::Custom, DatabaseUpdate::CustomEntries(), in.since_custom, CUSTOM_BINARY_DATABASE_VERSION);
	j["migrations"] = migrations;

	json binaries = json::object();
	for (const auto& [name, sum] : in.binaries) {
		binaries[name] = sum;
	}
	j["binaries"] = binaries;
	return j;
}

bool CheckManifest(const json& m, std::string* error)
{
	if (!m.is_object()) {
		SetError(error, "release.json is not a JSON object");
		return false;
	}
	if (!m.contains("format") || !m["format"].is_number_integer()) {
		SetError(error, "release.json has no format");
		return false;
	}
	if (m["format"].get<int>() != kReleaseFormat) {
		SetError(error, fmt::format("release.json format {} (this build reads {})", m["format"].get<int>(), kReleaseFormat));
		return false;
	}
	struct Field {
		const char*      name;
		json::value_t    type;
	};
	static const Field fields[] = {
		{"sha", json::value_t::string},           {"built_at", json::value_t::string},
		{"dev", json::value_t::boolean},          {"build_id", json::value_t::string},
		{"submodules", json::value_t::object},    {"vcpkg", json::value_t::object},
		{"servertalk", json::value_t::object},    {"zone_state", json::value_t::object},
		{"content_build_hash", json::value_t::string}, {"segment_format", json::value_t::number_unsigned},
		{"hailstone", json::value_t::object},     {"db", json::value_t::object},
		{"migrations", json::value_t::array},     {"control_api", json::value_t::number_unsigned},
		{"node_protocol", json::value_t::number_unsigned}, {"binaries", json::value_t::object},
	};
	for (const auto& f : fields) {
		if (!m.contains(f.name)) {
			SetError(error, fmt::format("release.json has no {}", f.name));
			return false;
		}
		const auto t  = m[f.name].type();
		// a parsed number is unsigned when it is not negative; one written as signed counts too
		const bool ok = t == f.type ||
		                (f.type == json::value_t::number_unsigned && t == json::value_t::number_integer &&
		                 m[f.name].get<int64_t>() >= 0);
		if (!ok) {
			SetError(error, fmt::format("release.json: {} has the wrong type", f.name));
			return false;
		}
	}
	const auto sha = m["sha"].get<std::string>();
	if (sha.size() != 40 || !IsLowerHex(sha)) {
		SetError(error, "release.json: sha is not 40 lower-case hex digits");
		return false;
	}
	for (const char* k : {"version", "min_peer"}) {
		if (!m["servertalk"].contains(k) || !m["servertalk"][k].is_number_integer()) {
			SetError(error, fmt::format("release.json: servertalk.{} is missing", k));
			return false;
		}
	}
	for (const char* k : {"server", "bots", "custom_newest", "custom_required_expand"}) {
		if (!m["db"].contains(k) || !m["db"][k].is_number_integer()) {
			SetError(error, fmt::format("release.json: db.{} is missing", k));
			return false;
		}
	}
	for (const char* k : {"protocol", "min_client", "caps"}) {
		if (!m["hailstone"].contains(k) || !m["hailstone"][k].is_number_integer()) {
			SetError(error, fmt::format("release.json: hailstone.{} is missing", k));
			return false;
		}
	}
	return true;
}

std::string Sha256Hex(std::string_view data)
{
	std::array<std::uint8_t, crypto_hash_sha256_BYTES> out{};
	crypto_hash_sha256(out.data(), reinterpret_cast<const unsigned char*>(data.data()), data.size());
	return hailstone::hex_encode(out);
}

std::optional<std::string> Sha256File(const fs::path& path, std::string* error)
{
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		SetError(error, fmt::format("cannot read {}", path.string()));
		return std::nullopt;
	}
	crypto_hash_sha256_state state;
	crypto_hash_sha256_init(&state);
	std::vector<char> buf(1 << 20);
	while (in) {
		in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
		const auto n = in.gcount();
		if (n > 0) {
			crypto_hash_sha256_update(&state, reinterpret_cast<const unsigned char*>(buf.data()),
			                          static_cast<unsigned long long>(n));
		}
	}
	if (in.bad()) {
		SetError(error, fmt::format("error reading {}", path.string()));
		return std::nullopt;
	}
	std::array<std::uint8_t, crypto_hash_sha256_BYTES> out{};
	crypto_hash_sha256_final(&state, out.data());
	return hailstone::hex_encode(out);
}

std::optional<std::string> MakeSums(const fs::path& root, std::string* error)
{
	std::error_code                      ec;
	std::vector<std::pair<std::string, fs::path>> files;
	fs::recursive_directory_iterator it(root, fs::directory_options::none, ec), end;
	if (ec) {
		SetError(error, fmt::format("cannot list {}: {}", root.string(), ec.message()));
		return std::nullopt;
	}
	for (; it != end; it.increment(ec)) {
		if (ec) {
			SetError(error, fmt::format("cannot list {}: {}", root.string(), ec.message()));
			return std::nullopt;
		}
		const auto  status = it->symlink_status(ec);
		const auto  rel    = Relative(root, it->path());
		if (fs::is_symlink(status)) {
			SetError(error, fmt::format("{} is a symbolic link: a release holds plain files only", rel));
			return std::nullopt;
		}
		if (fs::is_directory(status)) {
			continue;
		}
		if (!fs::is_regular_file(status)) {
			SetError(error, fmt::format("{} is not a plain file", rel));
			return std::nullopt;
		}
		if (rel.find('\n') != std::string::npos || rel.find('\\') != std::string::npos) {
			SetError(error, fmt::format("{}: a release file's name may not hold a newline or a backslash", rel));
			return std::nullopt;
		}
		if (!IsSumsOrSignature(rel)) {
			files.emplace_back(rel, it->path());
		}
	}
	std::sort(files.begin(), files.end());
	std::string out;
	for (const auto& [rel, path] : files) {
		auto sum = Sha256File(path, error);
		if (!sum) {
			return std::nullopt;
		}
		out += *sum + "  " + rel + "\n";
	}
	return out;
}

std::optional<std::map<std::string, std::string>> ParseSums(std::string_view text, std::string* error)
{
	std::map<std::string, std::string> sums;
	size_t                             line_no = 0;
	while (!text.empty()) {
		++line_no;
		const auto nl = text.find('\n');
		if (nl == std::string_view::npos) {
			SetError(error, fmt::format("SHA256SUMS line {} does not end with a newline", line_no));
			return std::nullopt;
		}
		const auto line = text.substr(0, nl);
		text.remove_prefix(nl + 1);
		if (line.size() < 67 || line.substr(64, 2) != "  " || !IsLowerHex(line.substr(0, 64))) {
			SetError(error, fmt::format("SHA256SUMS line {} is not \"<sha256>  <path>\"", line_no));
			return std::nullopt;
		}
		const std::string path(line.substr(66));
		if (path.starts_with("/") || path == ".." || path.starts_with("../") || path.find("/../") != std::string::npos) {
			SetError(error, fmt::format("SHA256SUMS line {}: {} is outside the release", line_no, path));
			return std::nullopt;
		}
		if (!sums.emplace(path, std::string(line.substr(0, 64))).second) {
			SetError(error, fmt::format("SHA256SUMS lists {} twice", path));
			return std::nullopt;
		}
	}
	return sums;
}

bool VerifySums(const fs::path& root, std::string_view sums_text, std::string* error)
{
	auto listed = ParseSums(sums_text, error);
	if (!listed) {
		return false;
	}
	std::error_code ec;
	const bool      debug_pruned = !fs::exists(root / "debug", ec);
	// every file there must be listed, with its sum
	std::map<std::string, bool> seen;
	fs::recursive_directory_iterator it(root, fs::directory_options::none, ec), end;
	if (ec) {
		SetError(error, fmt::format("cannot list {}: {}", root.string(), ec.message()));
		return false;
	}
	for (; it != end; it.increment(ec)) {
		if (ec) {
			SetError(error, fmt::format("cannot list {}: {}", root.string(), ec.message()));
			return false;
		}
		const auto status = it->symlink_status(ec);
		const auto rel    = Relative(root, it->path());
		if (fs::is_directory(status)) {
			continue;
		}
		if (!fs::is_regular_file(status)) {
			SetError(error, fmt::format("{} is not a plain file", rel));
			return false;
		}
		if (IsSumsOrSignature(rel)) {
			continue;
		}
		const auto want = listed->find(rel);
		if (want == listed->end()) {
			SetError(error, fmt::format("{} is not in SHA256SUMS", rel));
			return false;
		}
		auto sum = Sha256File(it->path(), error);
		if (!sum) {
			return false;
		}
		if (*sum != want->second) {
			SetError(error, fmt::format("{} does not match SHA256SUMS", rel));
			return false;
		}
		seen[rel] = true;
	}
	for (const auto& [rel, sum] : *listed) {
		if (seen.count(rel)) {
			continue;
		}
		if (debug_pruned && rel.starts_with("debug/")) {
			continue;
		}
		SetError(error, fmt::format("{} is missing", rel));
		return false;
	}
	return true;
}

std::optional<hailstone::Ed25519SecretKey> ParseSecretKey(std::string_view text)
{
	return hailstone::hex_decode<64>(Trim(text));
}

std::optional<hailstone::Ed25519PublicKey> ParsePublicKey(std::string_view text)
{
	return hailstone::hex_decode<32>(Trim(text));
}

hailstone::Ed25519PublicKey PublicOf(const hailstone::Ed25519SecretKey& secret)
{
	hailstone::Ed25519PublicKey pub{};
	std::copy(secret.begin() + 32, secret.end(), pub.begin()); // Monocypher keeps the public half in the secret
	return pub;
}

std::string SignatureText(const hailstone::Ed25519SecretKey& secret, std::string_view sums)
{
	return "key " + hailstone::hex_encode(PublicOf(secret)) + "\nsignature " +
	       hailstone::hex_encode(hailstone::ed25519_sign(secret, sums)) + "\n";
}

bool CheckSignature(const hailstone::Ed25519PublicKey& key, std::string_view sums, std::string_view signature_text,
                    std::string* error)
{
	std::optional<hailstone::Ed25519PublicKey> signed_key;
	std::optional<hailstone::Ed25519Signature> signature;
	std::istringstream                         in{std::string(signature_text)};
	for (std::string line; std::getline(in, line);) {
		const auto l = Trim(line);
		if (l.empty()) {
			continue;
		}
		if (l.starts_with("key ")) {
			signed_key = hailstone::hex_decode<32>(Trim(l.substr(4)));
			if (!signed_key) {
				SetError(error, "SHA256SUMS.sig: the key line is not 64 hex digits");
				return false;
			}
		} else if (l.starts_with("signature ")) {
			signature = hailstone::hex_decode<64>(Trim(l.substr(10)));
			if (!signature) {
				SetError(error, "SHA256SUMS.sig: the signature line is not 128 hex digits");
				return false;
			}
		}
		// other records are skipped, as hailstone_sign's readers do
	}
	if (!signature) {
		SetError(error, "SHA256SUMS.sig has no signature");
		return false;
	}
	if (signed_key && *signed_key != key) {
		SetError(error, fmt::format("SHA256SUMS is signed with another key ({})", hailstone::hex_encode(*signed_key)));
		return false;
	}
	if (!hailstone::ed25519_verify(*signature, key, sums)) {
		SetError(error, "the signature over SHA256SUMS does not verify");
		return false;
	}
	return true;
}

bool VerifyRelease(const fs::path& root, const hailstone::Ed25519PublicKey& key, std::string* error,
                   bool check_folder_name)
{
	auto sums = ReadFile(root / kSumsFile, error);
	if (!sums) {
		return false;
	}
	auto sig = ReadFile(root / kSignatureFile, error);
	if (!sig) {
		return false;
	}
	if (!CheckSignature(key, *sums, *sig, error)) {
		return false;
	}
	if (!VerifySums(root, *sums, error)) {
		return false;
	}
	auto text = ReadFile(root / kManifestFile, error);
	if (!text) {
		return false;
	}
	const auto manifest = json::parse(*text, nullptr, false);
	if (!CheckManifest(manifest, error)) {
		return false;
	}
	if (!check_folder_name) {
		return true;
	}
	const auto name = root.filename().string();
	if (!IsReleaseName(name) || name.substr(0, 40) != manifest["sha"].get<std::string>()) {
		SetError(error, fmt::format("the folder {} does not hold release {}", name, manifest["sha"].get<std::string>()));
		return false;
	}
	if (name.size() > 40 && !manifest["dev"].get<bool>()) {
		SetError(error, "a -dev- folder holds a release not marked dev");
		return false;
	}
	return true;
}

} // namespace hs::release
