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

// The node link (hot-patch-ops.md 6.3, step5-plan.md 1.3 "HsNode", slice D5-4a): hs-node is a servertalk client of
// hs-control's listener on control.host_port (3011) with the identity "HsNode", authenticated by the shared key. Every
// message is the THSC envelope of common/hs_control_protocol.h on the same three ServerOPs, with fixed directions:
//
//   ServerOP_HsControlRequest 0x47B0  hs-control -> node (a reply is expected when request_id != 0)
//   ServerOP_HsControlReply   0x47B1  node -> hs-control (the request's request_id)
//   ServerOP_HsControlEvent   0x47B2  node -> hs-control (node.hello, proc.exit, metrics)
//
// The version is node_protocol (hs::release::kNodeProtocol, in release.json). hs-control refuses to command a node
// whose node_protocol it does not know (hot-patch-ops.md 4.3): it keeps the node's table for GET processes and
// answers its process requests 409.

#include "common/hs_release.h"

namespace hs::node::protocol {

constexpr const char* kIdentity     = "HsNode";
constexpr int         kNodeProtocol = hs::release::kNodeProtocol;

namespace op {
// events, node -> hs-control
constexpr const char* kHello   = "node.hello";   // {node, machine, node_protocol, build, pid, releases[], processes[], port_pool}
constexpr const char* kExit    = "proc.exit";    // {name, pid, status, signal, reason, breadcrumb, tick_page, core, ..., port_pool}
constexpr const char* kMetrics = "metrics";      // {node, processes[] (the table, with memory and CPU), port_pool}
// H5-6: every start of a process (hs-control writes it to hs_process_events): {node, name, pid, release, kind,
// restart (true: hs-node started it again after an exit, by its restart policy), restarts, at}
constexpr const char* kStarted = "proc.started";
// requests, hs-control -> node
constexpr const char* kStart        = "proc.start";    // {name, release?, bin?, args?, restart?, ports?, ...}
constexpr const char* kStop         = "proc.stop";     // {name, signal?, timeout_s?, pid?, ack?}; signal "NONE"
                                                       // (H5-6): no signal now (the asker ends it another way, a
                                                       // zone host's host.shutdown); SIGKILL at the timeout as
                                                       // always, and a later proc.stop with a signal sends it. pid:
                                                       // refused unless that run is running. ack: answered once
                                                       // the entry is stopping, not when it has gone
// Optional op. Older nodes return UnknownOp. Never fall back to an unguarded restart.
constexpr const char* kRestartZone = "proc.restart_zone"; // {name, pid, started_at, restart_at}
constexpr const char* kRestartInstallation = "proc.restart_installation"; // {name, members, restart_at}
constexpr const char* kRestart      = "proc.restart";  // {name, signal?, timeout_s?, delay_ms?}: stop and start, both by the node
constexpr const char* kReleaseFetch = "release.fetch"; // {sha}
// H5-6: {name, pid}: the zone host `name` said hello to hs-control on its ZoneHost link, so from now on an exit of it
// that its crash record or tick page puts on a zone is restarted without counting (hot-patch-ops.md 6.2, 6.6). Refused
// when the entry is not a running zonehost of that pid (a hello of an earlier run that came late).
constexpr const char* kReady        = "proc.ready";
} // namespace op

// proc.exit's reason.
namespace reason {
constexpr const char* kExit   = "exit";   // exited with a status (0 is clean; others count as abnormal)
constexpr const char* kCrash  = "crash";  // ended by a signal nobody asked for
constexpr const char* kHang   = "hang";   // killed by the pipe watchdog
constexpr const char* kFenced = "fenced"; // exit 75 (world) or 76 (zone host): restarted, never counted
constexpr const char* kStop   = "stop";   // ended by proc.stop or hs-node's own shutdown
} // namespace reason

// Exit codes of fenced processes (world-ha.md 2.5, step5-plan.md 1.10).
constexpr int kExitWorldFenced    = 75;
constexpr int kExitZoneHostFenced = 76;

} // namespace hs::node::protocol
