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

// The zone host's planned moves (docs/server/zone-state.md 7.1-7.6; slice S5-17): the host thread's coordinator.
// It takes hs-control's zone.move (this host is the source), the state link's move.prepare (this host is the target),
// runs the move's state machine (common/hs_zone_move.h SourceMove, TargetMove) and carries each step to the zone thread
// through the runner (zone/zone_move.h). What a zone thread reports comes back as functions run on the host thread
// (Pump). The step timings are logged when a move ends, and the source's are hs-control's answer.

#include "common/hs_host_protocol.h"
#include "common/hs_zone_move.h"
#include "zone/zone_host.h"
#include "zone/zone_state_link.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace hs::zonehost {

class MoveHost {
public:
	using Reply = std::function<void(const nlohmann::json &body, hs::hosts::Status status)>;

	MoveHost(Driver &driver, ZoneStateLink &link, std::string host);
	~MoveHost();
	MoveHost(const MoveHost &)            = delete;
	MoveHost &operator=(const MoveHost &) = delete;

	// hs-control's zone.move (this host runs the zone): answered when the move commits or aborts
	void OnRequest(const nlohmann::json &body, Reply reply);
	// the state link's messages, the driver's zone reports, the host loop's pass
	void OnLink(const ZoneStateLink::Message &m);
	void OnReport(const ZoneReport &r);
	void Pump(uint64_t now_ms);
	// the moves running now (host status lines)
	std::vector<std::string> Status() const;

	std::function<void(const ZoneSpec &, uint32_t)> on_start;

private:
	struct Source;
	struct Target;
	struct Queue; // what zone threads post for the host thread

	Source *FindSource(uint32_t conn);
	Source *SourceById(uint32_t id);
	Target *FindTarget(uint32_t conn, uint32_t move_id);
	Target *TargetById(uint32_t id);
	void    StartSource(hs::zone_move::MoveRequest request, Reply reply, const ZoneSpec &spec, uint64_t epoch,
	                    uint32_t zone_id, uint64_t now_ms);
	void    StartTarget(uint32_t conn, uint32_t move_id, const nlohmann::json &body, uint64_t now_ms);
	void    Reap();

	Driver                               &m_driver;
	ZoneStateLink                        &m_link;
	std::string                           m_host;
	std::shared_ptr<Queue>                m_queue;
	std::vector<std::unique_ptr<Source>>  m_sources;
	std::vector<std::unique_ptr<Target>>  m_targets;
	// C5-5: targets reaped lately (by the source's move id): session chunks still reach their zone thread
	struct Recent {
		ZoneSpec spec;
		uint32_t conn     = 0;
		uint64_t until_ms = 0;
	};
	static constexpr uint64_t             kRecentKeepMs = 60000;
	std::map<uint32_t, Recent>            m_recent;
	uint32_t                              m_next_id = 1;
};

} // namespace hs::zonehost
