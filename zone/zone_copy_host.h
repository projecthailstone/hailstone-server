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

// The zone host's continuous copies (docs/server/zone-state.md 8; slice S5-19), on the host thread. Both roles:
//
//   primary  hs-control's zone.backup names a backup for a zone this host runs: the copier connects to the backup's
//            state link (S5-17's, one connection per backup host), opens a stream (copy.open) and attaches it to the
//            zone thread (zone/zone_copy.h), which sends a full, then a delta every ZoneState:DeltaIntervalMS. Each
//            blob is compressed here (zlib 1) and sent as a copy state frame. Every 100 ms a copy.heartbeat carries
//            each stream's last seq and digest. A copy.resync from the backup makes the zone send a full. A lost
//            link detaches the streams on it; they open again (with a full) when it is back. A zone that stops
//            closes its stream (final) and keeps its assignment: the stream opens again when the zone runs here
//            again. A running zone whose stream is not open for ZoneState:LinkTimeoutMS: copy.stale to hs-control.
//   backup   each inbound stream has a CopyReceiver (common/zone_state/delta.h): its record map, the base_seq and
//            digest checks, the resync asks. Every ZoneState:FullEverySeconds the map is written as a full file
//            (<state dir>/<zone>-<instance>/<seq>.hszs) and the kept fulls are thinned by age (FullsToDelete). No
//            frame for ZoneState:LinkTimeoutMS: a warning and copy.stale to hs-control (never a takeover). A stream
//            whose link drops, or that closes without final, keeps its last good map (LastCopy, for the takeover,
//            9.4), written once more to disk at once, until a new stream for the zone holds a good map.
//
// Every 10 s each stream logs one HS_COPY line (both sides) with its counters; the host's metrics carry them too
// (Metrics()). Nothing here touches a zone's objects: the zone thread's side runs through the runner's Exec.

#include "common/hs_zone_copy.h"
#include "common/hs_zone_takeover.h"
#include "common/json/json.hpp"
#include "common/zone_state/delta.h"
#include "zone/zone_copy.h"
#include "zone/zone_host.h"
#include "zone/zone_state_link.h"

#include <functional>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>

namespace hs::zonehost {

class CopyHost {
public:
	CopyHost(Driver &driver, ZoneStateLink &link, std::string host);
	~CopyHost();
	CopyHost(const CopyHost &)            = delete;
	CopyHost &operator=(const CopyHost &) = delete;

	// hs-control's zone.backup: true (taken) or false with why (not a valid body)
	bool OnAssignment(const nlohmann::json &body, std::string &why);
	// the state link's messages of kinds 4 and 5, and every Up and Down (a connection may carry both moves and copies)
	void OnLink(const ZoneStateLink::Message &m);
	// a zone's report (a stopped zone closes its stream)
	void OnReport(const ZoneReport &r);
	// the host loop's pass: open streams, send what the zones made, heartbeats, timeouts, the full files, the logs
	void Pump(uint64_t now_ms);

	// the streams' counters for the host's metrics: {"out": [...], "in": [...], "kept": [...]}
	nlohmann::json Metrics() const;
	// copy.stale and copy.fresh for hs-control (zone-state.md 9.3)
	void SetEvents(std::function<void(const nlohmann::json &)> fn) { m_events = std::move(fn); }
	// The newest good copy this host holds of a zone (a live stream's, else one kept after its stream went), or null:
	// what a takeover loads (9.4, S5-20)
	const hs::zone_state::CopyReceiver *LastCopy(const hs::zone_takeover::Request &req) const;
	// A crash takeover ran the zone here (S5-20, zone-state.md 9.6 and 11.4): the kept map of it is dropped (the zone
	// runs here now), and each new backup of it gets this host's kept fulls of it (frame kind 7) after its first full
	void TakenOver(const std::string &zone, uint32_t instance_id);
	// a frame of kind 4, 5 or 7 (the state link's other frames are the moves')
	static bool IsCopyFrame(const std::string &bytes);

private:
	struct Queue;
	struct Out;
	struct In;
	struct Conn;

	Conn *ConnFor(const std::string &address, uint16_t port, uint64_t now_ms);
	Conn *ConnById(uint32_t id);
	Out  *OutByStream(uint32_t stream);
	void  HandleLink(const ZoneStateLink::Message &m);
	void  Attach(Out &o);
	void  Detach(Out &o, const std::string &reason, bool tell_backup);
	void  OnSent(uint32_t stream, std::string blob, bool full, uint64_t seq, uint64_t digest, uint32_t count);
	void  OnInbound(uint32_t conn, uint32_t stream, const nlohmann::json *control, std::string *blob, uint64_t now_ms);
	void  Resync(In &in, const std::string &reason, uint64_t now_ms);
	// an inbound stream that ended: its last good map kept (not final) or written and dropped (final)
	void  Retire(std::unique_ptr<In> in, const std::string &reason, bool final, uint64_t now_ms);
	void  Alert(bool stale, const std::string &zone, uint32_t instance_id, const std::string &side,
	            const std::string &primary, const std::string &backup, const std::string &reason);
	void  WriteFull(In &in, uint64_t now_ms);
	void  ScanFiles(In &in);
	void  SendKept(Out &o);
	void  OnKeptFull(uint32_t conn, uint32_t stream, const std::string &bytes);
	void  LogStreams(uint64_t now_ms);

	Driver                             &m_driver;
	ZoneStateLink                      &m_link;
	std::string                         m_host;
	std::shared_ptr<Queue>              m_queue;
	std::map<std::string, std::unique_ptr<Out>> m_out;   // by zone@instance
	std::map<std::pair<uint32_t, uint32_t>, std::unique_ptr<In>> m_in; // by (connection, stream)
	std::map<std::string, std::unique_ptr<In>> m_kept; // streams gone, their last good map kept, by zone@instance
	std::set<std::string>               m_taken_over;  // zone@instance taken over here: new backups get the kept fulls
	std::function<void(const nlohmann::json &)> m_events;
	std::vector<std::unique_ptr<Conn>>  m_conns;
	uint32_t                            m_next_stream = 1;
	uint64_t                            m_next_heartbeat_ms = 0;
	uint64_t                            m_next_log_ms = 0;
};

} // namespace hs::zonehost
