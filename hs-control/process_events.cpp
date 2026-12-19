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
#include "hs-control/process_events.h"

#include "hs-control/workers.h"
#include "hs-control/host_links.h"
#include "common/hs_crash_ladder.h"

#include "common/eqemu_logsys.h"
#include "common/hs_node_protocol.h"
#include "common/hs_process_events.h"

#include <atomic>

namespace hs::control {

bool RecordProcessEvent(Workers& workers, const nlohmann::json& event, const HostLinks* hosts)
{
	namespace pe     = hs::process_events;
	namespace nproto = hs::node::protocol;
	const auto op    = event.value("op", std::string());
	pe::Row    row;
	if (op == nproto::op::kExit) {
		row = pe::FromExit(event);
	}
	else if (op == nproto::op::kStarted) {
		row = pe::FromStarted(event);
	}
	else {
		return false;
	}
	if (row.process.empty()) {
		return false;
	}
	// Resolve against this process incarnation while the host list still describes it.
	std::optional<crash_ladder::Failure> failure;
	if (hosts && op == nproto::op::kExit && event.contains("by_zone") && event["by_zone"] == true) {
		failure = crash_ladder::Attribute(event, hosts->Json()["hosts"]);
		if (!failure) {
			LogWarning("Zone failure on [{}] pid [{}] could not be attributed", row.process, row.pid);
		}
	}
	workers.Run([row = std::move(row), failure = std::move(failure)](WorkerContext& ctx) {
		static std::atomic<int> failures{0};
		if (!ctx.connected) {
			LogError("Process event [{}] [{}] pid [{}] not written: no database", row.kind, row.process, row.pid);
			return;
		}
		const auto escape = [&ctx](const std::string& s) { return ctx.db.Escape(s); };
		if (failure) {
			const auto incident = ctx.db.QueryDatabase(crash_ladder::InsertSql(*failure, escape));
			if (!incident.Success()) {
				LogError("Zone incident for [{}] pid [{}] not written: {}", row.process, row.pid, incident.ErrorMessage());
			}
		}
		const auto sql = pe::InsertSql(row, escape);
		auto       r   = ctx.db.QueryDatabase(sql);
		if (!r.Success()) {
			// the first few in full, then every 100th: a missing table would otherwise log every start and exit
			const int n = ++failures;
			if (n <= 5 || n % 100 == 0) {
				LogError("Process event [{}] [{}] pid [{}] not written ({} so far): {}", row.kind, row.process, row.pid, n,
				         r.ErrorMessage());
			}
		}
	});
	return true;
}

} // namespace hs::control
