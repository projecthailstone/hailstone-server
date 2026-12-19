#include "common/hailstone/addon_manifest.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <set>

namespace hailstone {

namespace {

constexpr std::size_t kMaxManifest = 64 * 1024;
constexpr std::size_t kMaxText = 200;
constexpr std::size_t kMaxDependencies = 16;
constexpr std::size_t kMaxSettings = 64;
constexpr std::string_view kSignature = "signature ";

std::vector<std::string_view> fields(std::string_view line)
{
	std::vector<std::string_view> out;
	std::size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
		std::size_t j = i;
		while (j < line.size() && line[j] != ' ' && line[j] != '\t') ++j;
		if (j > i) out.push_back(line.substr(i, j - i));
		i = j;
	}
	return out;
}

std::string_view trimmed(std::string_view r)
{
	while (!r.empty() && (r.front() == ' ' || r.front() == '\t')) r.remove_prefix(1);
	while (!r.empty() && (r.back() == ' ' || r.back() == '\t')) r.remove_suffix(1);
	return r;
}

// The rest of the line after its first `skip` fields, trimmed.
std::string_view rest_after(std::string_view line, int skip)
{
	std::size_t i = 0;
	for (int n = 0; n < skip; ++n) {
		while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
		while (i < line.size() && line[i] != ' ' && line[i] != '\t') ++i;
	}
	return trimmed(line.substr(std::min(i, line.size())));
}

bool shown_text(std::string_view s)
{
	if (s.empty() || s.size() > kMaxText) return false;
	for (char c : s)
		if (static_cast<unsigned char>(c) < ' ' || c == 0x7f) return false;
	return true;
}

bool cap_word(std::string_view s)
{
	if (s.empty() || s.size() > 16) return false;
	for (char c : s)
		if (!((c >= 'a' && c <= 'z') || c == '_')) return false;
	return true;
}

bool setting_name_ok(std::string_view s)
{
	if (s.empty() || s.size() > 32) return false;
	for (char c : s)
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
	return true;
}

// A Lua file inside the add-on's folder: name.lua or folder/name.lua, nothing that leaves it.
bool main_file_ok(std::string_view s)
{
	if (s.size() < 5 || s.size() > 100 || s.substr(s.size() - 4) != ".lua" || s[0] == '/' || s[0] == '.') return false;
	for (char c : s)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
		      c == '.' || c == '/'))
			return false;
	return s.find("..") == std::string_view::npos && s.find("//") == std::string_view::npos;
}

bool iequals(std::string_view a, std::string_view b)
{
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
		       return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
	       });
}

std::nullopt_t fail(std::string* error, std::string why)
{
	if (error) *error = std::move(why);
	return std::nullopt;
}

std::optional<AddonDependency> parse_dependency(std::string_view text, bool required)
{
	auto f = fields(text);
	// <name> [<version>] [<source>]: the client's form; the source is for the client's installer and not used here.
	if (f.empty() || f.size() > 3 || !addon_name_ok(f[0])) return std::nullopt;
	AddonDependency d;
	d.name     = std::string(f[0]);
	d.required = required;
	if (f.size() >= 2) {
		if (auto v = parse_addon_version(f[1])) {
			d.min_version      = v;
			d.min_version_text = std::string(f[1]);
		} else if (f.size() == 3 || f[1].find('/') == std::string_view::npos) {
			return std::nullopt;
		}
	}
	return d;
}

} // namespace

std::optional<AddonVersion> parse_addon_version(std::string_view text)
{
	auto dash = text.find('-');
	if (dash != std::string_view::npos) {
		if (dash + 1 >= text.size()) return std::nullopt;
		text = text.substr(0, dash);
	}
	AddonVersion v;
	int* parts[] = {&v.major, &v.minor, &v.patch};
	int n = 0;
	while (true) {
		if (n == 3 || text.empty()) return std::nullopt;
		auto dot = text.find('.');
		auto part = text.substr(0, dot);
		if (part.empty() || part.size() > 9) return std::nullopt;
		auto [end, ec] = std::from_chars(part.data(), part.data() + part.size(), *parts[n]);
		if (ec != std::errc{} || end != part.data() + part.size()) return std::nullopt;
		++n;
		if (dot == std::string_view::npos) break;
		text.remove_prefix(dot + 1);
	}
	return v;
}

bool addon_name_ok(std::string_view name)
{
	if (name.empty() || name.size() > 32) return false;
	for (std::size_t i = 0; i < name.size(); ++i) {
		const char c = name[i];
		const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
		if (!alnum && (i == 0 || (c != '-' && c != '_'))) return false;
	}
	return true;
}

bool server_addon_cap_ok(std::string_view cap)
{
	return std::find(std::begin(kServerAddonCaps), std::end(kServerAddonCaps), cap) != std::end(kServerAddonCaps);
}

std::string_view addon_setting_type_name(AddonSettingType type)
{
	switch (type) {
		case AddonSettingType::Int: return "int";
		case AddonSettingType::Number: return "number";
		case AddonSettingType::Bool: return "bool";
		default: return "string";
	}
}

bool addon_setting_value_ok(AddonSettingType type, std::string_view value, std::string* normal)
{
	switch (type) {
		case AddonSettingType::Int: {
			long long v = 0;
			auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), v);
			if (value.empty() || ec != std::errc{} || end != value.data() + value.size()) return false;
			if (normal) *normal = std::to_string(v);
			return true;
		}
		case AddonSettingType::Number: {
			double v = 0;
			auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), v);
			if (value.empty() || ec != std::errc{} || end != value.data() + value.size() || !std::isfinite(v))
				return false;
			if (normal) *normal = std::string(value);
			return true;
		}
		case AddonSettingType::Bool:
			if (value == "true" || value == "1" || value == "on" || value == "yes") {
				if (normal) *normal = "true";
				return true;
			}
			if (value == "false" || value == "0" || value == "off" || value == "no") {
				if (normal) *normal = "false";
				return true;
			}
			return false;
		default:
			if (value.size() > 1000) return false;
			for (char c : value)
				if (static_cast<unsigned char>(c) < ' ' && c != '\t') return false;
			if (normal) *normal = std::string(value);
			return true;
	}
}

bool ServerAddonManifest::HasCap(std::string_view cap) const
{
	return std::find(caps.begin(), caps.end(), cap) != caps.end();
}

const AddonSetting* ServerAddonManifest::Setting(std::string_view n) const
{
	for (const auto& s : settings)
		if (s.name == n) return &s;
	return nullptr;
}

std::optional<ServerAddonManifest> parse_server_addon_manifest(std::string_view text, std::string* error)
{
	if (text.size() > kMaxManifest) return fail(error, "the manifest is too large");

	// The signature, as the client's: everything before its line, which ends the file.
	std::string_view body = text;
	for (std::size_t at = 0; at < text.size();) {
		if (text.substr(at, kSignature.size()) == kSignature) {
			body = text.substr(0, at);
			break;
		}
		std::size_t nl = text.find('\n', at);
		if (nl == std::string_view::npos) break;
		at = nl + 1;
	}
	std::optional<Ed25519Signature> signature;
	if (body.size() != text.size()) {
		std::string_view sig_line = text.substr(body.size());
		if (!sig_line.empty() && sig_line.back() == '\n') sig_line.remove_suffix(1);
		if (!sig_line.empty() && sig_line.back() == '\r') sig_line.remove_suffix(1);
		if (sig_line.find('\n') != std::string_view::npos) return fail(error, "the manifest has lines after its signature");
		signature = hex_decode<64>(sig_line.substr(kSignature.size()));
		if (!signature) return fail(error, "the signature is not readable");
	}

	ServerAddonManifest m;
	bool header = false, have_name = false, have_kind = false, have_version = false, have_caps = false;
	bool have_api = false, have_main = false;
	std::optional<Ed25519PublicKey> key;
	std::size_t at = 0;
	int line_no = 0;
	while (at < body.size()) {
		std::size_t nl = body.find('\n', at);
		if (nl == std::string_view::npos) nl = body.size();
		std::string_view line = body.substr(at, nl - at);
		at = nl + 1;
		++line_no;
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		const auto f = fields(line);
		if (f.empty() || f[0][0] == '#') continue;
		const std::string where = "line " + std::to_string(line_no);
		if (!header) {
			if (f.size() != 2 || f[0] != "hailstone-addon") return fail(error, "this is not a Hailstone add-on manifest");
			if (f[1] != "1") return fail(error, "the manifest is version " + std::string(f[1]) + ", newer than this server reads");
			header = true;
		} else if (f[0] == "name") {
			if (f.size() != 2 || !addon_name_ok(f[1]) || have_name) return fail(error, where + " has a bad name");
			m.name = std::string(f[1]);
			have_name = true;
		} else if (f[0] == "kind") {
			if (f.size() != 2 || have_kind) return fail(error, where + " has a bad kind");
			if (f[1] != "server") return fail(error, "not a server add-on (kind " + std::string(f[1]) + ")");
			have_kind = true;
		} else if (f[0] == "version" || f[0] == "min_server") {
			auto v = f.size() == 2 ? parse_addon_version(f[1]) : std::nullopt;
			const bool version = f[0] == "version";
			if (!v || (version ? have_version : m.min_server.has_value()))
				return fail(error, where + " has a bad " + std::string(f[0]));
			if (version) {
				m.version      = *v;
				m.version_text = std::string(f[1]);
				have_version   = true;
			} else {
				m.min_server = v;
			}
		} else if (f[0] == "api") {
			int api = 0;
			auto [end, ec] = f.size() == 2 ? std::from_chars(f[1].data(), f[1].data() + f[1].size(), api)
			                               : std::from_chars_result{nullptr, std::errc::invalid_argument};
			if (have_api || ec != std::errc{} || end != f[1].data() + f[1].size() || api < 1)
				return fail(error, where + " has a bad api");
			m.api    = api;
			have_api = true;
		} else if (f[0] == "main") {
			if (have_main || f.size() != 2 || !main_file_ok(f[1])) return fail(error, where + " has a bad main file");
			m.main    = std::string(f[1]);
			have_main = true;
		} else if (f[0] == "author" || f[0] == "description") {
			const std::string_view r = rest_after(line, 1);
			if (!shown_text(r)) return fail(error, where + " has a bad " + std::string(f[0]));
			(f[0] == "author" ? m.author : m.description) = std::string(r);
		} else if (f[0] == "caps") {
			if (have_caps) return fail(error, where + " repeats caps");
			have_caps = true;
			std::string_view r = rest_after(line, 1);
			while (!r.empty()) {
				std::size_t end = r.find_first_of(", \t");
				std::string_view w = r.substr(0, end);
				r = end == std::string_view::npos ? std::string_view() : r.substr(end + 1);
				if (w.empty()) continue;
				if (!cap_word(w)) return fail(error, where + " has a bad capability");
				if (w == "none") continue;
				if (!server_addon_cap_ok(w)) return fail(error, where + ": no server add-on capability is called " + std::string(w));
				if (!m.HasCap(w)) m.caps.emplace_back(w);
			}
		} else if (f[0] == "requires" || f[0] == "wants") {
			auto dep = parse_dependency(rest_after(line, 1), f[0] == "requires");
			if (!dep) return fail(error, where + " has a bad " + std::string(f[0]));
			for (const auto& d : m.dependencies)
				if (iequals(d.name, dep->name)) return fail(error, where + " names " + dep->name + " again");
			if (m.dependencies.size() >= kMaxDependencies) return fail(error, "the manifest names too many other add-ons");
			m.dependencies.push_back(std::move(*dep));
		} else if (f[0] == "setting") {
			if (f.size() < 4 || !setting_name_ok(f[1])) return fail(error, where + " has a bad setting (setting <name> <type> <default>)");
			AddonSetting s;
			s.name = std::string(f[1]);
			if (f[2] == "int") s.type = AddonSettingType::Int;
			else if (f[2] == "number") s.type = AddonSettingType::Number;
			else if (f[2] == "bool") s.type = AddonSettingType::Bool;
			else if (f[2] == "string") s.type = AddonSettingType::String;
			else return fail(error, where + ": a setting's type is int, number, bool or string");
			std::string_view def = s.type == AddonSettingType::String ? rest_after(line, 3) : f[3];
			if (s.type != AddonSettingType::String && f.size() > 4) s.description = std::string(rest_after(line, 4));
			if (!addon_setting_value_ok(s.type, def, &s.default_value)) return fail(error, where + " has a bad default for " + s.name);
			if (m.Setting(s.name)) return fail(error, where + " repeats the setting " + s.name);
			if (m.settings.size() >= kMaxSettings) return fail(error, "the manifest has too many settings");
			m.settings.push_back(std::move(s));
		} else if (f[0] == "key") {
			if (f.size() != 2 || key) return fail(error, where + " has a bad key");
			key = hex_decode<32>(f[1]);
			if (!key) return fail(error, where + " has a bad key");
		}
		// Any other record is a later version's, or the client's.
	}
	if (!header) return fail(error, "this is not a Hailstone add-on manifest");
	if (!have_name) return fail(error, "the manifest has no name");
	if (!have_kind) return fail(error, "the manifest has no kind (kind server)");
	if (!have_version) return fail(error, "the manifest has no version");
	if (!have_caps) return fail(error, "the manifest does not say what it needs (caps)");
	for (const auto& d : m.dependencies)
		if (iequals(d.name, m.name)) return fail(error, "the manifest names itself in " + std::string(d.required ? "requires" : "wants"));
	if (key && !signature) return fail(error, "the manifest has a key but no signature");
	if (signature && !key) return fail(error, "the manifest is signed but does not give its key");
	if (key) {
		if (!ed25519_verify(*signature, *key, body)) return fail(error, "the signature does not match its key");
		m.key = key;
	}
	return m;
}

AddonLoadPlan plan_addon_load(const std::vector<ServerAddonManifest>& manifests)
{
	AddonLoadPlan plan;
	std::map<std::string, const ServerAddonManifest*> by_name;
	for (const auto& m : manifests) {
		if (by_name.count(m.name)) {
			plan.refused[m.name] = "two add-ons are called " + m.name;
			continue;
		}
		by_name[m.name] = &m;
	}
	for (const auto& [name, why] : plan.refused) {
		by_name.erase(name);
	}

	// Refuse, until nothing changes, each add-on whose required add-on is missing, too old or refused.
	bool changed = true;
	while (changed) {
		changed = false;
		for (auto it = by_name.begin(); it != by_name.end();) {
			std::string why;
			for (const auto& d : it->second->dependencies) {
				if (!d.required) continue;
				auto dep = by_name.find(d.name);
				if (dep == by_name.end()) {
					why = plan.refused.count(d.name) ? "needs " + d.name + ", which cannot load" : "needs " + d.name + ", which is not installed";
					break;
				}
				if (d.min_version && dep->second->version < *d.min_version) {
					why = "needs " + d.name + " " + d.min_version_text + " or later (" + dep->second->version_text + " is installed)";
					break;
				}
			}
			if (!why.empty()) {
				plan.refused[it->first] = why;
				it = by_name.erase(it);
				changed = true;
			} else {
				++it;
			}
		}
	}

	// Kahn's order: an add-on after what it requires and the wanted add-ons that load; ties in name order.
	std::map<std::string, std::set<std::string>> waits_for;
	for (const auto& [name, m] : by_name) {
		auto& w = waits_for[name];
		for (const auto& d : m->dependencies)
			if (by_name.count(d.name)) w.insert(d.name);
	}
	while (!waits_for.empty()) {
		std::string next;
		for (const auto& [name, w] : waits_for) {
			if (w.empty()) {
				next = name;
				break;
			}
		}
		if (next.empty()) {
			// What is left waits in a cycle: a cycle of wants breaks at its first name, one of requires refuses all.
			bool broke = false;
			for (auto& [name, w] : waits_for) {
				for (auto it = w.begin(); it != w.end(); ++it) {
					bool required = false;
					for (const auto& d : by_name[name]->dependencies)
						if (d.name == *it) required = d.required;
					if (!required) {
						w.erase(it);
						broke = true;
						break;
					}
				}
				if (broke) break;
			}
			if (!broke) {
				for (const auto& [name, w] : waits_for) plan.refused[name] = "requires add-ons that require it (a cycle)";
				break;
			}
			continue;
		}
		plan.order.push_back(next);
		waits_for.erase(next);
		for (auto& [name, w] : waits_for) w.erase(next);
	}
	return plan;
}

} // namespace hailstone
