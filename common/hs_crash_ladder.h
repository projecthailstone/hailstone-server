#pragma once

// Zone-state.md 11. Decisions use wall times from the incident log and snapshot
// headers, so a restart of hs-control does not reset the window.
#include "common/json/json.hpp"
#include "common/zone_state/delta.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace hs::crash_ladder {

struct Zone {
	uint32_t id = 0;
	uint32_t instance = 0;
	bool operator==(const Zone&) const = default;
};

enum class Kind { Crash, Stuck, LoadFailed, Takeover, Rollback, Fresh, Down, Isolated };

struct Incident {
	Zone        zone;
	uint64_t    at_ms = 0;
	Kind        kind = Kind::Crash;
	uint64_t    seq = 0;
	std::string host;
};

struct Failure {
	Incident    incident;
	std::string thread;
	std::string build;
	std::string reason;
	int         signal = 0;
};

// Only the host incarnation that exited can resolve a zone name to an id.
// A signal on a shared thread and a DB stall leave the zone counts alone.
std::optional<Failure> Attribute(const nlohmann::json& event, const nlohmann::json& hosts);
std::string InsertSql(const Failure& failure, const std::function<std::string(const std::string&)>& escape);

enum class Load { Latest, Rollback, Fresh, Down };
enum class Quarantine { None, Latest, All };

struct Decision {
	Load       load = Load::Latest;
	Quarantine quarantine = Quarantine::None;
	uint32_t   failures = 0;
	uint64_t   rollback_seq = 0;
	bool       skipped_rollback = false;
	bool       isolate = false;
};

// History includes the current failure once and may include other zones and
// outcomes. The backup supplies only validated kept fulls for this zone.
Decision Decide(Zone zone, const std::vector<Incident>& history,
	const std::vector<zone_state::KeptFull>& fulls, uint64_t now_ms,
	uint64_t window_ms, uint64_t rollback_age_ms, uint64_t latest_seq);

} // namespace hs::crash_ladder
