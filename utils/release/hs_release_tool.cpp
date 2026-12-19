// hs-release-tool: the C++ half of making and checking a release (docs/server/hot-patch-ops.md section 3, slice
// D5-1). utils/release/hs-release runs it from the build it packages, so release.json's constants are that build's.
//
//   hs-release-tool keygen <secret-key-file>       makes a server release key (mode 0600, never overwritten) and
//                                                  prints its public half (the line release.pub holds)
//   hs-release-tool public <secret-key-file|->     prints the public half of a key
//   hs-release-tool constants                      prints release.json's fields that come from the code
//   hs-release-tool manifest <root> --sha <sha40> [--dev] [--built-at <iso>] [--submodules <json-file>]
//                   [--vcpkg <json-file>] [--zone-state <json-file>] [--since-custom <n>]
//                   [--since-server <n>] [--since-bots <n>]
//                                                  writes <root>/release.json (refused when there is one)
//   hs-release-tool sums <root>                    writes <root>/SHA256SUMS over every file under <root>
//   hs-release-tool sign <secret-key-file|-> <root>
//                                                  checks the files against SHA256SUMS, then writes SHA256SUMS.sig
//   hs-release-tool verify <public-key|file> <root> [--any-name]
//                                                  the supervisor's check (VerifyRelease); --any-name for a folder
//                                                  not yet renamed (<name>.partial)
//   hs-release-tool check-manifest <release.json>  whether this build reads it
//
// "-" for a secret key reads it from standard input, so the key never has to be on the machine's disk: the owner
// keeps it off the server and pipes it in (`... sign - <root> < key`). Exit codes: 0 ok, 1 refused or failed,
// 2 usage.

#include "common/hs_release.h"

#include "fmt/format.h"
#include <sodium.h>

#include <array>
#include <cerrno>
#include <ctime>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#ifdef _WIN32
#include "common/platform/win/private_file.h"
#else
#include <unistd.h>
#endif
#include <vector>

namespace fs = std::filesystem;
using json   = nlohmann::json;

namespace {

int Usage()
{
	std::fputs(
		"usage: hs-release-tool keygen <secret-key-file>\n"
		"       hs-release-tool public <secret-key-file|->\n"
		"       hs-release-tool constants\n"
		"       hs-release-tool manifest <root> --sha <sha40> [--dev] [--built-at <iso>] [--submodules <file>]\n"
		"                       [--vcpkg <file>] [--zone-state <file>] [--since-custom <n>]\n"
		"                       [--since-server <n>] [--since-bots <n>]\n"
		"       hs-release-tool sums <root>\n"
		"       hs-release-tool sign <secret-key-file|-> <root>\n"
		"       hs-release-tool verify <public-key-hex-or-file> <root> [--any-name]\n"
		"       hs-release-tool check-manifest <release.json>\n",
		stderr
	);
	return 2;
}

int Fail(const std::string& text)
{
	std::fprintf(stderr, "hs-release-tool: %s\n", text.c_str());
	return 1;
}

std::optional<std::string> ReadAll(const std::string& path)
{
	if (path == "-") {
		std::string s((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
		return s;
	}
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return std::nullopt;
	}
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

// Writes `text` to `path` through a temporary file and a rename, so a reader never sees half of it.
bool WriteReleaseFile(const fs::path& path, const std::string& text)
{
#ifdef _WIN32
	auto tmp = path;
	tmp += L".tmp";
	const auto file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	if (!hs::win::WriteAndFlush(file, text) ||
	    !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(tmp.c_str());
		return false;
	}
	return true;
#else
	const auto tmp = path.string() + ".tmp";
	const int  fd  = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		std::fprintf(stderr, "hs-release-tool: cannot write %s: %s\n", tmp.c_str(), std::strerror(errno));
		return false;
	}
	size_t done = 0;
	while (done < text.size()) {
		const auto n = ::write(fd, text.data() + done, text.size() - done);
		if (n <= 0) {
			std::fprintf(stderr, "hs-release-tool: cannot write %s: %s\n", tmp.c_str(), std::strerror(errno));
			::close(fd);
			return false;
		}
		done += static_cast<size_t>(n);
	}
	const int synced = ::fsync(fd);
	if (::close(fd) != 0 || synced != 0 || std::rename(tmp.c_str(), path.c_str()) != 0) {
		std::fprintf(stderr, "hs-release-tool: cannot write %s: %s\n", path.c_str(), std::strerror(errno));
		return false;
	}
	return true;
#endif
}

std::optional<hailstone::Ed25519SecretKey> ReadSecret(const std::string& path)
{
	auto text = ReadAll(path);
	if (!text) {
		std::fprintf(stderr, "hs-release-tool: cannot read %s\n", path.c_str());
		return std::nullopt;
	}
	auto key = hs::release::ParseSecretKey(*text);
	if (!key) {
		std::fprintf(stderr, "hs-release-tool: %s is not a secret key (128 hex digits)\n",
		             path == "-" ? "standard input" : path.c_str());
	}
	return key;
}

int Keygen(const std::string& path)
{
	if (sodium_init() < 0) {
		return Fail("libsodium did not start");
	}
#ifdef _WIN32
	const auto file = hs::win::CreatePrivateFile(path);
	if (file == INVALID_HANDLE_VALUE) {
		return Fail("cannot create the secret key (existing files are never overwritten)");
	}
#else
	// O_EXCL: an existing key is never overwritten; 0600 from the start, not chmodded after the umask's mode
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0) {
		return Fail(fmt::format("cannot make {}: {}", path, errno == EEXIST ? "it is there already, not overwritten"
		                                                                   : std::strerror(errno)));
	}
#endif
	std::array<std::uint8_t, 32> seed{};
	randombytes_buf(seed.data(), seed.size());
	hailstone::Ed25519SecretKey secret{};
	hailstone::Ed25519PublicKey pub{};
	hailstone::ed25519_key_pair(seed, secret, pub);
	sodium_memzero(seed.data(), seed.size());
	auto text = hailstone::hex_encode(secret) + "\n";
	sodium_memzero(secret.data(), secret.size());
#ifdef _WIN32
	const bool ok = hs::win::WriteAndFlush(file, text);
#else
	const bool ok = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && ::fsync(fd) == 0;
	::close(fd);
#endif
	sodium_memzero(text.data(), text.size());
	if (!ok) {
		return Fail(fmt::format("cannot write {}", path));
	}
	std::printf("%s\n", hailstone::hex_encode(pub).c_str());
	std::fprintf(stderr, "The secret key is in %s. The line above is the public key: put it in release.pub "
	                     "(hailstorm.json deploy.release_key) on every server. Keep the secret key off the servers.\n",
	             path.c_str());
	return 0;
}

std::optional<json> ReadJsonFile(const std::string& path)
{
	auto text = ReadAll(path);
	if (!text) {
		std::fprintf(stderr, "hs-release-tool: cannot read %s\n", path.c_str());
		return std::nullopt;
	}
	auto j = json::parse(*text, nullptr, false);
	if (j.is_discarded()) {
		std::fprintf(stderr, "hs-release-tool: %s is not JSON\n", path.c_str());
		return std::nullopt;
	}
	return j;
}

int Manifest(const std::vector<std::string>& a)
{
	if (a.size() < 2) {
		return Usage();
	}
	const fs::path              root = a[1];
	hs::release::ManifestInputs in;
	in.built_at = [] {
		char       buf[32];
		const auto now = std::time(nullptr);
		std::tm    tm{};
#ifdef _WIN32
		gmtime_s(&tm, &now);
#else
		gmtime_r(&now, &tm);
#endif
		std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
		return std::string(buf);
	}();
	for (size_t i = 2; i < a.size(); ++i) {
		const auto& k   = a[i];
		const bool  has = i + 1 < a.size();
		if (k == "--dev") {
			in.dev = true;
		} else if (k == "--sha" && has) {
			in.sha = a[++i];
		} else if (k == "--built-at" && has) {
			in.built_at = a[++i];
		} else if ((k == "--submodules" || k == "--vcpkg" || k == "--zone-state") && has) {
			auto j = ReadJsonFile(a[++i]);
			if (!j) {
				return 1;
			}
			if (!j->is_object()) {
				return Fail(fmt::format("{}: {} is not a JSON object", k, a[i]));
			}
			(k == "--submodules" ? in.submodules : k == "--vcpkg" ? in.vcpkg : in.zone_state) = *j;
		} else if ((k == "--since-custom" || k == "--since-server" || k == "--since-bots") && has) {
			const auto& v = a[++i];
			int&        n = k == "--since-custom" ? in.since_custom : k == "--since-server" ? in.since_server : in.since_bots;
			if (std::from_chars(v.data(), v.data() + v.size(), n).ec != std::errc{}) {
				return Fail(fmt::format("{} wants a number", k));
			}
		} else {
			return Usage();
		}
	}
	std::error_code ec;
	if (fs::exists(root / hs::release::kManifestFile, ec)) {
		return Fail(fmt::format("{} has a release.json already", root.string()));
	}
	for (fs::directory_iterator it(root / "bin", ec), end; !ec && it != end; it.increment(ec)) {
		if (it->is_regular_file()) {
			std::string error;
			auto        sum = hs::release::Sha256File(it->path(), &error);
			if (!sum) {
				return Fail(error);
			}
			in.binaries[it->path().filename().string()] = *sum;
		}
	}
	if (ec) {
		return Fail(fmt::format("cannot list {}/bin: {}", root.string(), ec.message()));
	}
	const auto  manifest = hs::release::BuildManifest(in);
	std::string error;
	if (!hs::release::CheckManifest(manifest, &error)) {
		return Fail(error);
	}
	if (!WriteReleaseFile(root / hs::release::kManifestFile, manifest.dump(2) + "\n")) {
		return 1;
	}
	std::printf("wrote %s\n", (root / hs::release::kManifestFile).string().c_str());
	return 0;
}

int Sums(const fs::path& root)
{
	std::string error;
	auto        sums = hs::release::MakeSums(root, &error);
	if (!sums) {
		return Fail(error);
	}
	if (!WriteReleaseFile(root / hs::release::kSumsFile, *sums)) {
		return 1;
	}
	std::printf("wrote %s\n", (root / hs::release::kSumsFile).string().c_str());
	return 0;
}

int Sign(const std::string& key_path, const fs::path& root)
{
	auto secret = ReadSecret(key_path);
	if (!secret) {
		return 1;
	}
	auto sums = ReadAll((root / hs::release::kSumsFile).string());
	if (!sums) {
		sodium_memzero(secret->data(), secret->size());
		return Fail(fmt::format("cannot read {}/SHA256SUMS", root.string()));
	}
	// sign only what is there
	std::string error;
	if (!hs::release::VerifySums(root, *sums, &error)) {
		sodium_memzero(secret->data(), secret->size());
		return Fail(error);
	}
	const auto text = hs::release::SignatureText(*secret, *sums);
	const auto pub  = hs::release::PublicOf(*secret);
	sodium_memzero(secret->data(), secret->size());
	if (!WriteReleaseFile(root / hs::release::kSignatureFile, text)) {
		return 1;
	}
	std::printf("signed %s with key %s\n", (root / hs::release::kSumsFile).string().c_str(), hailstone::hex_encode(pub).c_str());
	return 0;
}

int Verify(const std::string& key_arg, const fs::path& root, bool any_name)
{
	std::string hex = key_arg;
	if (key_arg != "-") {
		if (auto file = ReadAll(key_arg)) {
			hex = *file;
		}
	}
	auto key = hs::release::ParsePublicKey(hex);
	if (!key) {
		return Fail(fmt::format("{} is not a public key (64 hex digits)", key_arg));
	}
	std::string error;
	if (!hs::release::VerifyRelease(root, *key, &error, !any_name)) {
		return Fail(fmt::format("{}: {}", root.string(), error));
	}
	std::printf("%s: ok\n", root.string().c_str());
	return 0;
}

} // namespace

int main(int argc, char** argv)
{
	std::vector<std::string> a(argv + 1, argv + argc);
	if (a.empty()) {
		return Usage();
	}
	const auto& cmd = a[0];
	if (cmd == "keygen" && a.size() == 2) {
		return Keygen(a[1]);
	}
	if (cmd == "public" && a.size() == 2) {
		auto secret = ReadSecret(a[1]);
		if (!secret) {
			return 1;
		}
		std::printf("%s\n", hailstone::hex_encode(hs::release::PublicOf(*secret)).c_str());
		sodium_memzero(secret->data(), secret->size());
		return 0;
	}
	if (cmd == "constants" && a.size() == 1) {
		std::printf("%s\n", hs::release::ConstantFields().dump(2).c_str());
		return 0;
	}
	if (cmd == "manifest") {
		return Manifest(a);
	}
	if (cmd == "sums" && a.size() == 2) {
		return Sums(a[1]);
	}
	if (cmd == "sign" && a.size() == 3) {
		return Sign(a[1], a[2]);
	}
	if (cmd == "verify" && (a.size() == 3 || (a.size() == 4 && a[3] == "--any-name"))) {
		return Verify(a[1], a[2], a.size() == 4);
	}
	if (cmd == "check-manifest" && a.size() == 2) {
		auto j = ReadJsonFile(a[1]);
		if (!j) {
			return 1;
		}
		std::string error;
		if (!hs::release::CheckManifest(*j, &error)) {
			return Fail(error);
		}
		std::printf("%s: ok (release %s)\n", a[1].c_str(), (*j)["sha"].get<std::string>().c_str());
		return 0;
	}
	return Usage();
}
