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
#include "common/hs_placement.h"

#include "common/hs_process_events.h"

#include "fmt/format.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace hs::placement {

using nlohmann::json;

const char* const kCreateHostsSql = R"(
CREATE TABLE IF NOT EXISTS `hs_zone_hosts` (
  `name` varchar(64) NOT NULL COMMENT 'the host''s hello name (= its hs_holders holder id)',
  `machine` varchar(64) NOT NULL DEFAULT '',
  `address` varchar(255) NOT NULL DEFAULT '',
  `local_address` varchar(255) NOT NULL DEFAULT '',
  `port_low` int unsigned NOT NULL DEFAULT 0,
  `port_high` int unsigned NOT NULL DEFAULT 0,
  `resume_port` int unsigned NOT NULL DEFAULT 0 COMMENT 'the block''s first port (zone-hosts.md 4.11)',
  `build` varchar(64) NOT NULL DEFAULT '',
  `pid` int unsigned NOT NULL DEFAULT 0,
  `max_zones` int unsigned NOT NULL DEFAULT 0,
  `max_busy_zones` int unsigned NOT NULL DEFAULT 0,
  `state` varchar(16) NOT NULL DEFAULT 'up' COMMENT 'starting, up, draining, down, failed',
  `isolation` tinyint(1) NOT NULL DEFAULT 0 COMMENT 'an isolation host: max_zones 1, never a backup',
  `drain_deadline` datetime NULL DEFAULT NULL,
  `started_at` datetime NULL DEFAULT NULL,
  `last_seen` datetime NULL DEFAULT NULL,
  `node` varchar(64) NOT NULL DEFAULT '' COMMENT 'hs-node id ("" started by hand)',
  `process` varchar(64) NOT NULL DEFAULT '' COMMENT 'hs-node process name (zonehost-<n>)',
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

const char* const kCreatePlacementSql = R"(
CREATE TABLE IF NOT EXISTS `hs_zone_placement` (
  `zone_id` int unsigned NOT NULL,
  `instance_id` int unsigned NOT NULL DEFAULT 0 COMMENT '0 for the base zone',
  `zone` varchar(64) NOT NULL DEFAULT '' COMMENT 'the short name',
  `primary_host` varchar(64) NOT NULL DEFAULT '',
  `backup_host` varchar(64) NOT NULL DEFAULT '',
  `pinned` tinyint(1) NOT NULL DEFAULT 0,
  `static` tinyint(1) NOT NULL DEFAULT 0,
  `weight` double NOT NULL DEFAULT 1,
  `moved_at` datetime NULL DEFAULT NULL,
  `isolated` tinyint(1) NOT NULL DEFAULT 0,
  `updated_at` datetime NULL DEFAULT NULL,
  PRIMARY KEY (`zone_id`, `instance_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

const char* const kSelectPlacementSql =
	"SELECT `zone_id`, `instance_id`, `zone`, `primary_host`, `backup_host`, `pinned`, `static`, `weight`, "
	"COALESCE(UNIX_TIMESTAMP(`moved_at`), 0), `isolated`, COALESCE(UNIX_TIMESTAMP(`updated_at`), 0) "
	"FROM `hs_zone_placement`";

namespace {

std::string Str(const json& j, const char* key)
{
	const auto it = j.find(key);
	return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

int64_t Int(const json& j, const char* key, int64_t fallback = 0)
{
	const auto it = j.find(key);
	if (it == j.end()) {
		return fallback;
	}
	if (it->is_number_integer()) {
		return it->get<int64_t>();
	}
	if (it->is_number_unsigned()) {
		return static_cast<int64_t>(it->get<uint64_t>());
	}
	if (it->is_number_float()) {
		return static_cast<int64_t>(it->get<double>());
	}
	return fallback;
}

double Num(const json& j, const char* key, double fallback = 0)
{
	const auto it = j.find(key);
	return it != j.end() && it->is_number() ? it->get<double>() : fallback;
}

bool Bool(const json& j, const char* key, bool fallback = false)
{
	const auto it = j.find(key);
	return it != j.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

std::string Time(int64_t unix_s)
{
	return unix_s > 0 ? fmt::format("FROM_UNIXTIME({})", unix_s) : std::string("NULL");
}

std::string Quote(const std::string& s, const std::function<std::string(const std::string&)>& escape)
{
	return "'" + escape(s) + "'";
}

uint32_t U32(int64_t v)
{
	return v < 0 ? 0u : v > 0xffffffffLL ? 0xffffffffu : static_cast<uint32_t>(v);
}

bool Better(const HostView& a, const HostView& b)
{
	const double la = a.Load(), lb = b.Load();
	if (la < lb - 1e-9) {
		return true;
	}
	if (la > lb + 1e-9) {
		return false;
	}
	if (a.FreeSlots() != b.FreeSlots()) {
		return a.FreeSlots() > b.FreeSlots();
	}
	return a.name < b.name;
}

const HostView* FindHost(const std::vector<HostView>& hosts, const std::string& name)
{
	for (const auto& h : hosts) {
		if (h.name == name) {
			return &h;
		}
	}
	return nullptr;
}

} // namespace

std::string ZoneText(const std::string& zone, uint32_t instance_id)
{
	return instance_id ? fmt::format("{}@{}", zone, instance_id) : zone;
}

std::string ZoneKey(uint32_t zone_id, uint32_t instance_id)
{
	return fmt::format("{}@{}", zone_id, instance_id);
}

double ZoneWeight(uint32_t players, uint32_t npcs, double tick_p95_ms)
{
	return 1.0 + players / 10.0 + npcs / 200.0 + std::max(0.0, tick_p95_ms) / 5.0;
}

bool IsBusy(uint32_t players, double tick_p95_ms)
{
	return players >= kBusyPlayers || tick_p95_ms >= kBusyTickP95Ms;
}

// --- hs_zone_hosts ---

HostRow HostRowFromHello(const json& hello, int64_t now)
{
	HostRow r;
	r.name          = Str(hello, "host");
	r.machine       = Str(hello, "machine");
	r.address       = Str(hello, "address");
	r.local_address = Str(hello, "local_address");
	if (const auto it = hello.find("ports"); it != hello.end() && it->is_object()) {
		r.port_low  = U32(Int(*it, "low"));
		r.port_high = U32(Int(*it, "high"));
	}
	r.resume_port    = U32(Int(hello, "resume_port"));
	r.build          = Str(hello, "build");
	r.pid            = U32(Int(hello, "pid"));
	r.max_zones      = U32(Int(hello, "max_zones"));
	r.max_busy_zones = U32(Int(hello, "max_busy_zones"));
	r.isolation      = Bool(hello, "isolation");
	r.node           = Str(hello, "node");
	r.process        = Str(hello, "process");
	const bool accepting = Bool(hello, "accepting", true);
	r.state          = accepting ? state::kUp : state::kDraining;
	const auto left  = Int(hello, "drain_left_s");
	r.drain_deadline = !accepting && left > 0 ? now + left : 0;
	// HostLinks' JSON carries the hello's time as `since`: the 60 s refresh keeps it, so started_at stays this run's
	const auto since = Int(hello, "since");
	r.started_at     = since > 0 && since <= now ? since : now;
	r.last_seen      = now;
	return r;
}

std::string UpsertHostSql(const HostRow& r, const std::function<std::string(const std::string&)>& escape)
{
	return fmt::format(
		"INSERT INTO `hs_zone_hosts` (`name`, `machine`, `address`, `local_address`, `port_low`, `port_high`, "
		"`resume_port`, `build`, `pid`, `max_zones`, `max_busy_zones`, `state`, `isolation`, `drain_deadline`, "
		"`started_at`, `last_seen`, `node`, `process`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, "
		"{}, {}, {}) ON DUPLICATE KEY UPDATE `machine` = VALUES(`machine`), `address` = VALUES(`address`), "
		"`local_address` = VALUES(`local_address`), `port_low` = VALUES(`port_low`), `port_high` = VALUES(`port_high`), "
		"`resume_port` = VALUES(`resume_port`), `build` = VALUES(`build`), `pid` = VALUES(`pid`), "
		"`max_zones` = VALUES(`max_zones`), `max_busy_zones` = VALUES(`max_busy_zones`), `state` = VALUES(`state`), "
		"`isolation` = VALUES(`isolation`), `drain_deadline` = VALUES(`drain_deadline`), "
		"`started_at` = VALUES(`started_at`), `last_seen` = VALUES(`last_seen`), `node` = VALUES(`node`), "
		"`process` = VALUES(`process`)",
		Quote(r.name, escape), Quote(r.machine, escape), Quote(r.address, escape), Quote(r.local_address, escape),
		r.port_low, r.port_high, r.resume_port, Quote(r.build, escape), r.pid, r.max_zones, r.max_busy_zones,
		Quote(r.state, escape), r.isolation ? 1 : 0, Time(r.drain_deadline), Time(r.started_at), Time(r.last_seen),
		Quote(r.node, escape), Quote(r.process, escape)
	);
}

std::string HostStateSql(const std::string& name, const std::string& st, int64_t drain_deadline, int64_t now,
                         const std::function<std::string(const std::string&)>& escape)
{
	return fmt::format(
		"UPDATE `hs_zone_hosts` SET `state` = {}, `drain_deadline` = {}, `last_seen` = {} WHERE `name` = {}",
		Quote(st, escape), st == state::kDraining ? Time(drain_deadline) : std::string("NULL"), Time(now),
		Quote(name, escape)
	);
}

// --- hs_zone_placement ---

bool Placement::operator==(const Placement& o) const
{
	return zone_id == o.zone_id && instance_id == o.instance_id && zone == o.zone && primary == o.primary &&
	       backup == o.backup && pinned == o.pinned && is_static == o.is_static &&
	       std::fabs(weight - o.weight) < 0.005 && moved_at == o.moved_at && isolated == o.isolated;
}

json PlacementJson(const Placement& p)
{
	return json{
		{"zone", p.zone},
		{"zone_id", p.zone_id},
		{"instance_id", p.instance_id},
		{"primary", p.primary},
		{"backup", p.backup},
		{"pinned", p.pinned},
		{"static", p.is_static},
		{"weight", std::round(p.weight * 100.0) / 100.0},
		{"moved_at", p.moved_at ? json(p.moved_at) : json(nullptr)},
		{"isolated", p.isolated},
	};
}

bool ParsePlacement(const json& j, Placement& out, std::string& error)
{
	out = Placement{};
	if (!j.is_object()) {
		error = "a placement must be an object";
		return false;
	}
	const auto zid = Int(j, "zone_id", -1);
	const auto iid = Int(j, "instance_id", 0);
	if (zid <= 0 || zid > 0xffffffffLL || iid < 0 || iid > 0xffffffffLL) {
		error = "a placement needs zone_id (1 or more) and instance_id (0 or more)";
		return false;
	}
	out.zone_id     = static_cast<uint32_t>(zid);
	out.instance_id = static_cast<uint32_t>(iid);
	out.zone        = Str(j, "zone");
	out.primary     = Str(j, "primary");
	out.backup      = Str(j, "backup");
	out.pinned      = Bool(j, "pinned");
	out.is_static   = Bool(j, "static");
	out.weight      = Num(j, "weight", 1.0);
	out.moved_at    = Int(j, "moved_at");
	out.isolated    = Bool(j, "isolated");
	if (out.primary.size() > 64 || out.backup.size() > 64 || out.zone.size() > 64) {
		error = "a placement's names are at most 64 bytes";
		return false;
	}
	return true;
}

std::string UpsertPlacementSql(const Placement& p, const std::function<std::string(const std::string&)>& escape)
{
	return fmt::format(
		"INSERT INTO `hs_zone_placement` (`zone_id`, `instance_id`, `zone`, `primary_host`, `backup_host`, `pinned`, "
		"`static`, `weight`, `moved_at`, `isolated`, `updated_at`) VALUES ({}, {}, {}, {}, {}, {}, {}, {:.3f}, {}, {}, "
		"{}) ON DUPLICATE KEY UPDATE `zone` = VALUES(`zone`), `primary_host` = VALUES(`primary_host`), "
		"`backup_host` = VALUES(`backup_host`), `pinned` = VALUES(`pinned`), `static` = VALUES(`static`), "
		"`weight` = VALUES(`weight`), `moved_at` = VALUES(`moved_at`), `isolated` = VALUES(`isolated`), "
		"`updated_at` = VALUES(`updated_at`)",
		p.zone_id, p.instance_id, Quote(p.zone, escape), Quote(p.primary, escape), Quote(p.backup, escape),
		p.pinned ? 1 : 0, p.is_static ? 1 : 0, std::isfinite(p.weight) ? p.weight : 1.0, Time(p.moved_at),
		p.isolated ? 1 : 0, p.updated_at > 0 ? Time(p.updated_at) : std::string("NOW()")
	);
}

std::string DeletePlacementSql(uint32_t zone_id, uint32_t instance_id)
{
	return fmt::format("DELETE FROM `hs_zone_placement` WHERE `zone_id` = {} AND `instance_id` = {}", zone_id,
	                   instance_id);
}

Placement PlacementFromRow(const std::vector<std::string>& c)
{
	Placement  p;
	const auto col = [&](size_t i) -> const std::string& {
		static const std::string empty;
		return i < c.size() ? c[i] : empty;
	};
	const auto num = [&](size_t i) -> int64_t {
		try {
			return col(i).empty() ? 0 : std::stoll(col(i));
		}
		catch (...) {
			return 0;
		}
	};
	p.zone_id     = U32(num(0));
	p.instance_id = U32(num(1));
	p.zone        = col(2);
	p.primary     = col(3);
	p.backup      = col(4);
	p.pinned      = num(5) != 0;
	p.is_static   = num(6) != 0;
	try {
		p.weight = col(7).empty() ? 1.0 : std::stod(col(7));
	}
	catch (...) {
		p.weight = 1.0;
	}
	p.moved_at   = num(8);
	p.isolated   = num(9) != 0;
	p.updated_at = num(10);
	return p;
}

// --- hosts ---

double HostView::Load() const
{
	double load = 0;
	for (const auto& z : zones) {
		load += z.weight;
	}
	return load;
}

uint32_t HostView::BusyZones() const
{
	return static_cast<uint32_t>(std::count_if(zones.begin(), zones.end(), [](const ZoneLoad& z) { return z.busy; }));
}

uint32_t HostView::FreeSlots() const
{
	return zones.size() >= max_zones ? 0u : static_cast<uint32_t>(max_zones - zones.size());
}

std::vector<HostView> HostsFrom(const json& hosts, const json& world_zones)
{
	std::vector<HostView> out;
	if (!hosts.is_array()) {
		return out;
	}
	for (const auto& h : hosts) {
		if (!h.is_object()) {
			continue;
		}
		HostView v;
		v.name           = Str(h, "host");
		v.machine        = Str(h, "machine");
		v.connected      = Bool(h, "connected");
		v.accepting      = Bool(h, "accepting", true);
		v.isolation      = Bool(h, "isolation");
		v.max_zones      = U32(Int(h, "max_zones"));
		v.max_busy_zones = U32(Int(h, "max_busy_zones"));
		if (v.name.empty()) {
			continue;
		}
		const json* metric_zones = nullptr;
		if (const auto m = h.find("metrics"); m != h.end() && m->is_object()) {
			if (const auto mz = m->find("zones"); mz != m->end() && mz->is_array()) {
				metric_zones = &*mz;
			}
		}
		if (const auto zs = h.find("zones"); zs != h.end() && zs->is_array()) {
			for (const auto& z : *zs) {
				if (!z.is_object()) {
					continue;
				}
				ZoneLoad l;
				l.zone        = Str(z, "zone");
				l.zone_id     = U32(Int(z, "zone_id"));
				l.instance_id = U32(Int(z, "instance_id"));
				l.players     = U32(Int(z, "players"));
				l.npcs        = U32(Int(z, "npcs"));
				l.is_static   = Bool(z, "static");
				if (const auto t = z.find("tick_ms"); t != z.end() && t->is_object()) {
					l.tick_p95_ms = Num(*t, "p95");
				}
				if (metric_zones) {
					for (const auto& mz : *metric_zones) {
						if (mz.is_object() && Str(mz, "zone") == l.zone &&
						    U32(Int(mz, "instance_id")) == l.instance_id) {
							l.npcs = std::max(l.npcs, U32(Int(mz, "npcs")));
							if (const auto t = mz.find("tick_ms"); t != mz.end() && t->is_object()) {
								l.tick_p95_ms = std::max(l.tick_p95_ms, Num(*t, "p95"));
							}
						}
					}
				}
				// world counts the players (the host does not, H5-5c): its zone server of this zone and instance
				if (world_zones.is_array()) {
					for (const auto& w : world_zones) {
						if (!w.is_object()) {
							continue;
						}
						const bool same_id   = l.zone_id && U32(Int(w, "zone_id")) == l.zone_id;
						const bool same_name = !l.zone.empty() && Str(w, "short_name") == l.zone;
						if ((same_id || same_name) && U32(Int(w, "instance")) == l.instance_id) {
							l.players = std::max(l.players, U32(Int(w, "players")));
							if (!l.zone_id) {
								l.zone_id = U32(Int(w, "zone_id"));
							}
						}
					}
				}
				l.weight = ZoneWeight(l.players, l.npcs, l.tick_p95_ms);
				l.busy   = IsBusy(l.players, l.tick_p95_ms);
				v.zones.push_back(l);
			}
		}
		out.push_back(std::move(v));
	}
	std::sort(out.begin(), out.end(), [](const HostView& a, const HostView& b) { return a.name < b.name; });
	return out;
}

void WeightAverager::Add(const std::string& key, int64_t now, double weight)
{
	auto& v = m_samples[key];
	v.emplace_back(now, weight);
	std::erase_if(v, [now](const auto& s) { return s.first < now - kWeightWindowS; });
}

double WeightAverager::Average(const std::string& key, int64_t now, double fallback) const
{
	const auto it = m_samples.find(key);
	if (it == m_samples.end()) {
		return fallback;
	}
	double sum = 0;
	size_t n   = 0;
	for (const auto& [at, w] : it->second) {
		if (at >= now - kWeightWindowS) {
			sum += w;
			++n;
		}
	}
	return n ? sum / static_cast<double>(n) : fallback;
}

const HostView* ChoosePrimary(const std::vector<HostView>& hosts, bool busy)
{
	const HostView* best = nullptr;
	for (const auto& h : hosts) {
		if (!h.Usable() || h.FreeSlots() == 0) {
			continue;
		}
		if (busy && h.BusyZones() >= h.max_busy_zones) {
			continue;
		}
		if (!best || Better(h, *best)) {
			best = &h;
		}
	}
	return best;
}

const HostView* ChooseBackup(const std::vector<HostView>& hosts, const std::string& primary)
{
	const auto*     p          = FindHost(hosts, primary);
	const std::string machine  = p ? p->machine : std::string();
	const HostView* best_other = nullptr; // on another machine
	const HostView* best_same  = nullptr;
	for (const auto& h : hosts) {
		if (!h.Usable() || h.name == primary) {
			continue;
		}
		const bool other = !machine.empty() && !h.machine.empty() && h.machine != machine;
		auto&      best  = other ? best_other : best_same;
		if (!best || Better(h, *best)) {
			best = &h;
		}
	}
	return best_other ? best_other : best_same;
}

const HostView* ChooseIsolationHost(const std::vector<HostView>& hosts, const std::vector<Placement>& rows,
                                    const std::string& key, const std::string& prefer_machine)
{
	std::set<std::string> taken; // named by another isolated zone
	std::string           mine;
	for (const auto& r : rows) {
		if (!r.isolated || r.primary.empty()) {
			continue;
		}
		if (r.Key() == key) {
			mine = r.primary;
		}
		else {
			taken.insert(r.primary);
		}
	}
	const auto free_for_me = [&](const HostView& h) {
		if (!h.connected || !h.isolation || taken.count(h.name)) {
			return false;
		}
		// no zone but this one
		return std::all_of(h.zones.begin(), h.zones.end(), [&](const ZoneLoad& z) { return z.Key() == key; });
	};
	if (!mine.empty()) {
		if (const auto* h = FindHost(hosts, mine); h && free_for_me(*h)) {
			return h;
		}
	}
	const HostView* best = nullptr;
	for (const auto& h : hosts) {
		if (!free_for_me(h)) {
			continue;
		}
		if (!best) {
			best = &h;
			continue;
		}
		const bool a = !prefer_machine.empty() && h.machine == prefer_machine;
		const bool b = !prefer_machine.empty() && best->machine == prefer_machine;
		if (a != b) {
			if (a) {
				best = &h;
			}
			continue;
		}
		if (h.name < best->name) {
			best = &h;
		}
	}
	return best;
}

// --- rebalancing ---

MoveAdvice Rebalance(const std::vector<HostView>& hosts, const std::vector<Placement>& rows,
                     const std::map<std::string, int64_t>& host_moved, int64_t now)
{
	MoveAdvice              advice;
	std::vector<const HostView*> usable;
	for (const auto& h : hosts) {
		if (h.connected && !h.isolation) {
			usable.push_back(&h);
		}
	}
	if (usable.size() < 2) {
		return advice;
	}
	double total = 0;
	for (const auto* h : usable) {
		total += h->Load();
	}
	const double mean = total / static_cast<double>(usable.size());

	const auto over_cap = [](const HostView& h) {
		return h.zones.size() > h.max_zones || h.BusyZones() > h.max_busy_zones;
	};
	// the busiest host that is over: a cap first, else the load rule
	const HostView* from = nullptr;
	for (const auto* h : usable) {
		const bool over = over_cap(*h) || h->Load() > kRebalanceRatio * mean + 1e-9;
		if (!over) {
			continue;
		}
		if (!from || (over_cap(*h) && !over_cap(*from)) ||
		    (over_cap(*h) == over_cap(*from) && h->Load() > from->Load())) {
			from = h;
		}
	}
	if (!from) {
		return advice;
	}
	const bool        cap      = over_cap(*from);
	const auto        recent   = [&](const std::string& host) {
		const auto it = host_moved.find(host);
		return it != host_moved.end() && now - it->second < kHostMoveGapS;
	};
	if (recent(from->name)) {
		advice.note = fmt::format("{} is over ({}) but had a move in the last {} minutes", from->name,
		                          cap ? "cap" : "load", kHostMoveGapS / 60);
		return advice;
	}
	std::map<std::string, const Placement*> by_key;
	for (const auto& r : rows) {
		by_key[r.Key()] = &r;
	}
	// candidates: lightest first
	std::vector<const ZoneLoad*> zones;
	for (const auto& z : from->zones) {
		zones.push_back(&z);
	}
	std::sort(zones.begin(), zones.end(), [](const ZoneLoad* a, const ZoneLoad* b) {
		return a->weight != b->weight ? a->weight < b->weight : a->Key() < b->Key();
	});
	std::string why = "no zone there may move";
	for (const auto* z : zones) {
		const auto it = by_key.find(z->Key());
		if (it != by_key.end()) {
			const auto& r = *it->second;
			if (r.pinned || r.isolated) {
				continue;
			}
			if (r.moved_at > 0 && now - r.moved_at < kZoneMoveGapS) {
				why = "the zones there that may move were moved in the last 10 minutes";
				continue;
			}
		}
		// the target: the least-loaded other usable host that can take it, not moved recently
		const HostView* to = nullptr;
		for (const auto* h : usable) {
			if (h == from || !h->accepting || h->FreeSlots() == 0 || recent(h->name)) {
				continue;
			}
			if (z->busy && h->BusyZones() >= h->max_busy_zones) {
				continue;
			}
			if (!to || Better(*h, *to)) {
				to = h;
			}
		}
		if (!to) {
			why = "no other host can take a zone";
			break;
		}
		// it must fix it: the cap goes, or the source comes down without the target going over
		bool fixes = false;
		if (cap) {
			fixes = true;
		}
		else {
			const double from_after = from->Load() - z->weight;
			const double to_after   = to->Load() + z->weight;
			fixes = from_after < from->Load() - 1e-9 && to_after <= kRebalanceRatio * mean + 1e-9 &&
			        to_after < from->Load() - 1e-9;
		}
		if (!fixes) {
			why = "no single move brings it under 1.5 x the mean";
			continue;
		}
		advice.any         = true;
		advice.zone        = z->zone;
		advice.zone_id     = z->zone_id;
		advice.instance_id = z->instance_id;
		advice.from        = from->name;
		advice.to          = to->name;
		advice.weight      = z->weight;
		advice.reason      = cap ? "cap" : "load";
		return advice;
	}
	advice.note = fmt::format("{} is over ({}): {}", from->name, cap ? "cap" : "load", why);
	return advice;
}

json MoveAdviceJson(const MoveAdvice& m)
{
	if (!m.any) {
		return json{{"move", nullptr}, {"note", m.note}};
	}
	return json{
		{"move", json{{"zone", m.zone}, {"zone_id", m.zone_id}, {"instance_id", m.instance_id}, {"from", m.from},
		              {"to", m.to}, {"weight", std::round(m.weight * 100.0) / 100.0}, {"reason", m.reason}}},
		{"note", m.note},
	};
}

// --- recompute ---

Recomputed Recompute(const std::vector<HostView>& hosts, std::map<std::string, Placement>& rows, int64_t now)
{
	Recomputed            out;
	std::set<std::string> running;
	for (const auto& h : hosts) {
		if (!h.connected) {
			continue;
		}
		for (const auto& z : h.zones) {
			const auto key = z.Key();
			if (!z.zone_id || running.count(key)) {
				continue; // a zone with no id yet is placed once it has one; a zone twice: the first host's
			}
			running.insert(key);
			auto&      r      = rows[key];
			const auto before = r;
			const bool fresh  = r.zone_id == 0;
			r.zone_id         = z.zone_id;
			r.instance_id     = z.instance_id;
			if (!z.zone.empty()) {
				r.zone = z.zone;
			}
			if (fresh) {
				// a static zone (always up) is pinned in the placement table (zone-hosts.md 6.3): its row stays when it
				// stops, so it boots on its primary again, and the rebalancer leaves it
				r.is_static = z.is_static;
				r.pinned    = z.is_static;
			}
			else if (z.is_static && (!r.is_static || !r.pinned)) {
				// a zone that runs static is pinned, as a fresh static row is: also when its row was made while it
				// ran dynamic, or was written so by an older build (static and not pinned)
				r.is_static = true;
				r.pinned    = true;
			}
			// an isolated zone that runs elsewhere (it came up before it was isolated) keeps its isolation host as
			// primary: it moves there at its next boot; a zone no longer isolated that still runs on an isolation host
			// (cleared, not stopped yet) names none, so a static one boots by the usual choice next time
			if (r.isolated == h.isolation) {
				r.primary = h.name;
			}
			else if (!r.isolated) {
				r.primary.clear();
			}
			r.weight = z.weight;
			// the backup: kept while still good (usable, not the primary, on another machine when one exists)
			const auto* best = h.isolation ? ChooseBackup(hosts, "") : ChooseBackup(hosts, h.name);
			const auto* cur  = FindHost(hosts, r.backup);
			const bool  keep = cur && cur->Usable() && cur->name != h.name &&
			                   (!best || best->machine == h.machine || cur->machine != h.machine);
			if (!keep) {
				r.backup = best ? best->name : std::string();
			}
			if (fresh || !(r == before)) {
				r.updated_at = now;
				out.upsert.push_back(r);
			}
		}
	}
	for (auto it = rows.begin(); it != rows.end();) {
		const auto& r = it->second;
		if (!running.count(it->first) && !r.pinned && !r.isolated && !r.is_static) {
			out.remove.push_back(r);
			it = rows.erase(it);
			continue;
		}
		++it;
	}
	out.changed = !out.upsert.empty() || !out.remove.empty();
	return out;
}

// --- counted crashes ---

std::string CountedZone(const json& e)
{
	const auto reason = Str(e, "reason");
	if (reason == "fenced" || reason == "stop") {
		return "";
	}
	if (const auto it = e.find("status"); it != e.end() && it->is_number_integer()) {
		const int st = it->get<int>();
		if (st == 75 || st == 76) {
			return "";
		}
	}
	if (const auto it = e.find("breadcrumb"); it != e.end() && it->is_string()) {
		const auto record = json::parse(it->get<std::string>(), nullptr, false);
		if (record.is_object() && Str(record, "reason") == "watchdog:db") {
			return "";
		}
	}
	return hs::process_events::ZoneOf(e);
}

// --- push ---

json PushJson(const Push& p)
{
	json zones = json::array();
	for (const auto& z : p.zones) {
		zones.push_back(PlacementJson(z));
	}
	return json{
		{"op", kOpPlacement},
		{"zones", std::move(zones)},
		{"isolation_hosts", p.isolation_hosts},
		{"draining", p.draining},
		{"prefer", p.prefer},
		{"reserve", p.reserve},
		{"at", p.at},
	};
}

bool ParsePush(const json& body, Push& out, std::string& error)
{
	out = Push{};
	if (!body.is_object()) {
		error = "placement must be an object";
		return false;
	}
	const auto names = [&](const char* key, std::vector<std::string>& to) {
		const auto it = body.find(key);
		if (it == body.end() || it->is_null()) {
			return true;
		}
		if (!it->is_array()) {
			error = fmt::format("\"{}\" is not an array", key);
			return false;
		}
		for (const auto& n : *it) {
			if (!n.is_string() || n.get<std::string>().empty() || n.get<std::string>().size() > 64) {
				error = fmt::format("\"{}\" holds a name that is not a string of 1-64 bytes", key);
				return false;
			}
			to.push_back(n.get<std::string>());
		}
		return true;
	};
	if (!names("isolation_hosts", out.isolation_hosts) || !names("draining", out.draining) ||
	    !names("prefer", out.prefer)) {
		return false;
	}
	if (const auto it = body.find("reserve"); it != body.end() && !it->is_null()) {
		if (!it->is_object() || it->size() > 256) {
			error = "\"reserve\" is not an object of host names to slot counts";
			return false;
		}
		for (const auto& [name, n] : it->items()) {
			if (name.empty() || name.size() > 64 || !n.is_number_integer() || n.get<int64_t>() < 0 ||
			    n.get<int64_t>() > 4096) {
				error = "\"reserve\" holds an entry that is not a host name (1-64 bytes) and a count of 0-4096";
				return false;
			}
			out.reserve[name] = n.get<uint32_t>();
		}
	}
	if (const auto it = body.find("zones"); it != body.end() && !it->is_null()) {
		if (!it->is_array() || it->size() > 4096) {
			error = "\"zones\" is not an array of at most 4096";
			return false;
		}
		for (const auto& z : *it) {
			Placement p;
			if (!ParsePlacement(z, p, error)) {
				error = "zones: " + error;
				return false;
			}
			out.zones.push_back(std::move(p));
		}
	}
	out.at = Int(body, "at");
	return true;
}

BootHint HintFor(const Push& push, uint32_t zone_id, uint32_t instance_id)
{
	for (const auto& z : push.zones) {
		if (z.zone_id != zone_id || z.instance_id != instance_id || z.primary.empty()) {
			continue;
		}
		if (z.isolated) {
			return BootHint{z.primary, true};
		}
		if (z.pinned || z.is_static) {
			return BootHint{z.primary, false};
		}
	}
	return BootHint{};
}

// --- drain ---

DrainStep NextDrainStep(uint64_t deadline_ms, uint64_t now_ms, uint32_t& warned, bool& deadline_done, uint32_t& left_s)
{
	if (deadline_ms == 0 || deadline_done) {
		left_s = 0;
		return DrainStep::None;
	}
	if (now_ms >= deadline_ms) {
		left_s        = 0;
		deadline_done = true;
		return DrainStep::Deadline;
	}
	const uint64_t left_ms = deadline_ms - now_ms;
	left_s                 = static_cast<uint32_t>((left_ms + 999) / 1000);
	bool crossed           = false;
	for (size_t i = 0; i < std::size(kDrainWarnings); ++i) {
		const uint32_t bit = 1u << i;
		if (!(warned & bit) && left_ms <= static_cast<uint64_t>(kDrainWarnings[i]) * 1000) {
			warned |= bit;
			crossed = true;
		}
	}
	return crossed ? DrainStep::Warn : DrainStep::None;
}

std::string DrainWarning(uint32_t left_s)
{
	const std::string when = left_s >= 90 ? fmt::format("{} minutes", (left_s + 30) / 60)
	                         : left_s > 60 ? std::string("about a minute and a half")
	                         : left_s >= 50 ? std::string("1 minute")
	                                        : fmt::format("{} seconds", left_s);
	return fmt::format("This zone's server is being emptied for maintenance. In {} you will be moved to another "
	                   "server: you are saved first and see a short loading screen.", when);
}

} // namespace hs::placement
