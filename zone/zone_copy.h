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

// A continuous copy's zone-thread side (docs/server/zone-state.md 8.1-8.2; slice S5-19). The host's copier
// (zone/zone_copy_host.cpp) attaches a stream when the zone has a backup; then, every ZoneState:DeltaIntervalMS, at the
// top of a running tick (a tick boundary), the zone captures a frame and its delta producer
// (common/zone_state/delta.h) makes a delta: NPCs whose fingerprint did not change are not serialized (unless their
// refresh is due), the quest timers only when their generation moved, the quest scripts only those that ran (the "ran"
// flags), the add-ons only when one ran. S5-19b (8.2 step 2): the zone thread takes only the fingerprints and the plain
// record structs (CaptureForCopy); the stream's worker (common/zone_state/copy_job.h) encodes them, diffs, and hands
// the blob uncompressed to the host thread (it compresses and sends it). A resync asked by the backup, a new stream, or
// a state a delta cannot say makes the next frame a full.
// Thread-local: each zone thread has its own stream (at most one) and its worker.

#include "common/types.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace hs::zone_copy_z {

// Counters the zone thread and the host thread share (the host reads them for its metrics and logs)
struct Stats {
	std::atomic<uint64> frames{0};      // frames gathered
	std::atomic<uint64> deltas{0};      // deltas made
	std::atomic<uint64> fulls{0};       // fulls made (the first, resyncs, a state a delta cannot say)
	std::atomic<uint64> resyncs{0};     // fulls the backup asked for
	std::atomic<uint64> empty{0};       // frames with nothing to send
	std::atomic<uint64> raw_bytes{0};   // the blobs, uncompressed
	std::atomic<uint64> sent_bytes{0};  // the blobs as sent (compressed, by the host thread)
	std::atomic<uint64> frame_us{0};    // zone-thread time of every frame (fingerprints and capture, S5-19b)
	std::atomic<uint64> delta_us{0};    // zone-thread time of the frames that made a delta (not a full)
	std::atomic<uint64> max_delta_us{0};
	std::atomic<uint64> last_delta_us{0};
	std::atomic<uint64> full_us{0};
	std::atomic<uint64> changed{0};     // records sent new or changed
	std::atomic<uint64> refreshed{0};   // records sent for the rolling refresh
	std::atomic<uint64> removed{0};
	std::atomic<uint64> uid_sets{0};
	std::atomic<uint64> quiet_npcs{0};  // NPCs not serialized (fingerprint)
	std::atomic<uint64> timers_only{0}; // records whose only change was time left
	std::atomic<uint64> same{0};        // serialized, unchanged (hash)
	std::atomic<uint64> encode_us{0};   // S5-19b: the worker's time (encode, diff, blob), off the zone thread
	std::atomic<uint64> max_encode_us{0};
	std::atomic<uint64> last_encode_us{0};
	std::atomic<uint64> waits{0};       // due frames put off a tick because the worker still made the last one
	std::atomic<uint64> started_ms{0};  // steady clock ms when the stream started (rates)
	std::atomic<uint32> interval_ms{0}; // the rules the last frame used
	std::atomic<uint32> refresh_s{0};
	void Reset();
};

struct Channel {
	std::string client_address, client_local_address;
	uint16 client_port = 0;
	uint32                 stream = 0;
	std::string            backup; // the backup host (logs, #zonestate copy)
	std::shared_ptr<Stats> stats;
	std::function<void()>  disconnect; // test fault, closes the shared copy connection to this backup
	// a blob (uncompressed) for the host thread to compress and send on the stream: any thread
	std::function<void(std::string blob, bool full, uint64 seq, uint64 digest, uint32 count)> send;
};
using ChannelPtr = std::shared_ptr<Channel>;

// --- the host's commands (an Exec on the zone thread) ---
ChannelPtr Active();
void Start(ChannelPtr channel); // a new stream: the next frame is a full
void Stop();
void Resync(const std::string &reason); // the backup asked for a full

// --- the zone loop ---
// At the top of a running tick: a frame when one is due
void Tick();

// #zonestate copy [reset]: the stream, the rules, frames, deltas, fulls, bytes per second and zone-thread time
void Describe(std::vector<std::string> &lines, bool reset);
// Test faults (#zonestate copy drop|corrupt|full|disconnect, ZoneState:AllowFaultCommands): the next delta is not sent (the
// backup refuses the one after by base_seq and asks for a full); the next delta carries a wrong digest (the backup's
// check fails and it asks for a full); a full now, or close the state link. False when there is no stream.
enum class Fault : uint8 { DropNext, CorruptNext, Full, Disconnect };
bool Inject(Fault f);

} // namespace hs::zone_copy_z
