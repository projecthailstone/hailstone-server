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

// hs-control writes the node links' proc.started and proc.exit events to hs_process_events (logs DB;
// common/hs_process_events.h; slice H5-6), one row each, on a worker. A row that cannot be written (the table not made
// yet: world's migration at boot makes it, and hs-control may start first) is logged and dropped; the node's last 50
// exits stay in GET processes all the same.

#include "common/json/json.hpp"

namespace hs::control {

class Workers;
class HostLinks;

// True when `event` is one that becomes a row (proc.started, proc.exit); the row is then queued on a worker
bool RecordProcessEvent(Workers& workers, const nlohmann::json& event, const HostLinks* hosts);

} // namespace hs::control
