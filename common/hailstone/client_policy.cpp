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
#include "common/hailstone/client_policy.h"

#include "fmt/format.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace hs::policy {

namespace {

// hailstone.lua's schema (the Server Management editor), and [client] min_build, the server's key.
const std::map<std::string_view, std::map<std::string_view, std::string_view>>& Schema()
{
	static const std::map<std::string_view, std::map<std::string_view, std::string_view>> schema = {
		{"client", {{"deny", "deny"}, {"min_build", "version"}}},
		{"scripts", {{"player", "boolean"}, {"player_caps", "caps"}, {"run", "scripts"}}},
		{"plugins", {{"player", "boolean"}, {"player_caps", "caps"}}},
		{"assets", {{"player", "boolean"}}},
		{"socials", {{"mode", "social_mode"}, {"caps", "caps"}, {"press_commands", "press_commands"}, {"faces", "boolean"}}},
		{"abilities", {{"autoskill", "boolean"}}},
		{"camping", {{"client_fast_camp", "boolean"}}},
		{"map", {{"vanilla", "boolean"}}},
		{"movement", {{"npc_collision", "boolean"}, {"passable_ladders", "boolean"}, {"solid_ladders", "boolean"}}},
		{"qol",
		 {{"npc_level", "boolean"},
		  {"npc_class", "boolean"},
		  {"spell_slot_details", "boolean"},
		  {"buff_slot_details", "boolean"},
		  {"map_npcs", "boolean"},
		  {"map_target_line", "boolean"},
		  {"map_click_target", "boolean"},
		  {"map_shift_nav", "boolean"}}},
		{"web", {{"allow", "hosts"}}},
		{"login", {{"addresses", "login_addresses"}}},
		{"addons",
		 {{"enforce", "boolean"},
		  {"default", "mode"},
		  {"suggest", "suggest"},
		  {"required", "required"},
		  {"allow", "repos"},
		  {"block", "repos"}}},
		{"commands",
		 {{"default", "mode"},
		  {"allow", "commands"},
		  {"block", "commands"},
		  {"gm", "gm_commands"},
		  {"allow_groups", "groups"},
		  {"block_groups", "groups"},
		  {"blocked_message", "message"}}},
		{"tlos", {{"default", "mode"}, {"allow", "tlo_roots"}, {"block", "tlo_roots"}, {"addon_allow", "tlo_grants"}}},
		{"management", {{"min_status", "min_status"}}},
	};
	return schema;
}

std::string Lower(std::string_view s)
{
	std::string out(s);
	for (char& c : out) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return out;
}

std::string_view Trim(std::string_view s, std::string_view blanks = " \t\r\n")
{
	const auto b = s.find_first_not_of(blanks);
	if (b == std::string_view::npos) {
		return {};
	}
	return s.substr(b, s.find_last_not_of(blanks) - b + 1);
}

bool Digit(char c) { return c >= '0' && c <= '9'; }
bool Alnum(char c) { return Digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool AllOf(std::string_view s, bool (*ok)(char))
{
	return std::all_of(s.begin(), s.end(), ok);
}

// A section or key name as the table keeps it: [a-z0-9_], 1 to max bytes.
bool WellFormedName(std::string_view s, size_t max)
{
	return !s.empty() && s.size() <= max &&
		AllOf(s, [](char c) { return Digit(c) || (c >= 'a' && c <= 'z') || c == '_'; });
}

// hailstone.lua's unsigned(text, min, max): digits only, within the range.
bool Unsigned(std::string_view s, uint64 min, uint64 max)
{
	if (s.empty() || !AllOf(s, Digit)) {
		return false;
	}
	uint64 n = 0;
	for (char c : s) {
		n = n * 10 + static_cast<uint64>(c - '0');
		if (n > max) {
			return false;
		}
	}
	return n >= min;
}

// hailstone.lua's version_number: an unsigned 32-bit number without a leading zero.
bool VersionNumber(std::string_view s)
{
	return Unsigned(s, 0, 4294967295ull) && (s.size() == 1 || s[0] != '0');
}

// hailstone.lua's identifiers(s, pre): dot-separated [0-9A-Za-z-]; in a pre-release, a numeric one is a version
// number.
bool Identifiers(std::string_view s, bool pre, std::vector<std::string>* out)
{
	if (s.empty() || s.front() == '.' || s.back() == '.' || s.find("..") != std::string_view::npos) {
		return false;
	}
	while (!s.empty()) {
		const auto dot = s.find('.');
		const auto id  = s.substr(0, dot);
		if (!AllOf(id, [](char c) { return Alnum(c) || c == '-'; })) {
			return false;
		}
		if (pre && AllOf(id, Digit) && !VersionNumber(id)) {
			return false;
		}
		if (out) {
			out->emplace_back(id);
		}
		s = dot == std::string_view::npos ? std::string_view() : s.substr(dot + 1);
	}
	return true;
}

// hailstone.lua's valid_utf8: no control byte, well-formed UTF-8.
bool ValidUtf8(std::string_view text)
{
	size_t pos = 0;
	while (pos < text.size()) {
		const auto a = static_cast<uint8>(text[pos]);
		if (a < 32 || a == 127) {
			return false;
		}
		if (a < 128) {
			++pos;
			continue;
		}
		const size_t n = (a >= 194 && a <= 223) ? 2 : (a >= 224 && a <= 239) ? 3 : (a >= 240 && a <= 244) ? 4 : 0;
		if (!n || pos + n > text.size()) {
			return false;
		}
		const auto b = static_cast<uint8>(text[pos + 1]);
		if ((a == 224 && b < 160) || (a == 237 && b >= 160) || (a == 240 && b < 144) || (a == 244 && b >= 144)) {
			return false;
		}
		for (size_t i = pos + 1; i < pos + n; ++i) {
			const auto c = static_cast<uint8>(text[i]);
			if (c < 128 || c > 191) {
				return false;
			}
		}
		pos += n;
	}
	return true;
}

// hailstone.lua's valid_ref: a git ref in a repository link.
bool ValidRef(std::string_view ref)
{
	if (ref.empty() || ref.size() > 100 || ref.front() == '-' || ref.front() == '/' || ref.back() == '/' ||
		ref.find("//") != std::string_view::npos) {
		return false;
	}
	while (!ref.empty()) {
		const auto slash = ref.find('/');
		const auto part  = ref.substr(0, slash);
		if (part.empty() || part.front() == '.' ||
			!AllOf(part, [](char c) { return Alnum(c) || c == '_' || c == '.' || c == '-'; })) {
			return false;
		}
		ref = slash == std::string_view::npos ? std::string_view() : ref.substr(slash + 1);
	}
	return true;
}

std::vector<std::string_view> Split(std::string_view s, char sep)
{
	std::vector<std::string_view> parts;
	while (!s.empty()) {
		const auto at = s.find(sep);
		const auto p  = s.substr(0, at);
		if (!p.empty()) {
			parts.push_back(p);
		}
		s = at == std::string_view::npos ? std::string_view() : s.substr(at + 1);
	}
	return parts;
}

std::string Join(const std::vector<std::string_view>& parts, size_t from)
{
	std::string out;
	for (size_t i = from; i < parts.size(); ++i) {
		if (i > from) {
			out += '/';
		}
		out += parts[i];
	}
	return out;
}

// hailstone.lua's repo_identity: "owner/repo" (lower case) for a repository, an owner/repo@ref, or a GitHub link
// to one; "" for anything else.
std::string RepoIdentity(std::string_view s)
{
	if (s.size() > 400 || s.find_first_of(" \t\r\n\v\f\\") != std::string_view::npos) {
		return {};
	}
	const std::string lower = Lower(s);
	std::string_view  owner, repo;
	std::string_view  prefix;
	if (lower.rfind("https://", 0) == 0) {
		prefix = "https://";
	}
	else if (lower.rfind("http://", 0) == 0) {
		prefix = "http://";
	}
	const std::string_view after_prefix = std::string_view(lower).substr(prefix.size());
	const bool url = !prefix.empty() || lower.rfind("github.com/", 0) == 0 || lower.rfind("www.github.com/", 0) == 0;
	std::vector<std::string_view> parts;
	if (url) {
		std::string_view host;
		if (after_prefix.rfind("www.github.com/", 0) == 0) {
			host = "www.github.com/";
		}
		else if (after_prefix.rfind("github.com/", 0) == 0) {
			host = "github.com/";
		}
		else {
			return {};
		}
		auto rest = s.substr(prefix.size() + host.size());
		rest      = rest.substr(0, rest.find_first_of("?#"));
		parts     = Split(rest, '/');
		if (parts.size() >= 1) {
			owner = parts[0];
		}
		if (parts.size() >= 2) {
			repo = parts[1];
		}
		if (parts.size() >= 3) {
			const auto path = parts[2];
			if (path == "tree" && parts.size() >= 4) {
				if (!ValidRef(Join(parts, 3))) {
					return {};
				}
			}
			else if (path == "releases" && parts.size() >= 5 && parts[3] == "tag") {
				if (!ValidRef(Join(parts, 4))) {
					return {};
				}
			}
			else if (!(path == "releases" && (parts.size() == 3 || (parts.size() == 4 && parts[3] == "latest")))) {
				return {};
			}
		}
	}
	else {
		auto at = s.find('@');
		if (at != std::string_view::npos) {
			if (!ValidRef(s.substr(at + 1))) {
				return {};
			}
			s = s.substr(0, at);
		}
		const auto slash = s.find('/');
		if (slash == std::string_view::npos || s.find('/', slash + 1) != std::string_view::npos) {
			return {};
		}
		owner = s.substr(0, slash);
		repo  = s.substr(slash + 1);
	}
	if (owner.empty() || repo.empty() || owner.size() > 39 || !AllOf(owner, [](char c) { return Alnum(c) || c == '-'; }) ||
		owner.front() == '-' || owner.back() == '-' || owner.find("--") != std::string_view::npos) {
		return {};
	}
	if (repo.size() > 100 || !AllOf(repo, [](char c) { return Alnum(c) || c == '_' || c == '.' || c == '-'; }) ||
		repo == "." || repo == "..") {
		return {};
	}
	if (repo.size() > 4 && Lower(repo.substr(repo.size() - 4)) == ".git") {
		repo = repo.substr(0, repo.size() - 4);
	}
	return Lower(owner) + "/" + Lower(repo);
}

// hailstone.lua's repositories(text, minimum): a comma-separated list of repositories (each with :version when
// minimum). Empty is a valid list.
bool Repositories(std::string_view text, bool minimum)
{
	if (text.empty()) {
		return true;
	}
	std::string list(text);
	list += ',';
	std::string_view rest = list;
	while (!rest.empty()) {
		const auto comma = rest.find(',');
		const auto entry = Trim(rest.substr(0, comma));
		rest             = rest.substr(comma + 1);
		auto id          = RepoIdentity(entry);
		if (id.empty() && minimum) {
			const auto colon = entry.rfind(':');
			Version    v;
			if (colon != std::string_view::npos && colon + 1 < entry.size() &&
				ParseVersion(Trim(entry.substr(colon + 1)), v)) {
				id = RepoIdentity(Trim(entry.substr(0, colon)));
			}
		}
		if (id.empty()) {
			return false;
		}
	}
	return true;
}

bool TloName(std::string_view s)
{
	return !s.empty() && (Alnum(s[0]) || s[0] == '_') &&
		AllOf(s.substr(1), [](char c) { return Alnum(c) || c == '_' || c == '-'; });
}

// The words of a list value, as hailstone.lua's gmatch("[^ ,]+").
std::vector<std::string_view> Words(std::string_view value)
{
	std::vector<std::string_view> words;
	while (!value.empty()) {
		const auto b = value.find_first_not_of(" ,");
		if (b == std::string_view::npos) {
			break;
		}
		value        = value.substr(b);
		const auto e = value.find_first_of(" ,");
		words.push_back(value.substr(0, e));
		value = e == std::string_view::npos ? std::string_view() : value.substr(e);
	}
	return words;
}

const std::set<std::string_view> kBooleans     = {"on", "off", "yes", "no", "true", "false", "1", "0"};
const std::set<std::string_view> kCapabilities = {"none", "all", "read", "commands", "target", "actions", "move",
	"chat", "events", "ui", "packets", "extend", "login", "net", "web"};
const std::set<std::string_view> kGroups = {"non_rof2", "addon_commands", "movement_automation", "command_helpers"};

// The text a [commands] blocked_message shows: inside its quotes, or the whole (unquoted) value. False when it is
// quoted without a closing quote, or unquoted with a comment character in it (the client would cut it there).
bool MessageText(std::string_view value, std::string_view& text)
{
	if (!value.empty() && (value.front() == '"' || value.front() == '\'')) {
		if (value.size() < 2 || value.back() != value.front()) {
			return false;
		}
		text = value.substr(1, value.size() - 2);
		return true;
	}
	if (value.find_first_of(";#") != std::string_view::npos) {
		return false;
	}
	text = value;
	return true;
}

// Why a known key's value is wrong, or "" when it is right. hailstone.lua's valid_value, kind by kind.
std::string CheckValue(std::string_view kind, std::string_view value)
{
	if (kind == "message") {
		std::string_view text;
		if (!MessageText(value, text)) {
			return "a message with ';' or '#' must be in quotes, and a quote must be closed";
		}
		if (text.size() > kMaxMessageBytes || !ValidUtf8(text)) {
			return fmt::format("expected one line of UTF-8 text of at most {} bytes", kMaxMessageBytes);
		}
		return {};
	}
	if (kind == "login_addresses") {
		std::vector<LoginAddress> addresses;
		std::string               why;
		return ParseLoginAddresses(value, addresses, why) ? "" : why;
	}
	const std::string lower = Lower(value);
	if (kind == "deny") {
		return "the client refusing itself is not used here: use [client] min_build";
	}
	if (kind == "version") {
		Version v;
		return ParseVersion(value, v) ? "" : fmt::format("\"{}\" is not a version (MAJOR.MINOR.PATCH)", value);
	}
	if (kind == "boolean") {
		return kBooleans.count(lower) ? "" : fmt::format("\"{}\" is not on or off", value);
	}
	if (kind == "mode") {
		return lower == "allow" || lower == "deny" ? "" : fmt::format("\"{}\" is not allow or deny", value);
	}
	if (kind == "social_mode") {
		return lower == "off" || lower == "press" || lower == "full" ? ""
			: fmt::format("\"{}\" is not off, press or full", value);
	}
	if (kind == "press_commands") {
		return Unsigned(value, 0, 2147483647) ? "" : fmt::format("\"{}\" is not a number from 0", value);
	}
	if (kind == "min_status") {
		return Unsigned(value, 1, 32767) ? "" : "expected a GM status from 1 through 32767";
	}
	if (kind == "repos" || kind == "required") {
		if (Repositories(value, kind == "required")) {
			return {};
		}
		return kind == "required" ? "expected GitHub repositories (owner/repo or owner/repo:version), separated by ','"
			: "expected GitHub repositories (owner/repo), separated by ','";
	}
	for (const auto word : Words(value)) {
		const std::string low = Lower(word);
		if (kind == "caps" && !kCapabilities.count(low)) {
			return fmt::format("\"{}\" is not a capability", word);
		}
		if (kind == "scripts" &&
			(word.front() == '/' || word.find("..") != std::string_view::npos || word.find('\\') != std::string_view::npos)) {
			return fmt::format("\"{}\" is not a script of the server's scripts folder", word);
		}
		if (kind == "hosts") {
			const bool name = AllOf(word, [](char c) { return Alnum(c) || c == '_' || c == '.' || c == '-'; });
			const bool ip   = word.size() > 2 && word.front() == '[' && word.back() == ']' &&
				AllOf(word.substr(1, word.size() - 2), [](char c) {
					return Digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == ':' || c == '.';
				});
			if (word.size() > 253 || (!name && !ip)) {
				return fmt::format("\"{}\" is not a host name", word);
			}
		}
		if (kind == "suggest" && RepoIdentity(word).empty()) {
			return fmt::format("\"{}\" is not a GitHub repository or a link to one", word);
		}
		if (kind == "groups" && !kGroups.count(low)) {
			return fmt::format("\"{}\" is not a command group", word);
		}
		if (kind == "commands" && word == "/") {
			return "\"/\" is not a command";
		}
		if (kind == "tlo_roots" && !TloName(word)) {
			return fmt::format("\"{}\" is not a TLO root name", word);
		}
		if (kind == "tlo_grants") {
			const auto colon = word.find(':');
			const bool ok    = colon != std::string_view::npos && colon > 0 && colon + 1 < word.size() &&
				word.find(':', colon + 1) == std::string_view::npos &&
				RepoIdentity(word.substr(0, colon)) == Lower(word.substr(0, colon)) && TloName(word.substr(colon + 1));
			if (!ok) {
				return fmt::format("expected owner/repo:TLO, got \"{}\"", word);
			}
		}
		if (kind == "gm_commands") {
			const auto colon = word.rfind(':');
			const bool ok    = colon != std::string_view::npos && colon > 0 && word.substr(0, colon) != "/" &&
				Unsigned(word.substr(colon + 1), 1, 32767);
			if (!ok) {
				return fmt::format("expected command:status from 1 through 32767, got \"{}\"", word);
			}
		}
	}
	return {};
}

// Sections and their keys in rendering order.
using Grouped = std::vector<std::pair<std::string, std::map<std::string, std::string>>>;

Grouped Group(const std::vector<Entry>& entries, bool with_server_keys)
{
	std::map<std::string, std::map<std::string, std::string>> by_section;
	for (const auto& e : entries) {
		if (!with_server_keys && ServerKey(e.section, e.name)) {
			continue;
		}
		by_section[e.section][e.name] = e.value;
	}
	Grouped out;
	for (const auto s : KnownSections()) {
		auto it = by_section.find(std::string(s));
		if (it != by_section.end()) {
			out.emplace_back(it->first, std::move(it->second));
			by_section.erase(it);
		}
	}
	for (auto& [s, keys] : by_section) {
		out.emplace_back(s, std::move(keys));
	}
	return out;
}

std::string Render(const std::vector<Entry>& entries, bool with_server_keys)
{
	std::string out;
	for (const auto& [section, keys] : Group(entries, with_server_keys)) {
		if (keys.empty()) {
			continue;
		}
		if (!out.empty()) {
			out += '\n';
		}
		out += fmt::format("[{}]\n", section);
		for (const auto& [name, value] : keys) {
			out += fmt::format("{} = {}\n", name, value);
		}
	}
	return out;
}

void JsonString(std::string& out, std::string_view s)
{
	out += '"';
	for (char ch : s) {
		const auto c = static_cast<uint8>(ch);
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20 || c == 0x7f) {
				out += fmt::format("\\u{:04x}", c);
			}
			else {
				out += ch;
			}
		}
	}
	out += '"';
}

} // namespace

std::string JsonQuote(std::string_view s)
{
	std::string out;
	JsonString(out, s);
	return out;
}

namespace {

// A host name: labels of 1-63 of a-z, A-Z, 0-9, '-' and '_' (no '-' at either end), split by single dots, at most 253
// bytes in all. An IPv4 address is such a name too.
bool HostName(std::string_view s)
{
	if (s.empty() || s.size() > 253) {
		return false;
	}
	while (true) {
		const auto dot   = s.find('.');
		const auto label = s.substr(0, dot);
		if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
			!AllOf(label, [](char c) { return Alnum(c) || c == '-' || c == '_'; })) {
			return false;
		}
		if (dot == std::string_view::npos) {
			return true;
		}
		s = s.substr(dot + 1);
	}
}

// Four dot-separated numbers of 0-255 without a leading zero; their bytes in out when given.
bool Ipv4(std::string_view s, std::vector<uint8>* out = nullptr)
{
	std::vector<uint8> bytes;
	while (true) {
		const auto dot = s.find('.');
		const auto n   = s.substr(0, dot);
		if (!Unsigned(n, 0, 255) || (n.size() > 1 && n[0] == '0') || bytes.size() == 4) {
			return false;
		}
		bytes.push_back(static_cast<uint8>(std::stoul(std::string(n))));
		if (dot == std::string_view::npos) {
			break;
		}
		s = s.substr(dot + 1);
	}
	if (bytes.size() != 4) {
		return false;
	}
	if (out) {
		*out = std::move(bytes);
	}
	return true;
}

bool Hex(char c) { return Digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// The 16-bit groups of one side of an IPv6 address's "::" (RFC 4291 2.2): groups of 1-4 hex digits split by single
// colons; the last group of the address (last) may be a dotted IPv4 address, two groups. Empty is no groups.
bool Ipv6Groups(std::string_view s, bool last, std::vector<uint16>& groups)
{
	if (s.empty()) {
		return true;
	}
	while (true) {
		const auto colon = s.find(':');
		const auto group = s.substr(0, colon);
		if (colon == std::string_view::npos && last && group.find('.') != std::string_view::npos) {
			std::vector<uint8> b;
			if (!Ipv4(group, &b)) {
				return false;
			}
			groups.push_back(static_cast<uint16>(b[0] << 8 | b[1]));
			groups.push_back(static_cast<uint16>(b[2] << 8 | b[3]));
			return true;
		}
		if (group.empty() || group.size() > 4 || !AllOf(group, Hex)) {
			return false;
		}
		groups.push_back(static_cast<uint16>(std::stoul(std::string(group), nullptr, 16)));
		if (colon == std::string_view::npos) {
			return true;
		}
		s = s.substr(colon + 1);
	}
}

// What is inside the brackets of an IPv6 address (RFC 4291 2.2: eight groups, or fewer with one "::", an IPv4 tail
// allowed); its eight groups in out.
bool Ipv6(std::string_view s, std::vector<uint16>& out)
{
	out.clear();
	if (s.empty() || s.size() > 45) {
		return false;
	}
	const auto gap = s.find("::");
	if (gap == std::string_view::npos) {
		return Ipv6Groups(s, true, out) && out.size() == 8;
	}
	if (s.find("::", gap + 1) != std::string_view::npos) {
		return false; // one "::" at most (":::" is two)
	}
	std::vector<uint16> head, tail;
	if (!Ipv6Groups(s.substr(0, gap), false, head) || !Ipv6Groups(s.substr(gap + 2), true, tail) ||
		head.size() + tail.size() > 7) {
		return false;
	}
	out = head;
	out.resize(8 - tail.size(), 0);
	out.insert(out.end(), tail.begin(), tail.end());
	return true;
}

} // namespace

bool ParseLoginAddresses(std::string_view value, std::vector<LoginAddress>& out, std::string& error)
{
	out.clear();
	if (Trim(value, " \t").empty()) {
		return true;
	}
	std::set<std::pair<std::string, uint16>> seen;
	size_t                                   index = 0;
	std::string_view                         rest  = value;
	while (true) {
		const auto comma = rest.find(',');
		const auto entry = Trim(rest.substr(0, comma), " \t");
		++index;
		const auto fail = [&](const std::string& why) {
			error = fmt::format("entry {} (\"{}\"): {}", index, entry, why);
			out.clear();
			return false;
		};
		if (entry.empty()) {
			return fail("empty (a ',' too many)");
		}
		if (index > kMaxLoginAddresses) {
			error = fmt::format("more than {} addresses", kMaxLoginAddresses);
			out.clear();
			return false;
		}
		std::string_view host, port;
		bool             ipv6 = false;
		if (entry.front() == '[') {
			const auto close = entry.find(']');
			if (close == std::string_view::npos || close + 1 >= entry.size() || entry[close + 1] != ':') {
				return fail("expected [IPv6]:port");
			}
			host = entry.substr(1, close - 1);
			port = entry.substr(close + 2);
			ipv6 = true;
		}
		else {
			const auto colon = entry.find(':');
			if (colon == std::string_view::npos) {
				return fail("expected host:port");
			}
			if (entry.find(':', colon + 1) != std::string_view::npos) {
				return fail("an IPv6 address goes in brackets: [address]:port");
			}
			host = entry.substr(0, colon);
			port = entry.substr(colon + 1);
		}
		// the key an entry is compared by: a name without case, an IPv4 address as written (it has one spelling), an
		// IPv6 address by its eight groups (so "fd00::1" and "fd00:0::1" are one), an IPv4-mapped one as its IPv4
		std::string key;
		if (ipv6) {
			std::vector<uint16> g;
			if (!Ipv6(host, g)) {
				return fail(fmt::format("\"{}\" is not an IPv6 address", host));
			}
			if (g[0] == 0 && g[1] == 0 && g[2] == 0 && g[3] == 0 && g[4] == 0 && g[5] == 0xffff) {
				key = fmt::format("{}.{}.{}.{}", g[6] >> 8, g[6] & 0xff, g[7] >> 8, g[7] & 0xff);
			}
			else {
				key = fmt::format("[{:x}:{:x}:{:x}:{:x}:{:x}:{:x}:{:x}:{:x}]", g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7]);
			}
		}
		else {
			if (!HostName(host)) {
				return fail(fmt::format("\"{}\" is not a host name or an IP address", host));
			}
			// a name made only of digits and dots must be a well-formed IPv4 address
			if (AllOf(host, [](char c) { return Digit(c) || c == '.'; }) && !Ipv4(host)) {
				return fail(fmt::format("\"{}\" is not an IPv4 address", host));
			}
			key = Lower(host);
		}
		if (!Unsigned(port, 1, 65535) || port[0] == '0') {
			return fail(fmt::format("\"{}\" is not a port from 1 through 65535", port));
		}
		LoginAddress a{std::string(host), static_cast<uint16>(std::stoul(std::string(port)))};
		if (!seen.emplace(key, a.port).second) {
			return fail("listed twice");
		}
		out.push_back(std::move(a));
		if (comma == std::string_view::npos) {
			return true;
		}
		rest = rest.substr(comma + 1);
	}
}

bool ParseVersion(std::string_view s, Version& out)
{
	Version v;
	if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) {
		s.remove_prefix(1);
	}
	const auto plus = s.find('+');
	if (plus != std::string_view::npos) {
		if (!Identifiers(s.substr(plus + 1), false, nullptr)) {
			return false;
		}
		s = s.substr(0, plus);
	}
	const auto dash = s.find('-');
	if (dash != std::string_view::npos) {
		if (!Identifiers(s.substr(dash + 1), true, &v.pre)) {
			return false;
		}
		s = s.substr(0, dash);
	}
	uint32* parts[] = {&v.major, &v.minor, &v.patch};
	for (int i = 0; i < 3; ++i) {
		const auto dot = s.find('.');
		if ((i < 2) == (dot == std::string_view::npos)) {
			return false;
		}
		const auto n = s.substr(0, dot);
		if (!VersionNumber(n)) {
			return false;
		}
		uint64 x = 0;
		for (char c : n) {
			x = x * 10 + static_cast<uint64>(c - '0');
		}
		*parts[i] = static_cast<uint32>(x);
		s = i < 2 ? s.substr(dot + 1) : std::string_view();
	}
	out = std::move(v);
	return true;
}

int CompareVersions(const Version& a, const Version& b)
{
	if (a.major != b.major) {
		return a.major < b.major ? -1 : 1;
	}
	if (a.minor != b.minor) {
		return a.minor < b.minor ? -1 : 1;
	}
	if (a.patch != b.patch) {
		return a.patch < b.patch ? -1 : 1;
	}
	if (a.pre.empty() || b.pre.empty()) {
		return a.pre.empty() == b.pre.empty() ? 0 : (a.pre.empty() ? 1 : -1);
	}
	for (size_t i = 0; i < a.pre.size() && i < b.pre.size(); ++i) {
		const auto& x  = a.pre[i];
		const auto& y  = b.pre[i];
		const bool  xn = AllOf(x, Digit);
		const bool  yn = AllOf(y, Digit);
		if (xn && yn) {
			if (x.size() != y.size()) {
				return x.size() < y.size() ? -1 : 1;
			}
			if (x != y) {
				return x < y ? -1 : 1;
			}
		}
		else if (xn != yn) {
			return xn ? -1 : 1; // numeric identifiers are below text ones
		}
		else if (x != y) {
			return x < y ? -1 : 1;
		}
	}
	if (a.pre.size() != b.pre.size()) {
		return a.pre.size() < b.pre.size() ? -1 : 1;
	}
	return 0;
}

const std::vector<std::string_view>& KnownSections()
{
	static const std::vector<std::string_view> order = {"client", "scripts", "plugins", "assets", "socials",
		"abilities", "camping", "map", "movement", "qol", "management", "commands", "tlos", "addons", "web", "login"};
	return order;
}

bool KnownSection(std::string_view section)
{
	return Schema().count(section) != 0;
}

std::string_view KeyKind(std::string_view section, std::string_view name)
{
	const auto s = Schema().find(section);
	if (s == Schema().end()) {
		return {};
	}
	const auto k = s->second.find(name);
	return k == s->second.end() ? std::string_view() : k->second;
}

std::vector<std::pair<std::string_view, std::string_view>> KnownKeys(std::string_view section)
{
	std::vector<std::pair<std::string_view, std::string_view>> out;
	const auto s = Schema().find(section);
	if (s != Schema().end()) {
		out.assign(s->second.begin(), s->second.end());
	}
	return out;
}

bool ServerKey(std::string_view section, std::string_view name)
{
	return section == "client" && name == "min_build";
}

bool Validate(const std::vector<Entry>& entries, Report& report)
{
	const size_t errors_before = report.errors.size();
	std::set<std::pair<std::string, std::string>> seen;
	for (const auto& e : entries) {
		const auto where = fmt::format("{}.{}", e.section, e.name);
		const auto error = [&](const std::string& why) { report.errors.push_back(fmt::format("{}: {}", where, why)); };

		if (!WellFormedName(e.section, kMaxSectionLength)) {
			error(fmt::format("a section name is 1 to {} of a-z, 0-9 and _", kMaxSectionLength));
			continue;
		}
		if (!WellFormedName(e.name, kMaxNameLength)) {
			error(fmt::format("a key name is 1 to {} of a-z, 0-9 and _", kMaxNameLength));
			continue;
		}
		if (!seen.emplace(e.section, e.name).second) {
			error("set twice");
			continue;
		}
		if (e.value.size() > kMaxValueLength) {
			error(fmt::format("the value has {} bytes, more than {}", e.value.size(), kMaxValueLength));
			continue;
		}
		if (e.value.find_first_of("\r\n") != std::string::npos) {
			error("the value holds a line end");
			continue;
		}
		if (Trim(e.value, " \t").size() != e.value.size()) {
			error("the value has blanks at its start or end");
			continue;
		}

		const auto kind = KeyKind(e.section, e.name);
		if (kind != "message") {
			// the client cuts a value at ';' or '#' (a comment) and the editor refuses control bytes
			if (std::any_of(e.value.begin(), e.value.end(), [](char ch) {
					const auto c = static_cast<uint8>(ch);
					return c < 0x20 || c == 0x7f || c == ';' || c == '#';
				})) {
				error("the value holds a control character, ';' or '#' (the client reads those as a comment)");
				continue;
			}
		}
		if (!kind.empty()) {
			const auto why = CheckValue(kind, e.value);
			if (!why.empty()) {
				error(why);
			}
			continue;
		}
		if (KnownSection(e.section)) {
			report.warnings.push_back(
				fmt::format("{}: not a key Hailstone knows (a typo, or a newer client's); kept and sent", where)
			);
		}
		// an unknown section is the server's own, for its scripts (hailstone.server_rule): kept as it is
	}

	if (report.errors.size() == errors_before) {
		const auto size = RenderForClient(entries).size();
		if (size > kMaxClientBytes) {
			report.errors.push_back(
				fmt::format("policy: the client form has {} bytes, more than {}", size, kMaxClientBytes)
			);
		}
	}
	return report.errors.size() == errors_before;
}

std::string RenderForClient(const std::vector<Entry>& entries)
{
	return Render(entries, false);
}

std::string RenderAll(const std::vector<Entry>& entries)
{
	return Render(entries, true);
}

namespace {

constexpr std::string_view kServerMinBuild  = "client.min_build";
constexpr std::string_view kServerFastCamp  = "camping.client_fast_camp";
const std::set<std::string_view> kTrue  = {"on", "yes", "true", "1"};
const std::set<std::string_view> kFalse = {"off", "no", "false", "0"};

const Entry* FindEntry(const std::vector<Entry>& entries, std::string_view section, std::string_view name)
{
	const Entry* found = nullptr;
	for (const auto& e : entries) {
		if (e.section == section && e.name == name) {
			found = &e; // the last one, as the client reads a key set twice
		}
	}
	return found;
}

} // namespace

std::string RenderServer(const std::vector<Entry>& entries)
{
	std::string out;
	if (const auto* e = FindEntry(entries, "client", "min_build")) {
		out += fmt::format("{} = {}\n", kServerMinBuild, e->value);
	}
	if (const auto* e = FindEntry(entries, "camping", "client_fast_camp")) {
		const auto lower = Lower(e->value);
		const auto value = kTrue.count(lower) ? std::string("on") : kFalse.count(lower) ? std::string("off") : e->value;
		out += fmt::format("{} = {}\n", kServerFastCamp, value);
	}
	return out;
}

bool ServerPolicy::operator==(const ServerPolicy& o) const
{
	if (client_fast_camp != o.client_fast_camp || min_build.has_value() != o.min_build.has_value()) {
		return false;
	}
	return !min_build || CompareVersions(*min_build, *o.min_build) == 0;
}

bool ParseServer(std::string_view payload, ServerPolicy& out, std::string& error)
{
	ServerPolicy p;
	bool         seen_build = false, seen_camp = false;
	while (!payload.empty()) {
		const auto end  = payload.find('\n');
		const auto line = payload.substr(0, end);
		payload         = end == std::string_view::npos ? std::string_view() : payload.substr(end + 1);
		if (end == std::string_view::npos) {
			error = fmt::format("server policy: the last line has no line end: \"{}\"", line);
			return false;
		}
		const auto eq = line.find(" = ");
		if (eq == std::string_view::npos) {
			error = fmt::format("server policy: \"{}\" is not \"name = value\"", line);
			return false;
		}
		const auto name  = line.substr(0, eq);
		const auto value = line.substr(eq + 3);
		if (name == kServerMinBuild && !seen_build && !seen_camp) {
			Version v;
			if (!ParseVersion(value, v)) {
				error = fmt::format("server policy: {}: \"{}\" is not a version", name, value);
				return false;
			}
			p.min_build = std::move(v);
			seen_build  = true;
		}
		else if (name == kServerFastCamp && !seen_camp) {
			if (value != "on" && value != "off") {
				error = fmt::format("server policy: {}: \"{}\" is not on or off", name, value);
				return false;
			}
			p.client_fast_camp = value == "on";
			seen_camp          = true;
		}
		else {
			error = fmt::format("server policy: \"{}\" is not expected here", line);
			return false;
		}
	}
	out = std::move(p);
	return true;
}

ServerPolicy ParseServer(std::string_view payload)
{
	ServerPolicy p;
	while (!payload.empty()) {
		const auto end  = payload.find('\n');
		const auto line = payload.substr(0, end);
		payload         = end == std::string_view::npos ? std::string_view() : payload.substr(end + 1);
		const auto eq   = line.find('=');
		if (eq == std::string_view::npos) {
			continue;
		}
		auto name  = line.substr(0, eq);
		auto value = line.substr(eq + 1);
		while (!name.empty() && name.back() == ' ') {
			name.remove_suffix(1);
		}
		while (!value.empty() && value.front() == ' ') {
			value.remove_prefix(1);
		}
		if (name == kServerMinBuild) {
			Version v;
			if (ParseVersion(value, v)) {
				p.min_build = std::move(v);
			}
		}
		else if (name == kServerFastCamp) {
			const auto lower = Lower(value);
			if (kTrue.count(lower)) {
				p.client_fast_camp = true;
			}
			else if (kFalse.count(lower)) {
				p.client_fast_camp = false;
			}
		}
	}
	return p;
}

std::string Describe(const ServerPolicy& policy)
{
	std::string build = "no min_build";
	if (policy.min_build) {
		const auto& v = *policy.min_build;
		build         = fmt::format("min_build {}.{}.{}", v.major, v.minor, v.patch);
		for (size_t i = 0; i < v.pre.size(); ++i) {
			build += (i == 0 ? "-" : ".") + v.pre[i];
		}
	}
	return fmt::format("{}, client_fast_camp {}", build, policy.client_fast_camp ? "on" : "off");
}

bool ParseBuild(std::string_view build, Version& out)
{
	while (!build.empty() && build.front() == ' ') {
		build.remove_prefix(1);
	}
	const auto blank = build.find_first_of(" \t");
	if (blank != std::string_view::npos) {
		build = build.substr(0, blank);
	}
	return !build.empty() && ParseVersion(build, out);
}

bool BuildAdmitted(const ServerPolicy& policy, std::string_view build)
{
	if (!policy.min_build) {
		return true;
	}
	Version v;
	return ParseBuild(build, v) && CompareVersions(v, *policy.min_build) >= 0;
}

bool LogoutAllowed(const ServerPolicy& policy, const LogoutFacts& facts)
{
	if (facts.camp_finished || facts.gm) {
		return true;
	}
	if (facts.camping && facts.camp_remaining_ms <= kCampFinishGraceMs) {
		return true; // the full camp, all but done (in combat too, as a finished one)
	}
	return policy.client_fast_camp && facts.camping && !facts.in_combat;
}

bool ParseCfg(std::string_view text, std::vector<Entry>& out, std::string& error)
{
	if (text.substr(0, 3) == "\xef\xbb\xbf") {
		text.remove_prefix(3);
	}
	std::vector<Entry>                            entries;
	std::set<std::pair<std::string, std::string>> seen;
	std::string                                   section;
	bool                                          in_section = false;
	size_t                                        line_no    = 0;
	while (!text.empty()) {
		const auto nl   = text.find('\n');
		auto       line = text.substr(0, nl);
		text            = nl == std::string_view::npos ? std::string_view() : text.substr(nl + 1);
		++line_no;
		const auto syntax = Trim(line, " \t\r");
		if (syntax.empty() || syntax.front() == ';' || syntax.front() == '#') {
			continue;
		}
		if (syntax.front() == '[') {
			const auto close = syntax.find(']');
			section    = Lower(Trim(syntax.substr(1, close == std::string_view::npos ? std::string_view::npos : close - 1), " \t"));
			in_section = true;
			if (section.empty()) {
				error = fmt::format("line {}: a section without a name", line_no);
				return false;
			}
			continue;
		}
		const auto eq = syntax.find('=');
		if (eq == std::string_view::npos) {
			error = fmt::format("line {}: not a [section] or a name = value line", line_no);
			return false;
		}
		if (!in_section) {
			error = fmt::format("line {}: a key before the first [section]", line_no);
			return false;
		}
		const auto name = Lower(Trim(syntax.substr(0, eq), " \t"));
		if (name.empty()) {
			error = fmt::format("line {}: a value without a name", line_no);
			return false;
		}
		const auto raw = Trim(syntax.substr(eq + 1), " \t");
		std::string value;
		if (section == "commands" && name == "blocked_message" && !raw.empty() && (raw.front() == '"' || raw.front() == '\'')) {
			// the client's blocked_message_value: the last matching quote that only a comment follows
			bool found = false;
			for (auto close = raw.rfind(raw.front()); close != std::string_view::npos && close > 0;
				 close = raw.rfind(raw.front(), close - 1)) {
				const auto after = Trim(raw.substr(close + 1), " \t");
				if (after.empty() || after.front() == '#' || after.front() == ';') {
					value = std::string(raw.substr(0, close + 1));
					found = true;
					break;
				}
			}
			if (!found) {
				error = fmt::format("line {}: [commands] blocked_message: the quote is not closed", line_no);
				return false;
			}
		}
		else {
			value = std::string(Trim(raw.substr(0, raw.find_first_of(";#")), " \t"));
		}
		if (!seen.emplace(section, name).second) {
			error = fmt::format("line {}: [{}] {} is set twice", line_no, section, name);
			return false;
		}
		entries.push_back(Entry{section, name, std::move(value)});
	}
	out = std::move(entries);
	return true;
}

std::string ToJson(const std::vector<Entry>& entries)
{
	std::vector<const Entry*> sorted;
	for (const auto& e : entries) {
		sorted.push_back(&e);
	}
	std::sort(sorted.begin(), sorted.end(), [](const Entry* a, const Entry* b) {
		return std::tie(a->section, a->name) < std::tie(b->section, b->name);
	});
	std::string out = "[";
	for (size_t i = 0; i < sorted.size(); ++i) {
		if (i) {
			out += ',';
		}
		out += "{\"section\":";
		JsonString(out, sorted[i]->section);
		out += ",\"name\":";
		JsonString(out, sorted[i]->name);
		out += ",\"value\":";
		JsonString(out, sorted[i]->value);
		out += '}';
	}
	out += ']';
	return out;
}

} // namespace hs::policy
