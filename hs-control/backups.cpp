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
#include "hs-control/backups.h"

#include "common/database.h"

#include "fmt/format.h"

#include <algorithm>
#include <map>

namespace hs::control::backups {

namespace {

constexpr const char* kColumns =
	"id, kind, state, requested_by, UNIX_TIMESTAMP(requested_at), UNIX_TIMESTAMP(started_at), UNIX_TIMESTAMP(ended_at), "
	"UNIX_TIMESTAMP(updated_at), ok, detail";

std::string Dump(const json& j)
{
	return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

int64_t Seconds(const char* v)
{
	if (!v || !*v) {
		return 0;
	}
	try {
		return static_cast<int64_t>(std::stod(v));
	}
	catch (...) {
		return 0;
	}
}

json TimeOrNull(int64_t t)
{
	return t ? json(t) : json(nullptr);
}

bool ReadRows(Database& db, const std::string& query, std::vector<Run>& rows, std::string& error)
{
	auto r = db.QueryDatabase(query, false);
	if (!r.Success()) {
		error = r.ErrorMessage();
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		Run run;
		run.id           = row[0] ? std::stoull(row[0]) : 0;
		run.kind         = row[1] ? row[1] : "";
		run.state        = row[2] ? row[2] : "";
		run.requested_by = row[3] ? row[3] : "";
		run.requested_at = Seconds(row[4]);
		run.started_at   = Seconds(row[5]);
		run.ended_at     = Seconds(row[6]);
		run.updated_at   = Seconds(row[7]);
		if (row[8]) {
			run.ok = std::string(row[8]) != "0";
		}
		if (row[9]) {
			auto j     = json::parse(row[9], nullptr, false);
			run.detail = j.is_discarded() ? json(std::string(row[9])) : j;
		}
		rows.push_back(std::move(run));
	}
	return true;
}

std::string DetailString(const Run& r, const char* key)
{
	if (r.detail.is_object()) {
		auto it = r.detail.find(key);
		if (it != r.detail.end() && it->is_string()) {
			return it->get<std::string>();
		}
	}
	return "";
}

int64_t DetailInt(const Run& r, const char* key, int64_t fallback)
{
	if (r.detail.is_object()) {
		auto it = r.detail.find(key);
		if (it != r.detail.end() && it->is_number()) {
			return it->get<int64_t>();
		}
	}
	return fallback;
}

bool IsGap(const Run& r)
{
	if (r.kind != "stream" || r.state != "done" || !r.ok.has_value() || *r.ok) {
		return false;
	}
	const auto e = DetailString(r, "error");
	return e.rfind("gap", 0) == 0 || e.rfind("reset", 0) == 0;
}

std::string Age(int64_t s)
{
	if (s < 120) {
		return fmt::format("{} s", s);
	}
	if (s < 7200) {
		return fmt::format("{} min", s / 60);
	}
	if (s < 2 * 86400) {
		return fmt::format("{} h", s / 3600);
	}
	return fmt::format("{} days", s / 86400);
}

} // namespace

bool RunnableKind(const std::string& kind)
{
	return kind == "dump" || kind == "archive" || kind == "restore_test";
}

bool RestoreSource(const std::string& from)
{
	return from == "disk" || from == "lan";
}

bool KnownKind(const std::string& kind)
{
	return kind == "stream" || kind == "dump" || kind == "archive" || kind == "restore_test";
}

json RunJson(const Run& r)
{
	return json{
		{"id", r.id},
		{"kind", r.kind},
		{"state", r.state},
		{"requested_by", r.requested_by},
		{"requested_at", TimeOrNull(r.requested_at)},
		{"started_at", TimeOrNull(r.started_at)},
		{"ended_at", TimeOrNull(r.ended_at)},
		{"updated_at", TimeOrNull(r.updated_at)},
		{"ok", r.ok ? json(*r.ok) : json(nullptr)},
		{"detail", r.detail},
	};
}

json Summary(const std::vector<Run>& rows, int64_t now, const Thresholds& t)
{
	std::map<std::string, const Run*> newest, newest_good;
	const Run*                        stream_running = nullptr;
	std::vector<const Run*>           pending, gaps;
	for (const auto& r : rows) {
		auto& n = newest[r.kind];
		if (!n || r.id > n->id) {
			n = &r;
		}
		if (r.state == "done" && r.ok.value_or(false)) {
			auto& g = newest_good[r.kind];
			if (!g || r.id > g->id) {
				g = &r;
			}
		}
		if (r.state != "done") {
			pending.push_back(&r);
			if (r.kind == "stream" && r.state == "running" && (!stream_running || r.id > stream_running->id)) {
				stream_running = &r;
			}
		}
		if (IsGap(r) && r.requested_at && now - r.requested_at <= t.gap_window_s) {
			gaps.push_back(&r);
		}
	}
	std::sort(pending.begin(), pending.end(), [](const Run* a, const Run* b) { return a->id < b->id; });
	std::sort(gaps.begin(), gaps.end(), [](const Run* a, const Run* b) { return a->id < b->id; });

	json alerts = json::array();
	auto alert  = [&](const char* code, const char* severity, const std::string& message) {
		alerts.push_back(json{{"code", code}, {"severity", severity}, {"message", message}});
	};
	auto get = [](const std::map<std::string, const Run*>& m, const char* kind) -> const Run* {
		auto it = m.find(kind);
		return it == m.end() ? nullptr : it->second;
	};
	auto run_or_null = [](const Run* r) { return r ? RunJson(*r) : json(nullptr); };

	// the binary log stream
	json stream;
	if (stream_running) {
		const int64_t beat = stream_running->updated_at ? stream_running->updated_at : stream_running->started_at;
		const int64_t age  = beat ? std::max<int64_t>(0, now - beat) : 0;
		const int64_t lag  = DetailInt(*stream_running, "lag_bytes", 0);
		const bool    stale = beat && age > t.stream_heartbeat_s;
		stream = json{
			{"state", stale ? "stale" : "running"},
			{"run", stream_running->id},
			{"since", TimeOrNull(stream_running->started_at)},
			{"file", DetailString(*stream_running, "file")},
			{"lag_bytes", lag},
			{"heartbeat_age_s", age},
		};
		if (stale) {
			alert("stream_stale", "error",
			      fmt::format("the binary log stream's last heartbeat was {} ago: is the backup container running?", Age(age)));
		}
		else if (lag > t.stream_lag_bytes) {
			alert("stream_lag", "warn", fmt::format("the binary log stream is {} bytes behind the server", lag));
		}
		else if (lag < 0) {
			alert("stream_lag", "warn", "the stream's newest file is not on the server (just after a gap, or the server's list could not be read)");
		}
	}
	else if (const Run* last = get(newest, "stream")) {
		const auto why = DetailString(*last, "error");
		stream         = json{{"state", "down"}, {"run", last->id}, {"since", nullptr}, {"error", why}};
		alert("stream_down", "error", "the binary log stream is not running" + (why.empty() ? std::string() : ": " + why));
	}
	else {
		stream = json{{"state", "never"}};
		alert("stream_down", "error", "the binary log stream has never run (backup container not set up)");
	}
	for (const Run* g : gaps) {
		alert("stream_gap", "error",
		      fmt::format("run {}: the binary log archive has a gap ({}); a restore cannot cross it: take a dump", g->id,
		                  DetailString(*g, "error")));
	}

	// dumps
	const Run* dump      = get(newest, "dump");
	const Run* good_dump = get(newest_good, "dump");
	if (!good_dump) {
		alert("no_dump", "error", "no dump has succeeded yet");
	}
	else {
		const int64_t when = good_dump->ended_at ? good_dump->ended_at : good_dump->requested_at;
		if (now - when > t.dump_max_age_s) {
			alert("dump_old", "error", fmt::format("the last good dump is {} old", Age(now - when)));
		}
	}
	if (dump && dump->state == "done" && !dump->ok.value_or(false)) {
		alert("dump_failed", "error", fmt::format("dump run {} failed: {}", dump->id, DetailString(*dump, "error")));
	}

	// the LAN copy
	const Run* archive      = get(newest, "archive");
	const Run* good_archive = get(newest_good, "archive");
	if (!archive) {
		alert("no_lan_copy", "warn", "no LAN copy has run: the backup disk is the only copy");
	}
	else {
		if (archive->state == "done" && !archive->ok.value_or(false)) {
			alert("archive_failed", "error",
			      fmt::format("LAN copy run {} failed: {}", archive->id, DetailString(*archive, "error")));
		}
		if (!good_archive) {
			alert("archive_old", "error", "no LAN copy has succeeded yet");
		}
		else {
			const int64_t when = good_archive->ended_at ? good_archive->ended_at : good_archive->requested_at;
			if (now - when > t.archive_max_age_s) {
				alert("archive_old", "error", fmt::format("the last good LAN copy is {} old", Age(now - when)));
			}
		}
	}

	// the restore test (slice D5-11): weekly, so the last good one older than 8 days is an alert
	const Run* restore      = get(newest, "restore_test");
	const Run* good_restore = get(newest_good, "restore_test");
	if (!good_restore) {
		alert("no_restore_test", "warn",
		      restore ? "no restore test has passed yet" : "no restore test has run yet (weekly; hsctl backup run restore_test)");
	}
	else {
		const int64_t when = good_restore->ended_at ? good_restore->ended_at : good_restore->requested_at;
		if (now - when > t.restore_max_age_s) {
			alert("restore_old", "error", fmt::format("the last good restore test is {} old", Age(now - when)));
		}
	}
	if (restore && restore->state == "done" && !restore->ok.value_or(false)) {
		// inconclusive: the replay was refused across DDL on another schema's table in the window (restore_test.sh
		// replays one schema at a time); it says nothing about the backups, and restore_old still follows the last good run
		const bool inconclusive = restore->detail.is_object() && restore->detail.value("inconclusive", false) == true;
		if (inconclusive) {
			alert("restore_inconclusive", "warn",
			      fmt::format("restore test run {} was inconclusive: {}", restore->id, DetailString(*restore, "error")));
		}
		else {
			alert("restore_failed", "error",
			      fmt::format("restore test run {} failed: {}", restore->id, DetailString(*restore, "error")));
		}
	}

	json pend = json::array();
	for (const Run* p : pending) {
		pend.push_back(RunJson(*p));
		if (p->state == "requested" && p->requested_at && now - p->requested_at > t.request_wait_s) {
			alert("request_waiting", "warn",
			      fmt::format("{} run {} has waited {} for the backup container", p->kind, p->id, Age(now - p->requested_at)));
		}
	}

	return json{
		{"stream", stream},
		{"last_dump", run_or_null(dump)},
		{"last_good_dump", run_or_null(good_dump)},
		{"last_archive", run_or_null(archive)},
		{"last_good_archive", run_or_null(good_archive)},
		{"last_restore_test", run_or_null(restore)},
		{"last_good_restore_test", run_or_null(good_restore)},
		{"pending", pend},
		{"alerts", alerts},
	};
}

bool SummaryRows(Database& db, std::vector<Run>& rows, std::string& error, const Thresholds& t)
{
	return ReadRows(
		db,
		fmt::format(
			"SELECT {} FROM hs_backup_runs WHERE id IN (SELECT MAX(id) FROM hs_backup_runs GROUP BY kind "
			"UNION SELECT MAX(id) FROM hs_backup_runs WHERE state = 'done' AND ok = 1 GROUP BY kind) "
			"OR state <> 'done' "
			"OR (kind = 'stream' AND state = 'done' AND ok = 0 AND requested_at > NOW(3) - INTERVAL {} SECOND "
			"AND (JSON_VALUE(detail, '$.error') LIKE 'gap%' OR JSON_VALUE(detail, '$.error') LIKE 'reset%')) "
			"ORDER BY id",
			kColumns, t.gap_window_s),
		rows, error);
}

bool ListRuns(Database& db, const std::string& kind, int limit, uint64_t before_id, std::vector<Run>& rows, std::string& error)
{
	std::string where = "WHERE 1";
	if (!kind.empty()) {
		where += fmt::format(" AND kind = '{}'", db.Escape(kind));
	}
	if (before_id) {
		where += fmt::format(" AND id < {}", before_id);
	}
	return ReadRows(db, fmt::format("SELECT {} FROM hs_backup_runs {} ORDER BY id DESC LIMIT {}", kColumns, where, limit),
	                rows, error);
}

RequestResult Request(Database& db, const std::string& kind, const std::string& who, const json& detail, uint64_t& id,
                      uint64_t& existing, std::string& error)
{
	id       = 0;
	existing = 0;
	auto r   = db.QueryDatabase(
		fmt::format(
			"INSERT INTO hs_backup_runs (kind, state, pending, requested_by, requested_at, detail) "
			"VALUES ('{0}', 'requested', '{0}', '{1}', NOW(3), '{2}')",
			db.Escape(kind), db.Escape(who.substr(0, 64)), db.Escape(Dump(detail))),
		false);
	if (r.Success()) {
		id = r.LastInsertedID();
		return RequestResult::Ok;
	}
	if (r.ErrorNumber() == 1062) { // ER_DUP_ENTRY on `pending`: one of this kind is requested or running
		auto e = db.QueryDatabase(fmt::format("SELECT id FROM hs_backup_runs WHERE pending = '{}'", db.Escape(kind)), false);
		if (e.Success() && e.RowCount() > 0) {
			auto row = e.begin();
			existing = row[0] ? std::stoull(row[0]) : 0;
		}
		return RequestResult::Busy;
	}
	error = r.ErrorMessage();
	return RequestResult::Error;
}

} // namespace hs::control::backups
