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

// The zone host's crash takeovers (docs/server/zone-state.md 9.4-9.6; slice S5-20), on the host thread. hs-control
// sends zone.takeover (common/hs_zone_takeover.h) to the zone's backup host: the coordinator checks it holds a good
// copy of the zone (CopyHost::LastCopy) and does not run it already, makes the copy a full, boots the zone frozen as a
// shadow (S5-17's boot: no epoch, registered with world as a shadow), and once the zone is up runs
// zone_takeover_z::Run on its zone thread (epoch, leases, load, effects, owner, zone.resumed). Then the zone resumes,
// the copier learns the zone runs here (CopyHost::TakenOver: the kept fulls go to the next backup) and hs-control gets
// the answer with the timings. A takeover that fails stops the shadow (Stop{abandon}) and answers why.

#include "common/hs_host_protocol.h"
#include "common/hs_zone_takeover.h"
#include "zone/zone_host.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace hs::zonehost {

class CopyHost;

class TakeoverHost {
public:
	using Reply = std::function<void(const nlohmann::json &body, hs::hosts::Status status)>;

	static constexpr uint64_t kBootWaitMs = 20000; // a shadow that does not boot (and load) in this long: failed

	TakeoverHost(Driver &driver, CopyHost &copier, std::string host);
	~TakeoverHost();
	TakeoverHost(const TakeoverHost &)            = delete;
	TakeoverHost &operator=(const TakeoverHost &) = delete;

	// hs-control's zone.takeover: answered when the zone runs here or the takeover failed
	void OnRequest(const nlohmann::json &body, Reply reply);
	void OnReport(const ZoneReport &r);
	void Pump(uint64_t now_ms);
	std::vector<std::string> Status() const;

	// A takeover bypasses zone.start. Register the id before the first boot report.
	std::function<void(const ZoneSpec &, uint32_t)> on_start;

private:
	struct Job;
	struct Queue;

	Job *JobById(uint32_t id);
	void Fail(Job &j, const std::string &why);
	void Finish(Job &j);

	Driver                            &m_driver;
	CopyHost                          &m_copier;
	std::string                        m_host;
	std::shared_ptr<Queue>             m_queue;
	std::vector<std::unique_ptr<Job>>  m_jobs;
	uint32_t                           m_next_id = 1;
};

} // namespace hs::zonehost
