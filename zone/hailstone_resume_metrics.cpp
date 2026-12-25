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
#include "zone/hailstone_resume_metrics.h"

#include "zone/zone.h"
#include "common/rulesys.h"

#include <ctime>

#include "zone/zone_globals.h"

namespace HsResumeMetrics {

namespace {

struct State {
	hs::resume::Metrics metrics;
	int64               since = static_cast<int64>(std::time(nullptr));
};

State& Local()
{
	thread_local State s; // one per zone thread (zone-hosts.md 3.3: class Z)
	return s;
}

} // namespace

hs::resume::Metrics& Get()
{
	return Local().metrics;
}

int64 Since()
{
	return Local().since;
}

void Reset()
{
	Local() = State{};
}

void BufferLoss(bool overflow)
{
	if (overflow) {
		Get().CountBufferOverflow();
	}
	else {
		Get().CountBufferTrim();
	}
}

nlohmann::json ReportJson()
{
	hs::resume::ZoneReport r;
	if (zone && is_zone_loaded) {
		r.zone        = zone->GetShortName();
		r.zone_id     = zone->GetZoneID();
		r.instance_id = zone->GetInstanceID();
		r.has_ruleset_id = true;
		r.ruleset_id = RuleManager::Instance()->GetActiveRulesetID();
	}
	r.since    = Since();
	r.at       = static_cast<int64>(std::time(nullptr));
	r.counters = Get();
	return hs::resume::ZoneReportJson(r);
}

} // namespace HsResumeMetrics
