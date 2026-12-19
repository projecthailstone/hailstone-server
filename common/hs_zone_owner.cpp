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
#include "common/hs_zone_owner.h"

#include "common/dbcore.h"
#include "common/eqemu_logsys.h"
#include "common/hs_crash_record.h"

#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#ifndef _WIN32
#include <pthread.h>
#include <unistd.h>
#else
#include <process.h>
#endif

namespace hs::zone_owner {

const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_zone_owner` (
  `zone_id` int unsigned NOT NULL,
  `instance_id` int unsigned NOT NULL DEFAULT 0,
  `epoch` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'the owner''s epoch: +1 at every take (zone-state.md 9.2)',
  `host` varchar(64) NOT NULL DEFAULT '' COMMENT 'the owner''s host id',
  `uid_era` int unsigned NOT NULL DEFAULT 0 COMMENT 'the zone''s entity uid era (zone-state.md 4 rule 1): new at every take',
  `lease_until` datetime(3) NOT NULL DEFAULT '1970-01-02 00:00:00.000' COMMENT 'the owner''s lease, on the DB clock',
  `updated_at` datetime(3) NOT NULL DEFAULT current_timestamp(3),
  PRIMARY KEY (`zone_id`, `instance_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

Settings MakeSettings(int lease_ms, int renew_ms)
{
	Settings s;
	s.lease_ms = static_cast<uint32>(std::clamp(lease_ms, 500, 60000));
	s.renew_ms = static_cast<uint32>(std::clamp(renew_ms, 100, static_cast<int>(s.lease_ms / 2)));
	return s;
}

std::string HostId()
{
#ifndef _WIN32
	const long pid = static_cast<long>(getpid());
#else
	const long pid = static_cast<long>(_getpid());
#endif
	std::string machine = hs::crash::HostName();
	const std::string tail = fmt::format("-{}", pid);
	if (machine.size() + tail.size() > 64) {
		machine.resize(64 - tail.size());
	}
	return machine + tail;
}

std::string EnsureRowSql(uint32 zone_id, uint32 instance_id)
{
	return fmt::format(
		"INSERT IGNORE INTO `hs_zone_owner` (`zone_id`, `instance_id`, `epoch`, `host`, `uid_era`, `lease_until`, "
		"`updated_at`) VALUES ({}, {}, 0, '', 0, NOW(3) - INTERVAL 1 SECOND, NOW(3))", zone_id, instance_id);
}

std::string ReadSql(uint32 zone_id, uint32 instance_id)
{
	return fmt::format(
		"SELECT `epoch`, `host`, `uid_era`, `lease_until` > NOW(3) FROM `hs_zone_owner` WHERE `zone_id` = {} AND "
		"`instance_id` = {}", zone_id, instance_id);
}

std::string TakeSql(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, std::string_view host, uint32 lease_ms)
{
	return fmt::format(
		"UPDATE `hs_zone_owner` SET `epoch` = `epoch` + 1, `host` = '{}', `uid_era` = LEAST(GREATEST(`uid_era` + 1, "
		"UNIX_TIMESTAMP()), {}), `lease_until` = NOW(3) + INTERVAL {} MICROSECOND, `updated_at` = NOW(3) WHERE "
		"`zone_id` = {} AND `instance_id` = {} AND `epoch` = {}",
		host, kMaxEra, static_cast<uint64>(lease_ms) * 1000, zone_id, instance_id, expected_epoch);
}

std::string RenewSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 lease_ms)
{
	return fmt::format(
		"UPDATE `hs_zone_owner` SET `lease_until` = NOW(3) + INTERVAL {} MICROSECOND, `updated_at` = NOW(3) WHERE "
		"`zone_id` = {} AND `instance_id` = {} AND `epoch` = {} AND `host` = '{}'",
		static_cast<uint64>(lease_ms) * 1000, zone_id, instance_id, epoch, host);
}

std::string FenceSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 lease_ms)
{
	return fmt::format(
		"UPDATE `hs_zone_owner` SET `epoch` = `epoch` + 1, `lease_until` = NOW(3) + INTERVAL {} MICROSECOND, "
		"`updated_at` = NOW(3) WHERE `zone_id` = {} AND `instance_id` = {} AND `epoch` = {} AND `host` = '{}'",
		static_cast<uint64>(lease_ms) * 1000, zone_id, instance_id, epoch, host);
}

std::string RetakeSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 lease_ms)
{
	return "SET STATEMENT innodb_lock_wait_timeout = 1 FOR " + RenewSql(zone_id, instance_id, epoch, host, lease_ms);
}

std::string ReleaseSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host)
{
	return fmt::format(
		"UPDATE `hs_zone_owner` SET `lease_until` = NOW(3), `updated_at` = NOW(3) WHERE `zone_id` = {} AND "
		"`instance_id` = {} AND `epoch` = {} AND `host` = '{}'", zone_id, instance_id, epoch, host);
}

std::string RaiseEraSql(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host, uint32 era)
{
	return fmt::format(
		"UPDATE `hs_zone_owner` SET `uid_era` = GREATEST(`uid_era`, {}), `updated_at` = NOW(3) WHERE `zone_id` = {} "
		"AND `instance_id` = {} AND `epoch` = {} AND `host` = '{}'",
		std::min(era, kMaxEra), zone_id, instance_id, epoch, host);
}

std::string CheckSql(uint32 zone_id, uint32 instance_id)
{
	return fmt::format(
		"SELECT `epoch` FROM `hs_zone_owner` WHERE `zone_id` = {} AND `instance_id` = {} LOCK IN SHARE MODE",
		zone_id, instance_id);
}

// ---- the plain connection ----

uint32 DbConnection::Exec(std::string_view sql, uint64& affected)
{
	affected = 0;
	auto r   = m_db.QueryDatabase(std::string(sql), false);
	if (!r.Success()) {
		return r.ErrorNumber() ? r.ErrorNumber() : 1;
	}
	affected = r.RowsAffected();
	return 0;
}

uint32 DbConnection::Select(std::string_view sql, std::vector<hs::db::FenceRow>& rows)
{
	rows.clear();
	auto r = m_db.QueryDatabase(std::string(sql), false);
	if (!r.Success()) {
		return r.ErrorNumber() ? r.ErrorNumber() : 1;
	}
	for (auto row : r) {
		hs::db::FenceRow out;
		for (uint32 i = 0; i < r.ColumnCount(); ++i) {
			out.push_back(row[i] ? std::optional<std::string>(row[i]) : std::nullopt);
		}
		rows.push_back(std::move(out));
	}
	return 0;
}

std::string DbConnection::Escape(std::string_view s) { return m_db.Escape(std::string(s)); }

bool IsConnectionError(uint32 e)
{
	// CR_CONNECTION_ERROR, CR_CONN_HOST_ERROR, CR_SERVER_GONE_ERROR, CR_SERVER_LOST, CR_SERVER_LOST_EXTENDED
	return e == 2002 || e == 2003 || e == 2006 || e == 2013 || e == 2055;
}

namespace {

uint64 U64(const hs::db::FenceRow& row, size_t i)
{
	return i < row.size() && row[i] ? std::strtoull(row[i]->c_str(), nullptr, 10) : 0;
}

std::string Str(const hs::db::FenceRow& row, size_t i) { return i < row.size() && row[i] ? *row[i] : std::string(); }

} // namespace

std::string TakeOverSql(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, bool require_expired,
	std::string_view host, uint32 lease_ms)
{
	std::string sql = TakeSql(zone_id, instance_id, expected_epoch, host, lease_ms);
	if (require_expired) {
		sql += " AND `lease_until` <= NOW(3)";
	}
	return sql;
}

bool ReadRow(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, Row& out, std::string& error)
{
	out = Row{};
	std::vector<hs::db::FenceRow> rows;
	if (const uint32 e = c.Select(ReadSql(zone_id, instance_id), rows); e != 0) {
		error = fmt::format("the owner row could not be read (error {})", e);
		return false;
	}
	if (rows.empty()) {
		return true;
	}
	out.found   = true;
	out.epoch   = U64(rows[0], 0);
	out.host    = Str(rows[0], 1);
	out.uid_era = static_cast<uint32>(U64(rows[0], 2));
	out.live    = U64(rows[0], 3) != 0;
	return true;
}

TakeResult Take(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, std::string_view host, uint32 lease_ms)
{
	TakeResult t;
	uint64     affected = 0;
	if (const uint32 e = c.Exec(EnsureRowSql(zone_id, instance_id), affected); e != 0) {
		t.error = fmt::format("the owner row could not be made (error {})", e);
		return t;
	}
	const std::string escaped = c.Escape(host);
	for (int attempt = 0; attempt < 3; ++attempt) {
		Row before;
		if (!ReadRow(c, zone_id, instance_id, before, t.error)) {
			return t;
		}
		if (!before.found) {
			t.error = "the owner row is missing after it was made";
			return t;
		}
		if (const uint32 e = c.Exec(TakeSql(zone_id, instance_id, before.epoch, escaped, lease_ms), affected); e != 0) {
			t.error = fmt::format("the take failed (error {})", e);
			return t;
		}
		if (affected != 1) {
			continue; // another take came between the read and the update: read again
		}
		Row after;
		if (!ReadRow(c, zone_id, instance_id, after, t.error)) {
			return t;
		}
		if (!after.found || after.epoch != before.epoch + 1 || after.host != host) {
			continue; // taken again at once by another host: try once more from the new epoch
		}
		t.ok      = true;
		t.epoch   = after.epoch;
		t.uid_era = after.uid_era;
		t.before  = std::move(before);
		return t;
	}
	t.error = "three takes in a row lost a race with another host";
	return t;
}

TakeResult TakeOver(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 expected_epoch,
	bool require_expired, std::string_view host, uint32 lease_ms)
{
	TakeResult t;
	Row        before;
	if (!ReadRow(c, zone_id, instance_id, before, t.error)) {
		return t;
	}
	if (!before.found) {
		t.error = "the zone has no owner row";
		return t;
	}
	if (before.epoch != expected_epoch) {
		t.error = fmt::format("the epoch moved: [{}] where the takeover expected [{}] (host [{}])", before.epoch,
			expected_epoch, before.host);
		return t;
	}
	if (require_expired && before.live) {
		t.error = fmt::format("the owner lease of host [{}] is live again at epoch [{}]: no takeover", before.host,
			before.epoch);
		return t;
	}
	uint64 affected = 0;
	const std::string escaped = c.Escape(host);
	if (const uint32 e = c.Exec(TakeOverSql(zone_id, instance_id, expected_epoch, require_expired, escaped, lease_ms),
		affected); e != 0) {
		t.error = fmt::format("the take failed (error {})", e);
		return t;
	}
	if (affected != 1) {
		t.error = fmt::format("the epoch moved from [{}], or the lease was renewed, between the read and the take",
			expected_epoch);
		return t;
	}
	Row after;
	if (!ReadRow(c, zone_id, instance_id, after, t.error)) {
		return t;
	}
	if (!after.found || after.epoch != expected_epoch + 1 || after.host != host) {
		t.error = fmt::format("taken again at once (epoch [{}] host [{}])", after.epoch, after.host);
		return t;
	}
	t.ok      = true;
	t.epoch   = after.epoch;
	t.uid_era = after.uid_era;
	t.before  = std::move(before);
	return t;
}

TakeResult TakeExact(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 expected_epoch,
	std::string_view host, uint32 lease_ms)
{
	TakeResult t;
	Row        before;
	if (!ReadRow(c, zone_id, instance_id, before, t.error)) {
		return t;
	}
	if (!before.found) {
		t.error = "the zone has no owner row";
		return t;
	}
	if (before.epoch != expected_epoch) {
		t.error = fmt::format("the epoch moved: [{}] where the move expected [{}] (host [{}])", before.epoch,
			expected_epoch, before.host);
		return t;
	}
	uint64 affected = 0;
	const std::string escaped = c.Escape(host);
	if (const uint32 e = c.Exec(TakeSql(zone_id, instance_id, expected_epoch, escaped, lease_ms), affected); e != 0) {
		t.error = fmt::format("the take failed (error {})", e);
		return t;
	}
	if (affected != 1) {
		t.error = fmt::format("the epoch moved from [{}] between the read and the take", expected_epoch);
		return t;
	}
	Row after;
	if (!ReadRow(c, zone_id, instance_id, after, t.error)) {
		return t;
	}
	if (!after.found || after.epoch != expected_epoch + 1 || after.host != host) {
		t.error = fmt::format("taken again at once (epoch [{}] host [{}])", after.epoch, after.host);
		return t;
	}
	t.ok      = true;
	t.epoch   = after.epoch;
	t.uid_era = after.uid_era;
	t.before  = std::move(before);
	return t;
}

FenceResult Fence(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	uint32 lease_ms)
{
	FenceResult f;
	uint64      affected = 0;
	const std::string escaped = c.Escape(host);
	if (const uint32 e = c.Exec(FenceSql(zone_id, instance_id, epoch, escaped, lease_ms), affected); e != 0) {
		f.error = true;
		f.why   = fmt::format("the fence failed (error {})", e);
		return f;
	}
	if (affected == 1) {
		f.ok    = true;
		f.epoch = epoch + 1;
		return f;
	}
	if (!ReadRow(c, zone_id, instance_id, f.row, f.why)) {
		f.error = true;
		return f;
	}
	f.why = f.row.found ? fmt::format("the row is at epoch [{}] host [{}]", f.row.epoch, f.row.host) :
		"the owner row is gone";
	return f;
}

RenewResult Renew(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	uint32 lease_ms)
{
	RenewResult r;
	uint64      affected = 0;
	const std::string escaped = c.Escape(host);
	if (const uint32 e = c.Exec(RenewSql(zone_id, instance_id, epoch, escaped, lease_ms), affected); e != 0) {
		r.error_number = e;
		r.error        = fmt::format("the renewal failed (error {})", e);
		return r;
	}
	if (affected == 1) {
		r.outcome = RenewOutcome::Renewed;
		return r;
	}
	// 0 rows: the epoch or the host moved, or the row is gone. Read it to say which (and to tell a renewal that
	// changed nothing, which found rows never reports, from a lost one).
	if (!ReadRow(c, zone_id, instance_id, r.row, r.error)) {
		r.error_number = 1;
		return r;
	}
	if (r.row.found && r.row.epoch == epoch && r.row.host == host) {
		r.outcome = RenewOutcome::Renewed;
		return r;
	}
	r.outcome = RenewOutcome::Moved;
	return r;
}

RetakeResult Retake(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch,
	std::string_view host, uint32 lease_ms)
{
	RetakeResult r;
	const auto   ours = [&](const Row& row) { return row.found && row.epoch == epoch && row.host == host; };
	if (!ReadRow(c, zone_id, instance_id, r.row, r.error)) {
		return r;
	}
	if (!ours(r.row)) {
		r.outcome = RetakeOutcome::Moved; // taken (or gone) while the lease had lapsed: for good
		return r;
	}
	uint64 affected = 0;
	if (const uint32 e = c.Exec(RetakeSql(zone_id, instance_id, epoch, c.Escape(host), lease_ms), affected); e != 0) {
		r.error = fmt::format("the re-take failed (error {})", e);
		return r;
	}
	if (affected == 1) {
		r.outcome = RetakeOutcome::Retaken;
		return r;
	}
	// 0 rows: a take came between the read and the update (it stands: the epoch is no longer ours). Read which.
	if (!ReadRow(c, zone_id, instance_id, r.row, r.error)) {
		return r;
	}
	r.outcome = ours(r.row) ? RetakeOutcome::Retaken : RetakeOutcome::Moved;
	return r;
}

bool Release(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	std::string& error)
{
	uint64 affected = 0;
	if (const uint32 e = c.Exec(ReleaseSql(zone_id, instance_id, epoch, c.Escape(host)), affected); e != 0) {
		error = fmt::format("the release failed (error {})", e);
		return false;
	}
	if (affected != 1) {
		error = "the zone is not this host's at this epoch any more";
		return false;
	}
	return true;
}

bool RaiseEra(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string_view host,
	uint32 era, std::string& error)
{
	uint64 affected = 0;
	if (const uint32 e = c.Exec(RaiseEraSql(zone_id, instance_id, epoch, c.Escape(host), era), affected); e != 0) {
		error = fmt::format("the era update failed (error {})", e);
		return false;
	}
	if (affected != 1) {
		error = "the zone is not this host's at this epoch any more";
		return false;
	}
	return true;
}

bool CheckZone(hs::db::FenceConnection& c, uint32 zone_id, uint32 instance_id, uint64 epoch, std::string& why)
{
	std::vector<hs::db::FenceRow> rows;
	if (const uint32 e = c.Select(CheckSql(zone_id, instance_id), rows); e != 0) {
		why = fmt::format("the zone's owner row could not be read (error {})", e);
		return false;
	}
	if (rows.empty()) {
		why = fmt::format("the zone has no owner row (this zone holds epoch {})", epoch);
		return false;
	}
	const uint64 now = U64(rows[0], 0);
	if (now != epoch) {
		why = fmt::format("the zone's epoch is {}, this zone holds {}: another host owns it", now, epoch);
		return false;
	}
	return true;
}

// ---- the lease ----

const char* VerdictName(Verdict v)
{
	switch (v) {
		case Verdict::Held: return "held";
		case Verdict::Moved: return "moved";
		case Verdict::Expired: return "expired";
	}
	return "?";
}

Verdict Judge(const Lease& lease, uint64 now_ms)
{
	if (lease.moved) {
		return Verdict::Moved;
	}
	if (now_ms >= lease.last_ok_ms + lease.lease_ms) {
		return Verdict::Expired;
	}
	return Verdict::Held;
}

const char* ActionName(Action a)
{
	switch (a) {
		case Action::None: return "none";
		case Action::Stop: return "stop";
		case Action::WouldStop: return "would stop";
	}
	return "?";
}

Action Decide(Verdict v, int unit_mode)
{
	if (v == Verdict::Held) {
		return Action::None;
	}
	return unit_mode >= 2 ? Action::Stop : Action::WouldStop;
}

uint64 LastActivity(uint64 tick_end, uint64 db_ms, uint64 now_ms)
{
	if (tick_end == 0) {
		return 0; // no tick ended yet: the renewer counts from the boot's end
	}
	const uint64 since = now_ms > tick_end ? now_ms - tick_end : 0;
	return tick_end + std::min(db_ms, since);
}

// ---- the renewer ----

Renewer::~Renewer() { Stop(); }

uint64 Renewer::Add(uint32 zone_id, uint32 instance_id, uint64 epoch, std::string host, uint32 lease_ms, uint64 now_ms,
	TickFn last_tick_end)
{
	std::lock_guard lock(m_mutex);
	const uint64    id = m_next_id++;
	Lease           l;
	l.zone_id     = zone_id;
	l.instance_id = instance_id;
	l.epoch       = epoch;
	l.host        = std::move(host);
	l.lease_ms    = lease_ms;
	l.last_ok_ms  = now_ms;
	m_leases[id]  = std::move(l);
	m_ticks[id]   = std::move(last_tick_end);
	return id;
}

void Renewer::Running(uint64 id, uint64 now_ms)
{
	std::lock_guard lock(m_mutex);
	if (auto it = m_leases.find(id); it != m_leases.end()) {
		it->second.booting    = false;
		it->second.running_ms = now_ms;
	}
}

void Renewer::Remove(uint64 id)
{
	std::lock_guard lock(m_mutex);
	m_leases.erase(id);
	m_ticks.erase(id);
}

std::optional<Lease> Renewer::Get(uint64 id) const
{
	std::lock_guard lock(m_mutex);
	if (auto it = m_leases.find(id); it != m_leases.end()) {
		return it->second;
	}
	return std::nullopt;
}

size_t Renewer::Count() const
{
	std::lock_guard lock(m_mutex);
	return m_leases.size();
}

void Renewer::HoldRenewals(uint64 id, uint64 until_ms)
{
	std::lock_guard lock(m_mutex);
	if (auto it = m_leases.find(id); it != m_leases.end()) {
		it->second.hold_until_ms = until_ms;
	}
}

void Renewer::PostEra(uint64 id, uint32 era)
{
	std::lock_guard lock(m_mutex);
	if (auto it = m_leases.find(id); it != m_leases.end()) {
		it->second.pending_era = std::max(it->second.pending_era, era);
	}
	m_cv.notify_all();
}

bool Renewer::Retaken(uint64 id, uint64 epoch, uint64 sent_ms)
{
	std::lock_guard lock(m_mutex);
	auto            it = m_leases.find(id);
	if (it == m_leases.end() || it->second.epoch != epoch || it->second.moved) {
		return false;
	}
	Lease& l     = it->second;
	l.last_ok_ms = std::max(l.last_ok_ms, sent_ms);
	++l.renewals;
	l.errors = 0;
	l.last_error.clear();
	l.db_errors = 0;
	l.last_db_error.clear();
	return true;
}

void Renewer::MarkMoved(uint64 id, uint64 epoch, const Row& row)
{
	std::lock_guard lock(m_mutex);
	auto            it = m_leases.find(id);
	if (it == m_leases.end() || it->second.epoch != epoch || it->second.moved) {
		return;
	}
	Lease& l      = it->second;
	l.moved       = true;
	l.moved_epoch = row.found ? row.epoch : 0;
	l.moved_host  = row.found ? row.host : std::string();
	l.last_error  = row.found ? fmt::format("the zone is at epoch {} on host [{}]", row.epoch, row.host) :
		std::string("the owner row is gone");
}

bool Renewer::RenewOnce(hs::db::FenceConnection* conn, uint64 now_ms)
{
	struct Job {
		uint64 id;
		Lease  lease;
		bool   has_tick = false;
		uint64 tick_end = 0;
	};
	std::vector<Job> jobs;
	{
		// The tick functions run here, under m_mutex, never later in the round: a tick function reads the zone's
		// watch, which its host frees once the zone ended (after Remove, which takes this mutex). A round that copied
		// the function and called it after a slow renewal of another zone could read a freed watch.
		std::lock_guard lock(m_mutex);
		for (const auto& [id, l] : m_leases) {
			Job job{id, l};
			if (!l.moved && !l.booting) {
				if (auto t = m_ticks.find(id); t != m_ticks.end() && t->second) {
					job.has_tick = true;
					job.tick_end = t->second(now_ms);
				}
			}
			jobs.push_back(std::move(job));
		}
	}
	bool drop = false;
	for (auto& job : jobs) {
		const Lease& l = job.lease;
		if (l.moved) {
			continue; // for good: the epoch never comes back
		}
		enum class Kind { Renewed, Moved, Failed } kind = Kind::Failed;
		std::string why;
		Row         row;
		uint32      era_done  = 0;
		bool        tick_skip = false; // skipped for a long tick (not a DB failure): Reclaim may take it again
		if (l.hold_until_ms > now_ms) {
			why = "renewals held (#zonestate owner hold)";
		}
		else if (!l.booting && job.has_tick) {
			const uint64 since = std::max(job.tick_end, l.running_ms);
			if (now_ms > since && now_ms - since > l.lease_ms) {
				why       = fmt::format("no tick ended for {} ms", now_ms - since);
				tick_skip = true;
			}
		}
		if (why.empty()) {
			if (!conn || drop) {
				why = "no DB connection";
			}
			else {
				const auto r = Renew(*conn, l.zone_id, l.instance_id, l.epoch, l.host, l.lease_ms);
				if (r.outcome == RenewOutcome::Renewed) {
					kind = Kind::Renewed;
					if (l.pending_era) {
						std::string era_error;
						if (RaiseEra(*conn, l.zone_id, l.instance_id, l.epoch, l.host, l.pending_era, era_error)) {
							era_done = l.pending_era;
						}
					}
				}
				else if (r.outcome == RenewOutcome::Moved) {
					kind = Kind::Moved;
					row  = r.row;
				}
				else {
					why = r.error;
					if (IsConnectionError(r.error_number)) {
						drop = true;
					}
				}
			}
		}
		std::lock_guard lock(m_mutex);
		auto            it = m_leases.find(job.id);
		if (it == m_leases.end() || it->second.epoch != l.epoch) {
			continue; // removed meanwhile
		}
		Lease& cur = it->second;
		switch (kind) {
			case Kind::Renewed:
				cur.last_ok_ms = std::max(cur.last_ok_ms, now_ms); // the round's start: never after the DB's NOW(3)
				++cur.renewals;
				cur.errors = 0;
				cur.last_error.clear();
				cur.db_errors = 0;
				cur.last_db_error.clear();
				if (era_done && cur.pending_era <= era_done) {
					cur.pending_era = 0;
				}
				break;
			case Kind::Moved:
				cur.moved       = true;
				cur.moved_epoch = row.found ? row.epoch : 0;
				cur.moved_host  = row.found ? row.host : std::string();
				cur.last_error  = row.found ?
					fmt::format("the zone is at epoch {} on host [{}]", row.epoch, row.host) :
					std::string("the owner row is gone");
				break;
			case Kind::Failed:
				++cur.errors;
				cur.last_error = why;
				if (!tick_skip) {
					++cur.db_errors;
					cur.last_db_error = why;
				}
				break;
		}
	}
	return drop;
}

void Renewer::Start(ConnectFn connect, ClockFn clock, uint32 period_ms)
{
	std::lock_guard lock(m_mutex);
	if (m_thread.joinable()) {
		return;
	}
	m_connect   = std::move(connect);
	m_clock     = std::move(clock);
	m_period_ms = std::max<uint32>(period_ms, 50);
	m_stop      = false;
	m_thread    = std::thread([this] { Run(); });
}

void Renewer::SetPeriod(uint32 period_ms)
{
	std::lock_guard lock(m_mutex);
	m_period_ms = std::max<uint32>(period_ms, 50);
}

void Renewer::Stop()
{
	{
		std::lock_guard lock(m_mutex);
		m_stop = true;
	}
	m_cv.notify_all();
	if (m_thread.joinable()) {
		m_thread.join();
	}
}

void Renewer::Run()
{
	EQEmuLogSys::MarkWorkerThread();
	hs::crash::SetThreadKind(hs::crash::ThreadKind::Db);
#if defined(__linux__)
	// its own name: started by the first zone thread to take a zone, it inherited that thread's "z:<zone>" and outlived
	// the zone, so a host seemed to still run the zone's thread after the zone ended (wave 9 live, h5_5a.sh)
	pthread_setname_np(pthread_self(), "zone-owner");
#endif
	std::unique_ptr<hs::db::FenceConnection> conn;
	for (;;) {
		uint32 period = 0;
		{
			std::unique_lock lock(m_mutex);
			if (m_stop) {
				return;
			}
			period = m_period_ms;
		}
		const uint64 start = m_clock();
		if (!conn && m_connect) {
			conn = m_connect();
		}
		if (RenewOnce(conn.get(), start)) {
			conn.reset();
		}
		std::unique_lock lock(m_mutex);
		const uint64     spent = m_clock() - start;
		const uint64     wait  = spent >= period ? 0 : period - spent;
		if (m_cv.wait_for(lock, std::chrono::milliseconds(wait), [this] { return m_stop; })) {
			return;
		}
	}
}

// ---- a lapsed lease taken again (S5-13b) ----

Verdict Reclaim(Renewer& renewer, uint64 id, const Renewer::ConnectFn& connect, uint64 now_ms, std::string& why)
{
	why.clear();
	const auto l = renewer.Get(id);
	if (!l) {
		why = "the zone is not in the renewer";
		return Verdict::Expired;
	}
	if (l->moved) {
		why = l->last_error;
		return Verdict::Moved;
	}
	if (l->hold_until_ms > now_ms) {
		why = "renewals held (#zonestate owner hold)"; // the fault stands for a DB that does not answer
		return Verdict::Expired;
	}
	if (l->db_errors > 0) {
		// the renewer failed on the DB in this lapse: not a long tick alone. Stop now, without a statement that could
		// wait on a DB that does not answer (zone-state.md 9.2: an owner cut from the DB stops after OwnerLeaseMS).
		why = fmt::format("the renewer could not renew it on the DB in this lapse ({} such rounds; last: {}), so it is "
			"not taken again", l->db_errors, l->last_db_error);
		return Verdict::Expired;
	}
	const auto conn = connect ? connect() : nullptr;
	if (!conn) {
		why = "no DB connection for the re-take";
		return Verdict::Expired;
	}
	const auto r = Retake(*conn, l->zone_id, l->instance_id, l->epoch, l->host, l->lease_ms);
	switch (r.outcome) {
		case RetakeOutcome::Retaken:
			if (renewer.Retaken(id, l->epoch, now_ms)) {
				return Verdict::Held;
			}
			// the renewer found it moved meanwhile (a take right after the re-take): moved
			if (const auto now = renewer.Get(id); now && now->moved) {
				why = now->last_error;
				return Verdict::Moved;
			}
			why = "the zone is not in the renewer";
			return Verdict::Expired;
		case RetakeOutcome::Moved:
			renewer.MarkMoved(id, l->epoch, r.row);
			why = r.row.found ? fmt::format("the zone is at epoch {} on host [{}]", r.row.epoch, r.row.host) :
				std::string("the owner row is gone");
			return Verdict::Moved;
		case RetakeOutcome::Error:
			break;
	}
	why = r.error;
	return Verdict::Expired;
}

// ---- the thread's zone ----

namespace {
thread_local uint32 t_zone_id     = 0;
thread_local uint32 t_instance_id = 0;
} // namespace

void SetThreadZone(uint32 zone_id, uint32 instance_id)
{
	t_zone_id     = zone_id;
	t_instance_id = instance_id;
}

void TouchZoneTables()
{
	if (t_zone_id) {
		hs::db::AddZoneParticipant(t_zone_id, t_instance_id);
	}
}

} // namespace hs::zone_owner
