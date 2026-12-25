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

// The audit log (docs/server/management.md, "The audit log"): hs_audit_log in the logs DB. World and hs-control
// both write it through here.
//
// Writers never chain: they only INSERT rows with seal_seq and hash NULL, so no writer reads the chain head, there
// is no lock and no fork, and world never waits on a publish. One sealer (hs-control, one instance by its instance
// lock) later gives each unsealed row older than 60 s, in id order, the next seal_seq and
//   hash = SHA-256(hash of seal_seq - 1 || canonical JSON of the row's columns)
// (32 zero bytes before the first). The chain follows seal_seq, not id: a row that commits late is sealed at the
// head. Nothing but the sealer's one UPDATE of seal_seq and hash ever changes a row.
//
// The pure parts (canonical JSON, the seal plan, chain verification) are tested in tests/hs_audit_test.h; the SQL
// parts are thin wrappers over them.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class DBcore;

namespace hs::audit {

constexpr const char* kTable = "hs_audit_log";

// source ENUM('web','cli','cli-local','ingame','world','system'); result ENUM('ok','denied','failed','requested','unknown').
struct Entry {
	std::string                source = "system";
	std::optional<uint32_t>    admin_id;
	std::string                admin_name; // as it was; for ingame and world the account and character
	std::string                role;
	std::string                request_id; // the X-Request-Id, at most 16 characters
	std::string                action;     // "auth.login", "admin.create", "token.create", ...
	std::string                result = "ok";
	std::string                target_type;
	std::string                target_key;
	std::optional<uint64_t>    changeset_id;
	std::optional<uint32_t>    content_version;
	std::optional<std::string> before;
	std::optional<std::string> after;
	std::string                message;
};

// Text as the log stores it: every byte that is not part of a valid UTF-8 sequence becomes '?', then the text is cut
// to `max_bytes` without splitting a sequence. Write() applies it to every text field (a utf8mb4 column refuses
// invalid UTF-8 in strict mode, and the row would be lost).
std::string CleanText(const std::string& s, size_t max_bytes = std::string::npos);
bool ValidResult(std::string_view result);

// A stored row, every value as the text protocol returns it (nullopt is SQL NULL).
struct Row {
	uint64_t                   id = 0;
	std::optional<std::string> at, source, admin_id, admin_name, role, request_id, action, result, target_type,
		target_key, changeset_id, content_version, before, after, message;
	std::optional<uint64_t>    seal_seq;
	std::string                hash; // 32 raw bytes, empty when unsealed
};

// The row's hashed columns as a JSON object in column-name order:
//   action admin_id admin_name after at before changeset_id content_version id message request_id result role
//   seal_seq source target_key target_type
// Every value a JSON string (the text protocol's text) or null. Escapes: \" \\ and \u00XX for bytes below 0x20;
// other bytes are copied as they are (so the form is exact even for text that is not UTF-8).
std::string CanonicalJson(const Row& row);

// SHA-256(prev_hash || canonical), 32 raw bytes. `prev_hash` empty means the first link (32 zero bytes).
std::string ChainHash(std::string_view prev_hash, std::string_view canonical);

struct Seal {
	uint64_t    id       = 0;
	uint64_t    seal_seq = 0;
	std::string hash;
};
// Seals `unsealed` (ordered by id) after the head (head_seq 0 and an empty hash when the chain is empty).
std::vector<Seal> PlanSeal(uint64_t head_seq, const std::string& head_hash, std::vector<Row> unsealed);

// Walks sealed rows in seal_seq order, in as many batches as needed.
class ChainVerifier {
public:
	// False at the first break (a gap in seal_seq, or a hash that does not match); later batches are ignored.
	bool Feed(const std::vector<Row>& sealed_in_order);

	bool               Ok() const { return m_ok; }
	uint64_t           Checked() const { return m_checked; }
	uint64_t           HeadSeq() const { return m_seq; }
	uint64_t           BreakSeq() const { return m_break_seq; } // 0 when none
	uint64_t           BreakId() const { return m_break_id; }
	const std::string& Problem() const { return m_problem; }

private:
	bool        m_ok        = true;
	uint64_t    m_checked   = 0;
	uint64_t    m_seq       = 0;
	std::string m_hash;
	uint64_t    m_break_seq = 0;
	uint64_t    m_break_id  = 0;
	std::string m_problem;
};

// Unsealed rows whose `at` is before `cutoff` (both "YYYY-MM-DD HH:MM:SS[.ffffff]" as the text protocol gives
// them, so text order is time order): a stopped sealer, or a row held back. At most 100 ids, in id order.
std::vector<uint64_t> OldUnsealed(const std::vector<Row>& rows, const std::string& cutoff);

// --- SQL ---

std::string CreateTableSql();
bool EnsureTable(DBcore& db, std::string* error = nullptr);

// One unsealed insert (at = NOW(6)). Values are cut to their column sizes.
bool Write(DBcore& db, const Entry& entry, std::string* error = nullptr);

// Seals unsealed rows whose `at` is at least `min_age_seconds` old, at most `limit`, in one short transaction.
// Returns how many were sealed, or -1 on an error.
int SealPending(DBcore& db, int min_age_seconds = 60, int limit = 500, std::string* error = nullptr);

struct VerifyReport {
	bool                  ok = true;      // chain intact and no old unsealed rows
	bool                  error = false;  // the database could not be read
	uint64_t              checked = 0;
	uint64_t              head_seq = 0;
	uint64_t              break_seq = 0;
	uint64_t              break_id = 0;
	std::string           problem;
	std::vector<uint64_t> old_unsealed; // ids of unsealed rows older than the limit (at most 100)
};
VerifyReport Verify(DBcore& db, int unsealed_limit_seconds = 600);

struct Filter {
	std::string actor;  // admin_name, exact
	std::string action; // exact, or a prefix ending in '*' ("auth.*")
	std::string target; // target_type, or target_type:key-substring
	std::string since;  // "YYYY-MM-DD HH:MM:SS"
	std::string until;
	int64_t     since_seconds_ago = 0; // relative to the database's NOW(), when set
	int64_t     until_seconds_ago = 0;
	uint64_t    before_id = 0; // keyset cursor: rows with a smaller id (newest first)
	int         limit     = 100;
};
// Newest first. Rows carry every column except hash (hex in `hash` when sealed).
bool Query(DBcore& db, const Filter& filter, std::vector<Row>& rows, std::string* error = nullptr);

// Rows are read for sealing, verifying and listing with every hashed column exact (long text read as hex).
std::string SelectExactColumns();

} // namespace hs::audit
