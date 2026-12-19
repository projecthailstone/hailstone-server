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
#include "hs-control/auth/store.h"
#include "hs-control/auth/crypto.h"

#include "common/dbcore.h"
#include "common/database/engine_ddl.h"
#include "common/eqemu_logsys.h"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>

namespace hs::control::auth {

namespace {

std::string Lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
	return s;
}

} // namespace

// --- MemoryAuthStore ---

std::optional<Account> MemoryAuthStore::AccountByName(const std::string& name)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	for (auto& [id, a] : m_accounts) {
		if (Lower(a.name) == Lower(name)) {
			return a;
		}
	}
	return std::nullopt;
}

std::optional<Account> MemoryAuthStore::AccountById(uint32_t id)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	return it == m_accounts.end() ? std::nullopt : std::optional<Account>(it->second);
}

std::vector<Account> MemoryAuthStore::Accounts()
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	std::vector<Account> out;
	for (auto& [id, a] : m_accounts) {
		out.push_back(a);
	}
	return out;
}

int MemoryAuthStore::CountOwners(bool enabled_only)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	int n = 0;
	for (auto& [id, a] : m_accounts) {
		n += a.role == Role::Owner && (!enabled_only || !a.disabled);
	}
	return n;
}

std::optional<uint32_t> MemoryAuthStore::InsertAccount(const Account& account)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	if (AccountByName(account.name)) {
		return std::nullopt;
	}
	Account a     = account;
	a.id          = m_next_account++;
	m_accounts[a.id] = a;
	return a.id;
}

AccessResult MemoryAuthStore::SetAccess(uint32_t id, Role role, bool disabled, uint32_t grants)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end()) {
		return AccessResult::Missing;
	}
	auto& a = it->second;
	const bool was_owner = a.role == Role::Owner && !a.disabled;
	const bool is_owner  = role == Role::Owner && !disabled;
	if (was_owner && !is_owner && CountOwners(true) <= 1) {
		return AccessResult::LastOwner;
	}
	a.role     = role;
	a.disabled = disabled;
	a.grants   = grants;
	return AccessResult::Ok;
}

bool MemoryAuthStore::SetPassword(uint32_t id, const std::string& hash, int64_t at)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end()) {
		return false;
	}
	it->second.password_hash        = hash;
	it->second.must_change_password = false;
	it->second.password_changed_at  = at;
	return true;
}

bool MemoryAuthStore::ResetCredentials(uint32_t id, const std::string& temp_hash, int64_t at)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end()) {
		return false;
	}
	auto& a                = it->second;
	a.password_hash        = temp_hash;
	a.must_change_password = true;
	a.totp_secret.clear();
	a.totp_pending.clear();
	a.recovery_codes.clear();
	a.failed_logins       = 0;
	a.locked_until        = 0;
	a.password_changed_at = at;
	return true;
}

bool MemoryAuthStore::SetTotpPending(uint32_t id, const std::string& sealed)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end()) {
		return false;
	}
	it->second.totp_pending = sealed;
	return true;
}

bool MemoryAuthStore::ConfirmTotp(uint32_t id, const std::string& pending, int64_t step, const std::string& recovery_codes)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end() || pending.empty() || it->second.totp_pending != pending) {
		return false;
	}
	auto& a          = it->second;
	a.totp_secret    = a.totp_pending;
	a.totp_pending.clear();
	a.totp_last_step = std::max(a.totp_last_step, step);
	a.recovery_codes = recovery_codes;
	return true;
}

bool MemoryAuthStore::SwapRecoveryCodes(uint32_t id, const std::string& before, const std::string& after)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end() || it->second.recovery_codes != before) {
		return false;
	}
	it->second.recovery_codes = after;
	return true;
}

bool MemoryAuthStore::LoginSucceeded(uint32_t id, int64_t at)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end()) {
		return false;
	}
	it->second.failed_logins = 0;
	it->second.locked_until  = 0;
	it->second.last_login_at = at;
	return true;
}

int MemoryAuthStore::IncrementFailures(uint32_t id)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	return it == m_accounts.end() ? -1 : ++it->second.failed_logins;
}

bool MemoryAuthStore::SetLock(uint32_t id, int failed_logins, int64_t locked_until)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end()) {
		return false;
	}
	it->second.failed_logins = failed_logins;
	it->second.locked_until  = locked_until;
	return true;
}

bool MemoryAuthStore::AdvanceTotpStep(uint32_t id, int64_t step)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_accounts.find(id);
	if (it == m_accounts.end() || it->second.totp_last_step >= step) {
		return false;
	}
	it->second.totp_last_step = step;
	return true;
}

bool MemoryAuthStore::InsertSession(const Session& s)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	return m_sessions.emplace(s.token_hash, s).second;
}

std::optional<Session> MemoryAuthStore::SessionByHash(const std::string& hash)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_sessions.find(hash);
	return it == m_sessions.end() ? std::nullopt : std::optional<Session>(it->second);
}

bool MemoryAuthStore::TouchSession(const std::string& hash, int64_t now)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_sessions.find(hash);
	if (it == m_sessions.end()) {
		return false;
	}
	it->second.last_seen_at = now;
	return true;
}

bool MemoryAuthStore::DeleteSession(const std::string& hash)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	return m_sessions.erase(hash) > 0;
}

int MemoryAuthStore::DeleteSessionsOf(uint32_t admin_id, const std::string& except_hash)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	int n = 0;
	for (auto it = m_sessions.begin(); it != m_sessions.end();) {
		if (it->second.admin_id == admin_id && it->first != except_hash) {
			it = m_sessions.erase(it);
			++n;
		}
		else {
			++it;
		}
	}
	return n;
}

int MemoryAuthStore::DeleteExpiredSessions(int64_t now, int64_t idle_seconds)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	int n = 0;
	for (auto it = m_sessions.begin(); it != m_sessions.end();) {
		if (it->second.expires_at <= now || it->second.last_seen_at + idle_seconds <= now) {
			it = m_sessions.erase(it);
			++n;
		}
		else {
			++it;
		}
	}
	return n;
}

std::optional<uint32_t> MemoryAuthStore::InsertToken(const Token& t)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	Token copy = t;
	copy.id    = m_next_token++;
	m_tokens[copy.id] = copy;
	return copy.id;
}

std::optional<Token> MemoryAuthStore::TokenByHash(const std::string& hash)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	for (auto& [id, t] : m_tokens) {
		if (t.token_hash == hash) {
			return t;
		}
	}
	return std::nullopt;
}

std::optional<Token> MemoryAuthStore::TokenById(uint32_t id)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_tokens.find(id);
	return it == m_tokens.end() ? std::nullopt : std::optional<Token>(it->second);
}

std::vector<Token> MemoryAuthStore::TokensOf(uint32_t admin_id)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	std::vector<Token> out;
	for (auto& [id, t] : m_tokens) {
		if (t.admin_id == admin_id) {
			out.push_back(t);
		}
	}
	return out;
}

bool MemoryAuthStore::RevokeToken(uint32_t id, int64_t now)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_tokens.find(id);
	if (it == m_tokens.end() || it->second.revoked_at) {
		return false;
	}
	it->second.revoked_at = now;
	return true;
}

int MemoryAuthStore::RevokeTokensOf(uint32_t admin_id, int64_t now)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	int n = 0;
	for (auto& [id, t] : m_tokens) {
		if (t.admin_id == admin_id && !t.revoked_at) {
			t.revoked_at = now;
			++n;
		}
	}
	return n;
}

bool MemoryAuthStore::TouchToken(uint32_t id, int64_t now)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	auto it = m_tokens.find(id);
	if (it == m_tokens.end()) {
		return false;
	}
	it->second.last_used_at = now;
	return true;
}

bool MemoryAuthStore::WriteAudit(const hs::audit::Entry& entry)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	audit.push_back(entry);
	return true;
}

// --- SqlAuthStore ---

namespace {

std::string Q(DBcore& db, const std::string& s)
{
	return fmt::format("'{}'", db.Escape(s));
}

std::string BinOrNull(const std::string& bytes)
{
	return bytes.empty() ? std::string("NULL") : fmt::format("UNHEX('{}')", Hex(bytes));
}

std::string Time(int64_t t)
{
	return t ? fmt::format("FROM_UNIXTIME({})", t) : std::string("NULL");
}

int64_t I64(const char* v)
{
	return v ? std::stoll(v) : 0;
}

std::string S(const char* v)
{
	return v ? std::string(v) : std::string();
}

std::string FromHexCol(const char* v)
{
	if (!v) {
		return {};
	}
	auto bytes = Unhex(v);
	return bytes ? *bytes : std::string();
}

constexpr const char* kAccountColumns =
	"`id`, `name`, `password_hash`, `role`, HEX(`totp_secret`), HEX(`totp_pending`), `totp_last_step`, "
	"`recovery_codes`, `disabled`, `must_change_password`, `failed_logins`, UNIX_TIMESTAMP(`locked_until`), "
	"`grants`, UNIX_TIMESTAMP(`created_at`), `created_by`, UNIX_TIMESTAMP(`password_changed_at`), "
	"UNIX_TIMESTAMP(`last_login_at`)";

constexpr const char* kTokenColumns =
	"`id`, `admin_id`, `name`, HEX(`token_hash`), `role`, UNIX_TIMESTAMP(`created_at`), "
	"UNIX_TIMESTAMP(`last_used_at`), UNIX_TIMESTAMP(`expires_at`), UNIX_TIMESTAMP(`revoked_at`)";

// UNIX_TIMESTAMP of a DATETIME gives "123.000000" for fractional types; ours are whole seconds.
int64_t Ts(const char* v)
{
	return v ? static_cast<int64_t>(std::stod(v)) : 0;
}

} // namespace

bool SqlAuthStore::EnsureTables(DBcore& db, std::string& error)
{
	// the statements are in the engine DDL registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4)
	for (const char* name : {"hs_admin_accounts", "hs_admin_tokens", "hs_admin_sessions"}) {
		if (!hs::db::EnsureEngineDdl(db, name, &error)) {
			return false;
		}
	}
	return hs::audit::EnsureTable(db, &error);
}

std::vector<Account> SqlAuthStore::SelectAccounts(const std::string& where)
{
	std::vector<Account> out;
	auto r = m_db.QueryDatabase(fmt::format("SELECT {} FROM `hs_admin_accounts` {} ORDER BY `id`", kAccountColumns, where));
	if (!r.Success()) {
		return out;
	}
	for (auto row : r) {
		Account a;
		a.id                   = static_cast<uint32_t>(I64(row[0]));
		a.name                 = S(row[1]);
		a.password_hash        = S(row[2]);
		a.role                 = ParseRole(S(row[3])).value_or(Role::ReadOnly);
		a.totp_secret          = FromHexCol(row[4]);
		a.totp_pending         = FromHexCol(row[5]);
		a.totp_last_step       = I64(row[6]);
		a.recovery_codes       = S(row[7]);
		a.disabled             = I64(row[8]) != 0;
		a.must_change_password = I64(row[9]) != 0;
		a.failed_logins        = static_cast<int>(I64(row[10]));
		a.locked_until         = Ts(row[11]);
		a.grants               = ParseGrants(S(row[12]));
		a.created_at           = Ts(row[13]);
		a.created_by           = S(row[14]);
		a.password_changed_at  = Ts(row[15]);
		a.last_login_at        = Ts(row[16]);
		out.push_back(std::move(a));
	}
	return out;
}

std::optional<Account> SqlAuthStore::AccountByName(const std::string& name)
{
	auto v = SelectAccounts(fmt::format("WHERE `name` = {}", Q(m_db, name)));
	return v.empty() ? std::nullopt : std::optional<Account>(v.front());
}

std::optional<Account> SqlAuthStore::AccountById(uint32_t id)
{
	auto v = SelectAccounts(fmt::format("WHERE `id` = {}", id));
	return v.empty() ? std::nullopt : std::optional<Account>(v.front());
}

std::vector<Account> SqlAuthStore::Accounts()
{
	return SelectAccounts("");
}

int SqlAuthStore::CountOwners(bool enabled_only)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT COUNT(*) FROM `hs_admin_accounts` WHERE `role` = 'owner'{}", enabled_only ? " AND `disabled` = 0" : ""
	));
	if (!r.Success() || r.RowCount() == 0) {
		return -1;
	}
	auto row = r.begin();
	return static_cast<int>(I64(row[0]));
}

std::optional<uint32_t> SqlAuthStore::InsertAccount(const Account& a)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"INSERT INTO `hs_admin_accounts` (`name`, `password_hash`, `role`, `totp_secret`, `totp_pending`, "
		"`totp_last_step`, `recovery_codes`, `disabled`, `must_change_password`, `grants`, `created_at`, "
		"`created_by`, `password_changed_at`) VALUES ({}, {}, '{}', {}, {}, {}, {}, {}, {}, '{}', {}, {}, {})",
		Q(m_db, a.name), Q(m_db, a.password_hash), RoleName(a.role), BinOrNull(a.totp_secret),
		BinOrNull(a.totp_pending), a.totp_last_step, a.recovery_codes.empty() ? "NULL" : Q(m_db, a.recovery_codes),
		a.disabled ? 1 : 0, a.must_change_password ? 1 : 0, GrantsText(a.grants), Time(a.created_at),
		Q(m_db, a.created_by), Time(a.password_changed_at)
	));
	if (!r.Success()) {
		return std::nullopt;
	}
	return r.LastInsertedID();
}

AccessResult SqlAuthStore::SetAccess(uint32_t id, Role role, bool disabled, uint32_t grants)
{
	// One transaction: the enabled owners and the target are locked (FOR UPDATE) before the count, so a second
	// demotion running at the same time waits and then sees the first one's result.
	if (!m_db.QueryDatabase("START TRANSACTION").Success()) {
		return AccessResult::Error;
	}
	auto rollback = [&](AccessResult r) {
		m_db.QueryDatabase("ROLLBACK");
		return r;
	};
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT `id`, `role`, `disabled` FROM `hs_admin_accounts` WHERE (`role` = 'owner' AND `disabled` = 0) OR "
		"`id` = {} FOR UPDATE",
		id
	));
	if (!r.Success()) {
		return rollback(AccessResult::Error);
	}
	bool found = false, was_owner = false;
	int  other_owners = 0;
	for (auto row : r) {
		const auto row_id = static_cast<uint32_t>(I64(row[0]));
		const bool owner  = S(row[1]) == "owner" && I64(row[2]) == 0;
		if (row_id == id) {
			found     = true;
			was_owner = owner;
		}
		else if (owner) {
			++other_owners;
		}
	}
	if (!found) {
		return rollback(AccessResult::Missing);
	}
	const bool is_owner = role == Role::Owner && !disabled;
	if (was_owner && !is_owner && other_owners == 0) {
		return rollback(AccessResult::LastOwner);
	}
	auto u = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `role` = '{}', `disabled` = {}, `grants` = '{}' WHERE `id` = {}", RoleName(role),
		disabled ? 1 : 0, GrantsText(grants), id
	));
	if (!u.Success()) {
		return rollback(AccessResult::Error);
	}
	return m_db.QueryDatabase("COMMIT").Success() ? AccessResult::Ok : rollback(AccessResult::Error);
}

bool SqlAuthStore::SetPassword(uint32_t id, const std::string& hash, int64_t at)
{
	return m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `password_hash` = {}, `must_change_password` = 0, `password_changed_at` = {} "
		"WHERE `id` = {}",
		Q(m_db, hash), Time(at), id
	)).Success();
}

bool SqlAuthStore::ResetCredentials(uint32_t id, const std::string& temp_hash, int64_t at)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `password_hash` = {}, `must_change_password` = 1, `totp_secret` = NULL, "
		"`totp_pending` = NULL, `recovery_codes` = NULL, `failed_logins` = 0, `locked_until` = NULL, "
		"`password_changed_at` = {} WHERE `id` = {}",
		Q(m_db, temp_hash), Time(at), id
	));
	return r.Success() && r.RowsAffected() == 1;
}

bool SqlAuthStore::SetTotpPending(uint32_t id, const std::string& sealed)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `totp_pending` = {} WHERE `id` = {}", BinOrNull(sealed), id
	));
	return r.Success();
}

bool SqlAuthStore::ConfirmTotp(uint32_t id, const std::string& pending, int64_t step, const std::string& recovery_codes)
{
	if (pending.empty()) {
		return false;
	}
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `totp_secret` = `totp_pending`, `totp_pending` = NULL, "
		"`totp_last_step` = GREATEST(`totp_last_step`, {}), `recovery_codes` = {} WHERE `id` = {} AND "
		"`totp_pending` = UNHEX('{}')",
		step, recovery_codes.empty() ? "NULL" : Q(m_db, recovery_codes), id, Hex(pending)
	));
	return r.Success() && r.RowsAffected() == 1;
}

bool SqlAuthStore::SwapRecoveryCodes(uint32_t id, const std::string& before, const std::string& after)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `recovery_codes` = {} WHERE `id` = {} AND BINARY `recovery_codes` = {}",
		after.empty() ? "NULL" : Q(m_db, after), id, Q(m_db, before)
	));
	return r.Success() && r.RowsAffected() == 1;
}

bool SqlAuthStore::LoginSucceeded(uint32_t id, int64_t at)
{
	return m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `failed_logins` = 0, `locked_until` = NULL, `last_login_at` = {} WHERE `id` = {}",
		Time(at), id
	)).Success();
}

int SqlAuthStore::IncrementFailures(uint32_t id)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `failed_logins` = LAST_INSERT_ID(`failed_logins` + 1) WHERE `id` = {}", id
	));
	if (!r.Success() || r.RowsAffected() != 1) {
		return -1;
	}
	return static_cast<int>(r.LastInsertedID());
}

bool SqlAuthStore::SetLock(uint32_t id, int failed_logins, int64_t locked_until)
{
	return m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `failed_logins` = {}, `locked_until` = {} WHERE `id` = {}", failed_logins,
		Time(locked_until), id
	)).Success();
}

bool SqlAuthStore::AdvanceTotpStep(uint32_t id, int64_t step)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_accounts` SET `totp_last_step` = {} WHERE `id` = {} AND `totp_last_step` < {}", step, id, step
	));
	return r.Success() && r.RowsAffected() == 1;
}

bool SqlAuthStore::InsertSession(const Session& s)
{
	return m_db.QueryDatabase(fmt::format(
		"INSERT INTO `hs_admin_sessions` (`token_hash`, `admin_id`, `kind`, `created_at`, `last_seen_at`, "
		"`expires_at`, `user_agent`) VALUES (UNHEX('{}'), {}, '{}', {}, {}, {}, {})",
		Hex(s.token_hash), s.admin_id, s.kind == "cli" ? "cli" : "web", Time(s.created_at), Time(s.last_seen_at),
		Time(s.expires_at), Q(m_db, s.user_agent.substr(0, 255))
	)).Success();
}

std::optional<Session> SqlAuthStore::SessionByHash(const std::string& hash)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"SELECT HEX(`token_hash`), `admin_id`, `kind`, UNIX_TIMESTAMP(`created_at`), UNIX_TIMESTAMP(`last_seen_at`), "
		"UNIX_TIMESTAMP(`expires_at`), `user_agent` FROM `hs_admin_sessions` WHERE `token_hash` = UNHEX('{}')",
		Hex(hash)
	));
	if (!r.Success() || r.RowCount() == 0) {
		return std::nullopt;
	}
	auto    row = r.begin();
	Session s;
	s.token_hash   = FromHexCol(row[0]);
	s.admin_id     = static_cast<uint32_t>(I64(row[1]));
	s.kind         = S(row[2]);
	s.created_at   = Ts(row[3]);
	s.last_seen_at = Ts(row[4]);
	s.expires_at   = Ts(row[5]);
	s.user_agent   = S(row[6]);
	return s;
}

bool SqlAuthStore::TouchSession(const std::string& hash, int64_t now)
{
	return m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_sessions` SET `last_seen_at` = {} WHERE `token_hash` = UNHEX('{}')", Time(now), Hex(hash)
	)).Success();
}

bool SqlAuthStore::DeleteSession(const std::string& hash)
{
	return m_db.QueryDatabase(
		fmt::format("DELETE FROM `hs_admin_sessions` WHERE `token_hash` = UNHEX('{}')", Hex(hash))
	).Success();
}

int SqlAuthStore::DeleteSessionsOf(uint32_t admin_id, const std::string& except_hash)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"DELETE FROM `hs_admin_sessions` WHERE `admin_id` = {}{}", admin_id,
		except_hash.empty() ? std::string() : fmt::format(" AND `token_hash` <> UNHEX('{}')", Hex(except_hash))
	));
	return r.Success() ? static_cast<int>(r.RowsAffected()) : -1;
}

int SqlAuthStore::DeleteExpiredSessions(int64_t now, int64_t idle_seconds)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"DELETE FROM `hs_admin_sessions` WHERE `expires_at` <= {} OR `last_seen_at` <= {}", Time(now),
		Time(now - idle_seconds)
	));
	return r.Success() ? static_cast<int>(r.RowsAffected()) : -1;
}

std::vector<Token> SqlAuthStore::SelectTokens(const std::string& where)
{
	std::vector<Token> out;
	auto r = m_db.QueryDatabase(fmt::format("SELECT {} FROM `hs_admin_tokens` {} ORDER BY `id`", kTokenColumns, where));
	if (!r.Success()) {
		return out;
	}
	for (auto row : r) {
		Token t;
		t.id           = static_cast<uint32_t>(I64(row[0]));
		t.admin_id     = static_cast<uint32_t>(I64(row[1]));
		t.name         = S(row[2]);
		t.token_hash   = FromHexCol(row[3]);
		t.role         = ParseRole(S(row[4])).value_or(Role::ReadOnly);
		t.created_at   = Ts(row[5]);
		t.last_used_at = Ts(row[6]);
		t.expires_at   = Ts(row[7]);
		t.revoked_at   = Ts(row[8]);
		out.push_back(std::move(t));
	}
	return out;
}

std::optional<uint32_t> SqlAuthStore::InsertToken(const Token& t)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"INSERT INTO `hs_admin_tokens` (`admin_id`, `name`, `token_hash`, `role`, `created_at`, `expires_at`) VALUES "
		"({}, {}, UNHEX('{}'), '{}', {}, {})",
		t.admin_id, Q(m_db, t.name.substr(0, 64)), Hex(t.token_hash), RoleName(t.role), Time(t.created_at),
		Time(t.expires_at)
	));
	if (!r.Success()) {
		return std::nullopt;
	}
	return r.LastInsertedID();
}

std::optional<Token> SqlAuthStore::TokenByHash(const std::string& hash)
{
	auto v = SelectTokens(fmt::format("WHERE `token_hash` = UNHEX('{}')", Hex(hash)));
	return v.empty() ? std::nullopt : std::optional<Token>(v.front());
}

std::optional<Token> SqlAuthStore::TokenById(uint32_t id)
{
	auto v = SelectTokens(fmt::format("WHERE `id` = {}", id));
	return v.empty() ? std::nullopt : std::optional<Token>(v.front());
}

std::vector<Token> SqlAuthStore::TokensOf(uint32_t admin_id)
{
	return SelectTokens(fmt::format("WHERE `admin_id` = {}", admin_id));
}

bool SqlAuthStore::RevokeToken(uint32_t id, int64_t now)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_tokens` SET `revoked_at` = {} WHERE `id` = {} AND `revoked_at` IS NULL", Time(now), id
	));
	return r.Success() && r.RowsAffected() == 1;
}

int SqlAuthStore::RevokeTokensOf(uint32_t admin_id, int64_t now)
{
	auto r = m_db.QueryDatabase(fmt::format(
		"UPDATE `hs_admin_tokens` SET `revoked_at` = {} WHERE `admin_id` = {} AND `revoked_at` IS NULL", Time(now),
		admin_id
	));
	return r.Success() ? static_cast<int>(r.RowsAffected()) : -1;
}

bool SqlAuthStore::TouchToken(uint32_t id, int64_t now)
{
	return m_db.QueryDatabase(
		fmt::format("UPDATE `hs_admin_tokens` SET `last_used_at` = {} WHERE `id` = {}", Time(now), id)
	).Success();
}

bool SqlAuthStore::WriteAudit(const hs::audit::Entry& entry)
{
	std::string error;
	if (!hs::audit::Write(m_db, entry, &error)) {
		LogError("Audit write failed for [{}]: {}", entry.action, error);
		return false;
	}
	return true;
}

} // namespace hs::control::auth
