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
#include "common/hs_zone_watch.h"

#include "common/eqemu_logsys.h"
#include "common/hs_crash_record.h"
#include "common/json/json.h"

#include <algorithm>
#include <cstdlib>

namespace hs::watchdog {

namespace {

thread_local constinit ZoneWatch* t_watch = nullptr;
std::atomic<Watchdog*>            g_process_watchdog{nullptr};

bool ReadSeconds(
	const Json::Value& v, const char* key, uint32_t lo, uint32_t hi, uint32_t& out, std::vector<std::string>* problems
)
{
	if (!v.isObject() || !v.isMember(key)) {
		return false;
	}
	const auto& x = v[key];
	if (!x.isIntegral() || !x.isInt64() || x.asInt64() < lo || x.asInt64() > hi) {
		if (problems) {
			problems->push_back(fmt::format("zone_host.defaults.{} must be {} to {}: the default {} is used", key, lo,
				hi, out));
		}
		return false;
	}
	out = static_cast<uint32_t>(x.asInt64());
	return true;
}

} // namespace

Settings ParseSettings(const Json::Value& defaults, std::vector<std::string>* problems)
{
	Settings s;
	if (!defaults.isObject()) {
		return s;
	}
	ReadSeconds(defaults, "stuck_alert_seconds", 1, 3600, s.alert_s, problems);
	uint32_t abort_s = s.abort_s, db_abort_s = s.db_abort_s;
	if (ReadSeconds(defaults, "stuck_abort_seconds", 1, 3600, abort_s, problems)) {
		if (abort_s < s.alert_s) {
			if (problems) {
				problems->push_back(fmt::format("zone_host.defaults.stuck_abort_seconds {} is below "
					"stuck_alert_seconds {}: the default {} is used", abort_s, s.alert_s, s.abort_s));
			}
		}
		else {
			s.abort_s = abort_s;
		}
	}
	if (ReadSeconds(defaults, "stuck_db_abort_seconds", 1, 86400, db_abort_s, problems)) {
		if (db_abort_s < s.alert_s) {
			if (problems) {
				problems->push_back(fmt::format("zone_host.defaults.stuck_db_abort_seconds {} is below "
					"stuck_alert_seconds {}: the default {} is used", db_abort_s, s.alert_s, s.db_abort_s));
			}
		}
		else {
			s.db_abort_s = db_abort_s;
		}
	}
	if (s.abort_s < s.alert_s) { // a raised alert with the default abort below it: abort no sooner than the alert
		s.abort_s = s.alert_s;
	}
	if (s.db_abort_s < s.alert_s) {
		s.db_abort_s = s.alert_s;
	}
	return s;
}

// --- ZoneWatch ---

// The seqlock's writer side (the zone thread only): odd while the fields change
void ZoneWatch::WriteBegin()
{
	m_seq.store(m_seq.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
}

void ZoneWatch::WriteEnd()
{
	m_seq.store(m_seq.load(std::memory_order_relaxed) + 1, std::memory_order_release);
}

bool ZoneWatch::Read(Snapshot& out) const
{
	for (int attempt = 0; attempt < 64; ++attempt) {
		const uint32_t s1 = m_seq.load(std::memory_order_acquire);
		if (s1 & 1u) {
			continue;
		}
		out.tick_end = m_tick_end.load(std::memory_order_relaxed);
		out.phase    = static_cast<TickPhase>(m_phase.load(std::memory_order_relaxed));
		out.db_ms    = m_db_ms.load(std::memory_order_relaxed);
		out.db_since = m_db_since.load(std::memory_order_relaxed);
		out.armed    = m_armed.load(std::memory_order_relaxed);
		out.teardown = m_teardown.load(std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_acquire);
		if (m_seq.load(std::memory_order_relaxed) == s1) {
			return true;
		}
	}
	return false;
}

uint64_t ZoneWatch::Snapshot::DbMs(uint64_t now_ms) const
{
	uint64_t ms = db_ms;
	if (phase == TickPhase::Db && now_ms > db_since) {
		ms += now_ms - db_since;
	}
	return ms;
}

uint64_t ZoneWatch::DbMs(uint64_t now_ms) const
{
	Snapshot s;
	return Read(s) ? s.DbMs(now_ms) : 0;
}

void ZoneWatch::TickBegin(uint64_t now_ms)
{
	WriteBegin();
	const bool was_db = m_phase.load(std::memory_order_relaxed) == static_cast<uint32_t>(TickPhase::Db);
	if (was_db && now_ms > m_db_since.load(std::memory_order_relaxed)) { // a db stretch outside a tick ends here
		m_db_ms.store(m_db_ms.load(std::memory_order_relaxed) + (now_ms - m_db_since.load(std::memory_order_relaxed)),
			std::memory_order_relaxed);
	}
	m_tick_start.store(now_ms, std::memory_order_relaxed);
	m_phase.store(static_cast<uint32_t>(TickPhase::Boundary), std::memory_order_relaxed);
	WriteEnd();
	if (const int slot = m_slot.load(std::memory_order_relaxed); slot >= 0 && m_page) {
		m_page->SetPhase(slot, TickPhase::Boundary);
		m_page->Begin(slot, now_ms);
	}
}

void ZoneWatch::TickEnd(uint64_t now_ms)
{
	WriteBegin();
	m_tick_end.store(now_ms, std::memory_order_relaxed);
	m_phase.store(static_cast<uint32_t>(TickPhase::Idle), std::memory_order_relaxed);
	m_db_ms.store(0, std::memory_order_relaxed); // the DB time counts from the last tick end
	m_db_since.store(0, std::memory_order_relaxed);
	m_armed.store(true, std::memory_order_relaxed);
	WriteEnd();
	if (const int slot = m_slot.load(std::memory_order_relaxed); slot >= 0 && m_page) {
		m_page->End(slot, now_ms);
		m_page->SetPhase(slot, TickPhase::Idle);
	}
}

void ZoneWatch::SetPhase(TickPhase phase)
{
	const auto old = static_cast<TickPhase>(m_phase.load(std::memory_order_relaxed));
	// the clock only when a db stretch begins or ends (every statement; not every Lua call)
	const bool crosses_db = (old == TickPhase::Db) != (phase == TickPhase::Db);
	SetPhase(phase, crosses_db ? tickpage::MonotonicMs() : 0);
}

void ZoneWatch::SetPhase(TickPhase phase, uint64_t now_ms)
{
	const auto old = static_cast<TickPhase>(m_phase.load(std::memory_order_relaxed));
	WriteBegin();
	if (old != TickPhase::Db && phase == TickPhase::Db) {
		m_db_since.store(now_ms, std::memory_order_relaxed);
	}
	else if (old == TickPhase::Db && phase != TickPhase::Db) {
		const uint64_t since = m_db_since.load(std::memory_order_relaxed);
		if (now_ms > since) {
			m_db_ms.store(m_db_ms.load(std::memory_order_relaxed) + (now_ms - since), std::memory_order_relaxed);
		}
		m_db_since.store(0, std::memory_order_relaxed);
	}
	m_phase.store(static_cast<uint32_t>(phase), std::memory_order_relaxed);
	WriteEnd();
	if (const int slot = m_slot.load(std::memory_order_relaxed); slot >= 0 && m_page) {
		m_page->SetPhase(slot, phase);
	}
}

void ZoneWatch::BeginTeardown(uint64_t now_ms)
{
	// a new episode from now: the teardown's own time is what counts, with db_abort_s
	WriteBegin();
	m_tick_end.store(now_ms, std::memory_order_relaxed);
	m_db_ms.store(0, std::memory_order_relaxed);
	if (m_phase.load(std::memory_order_relaxed) == static_cast<uint32_t>(TickPhase::Db)) {
		m_db_since.store(now_ms, std::memory_order_relaxed);
	}
	m_teardown.store(true, std::memory_order_relaxed);
	m_armed.store(true, std::memory_order_relaxed);
	WriteEnd();
}

void ZoneWatch::Disarm()
{
	WriteBegin();
	m_armed.store(false, std::memory_order_relaxed);
	WriteEnd();
}

void ZoneWatch::SetKey(uint32_t zone_id, uint32_t instance_id, std::string_view short_name)
{
	{
		std::lock_guard<std::mutex> lock(m_key_mutex);
		m_key.zone_id     = zone_id;
		m_key.instance_id = instance_id;
		m_key.short_name  = std::string(short_name);
	}
	if (m_page && m_page_mutex) {
		std::lock_guard<std::mutex> lock(*m_page_mutex);
		if (const int old = m_slot.exchange(-1); old >= 0) {
			m_page->Free(old);
		}
		const int slot = m_page->Claim(zone_id, instance_id, short_name);
		if (slot >= 0) {
			m_page->SetPhase(slot, Phase());
			m_page->Begin(slot, TickStart());
			m_page->End(slot, TickEnd());
		}
		m_slot.store(slot);
	}
}

void ZoneWatch::ClearKey()
{
	{
		std::lock_guard<std::mutex> lock(m_key_mutex);
		m_key = Key{};
	}
	if (m_page && m_page_mutex) {
		std::lock_guard<std::mutex> lock(*m_page_mutex);
		if (const int old = m_slot.exchange(-1); old >= 0) {
			m_page->Free(old);
		}
	}
}

ZoneWatch::Key ZoneWatch::KeyNow() const
{
	std::lock_guard<std::mutex> lock(m_key_mutex);
	return m_key;
}

// --- The zone thread's bound watch ---

void Bind(ZoneWatch* watch) { t_watch = watch; }
ZoneWatch* Bound() { return t_watch; }

void SetPhase(TickPhase phase)
{
	if (t_watch) {
		t_watch->SetPhase(phase);
	}
}

TickPhase CurrentPhase() { return t_watch ? t_watch->Phase() : TickPhase::Idle; }

void Disarm()
{
	if (t_watch) {
		t_watch->Disarm();
	}
}

void BeginTeardown()
{
	if (t_watch) {
		t_watch->BeginTeardown(tickpage::MonotonicMs());
	}
}

void SetZoneKey(uint32_t zone_id, uint32_t instance_id, std::string_view short_name)
{
	crash::SetZoneKey(short_name, instance_id);
	if (t_watch) {
		t_watch->SetKey(zone_id, instance_id, short_name);
	}
}

void ClearZoneKey()
{
	crash::ClearZoneKey();
	if (t_watch) {
		t_watch->ClearKey();
	}
}

TickScope::TickScope() : m_watch(t_watch)
{
	if (m_watch) {
		m_watch->TickBegin(tickpage::MonotonicMs());
	}
}

TickScope::~TickScope()
{
	if (m_watch) {
		m_watch->TickEnd(tickpage::MonotonicMs());
	}
}

// --- Events ---

const char* EventName(EventKind kind)
{
	switch (kind) {
		case EventKind::Stuck:
			return "zone.stuck";
		case EventKind::DbStall:
			return "zone.db_stall";
		case EventKind::HostDbStall:
			return "db_stall";
		case EventKind::Recovered:
			return "zone.recovered";
		case EventKind::Abort:
			return "abort";
	}
	return "unknown";
}

std::string AbortReason(TickPhase phase)
{
	if (phase == TickPhase::Idle || phase == TickPhase::Db) {
		// code outside a tick (a world message handler, a boot), or a statement of a loop stuck in the zone's own code:
		// game code all the same (a DB stall's own reason is watchdog:db, below)
		return "watchdog:game";
	}
	return std::string("watchdog:") + tickpage::PhaseName(static_cast<uint32_t>(phase));
}

std::string Event::Describe() const
{
	const std::string who = zone.empty() ? std::string("(no zone yet)") :
		fmt::format("[{}] zone_id [{}] instance [{}]", zone, zone_id, instance_id);
	switch (kind) {
		case EventKind::Stuck:
			return fmt::format("zone.stuck {} has not ended a tick for [{}] ms, phase [{}]", who, stuck_ms,
				tickpage::PhaseName(static_cast<uint32_t>(phase)));
		case EventKind::DbStall:
			return fmt::format("zone.db_stall {} has waited on the database for [{}] ms", who, stuck_ms);
		case EventKind::HostDbStall:
			return fmt::format("db_stall [{}] zones of this host are waiting on the database", zones);
		case EventKind::Recovered:
			return fmt::format("zone.recovered {} ticks again after [{}] ms", who, stuck_ms);
		case EventKind::Abort:
			return fmt::format("abort {} stuck [{}] ms in phase [{}]: aborting the host ({})", who, stuck_ms,
				tickpage::PhaseName(static_cast<uint32_t>(phase)), reason);
	}
	return "unknown";
}

// --- Watchdog ---

Watchdog::Watchdog(Settings settings, tickpage::Writer* page, AbortFn abort_fn)
	: m_settings(settings), m_page(page), m_abort(std::move(abort_fn))
{
}

Watchdog::~Watchdog()
{
	if (g_process_watchdog.load() == this) {
		g_process_watchdog.store(nullptr);
	}
}

ZoneWatch* Watchdog::Add()
{
	auto w          = std::make_unique<ZoneWatch>();
	w->m_page       = m_page && m_page->IsOpen() ? m_page : nullptr;
	w->m_page_mutex = &m_page_mutex;
	std::lock_guard<std::mutex> lock(m_mutex);
	m_watches.push_back(std::move(w));
	return m_watches.back().get();
}

void Watchdog::Remove(ZoneWatch* watch)
{
	std::unique_ptr<ZoneWatch> gone;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = std::find_if(m_watches.begin(), m_watches.end(), [&](const auto& w) { return w.get() == watch; });
		if (it == m_watches.end()) {
			return;
		}
		gone = std::move(*it);
		m_watches.erase(it);
	}
	if (gone->m_page) {
		std::lock_guard<std::mutex> lock(m_page_mutex);
		if (const int slot = gone->m_slot.exchange(-1); slot >= 0) {
			gone->m_page->Free(slot);
		}
	}
}

size_t Watchdog::Count() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_watches.size();
}

std::vector<Event> Watchdog::Check(uint64_t now_ms)
{
	std::vector<Event> events;
	std::vector<Event> aborts;
	int                in_db_stall = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (auto& wp : m_watches) {
			ZoneWatch&          w = *wp;
			ZoneWatch::Snapshot snap;
			if (!w.Read(snap)) {
				continue; // the zone thread kept writing through 64 reads: it is not stuck
			}
			const auto end = snap.tick_end;
			auto make = [&](EventKind kind, uint64_t stuck_ms, TickPhase phase) {
				const auto key = w.KeyNow();
				Event      e;
				e.kind        = kind;
				e.zone        = key.short_name;
				e.zone_id     = key.zone_id;
				e.instance_id = key.instance_id;
				e.phase       = phase;
				e.stuck_ms    = stuck_ms;
				return e;
			};

			// a new tick ended (or the teardown began) since the episode began: over, and said so when it was alerted
			if (w.m_episode_end != end) {
				if ((w.m_alerted || w.m_db_alerted) && !w.m_aborted) {
					events.push_back(make(EventKind::Recovered, w.m_alerted_age_ms, snap.phase));
				}
				w.m_episode_end    = end;
				w.m_alerted        = false;
				w.m_db_alerted     = false;
				w.m_alerted_age_ms = 0;
			}
			if (!snap.armed || end == 0 || now_ms <= end || w.m_aborted) {
				continue;
			}
			const uint64_t  age     = now_ms - end;
			const TickPhase phase   = snap.phase;
			const bool      db      = phase == TickPhase::Db;
			const uint64_t  db_ms   = std::min(snap.DbMs(now_ms), age);
			const uint64_t  game_ms = age - db_ms; // the zone's own code: what the 60 s limit counts
			const uint64_t  alert   = uint64_t(m_settings.alert_s) * 1000;
			if (game_ms < alert && db_ms < alert) {
				continue;
			}
			w.m_alerted_age_ms = age;
			if (db && db_ms >= alert) {
				++in_db_stall;
				if (!w.m_db_alerted) {
					w.m_db_alerted = true;
					events.push_back(make(EventKind::DbStall, db_ms, phase));
				}
			}
			if (game_ms >= alert && !w.m_alerted) { // the zone's own code, wherever the check lands
				w.m_alerted = true;
				events.push_back(make(EventKind::Stuck, age, phase));
			}
			const bool game_due = game_ms >= uint64_t(m_settings.abort_s) * 1000;
			const bool any_due  = age >= uint64_t(m_settings.db_abort_s) * 1000;
			// in the zone's own code for abort_s: counted against the zone (in a teardown only at db_abort_s)
			if (game_due && (!snap.teardown || any_due)) {
				auto e   = make(EventKind::Abort, age, phase);
				e.reason = AbortReason(phase);
				aborts.push_back(std::move(e));
				w.m_aborted = true;
			}
			// no tick for db_abort_s, most of it waiting on the database: watchdog:db, never counted
			else if (any_due) {
				auto e   = make(EventKind::Abort, age, phase);
				e.reason = "watchdog:db";
				aborts.push_back(std::move(e));
				w.m_aborted = true;
			}
		}
	}
	if (in_db_stall >= 2 && !m_host_db_stall) {
		Event e;
		e.kind  = EventKind::HostDbStall;
		e.phase = TickPhase::Db;
		e.zones = in_db_stall;
		events.push_back(std::move(e));
	}
	m_host_db_stall = in_db_stall >= 2;

	// a zone stuck in game code is the one to name when two zones are due at once (it is counted; a DB stall is not)
	if (!aborts.empty()) {
		std::stable_sort(aborts.begin(), aborts.end(), [](const Event& a, const Event& b) {
			return (a.reason != "watchdog:db") > (b.reason != "watchdog:db");
		});
		events.push_back(aborts.front());
		if (m_abort) {
			m_abort(aborts.front());
		}
	}
	return events;
}

void Watchdog::DefaultAbort(const Event& e)
{
	LogError("[watchdog] {}", e.Describe());
	crash::SetWatchdogOverride(e.zone, e.instance_id, e.reason);
	std::abort(); // the crash handler runs on this (the host) thread: the record, then gdb's backtrace of every thread

}

void SetProcessWatchdog(Watchdog* w) { g_process_watchdog.store(w); }
Watchdog* ProcessWatchdog() { return g_process_watchdog.load(); }

} // namespace hs::watchdog
