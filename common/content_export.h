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

// Git export and import of the journaled content tables (docs/server/content-registry.md section 12, slice R8).
//
//   world content:export [folder] [--commit] [--message=text]   tables -> files (one consistent snapshot)
//   world content:import [folder] [path ...]                     files -> tables (one transaction, publish lock)
//   after every apply and adopt (Content:AutoExport)            history of the new version(s) -> files, git commit
//
// One file per key of a table: `column = value` per line in the table's column order, `\n`, `\r`, `\t` and `\\`
// escaped, NULL written `\N`; a key of several rows (skill caps, zones, AA effects and prerequisites) holds one
// block per row, separated by a blank line. CONTENT_VERSION names the set and version the folder holds. Quest data
// (domain 22) is not here: quests:export writes it with the scripts.
//
// The pure parts (format, paths, the folder walk, import and export against a ContentTables) are tested in
// tests/content_export_test.h with a database in memory; SqlContentTables and SqlHistorySource are the SQL.

#include "common/content_history.h"
#include "common/types.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class Database;

namespace hs::content {

constexpr const char* kContentVersionFile = "CONTENT_VERSION";
constexpr size_t      kExportBatch        = 500;  // keys per read
constexpr size_t      kImportAuditKeysMax = 2000; // keys named in the content.import audit row

// How a key becomes a path under the table's folder.
enum class ExportLayout : uint8 {
	Plain,     // <folder>/<k>.txt
	Nested,    // <folder>/<k1>/<k2>.txt
	Dashed,    // <folder>/<k1>-<k2>.txt
	Shard,     // <folder>/<k / 1000>/<k>.txt
	ShardPad4, // <folder>/<k / 1000, 4 digits>/<k>.txt
};

struct ExportTable {
	uint8                    domain = 0; // the journal domain whose history holds it (the policy table: 6 and 24)
	std::string              table;
	std::string              folder;
	std::vector<std::string> keys;       // key columns, in the journal key's order (joined by ':')
	std::string              filter;     // only these rows are content ("" all)
	std::string              order;      // a multi-row key's rows
	bool                     multi  = false;
	std::string              row_id;     // with fed: see HistoryTable (zone)
	std::vector<std::string> fed;
	ExportLayout             layout = ExportLayout::Plain;

	HistoryTable History() const;
};

// Every exported table, in export order.
const std::vector<ExportTable>& ExportTables();
const ExportTable* FindExportTable(std::string_view table);
// The table whose history a domain's entries are (6 and 24 both: hs_client_policy). Null: not exported (22).
const ExportTable* ExportTableOfDomain(uint8 domain);
// Domain 6 and 24 history rows are the whole policy table, not one key of it.
constexpr bool WholeTableDomain(uint8 domain) { return domain == kDomainPolicy || domain == kDomainPolicyServer; }

// ---- the file format ----

std::string ExportValue(const HistoryValue& value);
bool        ParseExportValue(std::string_view text, HistoryValue& value, std::string& error);
std::string FormatExport(const std::vector<HistoryRow>& rows);
// Every line `column = value`, blocks separated by one blank line; a trailing newline is optional. False, with the
// line number, for anything else (no rows, a line without " = ", a bad escape, a column twice in one block).
bool        ParseExport(std::string_view text, std::vector<HistoryRow>& rows, std::string& error);

// ---- paths ----

// The key's parts (a journal key "a:b" of a two-column key) and back.
std::vector<std::string> KeyParts(const ExportTable& t, const std::string& key);
std::string              JoinKey(const std::vector<std::string>& parts);
// The values of the key columns of one row; false when one is missing or NULL.
bool RowKeyParts(const ExportTable& t, const HistoryRow& row, std::vector<std::string>& parts);
// The relative path of a key's file ('/' separated). False for a key a layout cannot place (a shard of a key that is
// not a number, a part holding ':').
bool ExportPath(const ExportTable& t, const std::vector<std::string>& parts, std::string& path, std::string& error);
// A relative path back to its table and key: 1 a content file, 0 not one (CONTENT_VERSION, a file or folder outside
// every table folder, a name starting with '.'), -1 a malformed path inside a table folder (error says why).
int ParseExportPath(std::string_view rel, const ExportTable*& t, std::vector<std::string>& parts, std::string& error);

// from_tables: written by content:export, which reads the tables as they are, unapplied edits included; the
// version names what was applied then, not what the files hold (a line "source tables"). The next export from
// history rebuilds every key, so no file keeps a value that was never applied.
std::string ContentVersionText(uint64 set_id, uint32 version, bool from_tables = false);
bool        ParseContentVersion(std::string_view text, uint64& set_id, uint32& version, bool* from_tables = nullptr);

// ---- the folder ----

struct ExportCounts {
	size_t added   = 0;
	size_t changed = 0;
	size_t removed = 0;
	size_t same    = 0;
	ExportCounts& operator+=(const ExportCounts& o);
	size_t        Moved() const { return added + changed + removed; }
};

// Writes files under a folder: each one beside its place (".<name>.tmp": a dot name, which export, sweep, import
// and the git commit all pass over, so one left by a crash is never content), then renamed over it, and only when
// its text differs.
class ExportWriter {
public:
	explicit ExportWriter(std::string dir);

	bool Put(const std::string& rel, const std::string& text, std::string& error, ExportCounts* counts = nullptr);
	bool Remove(const std::string& rel, std::string& error, ExportCounts* counts = nullptr);
	// Removes every file under folder (relative) that this writer did not Put, and the folders left empty.
	bool Sweep(const std::string& folder, std::string& error, ExportCounts* counts = nullptr);

	const std::string& Dir() const { return m_dir; }

private:
	void PruneEmpty(const std::string& rel);

	std::string           m_dir;
	std::set<std::string> m_put;
};

bool ReadTextFile(const std::string& path, std::string& text);

// ---- the tables ----

struct ImportReport;

// What content:export and content:import read and write. SqlContentTables is the real one.
class ContentTables {
public:
	virtual ~ContentTables() = default;

	virtual bool Exists(const ExportTable& t, bool& exists, std::string& error) = 0;
	// Every key, joined by ':', in key order.
	virtual bool Keys(const ExportTable& t, std::vector<std::string>& keys, std::string& error) = 0;
	// The rows of these keys in table column order (a key with no row is left out).
	virtual bool Rows(
		const ExportTable& t, const std::vector<std::string>& keys, std::map<std::string, std::vector<HistoryRow>>& out,
		std::string& error) = 0;
	// The key's rows replaced by these (null: removed).
	virtual bool Write(const ExportTable& t, const std::string& key, const std::vector<HistoryRow>* rows, std::string& error) = 0;
	// hs_content_meta's set and version (0, 0: nothing applied).
	virtual bool Meta(uint64& set_id, uint32& version, std::string& error) = 0;

	// content:export: one consistent read.
	virtual bool BeginRead(std::string& error) = 0;
	virtual void EndRead() = 0;
	// content:import: the publish lock (1 taken, 0 held elsewhere, -1 an error), then one transaction.
	virtual int  Lock(std::string& error) = 0;
	virtual void Unlock() = 0;
	virtual bool Begin(std::string& error) = 0;
	virtual bool Commit(std::string& error) = 0;
	virtual void Rollback() = 0;
	// In the import's transaction: the content.import audit row.
	virtual bool Audit(const ImportReport& report, std::string& error) = 0;
};

class SqlContentTables : public ContentTables {
public:
	explicit SqlContentTables(Database& db) : m_db(db) {}

	bool Exists(const ExportTable& t, bool& exists, std::string& error) override;
	bool Keys(const ExportTable& t, std::vector<std::string>& keys, std::string& error) override;
	bool Rows(
		const ExportTable& t, const std::vector<std::string>& keys, std::map<std::string, std::vector<HistoryRow>>& out,
		std::string& error) override;
	bool Write(const ExportTable& t, const std::string& key, const std::vector<HistoryRow>* rows, std::string& error) override;
	bool Meta(uint64& set_id, uint32& version, std::string& error) override;
	bool BeginRead(std::string& error) override;
	void EndRead() override;
	int  Lock(std::string& error) override;
	void Unlock() override;
	bool Begin(std::string& error) override;
	bool Commit(std::string& error) override;
	void Rollback() override;
	bool Audit(const ImportReport& report, std::string& error) override;

private:
	Database& m_db;
	bool      m_locked = false;
};

// ---- content:export ----

struct ExportReport {
	uint64                              set_id  = 0;
	uint32                              version = 0;
	std::map<std::string, ExportCounts> tables;  // by table
	std::vector<std::string>            missing; // tables this database does not have (not exported)
	ExportCounts                        Total() const;
};
// Every exported table into the folder (made when missing), in one snapshot: a file per key, files of keys the
// table no longer has removed, CONTENT_VERSION last (marked "source tables": see ContentVersionText). Files that already hold the same text are not written again.
// Each table's folder gets a .gitkeep, so an empty table still has its folder (and an import empties it).
bool RunExport(ContentTables& tables, const std::string& dir, ExportReport& report, std::string& error);

// ---- content:import ----

struct ImportReport {
	std::string                                      folder;
	std::vector<std::string>                         paths;   // as given (empty: everything)
	std::string                                      who;
	std::map<std::string, ExportCounts>              tables;
	std::vector<std::pair<std::string, std::string>> keys;    // (table, key) added, changed or removed
	std::vector<std::string>                         absent;  // tables whose folder the export lacks: left as they are
	size_t                                           files = 0;
	ExportCounts                                     Total() const;
};

// The part of the folder an import touches: everything, or the files and folders named.
struct ImportScope {
	bool                     all = true;
	std::set<std::string>    files;   // relative file paths (they may not exist: the key is removed)
	std::vector<std::string> folders; // relative folder paths, ending in '/'
	bool Has(const std::string& rel) const;
	bool Touches(const std::string& folder) const; // any of the folder's files may be in scope
};
// paths: relative to the folder, or absolute inside it. False for a path outside the folder, or a missing path that
// is not a content file's.
bool ImportScopeOf(const std::string& dir, const std::vector<std::string>& paths, ImportScope& scope, std::string& error);

// Makes the tables hold what the folder holds, for every key in scope, in one transaction under the publish lock,
// with its audit row. A table whose folder the export does not have at all (a database without that table) is left
// as it is. Every file in scope is read and checked first: any unreadable or malformed file, a key that
// does not match its path, or a file of a table this database lacks changes nothing. Does not apply.
bool RunImport(
	ContentTables& tables, const std::string& dir, const std::vector<std::string>& paths, const std::string& who,
	ImportReport& report, std::string& error);

// The audit row of an import (pure): action content.import, source cli-local.
std::string ImportAuditAfter(const ImportReport& report);
std::string ImportAuditMessage(const ImportReport& report);

// ---- the export after an apply or adopt (from history) ----

struct VersionNote {
	uint32      version = 0;
	std::string who;
	std::string note;
	uint8       kind    = 0;
};

class HistorySource {
public:
	virtual ~HistorySource() = default;
	// hs_content_meta.history_from (0: no history).
	virtual bool Floor(uint32& floor, std::string& error) = 0;
	// The newest entry of each key with a version in (above, upto], every domain but 22, in (domain, key) order.
	virtual bool Entries(
		uint32 above, uint32 upto, const std::function<bool(const HistoryEntry&)>& each, std::string& error) = 0;
	// hs_content_versions rows in (above, upto], oldest first.
	virtual bool Versions(uint32 above, uint32 upto, std::vector<VersionNote>& out, std::string& error) = 0;
};

class SqlHistorySource : public HistorySource {
public:
	explicit SqlHistorySource(Database& db) : m_db(db) {}
	bool Floor(uint32& floor, std::string& error) override;
	bool Entries(uint32 above, uint32 upto, const std::function<bool(const HistoryEntry&)>& each, std::string& error) override;
	bool Versions(uint32 above, uint32 upto, std::vector<VersionNote>& out, std::string& error) override;

private:
	Database& m_db;
};

struct HistoryExportResult {
	bool                     done    = false; // the folder now holds the version
	bool                     already = false; // it held it before: nothing written
	bool                     full    = false; // rebuilt from every key's newest history entry (set or gap)
	uint64                   from_set = 0;    // what CONTENT_VERSION held before
	uint32                   from_version = 0;
	ExportCounts             counts;
	size_t                   skipped = 0;     // entries of domains without a table here
	std::vector<VersionNote> versions;        // (from_version, version] when the set is the same; the version alone
	                                          // when full or already
	std::string              note;            // why nothing was done
};
// Brings the folder from what its CONTENT_VERSION names to (set_id, version): only the keys changed since, from
// history; a folder of another set, one ahead, one without CONTENT_VERSION or one content:export wrote from the
// tables gets every key's newest entry at or below the version, and files of keys that have none are removed.
// Nothing written when it already holds the version (already).
bool ExportHistory(
	HistorySource& source, const std::string& dir, uint64 set_id, uint32 version, HistoryExportResult& result,
	std::string& error);

// The commit message of an export: "content v<N>: <note> (<who>)", one line per version, newest first.
std::string ExportCommitMessage(uint32 version, const std::vector<VersionNote>& versions);

// ---- where the folder may be ----

// hailstorm.json content.export_dir, or "content" beside the quests folder (content-registry.md 12).
std::string ExportDirOf(const std::string& configured, const std::string& quests_dir);

// The nearest folder at or above `path` holding ".git" (empty: none).
std::string GitRoot(const std::string& path);
// Whether the export folder lies in the quests folder's git repository (or in the quests folder): world refuses to
// export there (two committers in one repository race on its index lock).
bool InQuestsRepository(const std::string& export_dir, const std::string& quests_dir);

} // namespace hs::content
