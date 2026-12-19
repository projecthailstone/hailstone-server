#pragma once

// Releases (docs/server/hot-patch-ops.md section 3, slice D5-1, common/hs_release.h): release.json's fields equal
// the constants they come from, the release a binary runs from, SHA256SUMS and its Ed25519 signature.

#include "common/content_build.h"
#include "common/content_registry.h"
#include "common/database/database_update.h"
#include "common/hailstone_protocol.h"
#include "common/hs_build_id.h"
#include "common/hs_release.h"
#include "common/version.h"
#include "hs-control/http/router.h"
#include "cppunit/cpptest.h"

#include "fmt/format.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

class ReleaseManifestTest : public Test::Suite {
public:
	ReleaseManifestTest()
	{
		TEST_ADD(ReleaseManifestTest::ConstantsTest);
		TEST_ADD(ReleaseManifestTest::ManifestTest);
		TEST_ADD(ReleaseManifestTest::CheckManifestTest);
		TEST_ADD(ReleaseManifestTest::ReleaseNameTest);
		TEST_ADD(ReleaseManifestTest::ReleaseRootTest);
		TEST_ADD(ReleaseManifestTest::SumsTest);
		TEST_ADD(ReleaseManifestTest::SignatureTest);
		TEST_ADD(ReleaseManifestTest::VerifyReleaseTest);
	}

	~ReleaseManifestTest() override
	{
		for (const auto& d : m_dirs) {
			std::error_code ec;
			std::filesystem::remove_all(d, ec);
		}
	}

private:
	using json = nlohmann::json;
	std::vector<std::filesystem::path> m_dirs;

	static constexpr const char* kSha = "0123456789abcdef0123456789abcdef01234567";

	std::filesystem::path TempDir()
	{
		static std::mt19937_64 rng{std::random_device{}()};
		auto dir = std::filesystem::temp_directory_path() / fmt::format("hs_release_test_{:x}", rng());
		std::filesystem::create_directories(dir);
		m_dirs.push_back(dir);
		return dir;
	}

	static void Write(const std::filesystem::path& p, const std::string& text)
	{
		std::filesystem::create_directories(p.parent_path());
		std::ofstream(p, std::ios::binary) << text;
	}

	static std::string Read(const std::filesystem::path& p)
	{
		std::ifstream      in(p, std::ios::binary);
		std::ostringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	static hailstone::Ed25519SecretKey Key(uint8_t fill)
	{
		std::array<std::uint8_t, 32> seed{};
		seed.fill(fill);
		hailstone::Ed25519SecretKey secret{};
		hailstone::Ed25519PublicKey pub{};
		hailstone::ed25519_key_pair(seed, secret, pub);
		return secret;
	}

	// A small release folder <parent>/<name>: bin/, assets/, debug/ and release.json.
	std::filesystem::path MakeRelease(const std::filesystem::path& parent, const std::string& name, bool dev = false)
	{
		const auto root = parent / name;
		Write(root / "bin" / "zone", "zone binary");
		Write(root / "bin" / "world", "world binary");
		Write(root / "assets" / "patches" / "patch_RoF2.conf", "OP_Test=0x1234\n");
		Write(root / "assets" / "opcodes" / "mail_opcodes.conf", "OP_Mail=0x1\n");
		Write(root / "debug" / "zone.debug", "debug info");
		hs::release::ManifestInputs in;
		in.sha      = name.substr(0, 40);
		in.built_at = "2026-12-13T00:00:00Z";
		in.dev      = dev;
		in.binaries = {{"world", hs::release::Sha256Hex("world binary")}, {"zone", hs::release::Sha256Hex("zone binary")}};
		Write(root / "release.json", hs::release::BuildManifest(in).dump(2));
		return root;
	}

	void ConstantsTest()
	{
		const auto c = hs::release::ConstantFields();
		TEST_ASSERT_EQUALS(c["format"].get<int>(), 1);
		TEST_ASSERT_EQUALS(c["format"].get<int>(), hs::release::kReleaseFormat);
		TEST_ASSERT_EQUALS(c["build_id"].get<std::string>(), std::string(hs::BuildId()));
		TEST_ASSERT(!std::string(hs::BuildId()).empty());
		TEST_ASSERT_EQUALS(c["servertalk"]["version"].get<int>(), hs::release::kServertalkVersion);
		TEST_ASSERT_EQUALS(c["servertalk"]["min_peer"].get<int>(), hs::release::kServertalkMinPeer);
		TEST_ASSERT_EQUALS(
			c["content_build_hash"].get<std::string>(),
			fmt::format("{:016x}", hs::content::BuildHash(hs::content::ItemBuildRules{}))
		);
		TEST_ASSERT_EQUALS(c["content_build_hash"].get<std::string>().size(), size_t(16));
		TEST_ASSERT_EQUALS(c["segment_format"].get<int>(), int(hs::content::kSegmentFormat));
		TEST_ASSERT_EQUALS(c["hailstone"]["protocol"].get<int>(), int(HAILSTONE_PROTOCOL_VERSION));
		TEST_ASSERT_EQUALS(c["hailstone"]["min_client"].get<int>(), int(HAILSTONE_MIN_CLIENT_PROTOCOL));
		TEST_ASSERT_EQUALS(c["hailstone"]["caps"].get<uint32>(), HAILSTONE_CLIENT_CAPS_KNOWN);
		TEST_ASSERT_EQUALS(c["hailstone"]["server_caps"].get<uint32>(), HAILSTONE_SERVER_CAPS);
		TEST_ASSERT_EQUALS(c["db"]["server"].get<int>(), CURRENT_BINARY_DATABASE_VERSION);
		TEST_ASSERT_EQUALS(c["db"]["bots"].get<int>(), CURRENT_BINARY_BOTS_DATABASE_VERSION);
		TEST_ASSERT_EQUALS(c["db"]["custom_newest"].get<int>(), CUSTOM_BINARY_DATABASE_VERSION);
		// D5-3a: the highest expand entry up to CUSTOM_REQUIRED_EXPAND (every entry so far is expand)
		TEST_ASSERT(c["db"]["custom_required_expand"].get<int>() <= CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(c["db"]["custom_required_expand"].get<int>() > 0);
		// the custom track's newest entry is the binary's version
		int newest = 0;
		for (const auto& e : DatabaseUpdate::CustomEntries()) {
			newest = std::max(newest, e.version);
		}
		TEST_ASSERT_EQUALS(newest, CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT_EQUALS(c["control_api"].get<int>(), hs::release::kControlApi);
		TEST_ASSERT_EQUALS(
			std::string(hs::control::http::kApiPrefix), fmt::format("/api/v{}/", hs::release::kControlApi)
		);
		TEST_ASSERT_EQUALS(c["node_protocol"].get<int>(), hs::release::kNodeProtocol);
		TEST_ASSERT_EQUALS(c["node_protocol"].get<int>(), 1);
	}

	void ManifestTest()
	{
		hs::release::ManifestInputs in;
		in.sha        = kSha;
		in.built_at   = "2026-12-13T10:00:00Z";
		in.submodules = {{"submodules/vcpkg", "aaaa"}, {"submodules/websocketpp", "bbbb"}};
		in.vcpkg      = {{"manifest_hash", "cccc"}, {"installed", "/server/build-cache/vcpkg/cccc"}};
		in.binaries   = {{"zone", "dd"}};
		auto m        = hs::release::BuildManifest(in);
		TEST_ASSERT_EQUALS(m["sha"].get<std::string>(), std::string(kSha));
		TEST_ASSERT_EQUALS(m["built_at"].get<std::string>(), std::string("2026-12-13T10:00:00Z"));
		TEST_ASSERT(!m["dev"].get<bool>());
		TEST_ASSERT_EQUALS(m["submodules"]["submodules/vcpkg"].get<std::string>(), std::string("aaaa"));
		TEST_ASSERT_EQUALS(m["vcpkg"]["manifest_hash"].get<std::string>(), std::string("cccc"));
		TEST_ASSERT(m["zone_state"].is_object() && m["zone_state"].empty());
		TEST_ASSERT_EQUALS(m["binaries"]["zone"].get<std::string>(), std::string("dd"));
		// the constants are all there, unchanged
		const auto constants = hs::release::ConstantFields();
		for (const auto& [k, v] : constants.items()) {
			TEST_ASSERT(m[k] == v);
		}
		// no parent: every custom migration, in order, with its phase (D5-3a; all expand so far)
		TEST_ASSERT_EQUALS(m["migrations"].size(), DatabaseUpdate::CustomEntries().size());
		int last = 0;
		for (const auto& e : m["migrations"]) {
			TEST_ASSERT_EQUALS(e["set"].get<std::string>(), std::string("custom"));
			TEST_ASSERT(e["phase"].get<std::string>() != "unset");
			TEST_ASSERT(e["version"].get<int>() > last);
			last = e["version"].get<int>();
		}
		// a parent at custom N: only the newer ones
		in.since_custom = CUSTOM_BINARY_DATABASE_VERSION - 2;
		m               = hs::release::BuildManifest(in);
		TEST_ASSERT_EQUALS(m["migrations"].size(), size_t(2));
		TEST_ASSERT_EQUALS(m["migrations"][0]["version"].get<int>(), CUSTOM_BINARY_DATABASE_VERSION - 1);
		in.since_custom = CUSTOM_BINARY_DATABASE_VERSION;
		TEST_ASSERT(hs::release::BuildManifest(in)["migrations"].empty());
		// a dev release says so
		in.dev = true;
		TEST_ASSERT(hs::release::BuildManifest(in)["dev"].get<bool>());
		// the file round-trips through text
		std::string error;
		TEST_ASSERT(hs::release::CheckManifest(json::parse(m.dump(2)), &error));
	}

	void CheckManifestTest()
	{
		hs::release::ManifestInputs in;
		in.sha        = kSha;
		in.built_at   = "x";
		const auto ok = hs::release::BuildManifest(in);
		std::string error;
		TEST_ASSERT(hs::release::CheckManifest(ok, &error));
		TEST_ASSERT(!hs::release::CheckManifest(json::array(), &error));

		auto bad      = ok;
		bad["format"] = 2;
		TEST_ASSERT(!hs::release::CheckManifest(bad, &error));
		TEST_ASSERT(error.find("format 2") != std::string::npos);

		for (const char* field : {"sha", "dev", "db", "servertalk", "binaries", "migrations", "control_api",
		                          "node_protocol", "zone_state", "content_build_hash", "build_id"}) {
			bad = ok;
			bad.erase(field);
			TEST_ASSERT(!hs::release::CheckManifest(bad, &error));
		}
		bad        = ok;
		bad["sha"] = "0123456789ABCDEF0123456789ABCDEF01234567"; // upper case
		TEST_ASSERT(!hs::release::CheckManifest(bad, &error));
		bad["sha"] = "0123456789abcdef"; // short
		TEST_ASSERT(!hs::release::CheckManifest(bad, &error));
		bad        = ok;
		bad["dev"] = "no";
		TEST_ASSERT(!hs::release::CheckManifest(bad, &error));
		bad = ok;
		bad["db"].erase("custom_newest");
		TEST_ASSERT(!hs::release::CheckManifest(bad, &error));
		bad                    = ok;
		bad["servertalk"]["min_peer"] = "1";
		TEST_ASSERT(!hs::release::CheckManifest(bad, &error));
	}

	void ReleaseNameTest()
	{
		TEST_ASSERT(hs::release::IsReleaseName(kSha));
		TEST_ASSERT(hs::release::IsReleaseName(std::string(kSha) + "-dev-20261213T101500Z"));
		TEST_ASSERT(!hs::release::IsReleaseName(std::string(kSha).substr(0, 12)));
		TEST_ASSERT(!hs::release::IsReleaseName("0123456789ABCDEF0123456789ABCDEF01234567"));
		TEST_ASSERT(!hs::release::IsReleaseName(std::string(kSha) + ".partial"));
		TEST_ASSERT(!hs::release::IsReleaseName(std::string(kSha) + "-dev-"));
		TEST_ASSERT(!hs::release::IsReleaseName(std::string(kSha) + "-dev-a/b"));
		TEST_ASSERT(!hs::release::IsReleaseName(std::string(kSha) + "x"));
		TEST_ASSERT(!hs::release::IsReleaseName("build"));
	}

	void ReleaseRootTest()
	{
		const auto releases = TempDir() / "releases";
		const auto root     = MakeRelease(releases, kSha);
		auto       found    = hs::release::ReleaseRootOf(root / "bin" / "zone");
		TEST_ASSERT(found.has_value());
		TEST_ASSERT(found && *found == root);
		// a dev release
		const auto dev = MakeRelease(releases, std::string(kSha) + "-dev-20261213T101500Z", true);
		TEST_ASSERT(hs::release::ReleaseRootOf(dev / "bin" / "world").has_value());
		// not in bin/
		TEST_ASSERT(!hs::release::ReleaseRootOf(root / "assets" / "zone").has_value());
		// a folder being made
		const auto partial = MakeRelease(releases, std::string(kSha).replace(0, 1, "f") + ".partial");
		TEST_ASSERT(!hs::release::ReleaseRootOf(partial / "bin" / "zone").has_value());
		// a release name without release.json: a build folder that happens to be named so
		const auto bare = releases / "1123456789abcdef0123456789abcdef01234567";
		Write(bare / "bin" / "zone", "x");
		TEST_ASSERT(!hs::release::ReleaseRootOf(bare / "bin" / "zone").has_value());
		// an ordinary build folder
		TEST_ASSERT(!hs::release::ReleaseRootOf("/src/build/bin/zone").has_value());
		// the test binary itself runs from a build folder, never a release
		TEST_ASSERT(!hs::release::ThisRelease().has_value());
	}

	void SumsTest()
	{
		const auto  root = MakeRelease(TempDir(), kSha);
		std::string error;
		auto        sums = hs::release::MakeSums(root, &error);
		TEST_ASSERT(sums.has_value());
		if (!sums) {
			return;
		}
		// sha256sum's format, sorted by path, every file
		const std::string zone_line = hs::release::Sha256Hex("zone binary") + "  bin/zone\n";
		TEST_ASSERT(sums->find(zone_line) != std::string::npos);
		TEST_ASSERT(sums->find("  release.json\n") != std::string::npos);
		TEST_ASSERT(sums->find("  debug/zone.debug\n") != std::string::npos);
		TEST_ASSERT(sums->find("assets/patches/patch_RoF2.conf") < sums->find("bin/world"));
		auto parsed = hs::release::ParseSums(*sums, &error);
		TEST_ASSERT(parsed && parsed->size() == 6);
		// SHA-256 of a known text
		TEST_ASSERT_EQUALS(
			hs::release::Sha256Hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
		);
		Write(root / "SHA256SUMS", *sums);
		TEST_ASSERT(hs::release::VerifySums(root, *sums, &error));
		// SHA256SUMS and the signature are not listed in themselves
		auto again = hs::release::MakeSums(root, &error);
		TEST_ASSERT(again && *again == *sums);

		// a changed file
		Write(root / "bin" / "zone", "patched zone");
		TEST_ASSERT(!hs::release::VerifySums(root, *sums, &error));
		TEST_ASSERT(error.find("bin/zone") != std::string::npos);
		Write(root / "bin" / "zone", "zone binary");
		TEST_ASSERT(hs::release::VerifySums(root, *sums, &error));
		// a file not listed
		Write(root / "bin" / "extra", "x");
		TEST_ASSERT(!hs::release::VerifySums(root, *sums, &error));
		TEST_ASSERT(error.find("not in SHA256SUMS") != std::string::npos);
		std::filesystem::remove(root / "bin" / "extra");
		// a missing file
		std::filesystem::rename(root / "bin" / "world", root / "world.moved");
		TEST_ASSERT(!hs::release::VerifySums(root, *sums, &error));
		std::filesystem::rename(root / "world.moved", root / "bin" / "world");
		// debug/ pruned as a whole is allowed; one debug file missing is not
		std::filesystem::rename(root / "debug" / "zone.debug", root / "zone.debug.moved");
		TEST_ASSERT(!hs::release::VerifySums(root, *sums, &error));
		std::filesystem::remove(root / "zone.debug.moved");
		std::filesystem::remove_all(root / "debug");
		TEST_ASSERT(hs::release::VerifySums(root, *sums, &error));
		// symbolic links are refused
		std::filesystem::create_symlink("zone", root / "bin" / "zone-link");
		TEST_ASSERT(!hs::release::MakeSums(root, &error).has_value());
		TEST_ASSERT(error.find("symbolic link") != std::string::npos);
		TEST_ASSERT(!hs::release::VerifySums(root, *sums, &error));

		// malformed text
		TEST_ASSERT(!hs::release::ParseSums("abc  bin/zone\n", &error));
		TEST_ASSERT(!hs::release::ParseSums(zone_line + zone_line, &error)); // twice
		TEST_ASSERT(!hs::release::ParseSums(hs::release::Sha256Hex("x") + "  ../etc/passwd\n", &error));
		TEST_ASSERT(!hs::release::ParseSums(hs::release::Sha256Hex("x") + "  /etc/passwd\n", &error));
		TEST_ASSERT(!hs::release::ParseSums(hs::release::Sha256Hex("x") + "  bin/zone", &error)); // no newline
		TEST_ASSERT(hs::release::ParseSums("", &error).has_value());
	}

	void SignatureTest()
	{
		const auto secret = Key(7);
		const auto other  = Key(8);
		const auto pub    = hs::release::PublicOf(secret);
		// hailstone_sign's key files: 128 and 64 hex digits, a trailing newline allowed
		TEST_ASSERT(hs::release::ParseSecretKey(hailstone::hex_encode(secret) + "\n") == secret);
		TEST_ASSERT(hs::release::ParsePublicKey(" " + hailstone::hex_encode(pub) + "\r\n") == pub);
		TEST_ASSERT(!hs::release::ParseSecretKey(hailstone::hex_encode(pub)).has_value());
		TEST_ASSERT(!hs::release::ParsePublicKey("xyz").has_value());

		const std::string sums = hs::release::Sha256Hex("zone") + "  bin/zone\n";
		const auto        sig  = hs::release::SignatureText(secret, sums);
		TEST_ASSERT(sig.starts_with("key " + hailstone::hex_encode(pub) + "\nsignature "));
		TEST_ASSERT_EQUALS(sig.size(), size_t(4 + 64 + 1 + 10 + 128 + 1));
		std::string error;
		TEST_ASSERT(hs::release::CheckSignature(pub, sums, sig, &error));
		// Ed25519 is deterministic: the same text signs the same
		TEST_ASSERT_EQUALS(hs::release::SignatureText(secret, sums), sig);
		// another key
		TEST_ASSERT(!hs::release::CheckSignature(hs::release::PublicOf(other), sums, sig, &error));
		TEST_ASSERT(error.find("another key") != std::string::npos);
		// without the key line, the signature alone still decides
		const auto sig_only = sig.substr(sig.find("signature "));
		TEST_ASSERT(hs::release::CheckSignature(pub, sums, sig_only, &error));
		TEST_ASSERT(!hs::release::CheckSignature(hs::release::PublicOf(other), sums, sig_only, &error));
		// a changed SHA256SUMS
		TEST_ASSERT(!hs::release::CheckSignature(pub, sums + "x", sig, &error));
		TEST_ASSERT(error.find("does not verify") != std::string::npos);
		// no signature, a broken one
		TEST_ASSERT(!hs::release::CheckSignature(pub, sums, "key " + hailstone::hex_encode(pub) + "\n", &error));
		TEST_ASSERT(!hs::release::CheckSignature(pub, sums, "signature 1234\n", &error));
	}

	void VerifyReleaseTest()
	{
		const auto secret = Key(9);
		const auto pub    = hs::release::PublicOf(secret);
		const auto parent = TempDir();
		const auto finish = [&](const std::filesystem::path& root) {
			std::string error;
			auto        sums = hs::release::MakeSums(root, &error);
			Write(root / "SHA256SUMS", *sums);
			Write(root / "SHA256SUMS.sig", hs::release::SignatureText(secret, *sums));
		};
		const auto root = MakeRelease(parent, kSha);
		finish(root);
		std::string error;
		TEST_ASSERT(hs::release::VerifyRelease(root, pub, &error));
		TEST_ASSERT(!hs::release::VerifyRelease(root, hs::release::PublicOf(Key(10)), &error));

		// release.json is covered: changing it breaks the sums
		auto m   = json::parse(Read(root / "release.json"));
		m["dev"] = true;
		Write(root / "release.json", m.dump(2));
		TEST_ASSERT(!hs::release::VerifyRelease(root, pub, &error));

		// a release in a folder named for another commit
		const auto other = MakeRelease(parent, kSha);
		std::filesystem::rename(other, parent / "f123456789abcdef0123456789abcdef01234567");
		finish(parent / "f123456789abcdef0123456789abcdef01234567");
		TEST_ASSERT(!hs::release::VerifyRelease(parent / "f123456789abcdef0123456789abcdef01234567", pub, &error));
		TEST_ASSERT(error.find("does not hold") != std::string::npos);
		// a folder being finished: the name is not checked
		std::filesystem::rename(parent / "f123456789abcdef0123456789abcdef01234567", parent / "work.partial");
		TEST_ASSERT(!hs::release::VerifyRelease(parent / "work.partial", pub, &error));
		TEST_ASSERT(hs::release::VerifyRelease(parent / "work.partial", pub, &error, false));

		// a dev folder must hold a dev release
		const auto dev_name = std::string(kSha) + "-dev-20261213T1015Z";
		const auto not_dev  = MakeRelease(TempDir(), dev_name, false);
		finish(not_dev);
		TEST_ASSERT(!hs::release::VerifyRelease(not_dev, pub, &error));
		const auto dev = MakeRelease(TempDir(), dev_name, true);
		finish(dev);
		TEST_ASSERT(hs::release::VerifyRelease(dev, pub, &error));
		// unsigned
		std::filesystem::remove(dev / "SHA256SUMS.sig");
		TEST_ASSERT(!hs::release::VerifyRelease(dev, pub, &error));
	}
};
