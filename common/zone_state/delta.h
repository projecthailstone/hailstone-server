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

// Continuous copies (docs/server/zone-state.md 8; slice S5-19), the parts that know bytes only: the writer's delta
// producer, the backup's receiver around its record map, and the spacing of the kept fulls on the backup's disk. No
// zone code, clocks, sockets or files: zone/zone_copy.cpp gathers the records and keeps the clock, zone/zone_copy_host.cpp
// carries the frames and writes the files.
//
// The writer (DeltaProducer), once per ZoneState:DeltaIntervalMS at a tick boundary:
//   1. For each entity it asks Skip(uid, fingerprint) (8.2 step 1): true when the fingerprint equals the last one taken
//      and the entity's rolling refresh is not due. A skipped entity is not serialized; Quiet() keeps its records as
//      last sent in the sections named.
//   2. Everything else is serialized into a StateBuilder (step 2), and Next() compares each record's hash with the last
//      one sent (step 3): a record is sent when it is new, changed, or due for the rolling refresh (1/N of the uids each
//      frame, N = RefreshSeconds / DeltaIntervalMS, so every record goes again within RefreshSeconds).
//   3. A record sent before that the frame neither has nor keeps quiet is removed (op 2). Once per refresh period each
//      section gets a uid set (op 3): the uids the writer holds, after dropping, in the sections the frame gives a live
//      set for (the mobs alive now), any it kept that is not alive. So a removal the writer missed heals there, and the
//      backup drops the same records.
//   4. Every delta carries the digest and count of the whole state at its seq, kept as the producer's own sum of the
//      records' hashes (5.3). An empty frame (nothing to send) sends nothing; the heartbeat says where the writer is.
//   A section that was in the state and is not any more (not touched, no record, nothing kept quiet) goes as one empty
//   section flagged kSectionGone: the backup's map drops it with its records, as a fresh full would not have it.
//
// The backup (CopyReceiver): a full replaces its map; a delta applies only on the map's seq (base_seq), then the digest
// and count are checked. Anything else asks for a full (one request at a time, asked again after kResyncRetryMs); the
// deltas in between are refused. A heartbeat whose seq equals the map's and whose digest differs, or whose seq is past
// the map's (a delta was lost), asks for one too. No frame for LinkTimeoutMS: the stream is stale (not a takeover).

#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/zone_records.h"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace hs::zone_state {

// The rule defaults (zone-state.md 14)
constexpr uint32 kDefaultDeltaIntervalMs = 200;
constexpr uint32 kDefaultRefreshSeconds  = 5;
constexpr uint32 kDefaultFullEverySeconds = 30;
constexpr uint32 kDefaultKeepFulls       = 5;
constexpr uint32 kDefaultLinkTimeoutMs   = 1000;
constexpr uint32 kHeartbeatMs            = 100;  // 8.1: a heartbeat every 100 ms when nothing else goes
constexpr uint32 kResyncRetryMs          = 2000; // a full asked for and not come is asked again

struct CopyConfig {
	uint32 interval_ms = kDefaultDeltaIntervalMs;
	uint32 refresh_ms  = kDefaultRefreshSeconds * 1000;
	// The rolling refresh's slots: every record is due once in this many frames (at least 1)
	uint32 Slots() const;
};

// The slot of a uid in the rolling refresh (a mix of its bits, so consecutive uids spread over the slots)
uint32 RefreshSlot(uint64 uid, uint32 slots);

// What one frame keeps from the writer's last state without serializing it
class CopyFrame {
public:
	// The records serialized this frame (sections touched, records by uid)
	StateBuilder builder;
	// The same records encoded without the running timers' time left (TimersWithoutTimeLeft), when `has_normalized`:
	// a record whose exact bytes changed but whose normalized bytes did not is not sent until its refresh is due
	StateBuilder normalized;
	bool         has_normalized = false;
	// A record of `section` and `uid` as it was last sent (a quiet entity)
	void Quiet(uint16 section, uint64 uid) { quiet_[section].insert(uid); }
	// Every record of `section` as last sent (a section the frame did not gather: no script ran, no timer changed)
	void QuietSection(uint16 section) { quiet_all_.insert(section); }
	// The uids alive now for the uid sets of these sections (the zone's mobs): a record kept only because it was quiet
	// and whose uid is not here goes at the section's uid set
	void Live(std::vector<uint16> sections, std::unordered_set<uint64> uids)
	{
		live_sections_ = std::move(sections);
		live_          = std::move(uids);
	}

	bool IsQuiet(uint16 section, uint64 uid) const;
	bool HasLive(uint16 section) const;
	bool IsLive(uint64 uid) const { return live_.count(uid) != 0; }
	bool HasQuiet(uint16 section) const;

private:
	std::map<uint16, std::unordered_set<uint64>> quiet_;
	std::set<uint16>                              quiet_all_;
	std::vector<uint16>                           live_sections_;
	std::unordered_set<uint64>                    live_;
};

struct DeltaStats {
	uint32 serialized    = 0; // records in the frame
	uint32 quiet         = 0; // records kept by Quiet
	uint32 same          = 0; // serialized, hash unchanged, not due: dropped (8.2 step 3)
	uint32 timers_only   = 0; // serialized, only running timers' time left changed, not due: dropped
	uint32 changed       = 0; // sent: new or changed
	uint32 refreshed     = 0; // sent: unchanged but due
	uint32 removed       = 0; // remove records
	uint32 uid_sets      = 0;
	uint32 uid_set_drops = 0; // records the uid sets dropped
	uint64 bytes         = 0; // the blob, uncompressed
};

class DeltaProducer {
public:
	enum class Result {
		Sent,     // `out` holds the delta
		Empty,    // nothing to send this frame
		NeedFull, // the state cannot be said as a delta (never started): send a full
		Failed,   // the writer failed (`error`)
	};

	explicit DeltaProducer(CopyConfig config = {}) : config_(config) {}

	void SetConfig(const CopyConfig &config);
	const CopyConfig &config() const { return config_; }

	// 8.2 step 1, before an entity is serialized: true (skip it, and Quiet its sections) when `fingerprint` equals
	// the last one taken for `uid` and its refresh is not due this frame. Never before the first full.
	bool Skip(uint64 uid, uint64 fingerprint);
	// The uid's refresh is due this frame (the zone serializes it whatever its fingerprint says)
	bool RefreshDue(uint64 uid) const;
	// The uid set of a section is due this frame
	bool UidSetDue(uint16 section) const;
	// Some record last sent in `section` is due for its refresh this frame (a section gathered as a whole)
	bool AnyDue(uint16 section) const;

	// A full of the frame (every record serialized; nothing quiet): the state starts again from it. `header`: zone,
	// seq, epoch and the rest; flags (kBlobResync) kept. Empty with `error` on failure.
	std::string Full(const Header &header, const CopyFrame &frame, std::string &error);
	// The delta from the last state to the frame's (header.seq the frame's tick)
	Result Next(const Header &header, const CopyFrame &frame, std::string &out, DeltaStats &stats, std::string &error);

	bool   started() const { return started_; }
	uint64 seq() const { return seq_; }
	uint64 digest() const { return digest_; }
	uint32 count() const { return count_; }
	uint64 frames() const { return frame_; }
	// Forget everything: the next frame must be a full (a resync, a new backup)
	void Reset();

private:
	struct Sent {
		uint32 kind = 0;
		uint64 hash = 0;
		uint64 norm = 0; // the normalized record's hash (0: none)
	};
	void Commit(); // the fingerprints taken this frame become the last ones

	CopyConfig                                       config_;
	std::map<uint16, std::map<uint64, Sent>>         sent_;
	std::unordered_map<uint64, uint64>               fingerprints_;
	std::unordered_map<uint64, uint64>               fingerprints_next_;
	uint64                                           digest_  = 0;
	uint32                                           count_   = 0;
	uint64                                           seq_     = 0;
	uint64                                           frame_   = 0; // frames since the last full
	bool                                             started_ = false;
};

// The backup's side of one stream
struct ReceiverMetrics {
	uint64 fulls          = 0;
	uint64 deltas         = 0;
	uint64 bytes          = 0;
	uint64 heartbeats     = 0;
	uint64 digest_ok      = 0; // fulls and deltas whose digest and count matched
	uint64 base_refused   = 0; // deltas refused by base_seq (one was lost, or a full is awaited)
	uint64 digest_bad     = 0; // a map that failed its digest check
	uint64 malformed      = 0;
	uint64 resyncs_asked  = 0;
	uint64 heartbeat_bad  = 0; // heartbeats that showed a lost delta or another digest
	uint64 stale_periods  = 0; // times the stream went stale
};

class CopyReceiver {
public:
	struct Action {
		bool        ask_full = false;
		std::string reason;
	};

	explicit CopyReceiver(uint32 link_timeout_ms = kDefaultLinkTimeoutMs) : link_timeout_ms_(link_timeout_ms) {}
	void SetLinkTimeout(uint32 ms) { link_timeout_ms_ = ms; }

	// A state frame's blob (HSZS or HSZD, compressed or not)
	Action OnBlob(std::string_view bytes, uint64 now_ms);
	// The writer's heartbeat: the seq, digest and count of the last state it sent
	Action OnHeartbeat(uint64 seq, uint64 digest, uint32 count, uint64 now_ms);
	// Once per host pass: a full asked for and not come is asked again after kResyncRetryMs
	Action Tick(uint64 now_ms);

	// No frame or heartbeat for LinkTimeoutMS (the first stale tick counts a period)
	bool Stale(uint64 now_ms);
	// The map holds a state the writer vouched for (loaded, not broken, no full awaited)
	bool Good() const { return map_.loaded() && !map_.broken() && !awaiting_full_; }
	bool AwaitingFull() const { return awaiting_full_; }

	// The map as a full (8.1's on-disk copy, 9.4's load), with the last header's zone, epoch and content. Empty when
	// the map is not Good().
	std::string ToFull(bool compress = true) const;

	const RecordMap       &map() const { return map_; }
	const Header          &last_header() const { return last_header_; }
	const ReceiverMetrics &metrics() const { return metrics_; }
	uint64                 last_frame_ms() const { return last_frame_ms_; }

private:
	Action Ask(std::string reason, uint64 now_ms);

	RecordMap       map_;
	Header          last_header_;
	ReceiverMetrics metrics_;
	uint32          link_timeout_ms_;
	uint64          last_frame_ms_  = 0;
	uint64          asked_ms_       = 0;
	bool            awaiting_full_  = false;
	bool            stale_          = false;
};

// ---------------------------------------------------------------------------------------------------------------------
// The kept fulls on the backup's disk (8.1, 11): one written every FullEverySeconds, KeepFulls of them kept by age.

struct KeptFull {
	uint64      seq     = 0;
	uint64      wall_ms = 0;
	std::string name; // the file's name (the caller's)
};

// The ages the kept fulls aim at: 30 s, 2 min, 5 min, 10 min, 30 min (8.1), the first `keep` of them; past five each
// next one doubles the last.
std::vector<uint64> KeepAges(uint32 keep);

// Which files to delete after a new one was written (indices into `files`). Kept: the newest (the next to age into the
// spacing) and, for each age in `ages`, one file of that age band: between ages[i] and ages[i+1] the oldest (it is the
// one about to move on), and past the last age the youngest (the copy nearest that age). Every other file goes. Files
// from the future (a clock step) count as new.
std::vector<size_t> FullsToDelete(const std::vector<KeptFull> &files, uint64 now_ms, const std::vector<uint64> &ages);

} // namespace hs::zone_state
