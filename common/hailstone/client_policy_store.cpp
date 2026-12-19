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
#include "common/hailstone/client_policy_store.h"

#include "common/content_history.h"
#include "common/database.h"
#include "common/eqemu_logsys.h"

#include "fmt/format.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <tuple>

namespace hs::policy {

namespace {

// The judgement of the last read, for the validate of the same apply.
std::mutex g_mutex;
Report     g_report;
bool       g_prepared = false;

bool WriteHsAudit(Database& db, const AuditRecord& record, std::string& error)
{
	return hs::audit::Write(db, AuditEntryOf(record), &error);
}

ImportAuditFn g_audit = WriteHsAudit;

constexpr const char* kErrorPrefix = "client policy: ";

bool TableExists(Database& db, bool& exists, std::string& error)
{
	auto r = db.QueryDatabase(std::string("SHOW TABLES LIKE 'hs_client_policy'"), false);
	if (!r.Success()) {
		error = fmt::format("hs_client_policy could not be looked up: {}", r.ErrorMessage());
		return false;
	}
	exists = r.RowCount() > 0;
	return true;
}

bool ReadDomain(Database& db, hs::content::Rows& rows, std::string& error)
{
	std::vector<Entry> entries;
	bool               missing = false;
	if (!ReadTable(db, entries, error, &missing)) {
		return false;
	}
	if (missing) {
		LogWarning("Content apply: hs_client_policy is missing (custom migration 15): no client policy is fed");
	}
	Prepare(entries, rows);
	return true;
}

void ValidateDomain(hs::content::ApplyContext& ctx)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	if (!g_prepared) {
		ctx.errors.push_back(fmt::format("{}the table was not read in this apply", kErrorPrefix));
		return;
	}
	for (const auto& e : g_report.errors) {
		ctx.errors.push_back(kErrorPrefix + e);
	}
	for (const auto& w : g_report.warnings) {
		ctx.warnings.push_back(kErrorPrefix + w);
	}
}

void Status(Database& db, const hs::content::State&, std::string& out)
{
	std::vector<Entry> entries;
	std::string        error;
	bool               missing = false;
	if (!ReadTable(db, entries, error, &missing)) {
		out += " Client policy: the table could not be read.";
		return;
	}
	if (missing) {
		out += " Client policy: hs_client_policy is missing.";
		return;
	}
	size_t server = 0;
	for (const auto& e : entries) {
		server += ServerKey(e.section, e.name) ? 1 : 0;
	}
	out += fmt::format(" Client policy: {} keys in hs_client_policy ({} for the server only).", entries.size(), server);
}

bool ReadServerDomain(Database& db, hs::content::Rows& rows, std::string& error)
{
	std::vector<Entry> entries;
	if (!ReadTable(db, entries, error)) {
		return false;
	}
	ServerRows(entries, rows); // a missing table is logged by domain 6's read
	return true;
}

void ValidateServerDomain(hs::content::ApplyContext& ctx)
{
	const uint8 d = hs::content::kDomainPolicyServer;
	for (auto it = ctx.next.rows.lower_bound({d, std::string()}); it != ctx.next.rows.end() && it->first.first == d;
		++it) {
		if (it->first.second != kRowKey) {
			ctx.errors.push_back(fmt::format("server policy: row key '{}' (only '{}' is used)", it->first.second, kRowKey));
			continue;
		}
		if (it->second.deleted) {
			continue;
		}
		ServerPolicy p;
		std::string  error;
		if (!ParseServer(it->second.payload, p, error)) {
			ctx.errors.push_back(error);
		}
	}
}

void ServerStatus(Database&, const hs::content::State& journal, std::string& out)
{
	bool       served = false;
	const auto p      = ServerPolicyOf(journal, &served);
	out += fmt::format(" Server policy: {}{}.", Describe(p), served ? "" : " (no server keys served)");
}

// History and undo (hailstone-native.md "History and undo", content-registry.md slice R6). Domains 6 and 24 are both
// rendered from all of hs_client_policy, so the history row of either (key "1") is the whole table as a JSON array,
// kept even when the rendered row is deleted (an empty client form while server keys remain). Their restore rewrites
// the table; the rollback hands it the newest entry of either domain (DomainHandler::group).
bool PolicyHistory(
	Database& db, const std::vector<std::string>& keys, std::map<std::string, std::string>& out, std::string& error)
{
	if (std::find(keys.begin(), keys.end(), std::string(kRowKey)) == keys.end()) {
		return true;
	}
	bool exists = false;
	if (!TableExists(db, exists, error)) {
		return false;
	}
	if (!exists) {
		return true;
	}
	std::string json;
	if (!hs::content::ReadQueryJson(db, "SELECT * FROM hs_client_policy ORDER BY section, name", json, error)) {
		return false;
	}
	out[kRowKey] = std::move(json);
	return true;
}

bool PolicyRestore(Database& db, const std::string& key, const std::string* row_data, std::string& error)
{
	if (key != kRowKey) {
		error = fmt::format("client policy: row key '{}' (only '{}' is used)", key, kRowKey);
		return false;
	}
	return hs::content::WriteTableJson(db, kTable, "", row_data, error);
}

bool PolicyEntries(const std::string& row_data, std::vector<Entry>& entries, std::string& error)
{
	std::vector<hs::content::HistoryRow> rows;
	if (!hs::content::ParseHistoryJson(row_data, rows, error)) {
		return false;
	}
	entries.clear();
	for (const auto& row : rows) {
		const auto text = [&](const char* c) {
			const auto* v = hs::content::FindHistoryValue(row, c);
			return v && *v ? **v : std::string();
		};
		entries.push_back(Entry{text("section"), text("name"), text("value")});
	}
	return true;
}

bool ClientPayload(const std::string& row_data, std::string& payload, std::string& error)
{
	std::vector<Entry> entries;
	if (!PolicyEntries(row_data, entries, error)) {
		return false;
	}
	payload = RenderForClient(entries);
	return true;
}

bool ServerPayload(const std::string& row_data, std::string& payload, std::string& error)
{
	std::vector<Entry> entries;
	if (!PolicyEntries(row_data, entries, error)) {
		return false;
	}
	payload = RenderServer(entries);
	return true;
}

} // namespace

bool ReadTable(Database& db, std::vector<Entry>& out, std::string& error, bool* missing)
{
	bool exists = false;
	if (!TableExists(db, exists, error)) {
		return false;
	}
	if (missing) {
		*missing = !exists;
	}
	out.clear();
	if (!exists) {
		return true;
	}
	auto r = db.QueryDatabase(std::string("SELECT section, name, value FROM hs_client_policy ORDER BY section, name"), false);
	if (!r.Success()) {
		error = fmt::format("hs_client_policy could not be read: {}", r.ErrorMessage());
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		out.push_back(Entry{row[0] ? row[0] : "", row[1] ? row[1] : "", row[2] ? row[2] : ""});
	}
	return true;
}

void ClientRows(const std::vector<Entry>& entries, hs::content::Rows& rows)
{
	auto text = RenderForClient(entries);
	if (text.empty()) {
		return;
	}
	rows.push_back(hs::content::Row{hs::content::kDomainPolicy, kRowKey, std::move(text)});
}

void Prepare(const std::vector<Entry>& entries, hs::content::Rows& rows)
{
	Report report;
	Validate(entries, report);
	ClientRows(entries, rows);
	std::lock_guard<std::mutex> lock(g_mutex);
	g_report   = std::move(report);
	g_prepared = true;
}

hs::content::DomainHandler ClientDomainHandler()
{
	hs::content::DomainHandler h;
	h.domain   = hs::content::kDomainPolicy;
	h.read     = &ReadDomain;
	h.validate = &ValidateDomain;
	h.status   = &Status;
	h.history  = &PolicyHistory;
	h.restore  = &PolicyRestore;
	h.payload  = &ClientPayload;
	h.group    = hs::content::kDomainPolicyServer;
	return h;
}

void ServerRows(const std::vector<Entry>& entries, hs::content::Rows& rows)
{
	auto text = RenderServer(entries);
	if (text.empty()) {
		return;
	}
	rows.push_back(hs::content::Row{hs::content::kDomainPolicyServer, kRowKey, std::move(text)});
}

hs::content::DomainHandler ServerDomainHandler()
{
	hs::content::DomainHandler h;
	h.domain   = hs::content::kDomainPolicyServer;
	h.read     = &ReadServerDomain;
	h.validate = &ValidateServerDomain;
	h.status   = &ServerStatus;
	h.history  = &PolicyHistory;
	h.restore  = &PolicyRestore; // the same table as domain 6: either rewrites it from the newest entry of both
	h.payload  = &ServerPayload;
	h.group    = hs::content::kDomainPolicy;
	return h;
}

bool SourceHash(Database& db, uint8 domain, std::optional<uint64>& hash, std::string& error)
{
	hash.reset();
	if (domain != hs::content::kDomainPolicy && domain != hs::content::kDomainPolicyServer) {
		error = fmt::format("domain {} is not the client policy's", domain);
		return false;
	}
	std::vector<Entry> entries;
	if (!ReadTable(db, entries, error)) {
		return false;
	}
	hash = SourceHashOf(entries, domain);
	return true;
}

std::optional<uint64> SourceHashOf(const std::vector<Entry>& entries, uint8 domain)
{
	// the rows the domain reads (ClientRows, ServerRows), hashed as the journal hashes them: one source of truth
	hs::content::Rows rows;
	if (domain == hs::content::kDomainPolicy) {
		ClientRows(entries, rows);
	}
	else if (domain == hs::content::kDomainPolicyServer) {
		ServerRows(entries, rows);
	}
	if (rows.empty()) {
		return std::nullopt;
	}
	return hs::content::RowHash(rows.front());
}

bool RegisterDomains(std::string* error)
{
	return hs::content::RegisterDomainHandler(ClientDomainHandler(), error) &&
		hs::content::RegisterDomainHandler(ServerDomainHandler(), error);
}

ServerPolicy ServerPolicyOf(const hs::content::State& state, bool* served)
{
	const auto it = state.rows.find({hs::content::kDomainPolicyServer, kRowKey});
	const bool live = it != state.rows.end() && !it->second.deleted;
	if (served) {
		*served = live;
	}
	return live ? ParseServer(it->second.payload) : ServerPolicy{};
}

ZonePolicyResult ResolveZoneServerPolicy(const ZonePolicyInput& in)
{
	ZonePolicyResult out;
	const auto mismatch = [&](const std::string& why) {
		out.clean = false;
		if (in.mode == ZonePolicyMode::Boot) {
			out.took    = true;
			out.policy  = ServerPolicy{};
			out.message = fmt::format("server policy: {}; no server keys until it matches ({})", why, Describe(out.policy));
		}
		else {
			out.took    = false;
			out.message = fmt::format("server policy: {}; the server keys stay as they were", why);
		}
		return out;
	};

	if (!in.journal_read) {
		return mismatch(fmt::format("the journal could not be read: {}", in.journal_error));
	}
	if (!in.table_read) {
		return mismatch(fmt::format("hs_client_policy could not be read: {}", in.table_error));
	}

	const auto& j = in.journal;
	if (j.present && in.told_version != 0 && j.version > in.told_version) {
		return mismatch(fmt::format("the journal is at version {}, world told {}", j.version, in.told_version));
	}
	const bool journal_live = j.present && !j.deleted;
	if (!journal_live) {
		if (!in.rendered.empty()) {
			return mismatch("hs_client_policy holds server keys that are not applied");
		}
	}
	else if (in.rendered.empty() || hs::content::Hash(in.rendered) != j.hash) {
		return mismatch("hs_client_policy's server keys differ from the applied ones");
	}

	out.took    = true;
	out.clean   = true;
	out.policy  = ParseServer(in.rendered);
	out.message = fmt::format("server policy: {}", Describe(out.policy));
	return out;
}

ZonePolicyResult LoadZoneServerPolicy(Database& db, uint32 told_version, ZonePolicyMode mode)
{
	ZonePolicyInput in;
	in.told_version = told_version;
	in.mode         = mode;

	auto r = db.QueryDatabase(
		fmt::format(
			"SELECT version, hash, deleted FROM hs_content_feed WHERE domain = {} AND row_key = '{}'",
			hs::content::kDomainPolicyServer,
			kRowKey
		)
	);
	in.journal_read = r.Success();
	if (!in.journal_read) {
		in.journal_error = r.ErrorMessage();
	}
	else if (auto row = r.begin(); row != r.end()) {
		in.journal.present = true;
		in.journal.version = static_cast<uint32>(std::strtoul(row[0] ? row[0] : "0", nullptr, 10));
		in.journal.hash    = std::strtoull(row[1] ? row[1] : "0", nullptr, 10);
		in.journal.deleted = std::strtoul(row[2] ? row[2] : "0", nullptr, 10) != 0;
	}

	if (in.journal_read) {
		std::vector<Entry> entries;
		in.table_read = ReadTable(db, entries, in.table_error);
		if (in.table_read) {
			in.rendered = RenderServer(entries);
		}
	}
	return ResolveZoneServerPolicy(in);
}

void SetImportAudit(ImportAuditFn fn)
{
	g_audit = fn ? fn : WriteHsAudit;
}

hs::audit::Entry AuditEntryOf(const AuditRecord& record)
{
	hs::audit::Entry e;
	e.source      = record.source;
	e.admin_name  = record.by;
	e.action      = record.action;
	e.result      = "ok";
	e.target_type = "hs_client_policy";
	e.before      = record.before_json.empty() ? std::string("[]") : record.before_json;
	e.after       = record.after_json.empty() ? std::string("[]") : record.after_json;
	e.message     = record.message;
	return e;
}

bool Import(
	Database&                 db,
	const std::vector<Entry>& entries,
	const std::string&        by,
	const std::string&        file,
	ImportResult&             result,
	std::string&              error
)
{
	result = {};

	bool exists = false;
	if (!TableExists(db, exists, error)) {
		return false;
	}
	if (!exists) {
		error = "hs_client_policy is missing: start world once so custom migration 15 creates it";
		return false;
	}

	// policy is content: no import while an apply or a publish reads it (docs/server/step4-plan.md, locks)
	auto lock = db.QueryDatabase(std::string(kLockSql));
	if (!lock.Success() || lock.RowCount() == 0 || !lock.begin()[0] || std::string(lock.begin()[0]) != "1") {
		error = "content is being published (lock hs_content_publish is held): try again";
		return false;
	}
	struct Unlock {
		Database& db;
		~Unlock() { db.QueryDatabase(std::string("SELECT RELEASE_LOCK('hs_content_publish')")); }
	} unlock{db};

	if (!db.TransactionBeginStrict().Success()) {
		error = "the import's transaction could not start";
		return false;
	}
	auto fail = [&](const std::string& what) {
		db.TransactionRollbackStrict();
		error = what;
		return false;
	};

	// GET_LOCK belongs to the session that took it: a reconnect since would have lost it
	{
		auto held = db.QueryDatabase(std::string("SELECT IS_USED_LOCK('hs_content_publish') = CONNECTION_ID()"), false);
		if (!held.Success() || held.RowCount() == 0 || !held.begin()[0] || std::string(held.begin()[0]) != "1") {
			return fail("the connection was lost after taking lock hs_content_publish: try again");
		}
	}

	std::map<std::pair<std::string, std::string>, std::string> before;
	{
		auto r = db.QueryDatabase(
			std::string("SELECT section, name, value FROM hs_client_policy ORDER BY section, name FOR UPDATE"),
			false
		);
		if (!r.Success()) {
			return fail(fmt::format("hs_client_policy could not be read: {}", r.ErrorMessage()));
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			before[{row[0] ? row[0] : "", row[1] ? row[1] : ""}] = row[2] ? row[2] : "";
		}
	}
	std::vector<Entry> old_entries;
	for (const auto& [key, value] : before) {
		old_entries.push_back(Entry{key.first, key.second, value});
	}

	std::map<std::pair<std::string, std::string>, std::string> after;
	for (const auto& e : entries) {
		after[{e.section, e.name}] = e.value;
	}

	for (const auto& [key, value] : before) {
		if (after.count(key)) {
			continue;
		}
		auto r = db.QueryDatabase(
			fmt::format(
				"DELETE FROM hs_client_policy WHERE section = '{}' AND name = '{}'",
				db.Escape(key.first),
				db.Escape(key.second)
			)
		);
		if (!r.Success()) {
			return fail(fmt::format("deleting from hs_client_policy failed: {}", r.ErrorMessage()));
		}
		++result.removed;
	}
	for (const auto& [key, value] : after) {
		const auto old = before.find(key);
		if (old != before.end() && old->second == value) {
			++result.same;
			continue;
		}
		(old == before.end() ? result.added : result.changed)++;
		auto r = db.QueryDatabase(
			fmt::format(
				"INSERT INTO hs_client_policy (section, name, value, updated_by) VALUES ('{}', '{}', '{}', '{}') "
				"ON DUPLICATE KEY UPDATE value = VALUES(value), updated_by = VALUES(updated_by)",
				db.Escape(key.first),
				db.Escape(key.second),
				db.Escape(value),
				db.Escape(by.substr(0, 64))
			)
		);
		if (!r.Success()) {
			return fail(fmt::format("writing hs_client_policy failed: {}", r.ErrorMessage()));
		}
	}

	result.before_json = ToJson(old_entries);
	result.after_json  = ToJson(entries);

	AuditRecord audit;
	audit.by          = by;
	audit.message     = fmt::format(
		"policy:import {}: {} added, {} changed, {} removed, {} unchanged",
		file,
		result.added,
		result.changed,
		result.removed,
		result.same
	);
	audit.before_json = result.before_json;
	audit.after_json  = result.after_json;
	{
		std::string why;
		if (!g_audit(db, audit, why)) {
			return fail("the audit row could not be written: " + why);
		}
	}

	if (db.TransactionStrictFailed()) {
		return fail("a statement in the import's transaction failed");
	}
	auto commit = db.TransactionCommitStrict();
	if (!commit.Success()) {
		db.TransactionRollbackStrict();
		error = fmt::format("the import could not be committed: {}", commit.ErrorMessage());
		return false;
	}
	return true;
}

} // namespace hs::policy
