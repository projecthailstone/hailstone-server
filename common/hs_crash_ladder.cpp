#include "common/hs_crash_ladder.h"
#include "common/hs_zone_effects.h"
#include "fmt/format.h"

#include <algorithm>
#include <limits>
#include <set>

namespace hs::crash_ladder {
namespace {
using nlohmann::json;

std::string Text(const json& obj, const char* key)
{
	const auto it = obj.find(key);
	return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::optional<uint32_t> Number(const json& obj, const char* key)
{
	const auto it = obj.find(key);
	if (it == obj.end() || !it->is_number_integer() || it->get<uint64_t>() > std::numeric_limits<uint32_t>::max()) {
		return {};
	}
	return it->get<uint32_t>();
}
} // namespace

std::optional<Failure> Attribute(const json& event, const json& hosts)
{
	const auto reason = Text(event, "reason");
	const auto pid = Number(event, "pid");
	const auto at = Number(event, "at");
	// The POSIX handler writes the breadcrumb before calling exit(1).
	// Accept that exit only with a matching, signal-bearing record.
	const bool handled = reason == "exit" && Number(event, "status") == 1;
	if ((!handled && reason != "crash" && reason != "hang") || !pid || !*pid || !at || !*at ||
	    !event.contains("by_zone") || event["by_zone"] != true || !hosts.is_array()) {
		return {};
	}
	Failure f;
	f.signal = Number(event, "signal").value_or(0);
	const auto breadcrumb = Text(event, "breadcrumb");
	json record;
	if (!breadcrumb.empty()) {
		record = json::parse(breadcrumb, nullptr, false);
		if (handled) {
			f.signal = Number(record, "signal").value_or(0);
			if (f.signal <= 0) {
				return {};
			}
		}
		f.thread = Text(record, "thread_kind");
		f.reason = Text(record, "reason");
		if (Number(record, "pid") != pid || (f.thread != "zone" && f.thread != "job") ||
		    f.reason == "watchdog:db") {
			return {};
		}
		if (f.reason.starts_with("watchdog:")) {
			f.incident.kind = Kind::Stuck;
		} else if (f.reason != "signal") {
			return {};
		}
	} else {
		if (handled || f.signal != 9 || !event.contains("tick_page") || !event["tick_page"].contains("stuck")) {
			return {};
		}
		record = event["tick_page"]["stuck"];
		const auto phase = Text(record, "phase");
		if (phase != "boundary" && phase != "game" && phase != "lua") {
			return {};
		}
		f.thread = "zone";
		f.reason = "watchdog:" + phase;
		f.incident.kind = Kind::Stuck;
	}
	const auto name = Text(record, "zone");
	const auto instance = Number(record, "instance");
	if (name.empty() || !instance || Text(event, "node").empty() || Text(event, "name").empty()) {
		return {};
	}
	for (const auto& host : hosts) {
		if (Number(host, "pid") != pid || Text(host, "node") != Text(event, "node") ||
		    Text(host, "process") != Text(event, "name") || !host.contains("zones") || Text(host, "host").empty()) {
			continue;
		}
		for (const auto& z : host["zones"]) {
			const auto id = Number(z, "zone_id");
			if (Text(z, "zone") != name || Number(z, "instance_id") != instance || !id || !*id ||
			    (record.contains("zone_id") && Number(record, "zone_id") != id)) {
				continue;
			}
			f.incident.zone = {*id, *instance};
			f.incident.at_ms = uint64_t(*at) * 1000;
			f.incident.host = Text(host, "host");
			f.build = Text(host, "build");
			return f;
		}
	}
	return {};
}

std::string InsertSql(const Failure& f, const std::function<std::string(const std::string&)>& escape)
{
	const auto& i = f.incident;
	return fmt::format(
		"INSERT INTO `hs_zone_incidents` (`zone_id`,`instance_id`,`at`,`host`,`kind`,`signal`,`thread`,`build_sha`,`note`) "
		"VALUES ({},{},FROM_UNIXTIME({}/1000.0),'{}','{}',{},'{}','{}','{}')",
		i.zone.id, i.zone.instance, i.at_ms, escape(i.host.substr(0, 64)), i.kind == Kind::Stuck ? "stuck" : "crash",
		f.signal, escape(f.thread), escape(f.build.substr(0, 64)), escape(f.reason));
}

Decision Decide(Zone zone, const std::vector<Incident>& history,
	const std::vector<zone_state::KeptFull>& fulls, uint64_t now_ms,
	uint64_t window_ms, uint64_t rollback_age_ms, uint64_t latest_seq)
{
	Decision d;
	uint64_t first = now_ms;
	std::set<uint64_t> used;
	// A crash while loading has two independent reporters. The control
	// link marks the copy bad and hs-node records the exit (whole seconds).
	// Pair those rows once, in either arrival order, only on the same host.
	std::multiset<std::pair<std::string, uint64_t>> exits;
	for (const auto& i : history) {
		if (i.zone == zone && i.at_ms <= now_ms && now_ms - i.at_ms < window_ms &&
		    !i.host.empty() && (i.kind == Kind::Crash || i.kind == Kind::Stuck)) {
			exits.emplace(i.host, i.at_ms);
		}
	}
	bool load_failed = false;
	for (const auto& i : history) {
		if (i.zone != zone || i.at_ms > now_ms || now_ms - i.at_ms >= window_ms) {
			continue;
		}
		if (i.kind == Kind::Crash || i.kind == Kind::Stuck || i.kind == Kind::LoadFailed) {
			auto match = exits.lower_bound({i.host, i.at_ms > 1000 ? i.at_ms - 1000 : 0});
			if (i.kind == Kind::LoadFailed && match != exits.end() && match->first == i.host &&
			    match->second <= i.at_ms + 1000) {
				exits.erase(match);
			} else {
				++d.failures;
			}
			first = std::min(first, i.at_ms);
		}
		if (i.kind == Kind::Takeover || i.kind == Kind::Rollback || i.kind == Kind::LoadFailed) {
			used.insert(i.seq);
		}
		load_failed |= i.kind == Kind::LoadFailed;
	}
	if (!d.failures) {
		return d;
	}
	if (d.failures >= 4) {
		d.load = Load::Down;
		d.quarantine = Quarantine::All;
		return d;
	}
	d.isolate = true;
	if (d.failures == 1 && !load_failed && !used.contains(latest_seq)) {
		return d;
	}
	if (d.failures <= 2) {
		const zone_state::KeptFull* best = nullptr;
		for (const auto& file : fulls) {
			// An idle backup can keep a file indefinitely, including across
			// restarts. World only guarantees the effect journal through
			// the crash window plus kOldestFullMinutes. Leave its sweep
			// margin for the transfer and restore, never for older loot.
			if (!file.seq || !file.wall_ms || file.wall_ms >= first ||
			    first - file.wall_ms > zone_effects::kOldestFullMinutes * 60000ULL ||
			    first - file.wall_ms < rollback_age_ms ||
			    file.seq == latest_seq || used.contains(file.seq)) {
				continue;
			}
			if (!best || file.wall_ms > best->wall_ms || (file.wall_ms == best->wall_ms && file.seq > best->seq)) {
				best = &file;
			}
		}
		if (best) {
			d.load = Load::Rollback;
			d.quarantine = Quarantine::Latest;
			d.rollback_seq = best->seq;
			return d;
		}
		d.skipped_rollback = true;
	}
	d.load = Load::Fresh;
	d.quarantine = Quarantine::All;
	return d;
}

} // namespace hs::crash_ladder
