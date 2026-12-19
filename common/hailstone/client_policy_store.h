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

#include "common/hs_audit.h"

// hs_client_policy in the content database (custom migration 15) and content domain 6, the client form
// (docs/server/hailstone-native.md section 1, slice N8a). The pure rules are client_policy.h.

#include "common/content_domains.h"
#include "common/hailstone/client_policy.h"

#include <optional>
#include <string>
#include <vector>

class Database;

namespace hs::policy {

constexpr const char* kTable   = "hs_client_policy";
constexpr const char* kRowKey  = "1"; // domain 6 has one row
constexpr const char* kLockSql = "SELECT GET_LOCK('hs_content_publish', 10)";

// Every row, by section and name. A missing table reads as no rows (and sets missing when given).
bool ReadTable(Database& db, std::vector<Entry>& out, std::string& error, bool* missing = nullptr);

// Domain 6's rows for these entries: one row, key "1", the client form; none (a tombstone once journaled) when the
// client form is empty, which the client reads as "no policy", as a server without hailstone.cfg.
void ClientRows(const std::vector<Entry>& entries, hs::content::Rows& rows);

// The domain 6 handler: read (the table, judged then and there), validate (that judgement: errors refuse the apply,
// warnings go to the GM with the result), status. The judgement is kept from the read to the validate of the same
// apply (one apply at a time). Prepare is the read without the database, for tests.
void Prepare(const std::vector<Entry>& entries, hs::content::Rows& rows);
hs::content::DomainHandler ClientDomainHandler();

// Domain 24, the server keys (slice N8b): one row, key "1", RenderServer; none (a tombstone once journaled) when the
// table holds no server key. Server-only: journaled and versioned, never in a client's body.
void ServerRows(const std::vector<Entry>& entries, hs::content::Rows& rows);
// The domain 24 handler: read (the table, as ServerRows), validate (the row in the next state parses strictly,
// ParseServer; domain 6's judgement covers the values of the table it read), status.
hs::content::DomainHandler ServerDomainHandler();

// What domain 6 or 24 reads from the table now, as a journal hash: Hash of the rendered client or server form,
// nullopt when that form is empty (no row). For hs-control's publish (management.md slice M6b): a policy change set
// claims its journal row only when the table matched the journal before the change set's writes.
bool SourceHash(Database& db, uint8 domain, std::optional<uint64>& hash, std::string& error);
// The same over given entries (no database): the RowHash of the row ClientRows or ServerRows builds, nullopt when none.
std::optional<uint64> SourceHashOf(const std::vector<Entry>& entries, uint8 domain);

// Registers both (world, before the first apply).
bool RegisterDomains(std::string* error = nullptr);

// The server keys of a served state (world: the feed's state after every apply, adopt or Restore): its live
// domain-24 row, or the defaults when the state holds none (no server key applied, or the row withheld by Restore
// because the table was edited since). served says which.
ServerPolicy ServerPolicyOf(const hs::content::State& state, bool* served = nullptr);

// A zone's server keys (hailstone-native.md "Zones"): the zone renders hs_client_policy itself and takes the
// result only when it matches world's journal for domain 24 at the version world told it.
struct ServerJournalRow {
	bool   present = false; // the journal has a domain-24 row (live or a tombstone)
	uint32 version = 0;
	uint64 hash    = 0;
	bool   deleted = false;
};
enum class ZonePolicyMode {
	Boot,       // nothing taken yet: a mismatch gives the defaults (what world's Restore serves then)
	AfterApply, // a mismatch keeps what the zone had
};
struct ZonePolicyInput {
	bool             journal_read = false;
	std::string      journal_error;
	ServerJournalRow journal;
	bool             table_read   = false;
	std::string      table_error;
	std::string      rendered;         // RenderServer of the table as the zone read it
	uint32           told_version = 0; // 0: any
	ZonePolicyMode   mode         = ZonePolicyMode::Boot;
};
struct ZonePolicyResult {
	bool         took  = false; // policy is to be taken
	bool         clean = false; // it matches the journal: nothing to read again
	ServerPolicy policy;
	std::string  message;       // one line for the zone log
};
// The rule, pure: a journal row at or below the told version whose hash equals Hash(rendered) (a live row), or a
// tombstone or no row with nothing rendered, is a match, taken as ParseServer(rendered). Anything else (an edit
// after world's apply, a version world has not told yet, a read that failed) is a mismatch.
ZonePolicyResult ResolveZoneServerPolicy(const ZonePolicyInput& in);
// The same with the zone's reads: hs_content_feed's domain-24 row and hs_client_policy.
ZonePolicyResult LoadZoneServerPolicy(Database& db, uint32 told_version, ZonePolicyMode mode);

// What policy:import did.
struct ImportResult {
	size_t      added = 0, changed = 0, removed = 0, same = 0;
	std::string before_json, after_json; // ToJson of the table before and after
};

// The audit row of a policy:import (management.md "The audit log": action policy.import, source cli-local, target
// hs_client_policy, the whole table before and after as ToJson). Written with common/hs_audit inside the import's
// transaction; a row that cannot be written rolls the import back. hs_audit_log must exist before (its CREATE
// TABLE would commit the transaction): world's CLI makes it first. SetImportAudit replaces the writer (tests).
struct AuditRecord {
	std::string action = "policy.import";
	std::string source = "cli-local";
	std::string by;      // who ran it (the OS user)
	std::string message; // the counts and the file
	std::string before_json, after_json;
};
using ImportAuditFn = bool (*)(Database& db, const AuditRecord& record, std::string& error);
void SetImportAudit(ImportAuditFn fn); // nullptr: back to the hs_audit writer

// The hs_audit row of a record.
hs::audit::Entry AuditEntryOf(const AuditRecord& record);

// Makes hs_client_policy hold exactly these entries (already judged by Validate), in one transaction under the
// publish lock (GET_LOCK('hs_content_publish', 10)): removed keys deleted, new and changed ones written with
// updated_by = by, unchanged ones untouched (their note and updated_at stay). Does not apply: #content apply does.
bool Import(
	Database&                 db,
	const std::vector<Entry>& entries,
	const std::string&        by,
	const std::string&        file,
	ImportResult&             result,
	std::string&              error
);

} // namespace hs::policy
