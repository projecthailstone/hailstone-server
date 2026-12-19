#pragma once

// A server add-on's manifest (docs/server/addons.md): addons/<name>/hailstone-addon.txt, in the client's add-on
// manifest format (hailstone-client src/core/addon_manifest.h) with the kind `server`. Text, one record a line:
//
//   hailstone-addon 1
//   name questlog                    the add-on's folder under addons/: 1 to 32 letters, digits, '-' and '_'
//   kind server
//   version 1.3.0
//   api 1                            optional: the hs.* API version it is written for (default 1)
//   min_server 1.0.0                 optional: the oldest add-on host it works with
//   main main.lua                    optional: the file the host runs first (default main.lua)
//   author Someone                   optional
//   description Keeps a quest log.   optional, the rest of the line
//   caps read,events,act,db          what it needs: read events act db items commands net cross_zone admin
//   requires bankcore 1.2.0          another server add-on it needs, loaded before it; repeated; optional
//   wants mapmarks                   another it uses when present, loaded before it when present; optional
//   setting greeting string Hello there   a setting: name, type (int number bool string), default, and for a
//                                    string default the rest of the line; repeated; optional
//   key <Ed25519 public key, 64 hex digits>          optional
//   signature <Ed25519 signature, 128 hex digits>    with a key: over every byte before this line, which ends the file
//
// The client's hailstone_sign signs and checks it as it does any add-on manifest. Unknown records are skipped, for
// later versions (and the client's records, package and notes, are allowed for an add-on published as a release);
// a record this knows that does not parse refuses the whole manifest.

#include "common/hailstone/ed25519.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone {

// The add-on host's version (min_server) and the newest hs.* API it offers (api).
inline constexpr std::string_view kAddonHostVersion = "1.0.0";
inline constexpr int kAddonApiVersion = 1;

struct AddonVersion {
	int major = 0, minor = 0, patch = 0;
	friend bool operator<(const AddonVersion& a, const AddonVersion& b)
	{
		if (a.major != b.major) return a.major < b.major;
		if (a.minor != b.minor) return a.minor < b.minor;
		return a.patch < b.patch;
	}
	friend bool operator==(const AddonVersion& a, const AddonVersion& b)
	{
		return a.major == b.major && a.minor == b.minor && a.patch == b.patch;
	}
};
// "1", "1.2" or "1.2.3", with an optional -suffix that does not count; nullopt otherwise.
std::optional<AddonVersion> parse_addon_version(std::string_view text);

struct AddonDependency {
	std::string name;
	std::optional<AddonVersion> min_version;
	std::string min_version_text;
	bool required = true; // requires; false: wants
};

enum class AddonSettingType : std::uint8_t { Int, Number, Bool, String };

struct AddonSetting {
	std::string name; // 1 to 32 of a-z 0-9 _
	AddonSettingType type = AddonSettingType::String;
	std::string default_value;
	std::string description;
};
// Whether `value` is one of `type`'s, as #addon set takes it; `normal` its stored form ("true", "12").
bool addon_setting_value_ok(AddonSettingType type, std::string_view value, std::string* normal = nullptr);
std::string_view addon_setting_type_name(AddonSettingType type);

// The capabilities a server add-on may ask for.
inline constexpr std::string_view kServerAddonCaps[] = {"read", "events", "act", "db", "items",
                                                        "commands", "net", "cross_zone", "admin"};
bool server_addon_cap_ok(std::string_view cap);

struct ServerAddonManifest {
	std::string name;
	AddonVersion version;
	std::string version_text;
	int api = 1;
	std::optional<AddonVersion> min_server;
	std::string main = "main.lua";
	std::string author;
	std::string description;
	std::vector<std::string> caps;
	std::vector<AddonDependency> dependencies;
	std::vector<AddonSetting> settings;
	std::optional<Ed25519PublicKey> key; // set only when the signature checked against it

	bool HasCap(std::string_view cap) const;
	const AddonSetting* Setting(std::string_view name) const;
};

// The manifest in `text`, nullopt with *error why not. A manifest with a key must carry a signature that matches it;
// one with a signature must carry the key. A manifest of another kind is refused ("not a server add-on").
std::optional<ServerAddonManifest> parse_server_addon_manifest(std::string_view text, std::string* error = nullptr);

// Whether `name` can be an add-on's (the client's rule).
bool addon_name_ok(std::string_view name);

// The order to load add-ons in, and why each that cannot load cannot (a required add-on missing, too old or not
// loading itself; a cycle of requires). An add-on comes after those it requires and those it wants that load;
// otherwise in name order.
struct AddonLoadPlan {
	std::vector<std::string> order;
	std::map<std::string, std::string> refused; // name -> why
};
AddonLoadPlan plan_addon_load(const std::vector<ServerAddonManifest>& manifests);

} // namespace hailstone
