/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#pragma once

// The Hailstone client policy (docs/server/hailstone-native.md section 1): the rows of hs_client_policy, one per
// key, judged and rendered as the hailstone.cfg text the client reads (its parse_server_cfg, plugin/policy.h).
// Pure: no database. The table, the content domain and policy:import are in client_policy_store.h.
//
// Known sections and keys and their value checks are hailstone.lua's (the Server Management editor's schema and
// valid_value), plus the server key [client] min_build. A bad value of a known key is an error. An unknown but
// well-formed key in a known section is a warning: it is kept and rendered, so a key a newer client understands can
// be set first. An unknown section is kept and rendered (the client keeps those for scripts).
//
// The client parser is the authority; tests/fixtures/policy/ holds the shared test vectors (README.md there).

#include "common/types.h"

#include <optional>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

namespace hs::policy {

constexpr size_t kMaxSectionLength = 32;    // hs_client_policy.section
constexpr size_t kMaxNameLength    = 48;    // hs_client_policy.name
constexpr size_t kMaxValueLength   = 8192;  // a value, in bytes
constexpr size_t kMaxClientBytes   = 16384; // the client form, in bytes (the in-game editor's limit)
constexpr size_t kMaxMessageBytes  = 240;   // [commands] blocked_message, without its quotes

struct Entry {
	std::string section; // lower case, e.g. "qol"
	std::string name;    // lower case, e.g. "npc_level"
	std::string value;   // as the client reads it: no comment, no blanks around it, one line

	bool operator==(const Entry& o) const { return section == o.section && name == o.name && value == o.value; }
};

// Each message starts "<section>.<name>: " (or "policy: " for the whole), so a reader can tell which key it is.
struct Report {
	std::vector<std::string> errors, warnings;
};

// SemVer 2.0.0 as hailstone.lua's version() takes it: an optional leading v, MAJOR.MINOR.PATCH without leading
// zeros, an optional pre-release and build metadata (ignored).
struct Version {
	uint32                   major = 0, minor = 0, patch = 0;
	std::vector<std::string> pre;
};
bool ParseVersion(std::string_view text, Version& out);
// <0, 0, >0 as a is below, equal to or above b (SemVer precedence: a pre-release is below its release).
int  CompareVersions(const Version& a, const Version& b);

// [login] addresses (world-ha.md section 9, slice W5-8): the login servers a Hailstone client may try, in order,
// "host:port, host:port". At most kMaxLoginAddresses entries, separated by ',' with optional blanks; a host is a name
// (labels of a-z, 0-9, '-' and '_', split by '.') or an IPv4 address, or an IPv6 address in brackets (RFC 4291
// text form: eight groups, or fewer with one "::", an IPv4 tail allowed); a port is 1-65535 without a leading zero; no
// entry twice (a name compared without case, an IPv6 address by its value, so [fd00::1] and [fd00:0::1] are one, and
// [::ffff:a.b.c.d] is a.b.c.d). Empty is a valid (empty) list.
constexpr size_t kMaxLoginAddresses = 8;

struct LoginAddress {
	std::string host; // as written, without the brackets of an IPv6 address
	uint16      port = 0;

	bool operator==(const LoginAddress& o) const { return host == o.host && port == o.port; }
};
// False with why (naming the entry) when the value is not such a list; out holds the entries in order otherwise.
bool ParseLoginAddresses(std::string_view value, std::vector<LoginAddress>& out, std::string& error);

// The sections in rendering order: hailstone.cfg.example's, then web (which the example does not show), then login
// (step 5, W5-8).
const std::vector<std::string_view>& KnownSections();
bool KnownSection(std::string_view section);
// The check a known key's value gets ("boolean", "caps", ...), or "" for a key the policy does not know.
std::string_view KeyKind(std::string_view section, std::string_view name);
// The keys of a known section with their checks, by name (none for another section): the schema a Policy page and
// GET policy show (management.md slice M6b).
std::vector<std::pair<std::string_view, std::string_view>> KnownKeys(std::string_view section);
// Keys only the server reads ([client] min_build): left out of the client form.
bool ServerKey(std::string_view section, std::string_view name);

// False when errors is not empty. Warnings do not fail it.
bool Validate(const std::vector<Entry>& entries, Report& report);

// The client form, the payload of content domain 6: known sections in KnownSections() order, then unknown ones by
// name; keys by name; "name = value" lines, "\n" line ends, a blank line between sections, no comments. Server keys
// are left out, and so is a section left empty. The same entries always give the same bytes.
std::string RenderForClient(const std::vector<Entry>& entries);
// The same with the server keys: what policy:export writes.
std::string RenderAll(const std::vector<Entry>& entries);

// The server keys (slice N8b): what world and the zones enforce. Payload of server-only content domain 24.
// "client.min_build = <v>" and "camping.client_fast_camp = <on|off>" lines, in that order, "\n" after each, only
// those present (a boolean is written on or off; a value that is not one is written as it is, so the domain-24
// check refuses it). No server key: "". [camping] client_fast_camp is in the client form too: the client plays by
// it, the zone enforces it.
std::string RenderServer(const std::vector<Entry>& entries);

struct ServerPolicy {
	std::optional<Version> min_build;               // [client] min_build: world refuses older builds at character select
	bool                   client_fast_camp = true; // [camping] client_fast_camp: the zone allows a fast camp out of combat

	bool operator==(const ServerPolicy& o) const;
};
// A domain-24 payload as the server keys; anything it cannot read is left at its default. "" gives the defaults.
ServerPolicy ParseServer(std::string_view server_payload);
// The same, strictly: false (with the line in error) for a line that is not one of RenderServer's, or a value that
// does not parse. The domain-24 check.
bool ParseServer(std::string_view server_payload, ServerPolicy& out, std::string& error);
// One line for a log: "min_build 0.9.0, client_fast_camp on" ("no min_build, ...").
std::string Describe(const ServerPolicy& policy);

// A Hailstone build string as the client's hello carries it ("0.9.0-beta (f6a07d7)", build_version(): the release
// version, then the commit in brackets) as its version. The text before the first blank, as ParseVersion takes it.
bool ParseBuild(std::string_view build, Version& out);

// Whether a client's build may enter (world, at character select). True when min_build is unset; otherwise only a
// build ParseBuild reads at or above it (no build, or an unreadable one, is refused).
bool BuildAdmitted(const ServerPolicy& policy, std::string_view build);

// Whether a client's OP_Logout may take its character out at once (zone, Client::LogoutAllowed). Otherwise the zone
// closes the stream only and the character goes linkdead.
struct LogoutFacts {
	bool camp_finished = false; // the 29 s camp completed (instalog)
	bool gm            = false; // GetGM()
	bool camping       = false; // OP_Camp received, the camp timer running
	bool in_combat     = false; // on a hate list (aggro count) or auto attack on
	uint32 camp_remaining_ms = 0xFFFFFFFF; // what is left of the 29 s camp timer (camp_timer.GetRemainingTime())
};
// A camp this close to its end counts as finished: the client sends OP_Logout 30 s after its OP_Camp, the zone's
// camp timer runs 29 s from the packet's arrival, so a delayed OP_Camp or a slow zone loop must not turn an honest
// full camp into a link loss. Four seconds early buys nothing in a fight.
constexpr uint32 kCampFinishGraceMs = 4000;
bool LogoutAllowed(const ServerPolicy& policy, const LogoutFacts& facts);

// A hailstone.cfg as entries (policy:import), read as the client's IniFile reads it: sections and keys lower case,
// a value cut at its first ';' or '#' (a quoted [commands] blocked_message keeps its quotes and what is in them),
// blanks around it dropped, comment lines skipped. Stricter than the client: a line that is neither a section nor
// "name = value", a key before the first section, an empty name and a key set twice are errors. The values are not
// judged here (Validate does that).
bool ParseCfg(std::string_view text, std::vector<Entry>& out, std::string& error);

// The entries as canonical JSON, sorted by section and name: [{"section":"..","name":"..","value":".."},...].
// For the audit's before and after.
std::string ToJson(const std::vector<Entry>& entries);

// s as a JSON string, quotes included (control characters escaped).
std::string JsonQuote(std::string_view s);

} // namespace hs::policy
