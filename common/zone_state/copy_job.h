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

// A continuous copy's frame made off the zone thread (docs/server/zone-state.md 8.2 step 2; slice S5-19b).
//
// The zone thread does only what must read live objects: the fingerprints (8.2 step 1, the producer's Skip), the
// quiet and live sets, the header, and the capture of the plain record structs (CopySnapshot, the Gather* functions
// TakeFull uses). Everything after that is pure and runs on the stream's worker thread (CopyPipeline): encoding the
// snapshot into records twice (exact, and without the running timers' time left), the producer's hash compare and diff,
// the blob, the test faults, and the hand-off to the host thread (which compresses and sends).
//
// The producer is used by one thread at a time: the zone thread between jobs (Reset, Skip, RefreshDue, AnyDue), the
// worker during one. At most one job per stream is in flight; a frame due while the last one still runs waits for the
// next tick. The on-thread path (CopyPipeline(false, ...)) runs RunCopyJob on the caller's thread: both paths run the
// same function on the same inputs, so they make the same bytes (zone_state_delta_test compares them).

#include "common/types.h"
#include "common/zone_state/addon_records.h"
#include "common/zone_state/companion_records.h"
#include "common/zone_state/corpse_records.h"
#include "common/zone_state/delta.h"
#include "common/zone_state/format.h"
#include "common/zone_state/lua_records.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/player_records.h"
#include "common/zone_state/quest_records.h"
#include "common/zone_state/system_records.h"
#include "common/zone_state/zone_records.h"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace hs::zone_state {

// A frame's state as plain values, taken on the zone thread (the structs TakeFull gathers)
struct CopySnapshot {
	ZoneLevelState  zone;
	NpcCombatState  combat;
	SystemsState    systems;
	QuestState      quest;
	bool            with_quest = true; // false: section 18 not gathered (kept quiet)
	CompanionState  companions;
	ShortLivedState short_lived;
	LuaState        lua;
	AddonState      addons;
	bool            with_addons = true; // false: section 20 not gathered (kept quiet)
	PlayerState     players;
};

// The snapshot's records into `out`, as TakeFull's Build orders them, and once more into `normalized` (when not null)
// with the running timers' time left out (TimersWithoutTimeLeft). Pure: any thread. False with `error`.
bool EncodeCopy(const CopySnapshot &snapshot, StateBuilder &out, StateBuilder *normalized, std::string &error);

// One frame for the producer
struct CopyJob {
	// Only IDs cross the thread boundary. Build the per-section hash sets on the worker.
	std::vector<uint64> quiet_ids;
	std::optional<std::vector<uint64>> live_ids;
	Header       header;            // CurrentHeader() at the capture (kBlobResync added for a resync full)
	bool         full    = false;   // a full: the zone thread Reset the producer before its Skip calls
	bool         resync  = false;   // the full answers the backup's ask
	bool         drop    = false;   // test fault: a delta is made and not sent
	bool         corrupt = false;   // test fault: a delta's header digest is changed (CRC resealed)
	CopyFrame    frame;             // the quiet and live sets; the job fills its builders from the snapshot
	CopySnapshot snapshot;
	// Set by the zone thread for the stats (they travel to the result)
	uint64       capture_us = 0;    // the zone thread's time for this frame
	uint64       quiet_npcs = 0;
	// The test's encoder in place of EncodeCopy (unit tests with model records); empty: EncodeCopy(snapshot)
	std::function<bool(StateBuilder &out, StateBuilder *normalized, std::string &error)> encode;
};

struct CopyResult {
	enum class Kind : uint8 {
		Full,     // `blob` is a full
		Delta,    // `blob` is a delta (empty when the drop fault took it)
		Empty,    // nothing changed: nothing to send
		NeedFull, // the producer cannot say it as a delta: the next frame is a full, at once
		Failed,   // encode, full or delta failed (`error`): the next frame is a full
	};
	Kind        kind = Kind::Failed;
	std::string blob;
	DeltaStats  stats;
	std::string error;
	bool        full      = false; // the job was a full
	bool        resync    = false;
	bool        dropped   = false; // the drop fault took this delta
	bool        corrupted = false; // the corrupt fault changed this delta
	uint64      seq       = 0;     // the producer after the job
	uint64      digest    = 0;
	uint32      count     = 0;
	uint64      raw_bytes = 0;     // the blob made, before a drop
	uint64      capture_us = 0;    // from the job
	uint64      quiet_npcs = 0;
	uint64      encode_us  = 0;    // this job's time (the worker's, off the zone thread)
};

// The header digest's offset in a blob (zone-state.md 5.1): the corrupt fault flips a byte there
constexpr size_t kHeaderDigestOffset = 92;

// One frame, on any thread: encode, then the producer's Full or Next, then the test faults. Both paths run this.
CopyResult RunCopyJob(DeltaProducer &producer, CopyJob &job);

// The producer of one stream and the worker that runs its jobs
class CopyPipeline {
public:
	// Called after each job, on the thread that ran it (the worker, or the caller's when not threaded), before the
	// zone thread can see the job finished: it sends the blob and counts. Jobs finish in submit order.
	using Done = std::function<void(CopyResult &result)>;

	// threaded: a worker thread runs the jobs (8.2 step 2); false: Submit runs the job at once (the on-thread path)
	CopyPipeline(bool threaded, Done done);
	~CopyPipeline(); // waits for a job in flight, then ends the worker
	CopyPipeline(const CopyPipeline &)            = delete;
	CopyPipeline &operator=(const CopyPipeline &) = delete;

	bool threaded() const { return m_threaded; }
	// No job is running (one that finished may wait for Collect)
	bool Idle();
	// The finished job's result, once; nullopt when none finished since the last Collect, or one is still running
	std::optional<CopyResult> Collect();
	// The producer, only while Idle() (the zone thread's Skip, Reset, RefreshDue, AnyDue, seq ...)
	DeltaProducer       &producer() { return m_producer; }
	const DeltaProducer &producer() const { return m_producer; }
	// A new job; only when Idle() and the last result was collected. Returns false (the job is dropped) otherwise.
	bool Submit(CopyJob job);
	// Until no job is running
	void Wait();

private:
	enum class State : uint8 { Free, Running, Finished };
	void Work();
	void Run(CopyJob &job); // the job, the Done callback, then Finished

	const bool              m_threaded;
	Done                    m_done;
	DeltaProducer           m_producer;
	std::mutex              m_mutex;
	std::condition_variable m_cv;
	State                   m_state = State::Free;
	bool                    m_stop  = false;
	std::optional<CopyJob>  m_job;    // handed to the worker
	CopyResult              m_result; // the finished job's, until Collect
	std::thread             m_thread;
};

} // namespace hs::zone_state
