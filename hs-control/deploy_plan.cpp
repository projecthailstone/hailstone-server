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
#include "hs-control/deploy_plan.h"

#include "common/hailstone_protocol.h"
#include "hs-control/host_roll.h"

#include "fmt/format.h"

#include <algorithm>
#include <set>

namespace hs::control::deploy {

namespace {

// The estimate's figures (hot-patch-ops.md 7.5): a planned move about 2 s with its checks; an idle host 43 MB
// (zone-hosts.md 4.10); a loaded zone about 170 MB; a world handover a few seconds.
constexpr int kMoveSeconds     = 2;
constexpr int kHostBaselineMb  = 43;
constexpr int kZoneMb          = 170;
constexpr int kWorldSeconds    = 10;

int IntAt(const json& j, const char* a, const char* b, int fallback = -1)
{
	if (!j.is_object() || !j.contains(a) || !j[a].is_object() || !j[a].contains(b) || !j[a][b].is_number_integer()) {
		return fallback;
	}
	return j[a][b].get<int>();
}

int IntOf(const json& j, const char* a, int fallback = -1)
{
	if (!j.is_object() || !j.contains(a) || !j[a].is_number_integer()) {
		return fallback;
	}
	return j[a].get<int>();
}

std::string StrOf(const json& j, const char* a)
{
	if (!j.is_object() || !j.contains(a) || !j[a].is_string()) {
		return "";
	}
	return j[a].get<std::string>();
}

std::string Short(const std::string& release)
{
	return release.substr(0, 12);
}

std::string Join(const std::vector<std::string>& v, const char* sep = ", ")
{
	std::string out;
	for (const auto& s : v) {
		if (!out.empty()) {
			out += sep;
		}
		out += s;
	}
	return out;
}

std::string JoinInts(const std::vector<int>& v)
{
	std::vector<std::string> s;
	for (int i : v) {
		s.push_back(std::to_string(i));
	}
	return Join(s);
}

bool Quieter(const Zone& a, const Zone& b)
{
	if (a.players != b.players) {
		return a.players < b.players;
	}
	if (a.short_name != b.short_name) {
		return a.short_name < b.short_name;
	}
	return a.instance < b.instance;
}

int Players(const Host& h)
{
	int n = 0;
	for (const auto& z : h.zones) {
		n += z.players;
	}
	return n;
}

// The zone_state map's section, or null.
const json* Section(const json& m, const std::string& name)
{
	if (!m.is_object() || !m.contains("zone_state") || !m["zone_state"].is_object()) {
		return nullptr;
	}
	const auto& zs = m["zone_state"];
	auto        it = zs.find(name);
	return it == zs.end() || !it->is_object() ? nullptr : &*it;
}

bool Reads(const json& section, int major)
{
	if (!section.contains("reads") || !section["reads"].is_array()) {
		return false;
	}
	for (const auto& v : section["reads"]) {
		if (v.is_number_integer() && v.get<int>() == major) {
			return true;
		}
	}
	return false;
}

int WriteOf(const json& section)
{
	return section.contains("write") && section["write"].is_number_integer() ? section["write"].get<int>() : -1;
}

bool Droppable(const json& section)
{
	return section.contains("droppable") && section["droppable"].is_boolean() && section["droppable"].get<bool>();
}

void Setting(const json& block, const char* key, int low, int high, int& out, std::vector<std::string>* problems,
	const char* where)
{
	if (!block.contains(key)) {
		return;
	}
	const auto& v = block[key];
	if (!v.is_number_integer() || v.get<int64_t>() < low || v.get<int64_t>() > high) {
		if (problems) {
			problems->push_back(fmt::format("{}.{} must be an integer from {} to {}; {} kept", where, key, low, high, out));
		}
		return;
	}
	out = v.get<int>();
}

void Setting(const json& block, const char* key, bool& out, std::vector<std::string>* problems, const char* where)
{
	if (!block.contains(key)) {
		return;
	}
	if (!block[key].is_boolean()) {
		if (problems) {
			problems->push_back(fmt::format("{}.{} must be true or false; {} kept", where, key, out));
		}
		return;
	}
	out = block[key].get<bool>();
}

} // namespace

// --- Settings, options, zones ---

json Settings::Json() const
{
	return json{
		{"allow_dev", allow_dev},
		{"canary_minutes", canary_minutes},
		{"parallel_pairs", parallel_pairs},
		{"parallel_moves", parallel_moves},
		{"keep_r_hosts", keep_r_hosts},
		{"rollback_minutes", rollback_minutes},
		{"max_zones", max_zones},
	};
}

Settings ParseSettings(const json& root, std::vector<std::string>* problems)
{
	Settings s;
	if (!root.is_object()) {
		return s;
	}
	if (root.contains("deploy")) {
		const auto& d = root["deploy"];
		if (!d.is_object()) {
			if (problems) {
				problems->push_back("deploy must be an object; its defaults kept");
			}
		}
		else {
			Setting(d, "allow_dev", s.allow_dev, problems, "deploy");
			Setting(d, "keep_r_hosts", s.keep_r_hosts, problems, "deploy");
			Setting(d, "canary_minutes", 0, 24 * 60, s.canary_minutes, problems, "deploy");
			Setting(d, "parallel_pairs", 1, 16, s.parallel_pairs, problems, "deploy");
			Setting(d, "parallel_moves", 1, 16, s.parallel_moves, problems, "deploy");
			Setting(d, "rollback_minutes", 0, 7 * 24 * 60, s.rollback_minutes, problems, "deploy");
		}
	}
	if (root.contains("zone_host") && root["zone_host"].is_object() && root["zone_host"].contains("defaults") &&
		root["zone_host"]["defaults"].is_object()) {
		Setting(root["zone_host"]["defaults"], "max_zones", 1, 1000, s.max_zones, problems, "zone_host.defaults");
	}
	return s;
}

json Options::Json() const
{
	return json{
		{"zones_only", zones_only},
		{"one_way", one_way},
		{"cold_ok", cold_ok},
		{"drop_caps", drop_caps},
		{"canary", canary.empty() ? json(nullptr) : json(canary)},
		{"hold_publishes", hold_publishes},
		{"canary_minutes", canary_minutes < 0 ? json(nullptr) : json(canary_minutes)},
		{"mode", mode},
	};
}

std::string Zone::Key() const
{
	return instance ? fmt::format("{}:{}", short_name, instance) : short_name;
}

json Zone::Json() const
{
	return json{
		{"zone", short_name},
		{"zone_id", zone_id},
		{"instance", instance},
		{"players", players},
		{"port", port},
		{"booting", booting},
	};
}

const char* ResultName(Result r)
{
	switch (r) {
		case Result::Pass:         return "pass";
		case Result::Refused:      return "refused";
		case Result::OneWay:       return "one_way";
		case Result::Held:         return "held";
		case Result::Sequenced:    return "sequenced";
		case Result::Cold:         return "cold";
		case Result::DropCaps:     return "drop_caps";
		case Result::ControlFirst: return "control_first";
		case Result::Unknown:      return "unknown";
	}
	return "unknown";
}

uint32_t CapsOf(const json& m)
{
	const int caps = IntAt(m, "hailstone", "caps", 0);
	return caps < 0 ? 0u : static_cast<uint32_t>(caps);
}

uint32_t CapsIntersection(const std::vector<json>& manifests)
{
	if (manifests.empty()) {
		return 0;
	}
	uint32_t caps = 0xffffffffu;
	for (const auto& m : manifests) {
		caps &= CapsOf(m);
	}
	return caps;
}

std::optional<std::string> ResolveRelease(const std::vector<std::string>& names, const std::string& prefix, std::string& error)
{
	if (std::find(names.begin(), names.end(), prefix) != names.end()) {
		return prefix;
	}
	if (prefix.size() < 7 || prefix.find_first_not_of("0123456789abcdef") != std::string::npos) {
		error = fmt::format("'{}' is not a release: give a release folder name, or 7 or more lower-case hex digits of its commit", prefix);
		return std::nullopt;
	}
	std::vector<std::string> found;
	for (const auto& n : names) {
		if (n.rfind(prefix, 0) == 0) {
			found.push_back(n);
		}
	}
	if (found.size() == 1) {
		return found[0];
	}
	error = found.empty() ? fmt::format("no release {} here", prefix)
	                      : fmt::format("{} names {} releases ({}): give more of it", prefix, found.size(), Join(found));
	return std::nullopt;
}

std::string THostName(const std::string& r_host, const std::string& t_release, int part, int parts)
{
	// Plans use process names. The runner names the host itself, then adds the process prefix.
	const std::string prefix = r_host.rfind("zonehost-", 0) == 0 ? "zonehost-" : "";
	auto name = prefix + HostRoll::THostName(r_host.substr(prefix.size()), t_release);
	if (parts > 1) {
		name += fmt::format("-{}", part);
	}
	return name;
}

// --- The plan ---

bool Plan::Startable() const
{
	return verdict == "ok" || (verdict == "one_way" && options.one_way);
}

const Row* Plan::Find(const std::string& check) const
{
	for (const auto& r : rows) {
		if (r.check == check) {
			return &r;
		}
	}
	return nullptr;
}

json Plan::Json() const
{
	json rows_j = json::array();
	for (const auto& r : rows) {
		rows_j.push_back(json{{"check", r.check}, {"result", ResultName(r.result)}, {"detail", r.detail}, {"data", r.data}});
	}
	json pairs_j = json::array();
	for (const auto& p : pairs) {
		json zones = json::array();
		for (const auto& z : p.zones) {
			zones.push_back(z.Json());
		}
		pairs_j.push_back(json{
			{"order", p.order}, {"step", p.step}, {"machine", p.machine}, {"r_host", p.r_host}, {"t_host", p.t_host},
			{"part", p.part}, {"parts", p.parts}, {"canary", p.canary}, {"zones", zones},
		});
	}
	json cold_j = json::array();
	for (const auto& z : cold) {
		cold_j.push_back(z.Json());
	}
	json canary_j = nullptr;
	if (canary) {
		canary_j         = canary->Json();
		canary_j["host"] = canary_host;
	}
	return json{
		{"from", from},
		{"to", to},
		{"verdict", verdict},
		{"startable", Startable()},
		{"refusals", refusals},
		{"rows", rows_j},
		{"one_way", one_way},
		{"publishes_held", publishes_held},
		{"control_first", control_first},
		{"caps_intersection", caps_intersection},
		{"sections_reset", sections_reset},
		{"canary", canary_j},
		{"pairs", pairs_j},
		{"cold", cold_j},
		{"migrations", migrations},
		{"estimate", estimate},
		{"options", options.Json()},
	};
}

namespace {

class Planner {
public:
	Planner(const json& r, const json& t, const Live& live, const Options& o, const Settings& s)
		: m_r(r), m_t(t), m_live(live), m_o(o), m_s(s)
	{
		m_plan.from    = StrOf(r, "release");
		m_plan.to      = StrOf(t, "release");
		if (m_plan.from.empty()) {
			m_plan.from = StrOf(r, "sha");
		}
		if (m_plan.to.empty()) {
			m_plan.to = StrOf(t, "sha");
		}
		m_plan.options = o;
	}

	Plan Make()
	{
		Release();
		Servertalk();
		ZoneState();
		ClientMinimum();
		ClientCaps();
		ContentLayout();
		Db();
		Ports();
		Control();
		Estimate();

		bool refused = false, one_way = false;
		for (const auto& row : m_plan.rows) {
			if (row.result == Result::Refused || row.result == Result::Unknown) {
				refused = true;
				m_plan.refusals.push_back(fmt::format("{}: {}", row.check, row.detail));
			}
			one_way = one_way || row.result == Result::OneWay;
		}
		m_plan.one_way = one_way;
		m_plan.verdict = refused ? "refused" : one_way ? "one_way" : "ok";
		if (!refused && one_way && !m_o.one_way) {
			m_plan.refusals.push_back("zone_state_back: a one-way patch: start it with one_way (--one-way)");
		}
		return std::move(m_plan);
	}

private:
	void Add(std::string check, Result result, std::string detail, json data = json::object())
	{
		m_plan.rows.push_back(Row{std::move(check), result, std::move(detail), std::move(data)});
	}

	void Release()
	{
		const auto r_sha = StrOf(m_r, "sha"), t_sha = StrOf(m_t, "sha");
		if (m_plan.from == m_plan.to || (!r_sha.empty() && r_sha == t_sha && !m_t.value("dev", false) && !m_r.value("dev", false))) {
			Add("release", Result::Refused, fmt::format("{} is the running release", Short(m_plan.to)));
			return;
		}
		if (m_t.value("dev", false) && !m_s.allow_dev) {
			Add("release", Result::Refused, fmt::format(
				"{} is a dev release (built from a worktree): set deploy.allow_dev on a test server", m_plan.to));
			return;
		}
		Add("release", Result::Pass, fmt::format("{} -> {}{}", Short(m_plan.from), Short(m_plan.to),
			m_t.value("dev", false) ? " (dev release, deploy.allow_dev)" : ""));
	}

	void Servertalk()
	{
		const int rv = IntAt(m_r, "servertalk", "version"), rm = IntAt(m_r, "servertalk", "min_peer");
		const int tv = IntAt(m_t, "servertalk", "version"), tm = IntAt(m_t, "servertalk", "min_peer");
		const json data{{"r", {{"version", rv}, {"min_peer", rm}}}, {"t", {{"version", tv}, {"min_peer", tm}}}};
		if (rv < 0 || rm < 0 || tv < 0 || tm < 0) {
			Add("servertalk", Result::Unknown, "a release.json has no servertalk window", data);
			return;
		}
		if (tm <= rv && rm <= tv) {
			Add("servertalk", Result::Pass, fmt::format("R [{},{}] and T [{},{}] overlap: they talk at {}", rm, rv, tm, tv,
				std::min(rv, tv)), data);
			return;
		}
		Add("servertalk", Result::Refused, fmt::format(
			"R [{},{}] and T [{},{}] do not overlap: R and T processes would refuse each other's hello", rm, rv, tm, tv), data);
	}

	void ZoneState()
	{
		const json& rz = m_r.contains("zone_state") && m_r["zone_state"].is_object() ? m_r["zone_state"] : json::object();
		const json& tz = m_t.contains("zone_state") && m_t["zone_state"].is_object() ? m_t["zone_state"] : json::object();

		// forward: every section R writes, T reads R's write major
		std::vector<std::string> refused, dropped;
		for (const auto& item : rz.items()) {
			const auto& name = item.key();
			const auto& rs   = item.value();
			if (!rs.is_object()) {
				continue;
			}
			const json* ts = Section(m_t, name);
			const int   w  = WriteOf(rs);
			if (ts && Reads(*ts, w)) {
				continue;
			}
			if (!ts && Droppable(rs)) {
				dropped.push_back(name);
				continue;
			}
			refused.push_back(ts ? fmt::format("{} (R writes major {}, T reads {})", name, w, (*ts).value("reads", json::array()).dump())
			                     : fmt::format("{} (T has no such section)", name));
		}
		if (rz.empty() && tz.empty()) {
			Add("zone_state_forward", Result::Pass, "neither release lists zone state sections (zone --state-caps)");
		}
		else if (!refused.empty()) {
			Add("zone_state_forward", Result::Refused, "T cannot read R's state of " + Join(refused) + ": every move would be refused",
				json{{"sections", refused}});
		}
		else {
			Add("zone_state_forward", Result::Pass,
				dropped.empty() ? std::string("T reads every section R writes") : "T reads every section R writes; dropped on the way: " + Join(dropped),
				json{{"dropped", dropped}});
		}

		// back: every non-droppable section T writes, R reads T's write major
		std::vector<std::string> one_way, reset;
		for (const auto& item : tz.items()) {
			const auto& name = item.key();
			const auto& ts   = item.value();
			if (!ts.is_object()) {
				continue;
			}
			const json* rs = Section(m_r, name);
			const int   w  = WriteOf(ts);
			if (rs && Reads(*rs, w)) {
				continue;
			}
			(Droppable(ts) ? reset : one_way).push_back(name);
		}
		m_plan.sections_reset = reset;
		if (!one_way.empty()) {
			Add("zone_state_back", Result::OneWay, fmt::format(
				"R cannot read T's {}: a one-way patch; a rollback starts those zones fresh from the DB (7.6){}", Join(one_way),
				m_o.one_way ? "; one_way given" : "; needs one_way (--one-way)"), json{{"sections", one_way}, {"reset", reset}});
		}
		else if (!reset.empty()) {
			Add("zone_state_back", Result::Pass, "a move back resets the droppable sections " + Join(reset), json{{"reset", reset}});
		}
		else {
			Add("zone_state_back", Result::Pass, tz.empty() ? std::string("T lists no zone state sections") : std::string("R reads every section T writes"));
		}
	}

	void ClientMinimum()
	{
		const int r = IntAt(m_r, "hailstone", "min_client"), t = IntAt(m_t, "hailstone", "min_client");
		if (r < 0 || t < 0) {
			Add("client_minimum", Result::Unknown, "a release.json has no hailstone.min_client");
			return;
		}
		if (t <= r) {
			Add("client_minimum", Result::Pass, fmt::format("T's minimum client protocol {} (R {})", t, r));
			return;
		}
		Add("client_minimum", Result::Refused, fmt::format(
			"T raises the minimum client protocol {} -> {}: a hot patch never does; that is its own release (4.1.1)", r, t));
	}

	void ClientCaps()
	{
		const uint32_t rc = CapsOf(m_r), tc = CapsOf(m_t);
		m_plan.caps_intersection = rc & tc;
		json data{{"r", rc}, {"t", tc}, {"intersection", rc & tc}};
		if (!m_live.caps_known) {
			Add("client_caps", Result::Unknown, "world did not say which caps live sessions hold (caps.held): is world connected?", data);
			return;
		}
		json held = json::object();
		for (const auto& [bit, n] : m_live.caps_held) {
			held[std::to_string(bit)] = n;
		}
		data["held"]     = held;
		data["sessions"] = m_live.sessions;
		std::vector<std::string> missing;
		int                      players = 0;
		json                     missing_j = json::array();
		// Bits used only at character select (HAILSTONE_CAPS_SELECT_ONLY, hailstone-native.md 7) never block a patch:
		// a session in a zone never uses them, and new logins during the patch have them masked by release.caps. A
		// world before W5-4n never reports them; one after it leaves them out of caps.held (hs::caps::Held).
		const uint32_t lacking = (rc & ~tc) & ~HAILSTONE_CAPS_SELECT_ONLY;
		for (const auto& [bit, n] : m_live.caps_held) {
			if (n > 0 && bit >= 0 && bit < 32 && !(tc & (1u << bit)) && !(HAILSTONE_CAPS_SELECT_ONLY & (1u << bit))) {
				missing.push_back(fmt::format("bit {} ({} players)", bit, n));
				missing_j.push_back(json{{"bit", bit}, {"players", n}});
				players = std::max(players, n);
			}
		}
		data["missing"] = missing_j;
		data["unknown"] = m_live.caps_unknown;
		// Sessions world rebuilt from the zones' reports (world restarted or handed over since they logged in) hold
		// caps world does not know until their next zone change. When T lacks a bit R offers, any of them may hold it.
		if (m_live.caps_unknown > 0 && lacking != 0) {
			if (m_o.drop_caps) {
				Add("client_caps", Result::DropCaps, fmt::format(
					"T lacks bits R offers ({:#x}); the {} live sessions whose caps world does not know (rebuilt after a "
					"world restart) count as holding them: they go to the server list before their zone moves (drop_caps)",
					lacking, m_live.caps_unknown), data);
				return;
			}
			Add("client_caps", Result::Unknown, fmt::format(
				"T lacks bits R offers ({:#x}) and world does not know the caps of {} live sessions (rebuilt after a world "
				"restart; known again at their next zone change): wait, or start with drop_caps (--drop-caps)",
				lacking, m_live.caps_unknown), data);
			return;
		}
		if (missing.empty()) {
			Add("client_caps", Result::Pass, fmt::format("T offers every cap the {} live sessions hold", m_live.sessions), data);
			return;
		}
		if (m_o.drop_caps) {
			Add("client_caps", Result::DropCaps, fmt::format(
				"T lacks {}: those players go to the server list before their zone moves and log in again (drop_caps)", Join(missing)), data);
			return;
		}
		Add("client_caps", Result::Refused, fmt::format("T lacks {}: refused, or start with drop_caps (--drop-caps)", Join(missing)), data);
	}

	void ContentLayout()
	{
		const auto rh = StrOf(m_r, "content_build_hash"), th = StrOf(m_t, "content_build_hash");
		const int  rf = IntOf(m_r, "segment_format"), tf = IntOf(m_t, "segment_format");
		const json data{{"r", rh}, {"t", th}, {"r_segment_format", rf}, {"t_segment_format", tf}};
		if (rh.empty() || th.empty()) {
			Add("content_layout", Result::Unknown, "a release.json has no content_build_hash", data);
			return;
		}
		if (rh == th && rf == tf) {
			Add("content_layout", Result::Pass, fmt::format("the same content layout ({})", rh), data);
			return;
		}
		m_plan.publishes_held = true;
		Add("content_layout", Result::Held, fmt::format(
			"the content layout differs ({} -> {}{}): T's segments are built in the segments phase and content publishes "
			"are held until commit or rollback (4.5)", rh, th, rf == tf ? std::string() : fmt::format(", segment format {} -> {}", rf, tf)), data);
	}

	void Db()
	{
		json expand = json::array(), data_e = json::array(), contract = json::array(), offline = json::array(),
		     upstream = json::array();
		std::vector<std::string> refusals;

		// the upstream and bots tracks: one integer each (5.2.1); every entry past the DB must be a reviewed expand
		auto track = [&](const char* set, int binary, int db, bool counted) {
			if (!counted || binary <= db) {
				return;
			}
			std::set<int> expand_listed, listed;
			if (m_t.contains("migrations") && m_t["migrations"].is_array()) {
				for (const auto& m : m_t["migrations"]) {
					if (m.value("set", std::string()) == set && m.contains("version") && m["version"].is_number_integer()) {
						listed.insert(m["version"].get<int>());
						if (m.value("phase", std::string()) == "expand") {
							expand_listed.insert(m["version"].get<int>());
						}
					}
				}
			}
			for (int v = db + 1; v <= binary; ++v) {
				if (expand_listed.count(v)) {
					upstream.push_back(json{{"set", set}, {"version", v}, {"phase", "expand"}});
					continue;
				}
				upstream.push_back(json{{"set", set}, {"version", v}, {"phase", listed.count(v) ? "offline" : "unlisted"}});
				refusals.push_back(fmt::format("{} {} is offline{} (a maintenance window, owner answer 4.36)", set, v,
					listed.count(v) ? "" : " (T's release.json does not list it)"));
			}
		};

		if (!m_live.db_known) {
			Add("db", Result::Unknown, "the database's migration state was not read");
			return;
		}
		track("server", IntAt(m_t, "db", "server", 0), m_live.db_server, true);
		track("bots", IntAt(m_t, "db", "bots", 0), m_live.db_bots, m_live.bots_enabled);

		std::set<int> t_expand;
		if (m_t.contains("migrations") && m_t["migrations"].is_array()) {
			for (const auto& m : m_t["migrations"]) {
				if (m.value("set", std::string()) != "custom" || !m.contains("version") || !m["version"].is_number_integer()) {
					continue;
				}
				const int  v     = m["version"].get<int>();
				const auto phase = m.value("phase", std::string());
				if (m_live.applied.Has(v)) {
					continue;
				}
				if (phase == "expand") {
					expand.push_back(v);
					t_expand.insert(v);
				}
				else if (phase == "data") {
					data_e.push_back(v);
				}
				else if (phase == "contract") {
					contract.push_back(v);
				}
				else {
					offline.push_back(v);
					refusals.push_back(fmt::format("custom {} is {}: a hot patch never carries one", v, phase.empty() ? "without a phase" : phase));
				}
			}
		}
		// What T's processes need to boot (migration_runner.cpp CheckBoot): every custom entry up to
		// custom_required_expand whose phase is expand or unset is applied. Data and contract entries never are
		// required (5.2.1). release.json lists only the entries newer than its parent release, so a version's phase
		// comes from T's list, else R's, else hs-control's own build; a version none of them has is not an entry.
		std::map<int, std::string> phases = m_live.custom_phases;
		for (const json* rel : {&m_r, &m_t}) {
			if (rel->contains("migrations") && (*rel)["migrations"].is_array()) {
				for (const auto& m : (*rel)["migrations"]) {
					if (m.value("set", std::string()) == "custom" && m.contains("version") && m["version"].is_number_integer()) {
						phases[m["version"].get<int>()] = m.value("phase", std::string());
					}
				}
			}
		}
		const int required = IntAt(m_t, "db", "custom_required_expand", 0);
		std::vector<int> missing;
		for (const auto& [v, phase] : phases) {
			if (v > required) {
				break;
			}
			const bool boot_needs = phase == "expand" || phase == "unset" || phase.empty();
			if (boot_needs && !m_live.applied.Has(v) && !t_expand.count(v)) {
				missing.push_back(v);
			}
		}
		if (!missing.empty()) {
			refusals.push_back(fmt::format(
				"custom {} {} not applied and not among T's expand entries (T needs every expand entry up to {} to boot)",
				JoinInts(missing), missing.size() == 1 ? "is" : "are", required));
		}

		// 4.7: T's new migrations pass the linter. The plan trusts the phases release.json gives, so they must have
		// been checked: hs-release records the linter's verdict ("migration_lint"); a release from a worktree (a dev
		// one above all) never went through CI. Only a T that brings entries the DB has not applied needs one.
		const json lint = m_t.contains("migration_lint") && m_t["migration_lint"].is_object() ? m_t["migration_lint"] : json();
		const bool brings = !expand.empty() || !data_e.empty() || !contract.empty() || !upstream.empty();
		if (brings) {
			if (lint.is_null()) {
				refusals.push_back(fmt::format(
					"T's release.json has no migration linter verdict (made by an older hs-release): its migrations' phases "
					"are unchecked; make the release again{}", m_t.value("dev", false) ? " (a dev release never went through CI)" : ""));
			}
			else if (!(lint.contains("passed") && lint["passed"].is_boolean() && lint["passed"].get<bool>())) {
				refusals.push_back(fmt::format("T's migrations did not pass the linter ({}): utils/scripts/migration_lint.py --track all",
					lint.contains("error") ? lint["error"].dump() : fmt::format("{} failing", lint.value("failing", -1))));
			}
		}

		m_plan.migrations = json{
			{"expand", expand}, {"data", data_e}, {"contract", contract}, {"offline", offline}, {"upstream", upstream},
			{"custom_required_expand", required}, {"lint", lint},
		};
		if (!refusals.empty()) {
			Add("db", Result::Refused, Join(refusals, "; "), m_plan.migrations);
			return;
		}
		std::vector<std::string> parts;
		parts.push_back(expand.empty() ? std::string("no expand entry to run") : "expand " + expand.dump() + " in the expand phase");
		if (!data_e.empty()) {
			parts.push_back("data " + data_e.dump() + " warmed during the deploy, run in full at commit");
		}
		if (!contract.empty()) {
			parts.push_back("contract " + contract.dump() + " wait for their after_release");
		}
		if (!upstream.empty()) {
			parts.push_back("reviewed upstream expand entries " + std::to_string(upstream.size()));
		}
		Add("db", Result::Pass, Join(parts, "; "), m_plan.migrations);
	}

	// Ports, zones, canary and the host pairs (6.4, 7.2 phases 6-7).
	void Ports()
	{
		const auto& r_name = m_plan.from;
		const auto& t_name = m_plan.to;
		std::vector<const Host*> r_hosts;
		std::vector<std::string> foreign, on_t;
		for (const auto& h : m_live.hosts) {
			if (h.release == r_name) {
				r_hosts.push_back(&h);
			}
			else if (h.release == t_name) {
				on_t.push_back(h.name);
			}
			else {
				foreign.push_back(fmt::format("{} ({})", h.name, h.release.empty() ? std::string("no release") : Short(h.release)));
			}
		}

		// the canary: the named zone, else the quietest zone of an R host that is not booting
		std::optional<std::pair<Zone, const Host*>> canary;
		std::string canary_error;
		for (const auto* h : r_hosts) {
			for (const auto& z : h->zones) {
				if (!m_o.canary.empty()) {
					if (z.Key() == m_o.canary || (z.short_name == m_o.canary && z.instance == 0)) {
						canary = std::make_pair(z, h);
					}
					continue;
				}
				if (z.booting) {
					continue;
				}
				if (!canary || Quieter(z, canary->first)) {
					canary = std::make_pair(z, h);
				}
			}
		}
		if (!m_o.canary.empty() && !canary) {
			canary_error = fmt::format("{} is not a zone on a host of R", m_o.canary);
		}

		// pairs: per machine, the canary's host first, then the quietest hosts
		std::map<std::string, std::vector<const Host*>> by_machine;
		for (const auto* h : r_hosts) {
			by_machine[h->machine].push_back(h);
		}
		const std::string canary_machine = canary ? canary->second->machine : std::string();
		std::vector<std::string> machine_order;
		if (canary) {
			machine_order.push_back(canary_machine);
		}
		for (const auto& [m, _] : by_machine) {
			if (m != canary_machine) {
				machine_order.push_back(m);
			}
		}

		std::vector<std::string> refusals, sequenced;
		json                     machines_j = json::array();
		int                      order      = 0;
		for (const auto& mname : machine_order) {
			auto hosts = by_machine[mname];
			std::sort(hosts.begin(), hosts.end(), [&](const Host* a, const Host* b) {
				const bool ca = canary && canary->second == a, cb = canary && canary->second == b;
				if (ca != cb) {
					return ca;
				}
				if (Players(*a) != Players(*b)) {
					return Players(*a) < Players(*b);
				}
				return a->name < b->name;
			});
			const Machine* machine = nullptr;
			for (const auto& m : m_live.machines) {
				if (m.name == mname) {
					machine = &m;
				}
			}
			if (!machine) {
				refusals.push_back(fmt::format("machine {} has R hosts but no connected supervisor", mname));
				continue;
			}
			int available = machine->free_blocks;
			// every T host this machine starts (an R host over max_zones splits into several)
			int t_hosts = 0;
			for (const auto* h : hosts) {
				t_hosts += std::max(1, static_cast<int>((h->zones.size() + m_s.max_zones - 1) / m_s.max_zones));
			}
			machines_j.push_back(json{{"machine", mname}, {"free_blocks", machine->free_blocks}, {"spare_blocks", machine->spare_blocks},
				{"r_hosts", hosts.size()}, {"t_hosts", t_hosts}});
			if (available < 1) {
				refusals.push_back(fmt::format("machine {} has no free port block for the first T host (node.ports, node.spare_blocks)", mname));
				continue;
			}
			// deploy.keep_r_hosts (7.2 phase 7): an emptied R host keeps its block until commit, so no block comes
			// back during the roll and every T host needs a block of its own
			if (m_s.keep_r_hosts && t_hosts > available) {
				refusals.push_back(fmt::format(
					"machine {}: keep_r_hosts keeps every R host (and its port block) until commit, so its {} T host(s) "
					"need {} free block(s) and {} are free (node.ports, or turn deploy.keep_r_hosts off)",
					mname, t_hosts, t_hosts, available));
				continue;
			}
			const int wanted   = std::min<int>(m_s.parallel_pairs, static_cast<int>(hosts.size()));
			int       step     = 0;
			int       in_step  = 0;
			int       capacity = std::max(1, std::min(m_s.parallel_pairs, available));
			if (capacity < wanted) {
				sequenced.push_back(fmt::format("machine {}: {} free block(s), so {} pair(s) at a time instead of {}", mname,
					available, capacity, wanted));
			}
			for (const auto* h : hosts) {
				auto zones = h->zones;
				std::sort(zones.begin(), zones.end(), Quieter);
				if (canary && canary->second == h) {
					auto it = std::find_if(zones.begin(), zones.end(), [&](const Zone& z) { return z.Key() == canary->first.Key(); });
					if (it != zones.end()) {
						std::rotate(zones.begin(), it, it + 1);
					}
				}
				const int parts = std::max(1, static_cast<int>((zones.size() + m_s.max_zones - 1) / m_s.max_zones));
				if (parts > 1) {
					// the R host's block frees only once it is empty, so its T hosts need `parts` blocks at once
					if (available < parts) {
						refusals.push_back(fmt::format(
							"R host {} on {} holds {} zones, over max_zones {}: it needs {} T hosts at once and {} block(s) are free",
							h->name, mname, zones.size(), m_s.max_zones, parts, available));
						continue;
					}
					sequenced.push_back(fmt::format("R host {} holds {} zones (max_zones {}): {} T hosts, alone in their step",
						h->name, zones.size(), m_s.max_zones, parts));
					if (in_step > 0) {
						++step;
					}
					for (int part = 1; part <= parts; ++part) {
						Pair p;
						p.order   = ++order;
						p.step    = step;
						p.machine = mname;
						p.r_host  = h->name;
						p.t_host  = THostName(h->name, t_name, part, parts);
						p.part    = part;
						p.parts   = parts;
						p.canary  = canary && canary->second == h;
						const size_t from = static_cast<size_t>((part - 1) * m_s.max_zones);
						const size_t to   = std::min(zones.size(), from + static_cast<size_t>(m_s.max_zones));
						p.zones.assign(zones.begin() + from, zones.begin() + to);
						m_plan.pairs.push_back(std::move(p));
					}
					// the R host's block comes back (unless keep_r_hosts keeps it); the extra T hosts keep theirs
					available -= m_s.keep_r_hosts ? parts : parts - 1;
					capacity = std::max(1, std::min(m_s.parallel_pairs, available));
					++step;
					in_step = 0;
					continue;
				}
				if (in_step >= capacity) {
					++step;
					in_step = 0;
				}
				Pair p;
				p.order   = ++order;
				p.step    = step;
				p.machine = mname;
				p.r_host  = h->name;
				p.t_host  = THostName(h->name, t_name, 1, 1);
				p.canary  = canary && canary->second == h;
				p.zones   = std::move(zones);
				m_plan.pairs.push_back(std::move(p));
				++in_step;
			}
		}

		json data{{"machines", machines_j}, {"max_zones", m_s.max_zones}, {"parallel_pairs", m_s.parallel_pairs},
			{"r_hosts", r_hosts.size()}, {"t_hosts_running", on_t}};
		if (!foreign.empty()) {
			refusals.push_back("hosts of a third release run: " + Join(foreign) + " (finish or roll back that deploy first)");
		}
		if (!refusals.empty()) {
			Add("ports", Result::Refused, Join(refusals, "; "), data);
		}
		else if (r_hosts.empty()) {
			Add("ports", Result::Pass, "no zone host runs R: no T host to start", data);
		}
		else if (!sequenced.empty()) {
			Add("ports", Result::Sequenced, Join(sequenced, "; ") + " (the pairs' steps give the order)", data);
		}
		else {
			Add("ports", Result::Pass, fmt::format("{} pair(s); every machine has a free block for its first T host", m_plan.pairs.size()), data);
		}

		// zones outside zone hosts move cold only (7.7)
		m_plan.cold = m_live.loose;
		std::sort(m_plan.cold.begin(), m_plan.cold.end(), Quieter);
		json                     loose_j = json::array();
		std::vector<std::string> loose_first; // the first 8, for the detail
		for (const auto& z : m_plan.cold) {
			loose_j.push_back(z.Key());
			if (loose_first.size() < 8) {
				loose_first.push_back(z.Key());
			}
		}
		if (m_plan.cold.empty()) {
			Add("zones", Result::Pass, "every zone runs in a zone host");
		}
		else if (m_o.cold_ok) {
			Add("zones", Result::Cold, fmt::format(
				"{} zone(s) run outside zone hosts: each is shut down on R (players saved, a loading screen) and booted on T (7.7, cold_ok)",
				m_plan.cold.size()), json{{"zones", loose_j}});
		}
		else {
			Add("zones", Result::Refused, fmt::format(
				"{} zone(s) run outside zone hosts ({}{}) and can only move cold (7.7): start with cold_ok (--cold-ok)",
				m_plan.cold.size(), Join(loose_first), loose_j.size() > 8 ? ", ..." : ""), json{{"zones", loose_j}});
		}

		if (!canary_error.empty()) {
			Add("canary", Result::Refused, canary_error);
		}
		else if (canary) {
			m_plan.canary      = canary->first;
			m_plan.canary_host = canary->second->name;
			Add("canary", Result::Pass, fmt::format("{} ({} players) on {}, {} minutes", canary->first.Key(), canary->first.players,
				canary->second->name, m_s.canary_minutes));
		}
		else {
			Add("canary", Result::Pass, "no zone on a host of R: no canary");
		}
	}

	void Control()
	{
		const int ta = IntOf(m_t, "control_api"), tn = IntOf(m_t, "node_protocol");
		std::vector<std::string> why;
		if (ta != m_live.control_api) {
			why.push_back(fmt::format("T's control_api {} (this hs-control {})", ta, m_live.control_api));
		}
		if (tn != m_live.node_protocol) {
			why.push_back(fmt::format("T's node_protocol {} (this hs-control {})", tn, m_live.node_protocol));
		}
		for (const auto& m : m_live.machines) {
			if (m.node_protocol != tn) {
				why.push_back(fmt::format("machine {}'s supervisor speaks node_protocol {}", m.name, m.node_protocol));
			}
		}
		const json data{{"t_control_api", ta}, {"t_node_protocol", tn}, {"control_api", m_live.control_api},
			{"node_protocol", m_live.node_protocol}};
		if (why.empty()) {
			Add("control", Result::Pass, "T's control API and node protocol are the running ones: hs-control moves to T at commit", data);
			return;
		}
		m_plan.control_first = true;
		Add("control", Result::ControlFirst, Join(why, "; ") + ": hs-control is patched first, after expand (7.3)", data);
	}

	void Estimate()
	{
		int zones = 0;
		for (const auto& p : m_plan.pairs) {
			zones += static_cast<int>(p.zones.size());
		}
		const int moves_at_once = std::max(1, m_s.parallel_moves * m_s.parallel_pairs);
		const int roll_s        = (zones + moves_at_once - 1) / moves_at_once * kMoveSeconds;
		const int canary_s      = m_plan.canary ? m_s.canary_minutes * 60 : 0;
		const int world_s       = m_o.zones_only ? 0 : kWorldSeconds;
		const int observe_s     = m_s.rollback_minutes * 60;
		const int cold          = static_cast<int>(m_plan.cold.size());
		m_plan.estimate = json{
			{"zones_moved", zones},
			{"zones_cold", cold},
			{"canary_s", canary_s},
			{"roll_s", roll_s},
			{"world_s", world_s},
			{"observe_s", observe_s},
			{"total_s", canary_s + roll_s + world_s + observe_s},
			// per machine, while a pair is in flight: the T host's baseline and the zones being moved (7.5); with
			// keep_r_hosts every emptied R host is also kept until commit (not counted here)
			{"extra_memory_mb", m_plan.pairs.empty() ? 0 : m_s.parallel_pairs * (kHostBaselineMb + m_s.parallel_moves * kZoneMb)},
			{"keep_r_hosts", m_s.keep_r_hosts},
		};
	}

	const json&     m_r;
	const json&     m_t;
	const Live&     m_live;
	const Options&  m_o;
	const Settings& m_s;
	Plan            m_plan;
};

} // namespace

Plan MakePlan(const json& r, const json& t, const Live& live, const Options& options, const Settings& settings)
{
	return Planner(r, t, live, options, settings).Make();
}

} // namespace hs::control::deploy
