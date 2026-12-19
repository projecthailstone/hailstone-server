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

// Continuous copies between zone hosts (docs/server/zone-state.md 8; slice S5-19): who sends to whom, and the
// messages. The bytes of the copies are common/zone_state/delta.h's.
//
//   hs-control -> primary host   zone.backup {zone, zone_id, instance_id, backup, address, state_port} on the host's
//                                ZoneHost link (port 3011), from hs_zone_placement's backup (H5-7): sent when it
//                                changes and again every kReassertS; backup "" stops the stream
//   primary -> backup            over the state link (S5-17's, common/hs_zone_move.h), frames of kind 4 (copy control,
//                                JSON) and 5 (copy state, an HSZS or HSZD blob); the frame's id is the stream's:
//     copy.open {zone, zone_id, instance_id, epoch, host}   the stream starts; a full follows
//     state frames               the first full, then the deltas every ZoneState:DeltaIntervalMS, a full on resync
//     copy.heartbeat {streams: [{stream, seq, digest, count}]}   every 100 ms, the last state sent on each stream
//     copy.close {reason, final}  the zone stopped, moved, or its backup changed. final: the copy is not needed any
//                                more (the backup writes its last full and drops the map); without it (and on a lost
//                                link) the backup keeps the last good map for a takeover until a new stream replaces it
//   backup -> primary
//     copy.resync {reason}       the map refused a delta or failed its digest: a full (flag resync) is sent
// A lost link closes every stream on it; the primary opens them again (with a full) when the link is back.
//   host -> hs-control           copy.stale / copy.fresh (below): a stream not open or not heard from for
//                                ZoneState:LinkTimeoutMS, from either side; hs-control logs it as a warning (the alert)

#include "common/json/json.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hs::placement {
struct Placement;
}

namespace hs::zone_copy {

namespace op {
inline constexpr const char *kZoneBackup = "zone.backup";
inline constexpr const char *kOpen       = "copy.open";
inline constexpr const char *kClose      = "copy.close";
inline constexpr const char *kHeartbeat  = "copy.heartbeat";
inline constexpr const char *kResync     = "copy.resync";
// host -> hs-control, on the ZoneHost link: {zone, instance_id, side (primary|backup), primary, backup, reason}
inline constexpr const char *kStale      = "copy.stale"; // the zone has no live copy on its backup (the alert, 9.3)
inline constexpr const char *kFresh      = "copy.fresh"; // its copy is live again
} // namespace op

// hs-control sends each assignment again this often, so a host that restarted gets its streams back
inline constexpr int64_t kReassertS = 60;

// One zone's backup as hs-control tells its primary host
struct Assignment {
	std::string host;  // the host that runs the zone (the primary): where the message goes
	std::string zone;
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	std::string backup;     // "" none: the stream stops
	std::string address;    // the backup's state link
	uint16_t    state_port = 0;

	// Client-facing endpoints differ from the internal state link, even on the same host.
	std::string client_address, client_local_address, owner_address;
	uint16_t owner_port = 0;

	bool operator==(const Assignment &o) const
	{
		return host == o.host && zone == o.zone && zone_id == o.zone_id && instance_id == o.instance_id &&
		       backup == o.backup && address == o.address && state_port == o.state_port &&
		       client_address == o.client_address && client_local_address == o.client_local_address &&
		       owner_address == o.owner_address && owner_port == o.owner_port;
	}
	bool operator!=(const Assignment &o) const { return !(*this == o); }
	std::string Key() const; // host, zone and instance
};
// A field of a JSON object that came over a link, type-checked: "" or 0 when `j` is not an object, the field is
// missing, or it is of another type (never throws)
std::string JsonStr(const nlohmann::json &j, const char *key);
uint64_t    JsonU64(const nlohmann::json &j, const char *key);

nlohmann::json AssignmentJson(const Assignment &a);
bool           ParseAssignment(const nlohmann::json &body, Assignment &out, std::string &error);

// hs-control's assignments from the zone hosts' list (HostLinks::Json()["hosts"]) and the placement rows: one per zone
// that runs on exactly one connected host, naming the row's backup when that is another connected host with an address
// and a resume port (hosts of one hs-node reach each other on 127.0.0.1, as a move does), else none. A zone on two
// hosts (a move under way) gets no assignment until it settles.
std::vector<Assignment> Assignments(const nlohmann::json &hosts, const std::vector<hs::placement::Placement> &rows);

} // namespace hs::zone_copy
