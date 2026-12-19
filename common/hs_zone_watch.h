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

// The zone watchdog and the phase marker (zone-hosts.md 4.3 phase 8, 4.7; zone-state.md 9.1; step5-plan.md 4.3;
// slice H5-4c).
//
// Each zone thread has a ZoneWatch the host gave it: the start and end of its last tick and its phase marker
// (boundary, game, lua, db, idle), all atomics, mirrored into the zone's slot of the tick page
// (common/hs_tick_page.h) so that hs-node can name a stuck zone after a SIGKILL. The zone thread binds its watch once
// (Bind) and from then on:
//   - the loop's TickScope marks each tick's start and end (and arms the watch at the first end);
//   - PhaseScope marks a phase for a stretch of code and restores the one before: DBcore wraps each statement in `db`,
//     LuaParser each event call in `lua`; the loop sets `game` after the tick boundary;
//   - SetZoneKey names the zone once it booted (also the crash record's key, common/hs_crash_record.h).
// A thread with no watch bound (world, the tests, a worker) pays one thread-local read per scope.
//
// The host thread runs Watchdog::Check once a second. A zone is stuck when its last tick ended long ago (a tick that
// never ends, or the loop held up outside a tick: a world message handler, a boot). The time since that tick end is
// split in two: the time spent in `db` (every db stretch since the tick end, the one under way included) and the rest,
// the zone's own code. A DB wait never counts toward the game-code limit, whatever phase the check happens to see
// once the statement returned (owner answer 4.3):
//   - the zone's own code (game, lua, boundary, idle) for alert_s (10): `zone.stuck`; for abort_s (60): the host aborts
//     itself, the crash record naming the zone with reason watchdog:<phase> (idle and db are reported as game).
//     Counted against the zone.
//   - in `db` with alert_s of DB time: `zone.db_stall` (and a host-level `db_stall` while 2 or more zones are in one).
//   - no tick for db_abort_s (300) without abort_s of the zone's own code: the host aborts with reason watchdog:db,
//     never counted against a zone.
// After the loop ends (BeginTeardown) the zone is still watched, from the teardown's start, but only db_abort_s ends
// it: a save of every player may take long; a teardown that hangs still ends the process (watchdog:db unless abort_s
// of it was the zone's own code). When the zone ticks again after an alert, `zone.recovered`. A thread cannot be
// killed safely, hence the host abort.
//
// The zone thread writes its fields under a sequence counter (one writer), so the host reads the tick end, the phase
// and the DB time of one moment, never a tick end from before a tick and a phase from after it.
// The events are log lines today ("[watchdog] zone.stuck ..."); H5-6 sends them to hs-control on the host link.

#include "common/hs_tick_page.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Json {
class Value;
}

namespace hs::watchdog {

using tickpage::TickPhase;

// zone_host.defaults in hailstorm.json (step5-plan.md 1.8)
struct Settings {
	uint32_t alert_s    = 10;  // stuck_alert_seconds
	uint32_t abort_s    = 60;  // stuck_abort_seconds
	uint32_t db_abort_s = 300; // stuck_db_abort_seconds
};
// The three keys of a zone_host.defaults object (null or missing: the defaults). A key out of range (alert 1-3600,
// abort 1-3600 and not below alert, db abort 1-86400 and not below alert) keeps its default and adds a problem line.
Settings ParseSettings(const Json::Value& defaults, std::vector<std::string>* problems = nullptr);

// One zone thread's watch. Written by its zone thread, read by the host thread.
class ZoneWatch {
public:
	ZoneWatch() = default;
	ZoneWatch(const ZoneWatch&)            = delete;
	ZoneWatch& operator=(const ZoneWatch&) = delete;

	// zone thread
	void TickBegin(uint64_t now_ms);
	void TickEnd(uint64_t now_ms);
	void SetPhase(TickPhase phase); // reads the clock only when it enters or leaves db
	void SetPhase(TickPhase phase, uint64_t now_ms);
	void BeginTeardown(uint64_t now_ms); // the loop ended (or the tick runs the shutdown): watched from now, db_abort_s
	void Disarm();                       // not watched any more (a test; a thread that ends without a teardown)
	void SetKey(uint32_t zone_id, uint32_t instance_id, std::string_view short_name);
	void ClearKey();

	// any thread
	uint64_t  TickStart() const { return m_tick_start.load(std::memory_order_relaxed); }
	uint64_t  TickEnd() const { return m_tick_end.load(std::memory_order_relaxed); }
	TickPhase Phase() const { return static_cast<TickPhase>(m_phase.load(std::memory_order_relaxed)); }
	bool      Armed() const { return m_armed.load(std::memory_order_relaxed); }
	bool      InTeardown() const { return m_teardown.load(std::memory_order_relaxed); }
	// The DB time since the last tick end at now_ms (the stretch under way included)
	uint64_t  DbMs(uint64_t now_ms) const;

	// One consistent view of the fields the check reads (false: the zone thread kept writing; try at the next check)
	struct Snapshot {
		uint64_t  tick_end = 0;
		TickPhase phase    = TickPhase::Idle;
		uint64_t  db_ms    = 0; // the db stretches since tick_end that ended
		uint64_t  db_since = 0; // phase db: when the stretch under way began
		bool      armed    = false;
		bool      teardown = false;
		uint64_t  DbMs(uint64_t now_ms) const;
	};
	bool Read(Snapshot& out) const;
	struct Key {
		uint32_t    zone_id     = 0;
		uint32_t    instance_id = 0;
		std::string short_name;
	};
	Key KeyNow() const;

private:
	friend class Watchdog;

	void WriteBegin();
	void WriteEnd();

	std::atomic<uint32_t> m_seq{0}; // odd while the zone thread writes the fields below (a seqlock, one writer)
	std::atomic<uint64_t> m_tick_start{0};
	std::atomic<uint64_t> m_tick_end{0};
	std::atomic<uint32_t> m_phase{static_cast<uint32_t>(TickPhase::Idle)};
	std::atomic<uint64_t> m_db_ms{0};
	std::atomic<uint64_t> m_db_since{0};
	std::atomic<bool>     m_armed{false};
	std::atomic<bool>     m_teardown{false};

	mutable std::mutex m_key_mutex;
	Key                m_key;

	// the tick page mirror (set by the Watchdog that made this watch)
	tickpage::Writer* m_page = nullptr;
	std::mutex*       m_page_mutex = nullptr; // Claim/Free are not thread-safe: the Watchdog's mutex
	std::atomic<int>  m_slot{-1};

	// the host thread's view of the current stuck episode
	uint64_t m_episode_end    = 0; // the tick end the episode started from
	bool     m_alerted        = false;
	bool     m_db_alerted     = false;
	bool     m_aborted        = false;
	uint64_t m_alerted_age_ms = 0;
};

// --- The zone thread's side: its bound watch ---

void       Bind(ZoneWatch* watch); // nullptr unbinds
ZoneWatch* Bound();
void       SetPhase(TickPhase phase); // on the bound watch; nothing when none is bound
TickPhase  CurrentPhase();            // Idle when none is bound
void       Disarm();
void       BeginTeardown(); // the zone's shutdown or teardown starts: still watched, with db_abort_s (H5-4c review)
// The bound watch's zone (also the crash record's zone key for this thread, and the tick page slot's name)
void SetZoneKey(uint32_t zone_id, uint32_t instance_id, std::string_view short_name);
void ClearZoneKey();

// A phase for a stretch of code; the phase before is restored at the end. Nests.
class PhaseScope {
public:
	explicit PhaseScope(TickPhase phase)
		: m_watch(Bound())
	{
		if (m_watch) {
			m_prev = m_watch->Phase();
			m_watch->SetPhase(phase);
		}
	}
	~PhaseScope()
	{
		if (m_watch) {
			m_watch->SetPhase(m_prev);
		}
	}
	PhaseScope(const PhaseScope&)            = delete;
	PhaseScope& operator=(const PhaseScope&) = delete;

private:
	ZoneWatch* m_watch;
	TickPhase  m_prev = TickPhase::Idle;
};

// One tick of the loop: begin (phase boundary) at construction, end (phase idle) at destruction.
class TickScope {
public:
	TickScope();
	~TickScope();
	TickScope(const TickScope&)            = delete;
	TickScope& operator=(const TickScope&) = delete;

private:
	ZoneWatch* m_watch;
};

// --- The host's side ---

enum class EventKind {
	Stuck,       // zone.stuck: alert, game/lua/boundary
	DbStall,     // zone.db_stall: alert, db
	HostDbStall, // db_stall: 2 or more zones in a DB stall at once
	Recovered,   // zone.recovered: a zone alerted on ticks again
	Abort,       // the host aborts for this zone (the abort function ran)
};
const char* EventName(EventKind kind); // "zone.stuck", "zone.db_stall", "db_stall", "zone.recovered", "abort"

struct Event {
	EventKind   kind        = EventKind::Stuck;
	std::string zone;               // short name ("" when the zone thread holds no zone yet)
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	TickPhase   phase       = TickPhase::Idle;
	uint64_t    stuck_ms    = 0;    // since the zone's last tick ended (DbStall: the DB time of it)
	std::string reason;             // Abort: "watchdog:game", "watchdog:lua", "watchdog:boundary", "watchdog:db"
	int         zones       = 0;    // HostDbStall: how many zones are in a DB stall
	std::string Describe() const;   // one log line's text
};

// The crash record's reason for an abort of the zone's own code seen in `phase` (idle, code outside a tick, and db, a
// statement of a stuck loop, are reported as game).
std::string AbortReason(TickPhase phase);

class Watchdog {
public:
	using AbortFn = std::function<void(const Event&)>;

	// abort_fn runs on the host thread when a zone must take the host down; the real one (DefaultAbort) logs, sets the
	// crash record's override and calls std::abort(). Tests pass a stub. page may be null (no tick page).
	Watchdog(Settings settings, tickpage::Writer* page, AbortFn abort_fn);
	~Watchdog();

	// A watch for a new zone thread (it claims its tick page slot when it sets its key). Owned by the Watchdog until
	// Remove; the zone thread must be gone (or unbound) before.
	ZoneWatch* Add();
	void       Remove(ZoneWatch* watch);
	size_t     Count() const;

	// The once-a-second check (host thread). Returns the events it raised; an Abort event means abort_fn ran (and,
	// for the real abort, did not return).
	std::vector<Event> Check(uint64_t now_ms);

	const Settings& GetSettings() const { return m_settings; }

	// The real abort: logs the event, flushes the logs, names the zone in the crash record, std::abort().
	static void DefaultAbort(const Event& e);

private:
	Settings                                m_settings;
	tickpage::Writer*                       m_page = nullptr;
	AbortFn                                 m_abort;
	mutable std::mutex                      m_mutex;
	std::mutex                              m_page_mutex;
	std::vector<std::unique_ptr<ZoneWatch>> m_watches;
	bool                                    m_host_db_stall = false;
};

// The process's watchdog, for code that has no handle (the zone thread's start finds its watch through it). Set by
// the host part of main(); null elsewhere.
void      SetProcessWatchdog(Watchdog* w);
Watchdog* ProcessWatchdog();

} // namespace hs::watchdog
