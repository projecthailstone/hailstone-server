#include "common/database/db_grants.h"

#include "common/database/db_roles.h"
#include "common/database/engine_ddl.h"
#include "common/dbcore.h"
#include "common/json/json.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace hs::db::grants {

namespace {

std::string QuoteName(std::string_view s)
{
	std::string out = "'";
	for (char c : s) {
		if (c == '\'' || c == '\\') {
			out += '\\';
		}
		out += c;
	}
	return out + "'";
}

std::string Lower(std::string_view s)
{
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
	return out;
}

std::string Upper(std::string_view s)
{
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::toupper(c); });
	return out;
}

// strips one pair of matching quotes ('x', `x`, "x")
std::string_view Unquote(std::string_view s)
{
	if (s.size() >= 2 && (s.front() == '\'' || s.front() == '`' || s.front() == '"') && s.back() == s.front()) {
		return s.substr(1, s.size() - 2);
	}
	return s;
}

// privileges that change or remove rows or the table itself
constexpr const char* kChanging[] = {"UPDATE", "DELETE", "DROP", "ALTER", "DELETE HISTORY", "INDEX", "TRIGGER",
	"REFERENCES"};

std::set<std::string> Effective(const Privileges& p, const std::string& table)
{
	std::set<std::string> out = p.global;
	out.insert(p.schema.begin(), p.schema.end());
	if (auto it = p.tables.find(table); it != p.tables.end()) {
		out.insert(it->second.begin(), it->second.end());
	}
	return out;
}

std::string Join(const std::vector<std::string>& v)
{
	std::string out;
	for (const auto& s : v) {
		out += (out.empty() ? "" : ", ") + s;
	}
	return out;
}

bool SealColumn(std::string_view name)
{
	return name == "seal_seq" || name == "hash";
}

// what of `changing` the user holds on hs_audit_log, at any level; columns other than the sealer's two count too.
// INSERT counts as well where it reaches the seal columns: a row inserted with its own seal_seq and hash would be a
// forged seal (or, with a wrong hash, a seal_seq the sealer can never take, which stops sealing for good). The game
// user may insert the other columns only; the sealer may not insert at all.
std::vector<std::string> AuditChanges(const Privileges& p, bool sealer)
{
	std::vector<std::string> out;
	const auto               audit = Effective(p, kAuditTable);
	for (const char* priv : kChanging) {
		if (audit.count(priv)) {
			out.push_back(priv);
		}
	}
	if (audit.count("INSERT")) {
		out.push_back(sealer ? "INSERT" : "INSERT (every column, seal_seq and hash included)");
	}
	const std::string prefix = std::string(kAuditTable) + ".";
	for (const auto& [col, privs] : p.columns) {
		if (col.rfind(prefix, 0) != 0) {
			continue;
		}
		const auto name = col.substr(prefix.size());
		if (privs.count("UPDATE") && !(sealer && SealColumn(name))) {
			out.push_back("UPDATE (" + name + ")");
		}
		if (privs.count("INSERT") && (sealer || SealColumn(name))) {
			out.push_back("INSERT (" + name + ")");
		}
	}
	return out;
}

} // namespace

std::string Account(std::string_view user, std::string_view host)
{
	return QuoteName(user) + "@" + QuoteName(host.empty() ? std::string_view("%") : host);
}

bool ParseAccount(std::string_view text, std::string* user, std::string* host)
{
	while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
	while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
	std::string_view u = text, h = "%";
	// the last @ outside quotes splits user and host
	char   quote = 0;
	size_t at    = std::string_view::npos;
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (quote) {
			if (c == quote) quote = 0;
		}
		else if (c == '\'' || c == '`' || c == '"') {
			quote = c;
		}
		else if (c == '@') {
			at = i;
		}
	}
	if (quote) {
		return false;
	}
	if (at != std::string_view::npos) {
		u = text.substr(0, at);
		h = text.substr(at + 1);
	}
	u = Unquote(u);
	h = Unquote(h);
	if (u.empty() || h.empty() || u.find_first_of("'\\") != std::string_view::npos ||
		h.find_first_of("'\\") != std::string_view::npos) {
		return false;
	}
	*user = std::string(u);
	*host = std::string(h);
	return true;
}

const std::vector<std::string>& AuditInsertColumns()
{
	// common/hs_audit.cpp Write() names exactly these; `id` is AUTO_INCREMENT, seal_seq and hash are the sealer's
	static const std::vector<std::string> cols = {"at", "source", "admin_id", "admin_name", "role", "request_id",
		"action", "result", "target_type", "target_key", "changeset_id", "content_version", "before", "after",
		"message"};
	return cols;
}

const std::vector<std::string>& ReservedLogsTables()
{
	// step5-plan.md 1.6: logs tables later step 5 slices add to kLogs (H5-6, S5-21, D5-14)
	static const std::vector<std::string> t = {"hs_process_events", "hs_zone_incidents", "hs_event_summaries"};
	return t;
}

std::vector<std::string> GameTables()
{
	std::set<std::string> out;
	for (const auto& t : RoleTables(Role::Logs)) {
		if (t != kAuditTable) {
			out.insert(t);
		}
	}
	for (const auto& t : ReservedLogsTables()) {
		out.insert(t);
	}
	return {out.begin(), out.end()};
}

std::vector<std::string> LogsGrantSql(
	std::string_view logs_schema, const std::vector<std::string>& game_accounts, std::string_view sealer_account
)
{
	std::vector<std::string> out;
	if (logs_schema.empty()) {
		return out;
	}
	const std::string schema = fmt::format("`{}`", logs_schema);
	const std::string audit  = fmt::format("{}.`{}`", schema, kAuditTable);

	// 1. the privileged creation: the registry's statement with the table qualified
	std::string       create = EngineDdlSql(kAuditTable);
	const std::string bare   = fmt::format("CREATE TABLE IF NOT EXISTS `{}`", kAuditTable);
	if (create.rfind(bare, 0) == 0) {
		create = fmt::format("CREATE TABLE IF NOT EXISTS {}", audit) + create.substr(bare.size());
		out.push_back(create + ";");
	}

	// 2. the game accounts
	for (const auto& account : game_accounts) {
		out.push_back(fmt::format("GRANT CREATE ON {}.* TO {};", schema, account));
		out.push_back(fmt::format("REVOKE ALL PRIVILEGES ON {}.* FROM {};", schema, account));
		out.push_back(fmt::format("GRANT CREATE ON {}.* TO {};", schema, account));
		for (const auto& t : GameTables()) {
			out.push_back(fmt::format("GRANT ALL PRIVILEGES ON {}.`{}` TO {};", schema, t, account));
		}
		out.push_back(fmt::format("GRANT SELECT ON {} TO {};", audit, account));
		out.push_back(fmt::format("REVOKE ALL PRIVILEGES ON {} FROM {};", audit, account));
		std::string cols;
		for (const auto& c : AuditInsertColumns()) {
			cols += fmt::format("{}`{}`", cols.empty() ? "" : ", ", c);
		}
		out.push_back(fmt::format("GRANT SELECT, INSERT ({}) ON {} TO {};", cols, audit, account));
	}

	// 3. the sealer
	if (!sealer_account.empty()) {
		out.push_back(fmt::format("GRANT SELECT ON {} TO {};", audit, sealer_account));
		out.push_back(fmt::format("REVOKE ALL PRIVILEGES ON {} FROM {};", audit, sealer_account));
		out.push_back(fmt::format("GRANT SELECT, UPDATE (`seal_seq`, `hash`) ON {} TO {};", audit, sealer_account));
	}
	return out;
}

CheckResult CheckGame(const Privileges& p)
{
	CheckResult r;
	const auto  changes = AuditChanges(p, false);
	r.audit_protected   = changes.empty();
	if (!changes.empty()) {
		r.problems.push_back(fmt::format(
			"{} is not append-only for this user: it holds {} on it (directly, on the schema or globally)", kAuditTable,
			Join(changes)
		));
	}
	const auto audit = Effective(p, kAuditTable);
	if (!audit.count("SELECT")) {
		r.problems.push_back(fmt::format("{} lacks SELECT", kAuditTable));
	}
	if (!audit.count("INSERT")) {
		std::vector<std::string> missing;
		for (const auto& c : AuditInsertColumns()) {
			const auto it = p.columns.find(fmt::format("{}.{}", kAuditTable, c));
			if (it == p.columns.end() || !it->second.count("INSERT")) {
				missing.push_back(c);
			}
		}
		if (!missing.empty()) {
			r.problems.push_back(fmt::format("{} lacks INSERT ({})", kAuditTable, Join(missing)));
		}
	}
	if (!p.global.count("CREATE") && !p.schema.count("CREATE")) {
		r.problems.push_back("no CREATE on the logs schema (engine tables and new logs tables cannot be made)");
	}
	std::set<std::string> logs;
	for (const auto& t : RoleTables(Role::Logs)) {
		logs.insert(t);
	}
	auto need_dml = [&](const std::string& t, const char* why) {
		const auto            have = Effective(p, t);
		std::vector<std::string> missing;
		for (const char* need : {"SELECT", "INSERT", "UPDATE", "DELETE"}) {
			if (!have.count(need)) {
				missing.push_back(need);
			}
		}
		if (!missing.empty()) {
			r.problems.push_back(fmt::format("{} ({}) lacks {}", t, why, Join(missing)));
			r.missing_tables.push_back(t);
		}
	};
	for (const auto& t : GameTables()) {
		need_dml(t, "kLogs");
	}
	for (const auto& t : p.existing) {
		if (!logs.count(t)) {
			need_dml(t, "in the logs schema, not in kLogs");
		}
	}
	return r;
}

CheckResult CheckSealer(const Privileges& p)
{
	CheckResult r;
	const auto  changes = AuditChanges(p, true);
	r.audit_protected   = changes.empty();
	if (!changes.empty()) {
		r.problems.push_back(fmt::format("the sealer holds {} on {}", Join(changes), kAuditTable));
	}
	if (!Effective(p, kAuditTable).count("SELECT")) {
		r.problems.push_back(fmt::format("the sealer lacks SELECT on {}", kAuditTable));
	}
	for (const char* col : {"seal_seq", "hash"}) {
		const auto it = p.columns.find(fmt::format("{}.{}", kAuditTable, col));
		if (it == p.columns.end() || !it->second.count("UPDATE")) {
			r.problems.push_back(fmt::format("the sealer lacks UPDATE ({}) on {}", col, kAuditTable));
		}
	}
	return r;
}

bool ParseSealerCredentials(const std::string& json_text, SealerCredentials* out, std::string* error)
{
	auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};
	nlohmann::json j = nlohmann::json::parse(json_text, nullptr, false);
	if (j.is_discarded() || !j.is_object()) {
		return fail("not a JSON object");
	}
	SealerCredentials c;
	for (const char* key : {"user", "password"}) {
		if (!j.contains(key) || !j[key].is_string() || j[key].get<std::string>().empty()) {
			return fail(fmt::format("\"{}\" must be a non-empty string", key));
		}
	}
	c.user     = j["user"].get<std::string>();
	c.password = j["password"].get<std::string>();
	*out       = std::move(c);
	return true;
}

bool LoadSealerCredentials(const std::string& path, SealerCredentials* out, std::string* error)
{
	if (error) {
		error->clear();
	}
	std::error_code ec;
	if (!std::filesystem::exists(path, ec)) {
		return false;
	}
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		if (error) {
			*error = fmt::format("[{}] cannot be read", path);
		}
		return false;
	}
	std::stringstream ss;
	ss << in.rdbuf();
	std::string why;
	if (!ParseSealerCredentials(ss.str(), out, &why)) {
		if (error) {
			*error = fmt::format("[{}]: {}", path, why);
		}
		return false;
	}
	return true;
}

bool ReadPrivileges(DBcore& db, std::string_view logs_schema, Privileges* out, std::string* error)
{
	*out = Privileges{};
	// GRANTEE is 'user'@'host'; CURRENT_USER() is user@host
	const std::string me =
		"CONCAT('''', SUBSTRING_INDEX(CURRENT_USER(), '@', 1), '''@''', SUBSTRING_INDEX(CURRENT_USER(), '@', -1), "
		"'''')";
	const std::string schema = db.Escape(std::string(logs_schema));
	auto fail = [&](const std::string& why) {
		if (error) {
			*error = why;
		}
		return false;
	};

	auto g = db.QueryDatabase(fmt::format(
		"SELECT PRIVILEGE_TYPE FROM information_schema.USER_PRIVILEGES WHERE GRANTEE = {}", me));
	if (!g.Success()) {
		return fail(g.ErrorMessage());
	}
	for (auto row : g) {
		if (row[0] && Upper(row[0]) != "USAGE") {
			out->global.insert(Upper(row[0]));
		}
	}
	auto s = db.QueryDatabase(fmt::format(
		"SELECT PRIVILEGE_TYPE FROM information_schema.SCHEMA_PRIVILEGES WHERE GRANTEE = {} AND TABLE_SCHEMA = '{}'",
		me, schema));
	if (!s.Success()) {
		return fail(s.ErrorMessage());
	}
	for (auto row : s) {
		if (row[0]) {
			out->schema.insert(Upper(row[0]));
		}
	}
	auto t = db.QueryDatabase(fmt::format(
		"SELECT TABLE_NAME, PRIVILEGE_TYPE FROM information_schema.TABLE_PRIVILEGES WHERE GRANTEE = {} AND "
		"TABLE_SCHEMA = '{}'",
		me, schema));
	if (!t.Success()) {
		return fail(t.ErrorMessage());
	}
	for (auto row : t) {
		if (row[0] && row[1]) {
			out->tables[Lower(row[0])].insert(Upper(row[1]));
		}
	}
	auto c = db.QueryDatabase(fmt::format(
		"SELECT TABLE_NAME, COLUMN_NAME, PRIVILEGE_TYPE FROM information_schema.COLUMN_PRIVILEGES WHERE GRANTEE = {} "
		"AND TABLE_SCHEMA = '{}'",
		me, schema));
	if (!c.Success()) {
		return fail(c.ErrorMessage());
	}
	for (auto row : c) {
		if (row[0] && row[1] && row[2]) {
			out->columns[Lower(row[0]) + "." + Lower(row[1])].insert(Upper(row[2]));
		}
	}
	auto e = db.QueryDatabase(fmt::format(
		"SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = '{}'", schema));
	if (!e.Success()) {
		return fail(e.ErrorMessage());
	}
	for (auto row : e) {
		if (row[0]) {
			out->existing.insert(Lower(row[0]));
		}
	}
	return true;
}

} // namespace hs::db::grants
