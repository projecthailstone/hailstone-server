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
#include "common/hs_audit.h"

#include "common/database/engine_ddl.h"
#include "common/dbcore.h"

#include "fmt/format.h"
#include "sodium.h"

#include <algorithm>
#include <cstring>

namespace hs::audit {

namespace {

void AppendJsonString(std::string& out, std::string_view s)
{
	out += '"';
	for (unsigned char c : s) {
		if (c == '"') {
			out += "\\\"";
		}
		else if (c == '\\') {
			out += "\\\\";
		}
		else if (c < 0x20) {
			out += fmt::format("\\u{:04x}", c);
		}
		else {
			out += static_cast<char>(c);
		}
	}
	out += '"';
}

void AppendField(std::string& out, const char* name, const std::optional<std::string>& value)
{
	if (out.size() > 1) {
		out += ',';
	}
	AppendJsonString(out, name);
	out += ':';
	if (value) {
		AppendJsonString(out, *value);
	}
	else {
		out += "null";
	}
}

std::string Sha256(std::string_view data)
{
	std::string out(crypto_hash_sha256_BYTES, '\0');
	crypto_hash_sha256(
		reinterpret_cast<unsigned char*>(out.data()), reinterpret_cast<const unsigned char*>(data.data()), data.size()
	);
	return out;
}

std::string ToHex(std::string_view bytes)
{
	static const char* digits = "0123456789abcdef";
	std::string        out;
	for (unsigned char c : bytes) {
		out += digits[c >> 4];
		out += digits[c & 15];
	}
	return out;
}

std::string FromHex(const char* hex)
{
	std::string out;
	if (!hex) {
		return out;
	}
	auto nibble = [](char c) -> int {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return 0;
	};
	const size_t n = std::strlen(hex);
	for (size_t i = 0; i + 1 < n; i += 2) {
		out += static_cast<char>(nibble(hex[i]) * 16 + nibble(hex[i + 1]));
	}
	return out;
}

std::optional<std::string> Opt(const char* v)
{
	return v ? std::optional<std::string>(v) : std::nullopt;
}

std::optional<std::string> OptHex(const char* v)
{
	return v ? std::optional<std::string>(FromHex(v)) : std::nullopt;
}

std::string Cut(const std::string& s, size_t max)
{
	return CleanText(s, max);
}

std::string Quote(DBcore& db, const std::string& s)
{
	return fmt::format("'{}'", db.Escape(s));
}

std::string QuoteOpt(DBcore& db, const std::optional<std::string>& s)
{
	return s ? Quote(db, CleanText(*s)) : std::string("NULL");
}

} // namespace

std::string CleanText(const std::string& s, size_t max_bytes)
{
	std::string out;
	out.reserve(std::min(s.size(), max_bytes));
	const auto   b = [&](size_t i) { return static_cast<unsigned char>(s[i]); };
	const size_t n = s.size();
	for (size_t i = 0; i < n;) {
		const unsigned char c = b(i);
		size_t len = 0;
		uint32_t cp = 0;
		if (c < 0x80) {
			len = 1;
			cp  = c;
		}
		else if (c >= 0xc2 && c <= 0xdf) {
			len = 2;
			cp  = c & 0x1f;
		}
		else if (c >= 0xe0 && c <= 0xef) {
			len = 3;
			cp  = c & 0x0f;
		}
		else if (c >= 0xf0 && c <= 0xf4) {
			len = 4;
			cp  = c & 0x07;
		}
		bool valid = len > 0 && i + len <= n;
		for (size_t k = 1; valid && k < len; ++k) {
			if ((b(i + k) & 0xc0) != 0x80) {
				valid = false;
			}
			else {
				cp = (cp << 6) | (b(i + k) & 0x3f);
			}
		}
		if (valid) {
			// No overlong forms, no surrogates, nothing above U+10FFFF.
			valid = !((len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) || (cp >= 0xd800 && cp <= 0xdfff) ||
			          cp > 0x10ffff);
		}
		if (!valid) {
			len = 1;
		}
		if (out.size() + len > max_bytes) {
			break;
		}
		if (valid) {
			out.append(s, i, len);
		}
		else {
			out += '?';
		}
		i += len;
	}
	return out;
}

bool ValidResult(std::string_view result)
{
	return result == "ok" || result == "denied" || result == "failed" || result == "requested" || result == "unknown";
}

std::string CanonicalJson(const Row& row)
{
	std::string out = "{";
	AppendField(out, "action", row.action);
	AppendField(out, "admin_id", row.admin_id);
	AppendField(out, "admin_name", row.admin_name);
	AppendField(out, "after", row.after);
	AppendField(out, "at", row.at);
	AppendField(out, "before", row.before);
	AppendField(out, "changeset_id", row.changeset_id);
	AppendField(out, "content_version", row.content_version);
	AppendField(out, "id", std::to_string(row.id));
	AppendField(out, "message", row.message);
	AppendField(out, "request_id", row.request_id);
	AppendField(out, "result", row.result);
	AppendField(out, "role", row.role);
	AppendField(
		out, "seal_seq", row.seal_seq ? std::optional<std::string>(std::to_string(*row.seal_seq)) : std::nullopt
	);
	AppendField(out, "source", row.source);
	AppendField(out, "target_key", row.target_key);
	AppendField(out, "target_type", row.target_type);
	out += '}';
	return out;
}

std::string ChainHash(std::string_view prev_hash, std::string_view canonical)
{
	std::string data = prev_hash.empty() ? std::string(32, '\0') : std::string(prev_hash);
	data.append(canonical);
	return Sha256(data);
}

std::vector<Seal> PlanSeal(uint64_t head_seq, const std::string& head_hash, std::vector<Row> unsealed)
{
	std::vector<Seal> out;
	uint64_t          seq  = head_seq;
	std::string       prev = head_hash;
	for (auto& row : unsealed) {
		row.seal_seq = ++seq;
		Seal s;
		s.id       = row.id;
		s.seal_seq = seq;
		s.hash     = ChainHash(prev, CanonicalJson(row));
		prev       = s.hash;
		out.push_back(std::move(s));
	}
	return out;
}

bool ChainVerifier::Feed(const std::vector<Row>& rows)
{
	if (!m_ok) {
		return false;
	}
	for (const auto& row : rows) {
		const uint64_t want = m_seq + 1;
		if (!row.seal_seq || *row.seal_seq != want) {
			m_ok        = false;
			m_break_seq = want;
			m_break_id  = row.id;
			m_problem   = fmt::format(
				"seal_seq {} is missing (row {} has {})", want, row.id,
				row.seal_seq ? std::to_string(*row.seal_seq) : std::string("none")
			);
			return false;
		}
		const auto hash = ChainHash(m_hash, CanonicalJson(row));
		if (row.hash.size() != hash.size() || std::memcmp(row.hash.data(), hash.data(), hash.size()) != 0) {
			m_ok        = false;
			m_break_seq = want;
			m_break_id  = row.id;
			m_problem   = fmt::format("row {} (seal_seq {}) does not match its hash: changed after sealing", row.id, want);
			return false;
		}
		m_seq  = want;
		m_hash = hash;
		++m_checked;
	}
	return true;
}

std::vector<uint64_t> OldUnsealed(const std::vector<Row>& rows, const std::string& cutoff)
{
	std::vector<uint64_t> out;
	for (const auto& r : rows) {
		if (!r.seal_seq && r.at && *r.at < cutoff) {
			out.push_back(r.id);
		}
	}
	std::sort(out.begin(), out.end());
	if (out.size() > 100) {
		out.resize(100);
	}
	return out;
}

std::string CreateTableSql()
{
	// in the engine DDL registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4)
	return hs::db::EngineDdlSql(kTable);
}

bool EnsureTable(DBcore& db, std::string* error)
{
	return hs::db::EnsureEngineDdl(db, kTable, error);
}

bool Write(DBcore& db, const Entry& in, std::string* error)
{
	// result is ENUM('ok','denied','failed','requested','unknown'): another word (a refusal, "refused") is written as failed with the word
	// kept at the head of the message, else the insert fails and the row is lost (wave 14 live run)
	Entry e = in;
	if (!ValidResult(e.result)) {
		e.message = e.result + (e.message.empty() ? std::string() : ": " + e.message);
		e.result  = "failed";
	}
	const auto sql = fmt::format(
		"INSERT INTO `{}` (`at`, `source`, `admin_id`, `admin_name`, `role`, `request_id`, `action`, `result`, "
		"`target_type`, `target_key`, `changeset_id`, `content_version`, `before`, `after`, `message`) VALUES "
		"(NOW(6), {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {})",
		kTable, Quote(db, Cut(e.source, 16)), e.admin_id ? std::to_string(*e.admin_id) : "NULL", Quote(db, Cut(e.admin_name, 64)),
		Quote(db, Cut(e.role, 32)), Quote(db, Cut(e.request_id, 16)), Quote(db, Cut(e.action, 64)),
		Quote(db, Cut(e.result, 16)), Quote(db, Cut(e.target_type, 64)), Quote(db, Cut(e.target_key, 512)),
		e.changeset_id ? std::to_string(*e.changeset_id) : "NULL",
		e.content_version ? std::to_string(*e.content_version) : "NULL", QuoteOpt(db, e.before),
		QuoteOpt(db, e.after), Quote(db, Cut(e.message, 65000))
	);
	auto r = db.QueryDatabase(sql);
	if (!r.Success() && error) {
		*error = r.ErrorMessage();
	}
	return r.Success();
}

std::string SelectExactColumns()
{
	return "`id`, `at`, `source`, `admin_id`, `admin_name`, `role`, `request_id`, `action`, `result`, "
	       "`target_type`, HEX(`target_key`), `changeset_id`, `content_version`, HEX(`before`), HEX(`after`), "
	       "HEX(`message`), `seal_seq`, HEX(`hash`)";
}

template <typename R>
Row ReadExactRow(R& r)
{
	Row row;
	row.id              = r[0] ? std::stoull(r[0]) : 0;
	row.at              = Opt(r[1]);
	row.source          = Opt(r[2]);
	row.admin_id        = Opt(r[3]);
	row.admin_name      = Opt(r[4]);
	row.role            = Opt(r[5]);
	row.request_id      = Opt(r[6]);
	row.action          = Opt(r[7]);
	row.result          = Opt(r[8]);
	row.target_type     = Opt(r[9]);
	row.target_key      = OptHex(r[10]);
	row.changeset_id    = Opt(r[11]);
	row.content_version = Opt(r[12]);
	row.before          = OptHex(r[13]);
	row.after           = OptHex(r[14]);
	row.message         = OptHex(r[15]);
	if (r[16]) {
		row.seal_seq = std::stoull(r[16]);
	}
	row.hash = FromHex(r[17]);
	return row;
}

int SealPending(DBcore& db, int min_age_seconds, int limit, std::string* error)
{
	auto fail = [&](const std::string& why) {
		db.QueryDatabase("ROLLBACK");
		if (error) {
			*error = why;
		}
		return -1;
	};
	auto begin = db.QueryDatabase("START TRANSACTION");
	if (!begin.Success()) {
		if (error) {
			*error = begin.ErrorMessage();
		}
		return -1;
	}
	auto head = db.QueryDatabase(fmt::format(
		"SELECT `seal_seq`, HEX(`hash`) FROM `{}` WHERE `seal_seq` IS NOT NULL ORDER BY `seal_seq` DESC LIMIT 1 "
		"FOR UPDATE",
		kTable
	));
	if (!head.Success()) {
		return fail(head.ErrorMessage());
	}
	uint64_t    head_seq = 0;
	std::string head_hash;
	for (auto row : head) {
		head_seq  = row[0] ? std::stoull(row[0]) : 0;
		head_hash = FromHex(row[1]);
	}
	auto pending = db.QueryDatabase(fmt::format(
		"SELECT {} FROM `{}` WHERE `seal_seq` IS NULL AND `at` <= NOW(6) - INTERVAL {} SECOND ORDER BY `id` "
		"LIMIT {} FOR UPDATE",
		SelectExactColumns(), kTable, min_age_seconds, limit
	));
	if (!pending.Success()) {
		return fail(pending.ErrorMessage());
	}
	std::vector<Row> rows;
	for (auto row : pending) {
		rows.push_back(ReadExactRow(row));
	}
	if (rows.empty()) {
		db.QueryDatabase("COMMIT");
		return 0;
	}
	for (const auto& s : PlanSeal(head_seq, head_hash, rows)) {
		auto u = db.QueryDatabase(fmt::format(
			"UPDATE `{}` SET `seal_seq` = {}, `hash` = UNHEX('{}') WHERE `id` = {} AND `seal_seq` IS NULL", kTable,
			s.seal_seq, ToHex(s.hash), s.id
		));
		if (!u.Success() || u.RowsAffected() != 1) {
			return fail(u.Success() ? fmt::format("row {} changed while sealing", s.id) : u.ErrorMessage());
		}
	}
	auto commit = db.QueryDatabase("COMMIT");
	if (!commit.Success()) {
		return fail(commit.ErrorMessage());
	}
	return static_cast<int>(rows.size());
}

VerifyReport Verify(DBcore& db, int unsealed_limit_seconds)
{
	VerifyReport  report;
	ChainVerifier verifier;
	uint64_t      after = 0;
	while (true) {
		auto r = db.QueryDatabase(fmt::format(
			"SELECT {} FROM `{}` WHERE `seal_seq` > {} ORDER BY `seal_seq` LIMIT 1000", SelectExactColumns(), kTable,
			after
		));
		if (!r.Success()) {
			report.ok      = false;
			report.error   = true;
			report.problem = r.ErrorMessage();
			return report;
		}
		std::vector<Row> rows;
		for (auto row : r) {
			rows.push_back(ReadExactRow(row));
		}
		if (rows.empty()) {
			break;
		}
		after = *rows.back().seal_seq;
		if (!verifier.Feed(rows)) {
			break;
		}
	}
	report.checked   = verifier.Checked();
	report.head_seq  = verifier.HeadSeq();
	report.break_seq = verifier.BreakSeq();
	report.break_id  = verifier.BreakId();
	report.problem   = verifier.Problem();
	report.ok        = verifier.Ok();

	auto cutoff = db.QueryDatabase(fmt::format("SELECT NOW(6) - INTERVAL {} SECOND", unsealed_limit_seconds));
	auto old    = db.QueryDatabase(fmt::format(
		"SELECT `id`, `at` FROM `{}` WHERE `seal_seq` IS NULL ORDER BY `id` LIMIT 1000", kTable
	));
	if (!cutoff.Success() || !old.Success() || cutoff.RowCount() != 1) {
		report.ok      = false;
		report.error   = true;
		report.problem = old.Success() ? cutoff.ErrorMessage() : old.ErrorMessage();
		return report;
	}
	std::string cutoff_at;
	for (auto row : cutoff) {
		cutoff_at = row[0] ? row[0] : "";
	}
	std::vector<Row> unsealed;
	for (auto row : old) {
		Row r;
		r.id = std::stoull(row[0]);
		r.at = Opt(row[1]);
		unsealed.push_back(std::move(r));
	}
	report.old_unsealed = OldUnsealed(unsealed, cutoff_at);
	if (!report.old_unsealed.empty()) {
		report.ok = false;
		if (report.problem.empty()) {
			report.problem = fmt::format(
				"{} row(s) unsealed for more than {} s (is the sealer running?)", report.old_unsealed.size(),
				unsealed_limit_seconds
			);
		}
	}
	return report;
}

bool Query(DBcore& db, const Filter& f, std::vector<Row>& rows, std::string* error)
{
	std::vector<std::string> where;
	if (!f.actor.empty()) {
		where.push_back(fmt::format("`admin_name` = {}", Quote(db, f.actor)));
	}
	if (!f.action.empty()) {
		if (f.action.back() == '*') {
			std::string prefix = f.action.substr(0, f.action.size() - 1);
			std::string escaped;
			for (char c : prefix) {
				if (c == '%' || c == '_' || c == '\\') {
					escaped += '\\';
				}
				escaped += c;
			}
			where.push_back(fmt::format("`action` LIKE '{}%'", db.Escape(escaped)));
		}
		else {
			where.push_back(fmt::format("`action` = {}", Quote(db, f.action)));
		}
	}
	if (!f.target.empty()) {
		const auto colon = f.target.find(':');
		if (colon == std::string::npos) {
			where.push_back(fmt::format("`target_type` = {}", Quote(db, f.target)));
		}
		else {
			where.push_back(fmt::format(
				"`target_type` = {} AND INSTR(`target_key`, {}) > 0", Quote(db, f.target.substr(0, colon)),
				Quote(db, f.target.substr(colon + 1))
			));
		}
	}
	if (!f.since.empty()) {
		where.push_back(fmt::format("`at` >= {}", Quote(db, f.since)));
	}
	if (!f.until.empty()) {
		where.push_back(fmt::format("`at` < {}", Quote(db, f.until)));
	}
	if (f.since_seconds_ago > 0) {
		where.push_back(fmt::format("`at` >= NOW(6) - INTERVAL {} SECOND", f.since_seconds_ago));
	}
	if (f.until_seconds_ago > 0) {
		where.push_back(fmt::format("`at` < NOW(6) - INTERVAL {} SECOND", f.until_seconds_ago));
	}
	if (f.before_id) {
		where.push_back(fmt::format("`id` < {}", f.before_id));
	}
	std::string clause;
	for (const auto& w : where) {
		clause += (clause.empty() ? " WHERE " : " AND ") + w;
	}
	auto r = db.QueryDatabase(fmt::format(
		"SELECT {} FROM `{}`{} ORDER BY `id` DESC LIMIT {}", SelectExactColumns(), kTable, clause,
		std::clamp(f.limit, 1, 500)
	));
	if (!r.Success()) {
		if (error) {
			*error = r.ErrorMessage();
		}
		return false;
	}
	for (auto row : r) {
		rows.push_back(ReadExactRow(row));
	}
	return true;
}

} // namespace hs::audit
