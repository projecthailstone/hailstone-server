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

// Where accounts, sessions, tokens and audit rows are kept (docs/server/management.md, "Tables"):
//   hs_admin_accounts, hs_admin_tokens   player DB
//   hs_admin_sessions                     runtime DB (hs::db::kRuntime; losing it logs everyone out)
//   hs_audit_log                          logs DB (common/hs_audit)
// The SQL store runs on one worker's own connection. The memory store is the unit tests' and has the same rules.
// Times are unix seconds (0 = none).

#include "common/hs_audit.h"
#include "hs-control/auth/roles.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

class DBcore;

namespace hs::control::auth {

struct Account {
	uint32_t    id = 0;
	std::string name;
	std::string password_hash;
	Role        role = Role::ReadOnly;
	std::string totp_secret;  // sealed; empty until enrolled
	std::string totp_pending; // sealed; a secret being enrolled
	int64_t     totp_last_step = 0;
	std::string recovery_codes; // JSON array of SHA-256 hex
	bool        disabled             = false;
	bool        must_change_password = false;
	int         failed_logins        = 0;
	int64_t     locked_until         = 0;
	uint32_t    grants               = 0;
	int64_t     created_at           = 0;
	std::string created_by;
	int64_t     password_changed_at = 0;
	int64_t     last_login_at       = 0;
};

struct Session {
	std::string token_hash; // SHA-256 of the bearer token, 32 raw bytes
	uint32_t    admin_id = 0;
	std::string kind     = "web"; // web or cli
	int64_t     created_at   = 0;
	int64_t     last_seen_at = 0;
	int64_t     expires_at   = 0;
	std::string user_agent;
};

struct Token {
	uint32_t    id       = 0;
	uint32_t    admin_id = 0;
	std::string name;
	std::string token_hash;
	Role        role         = Role::ReadOnly;
	int64_t     created_at   = 0;
	int64_t     last_used_at = 0;
	int64_t     expires_at   = 0;
	int64_t     revoked_at   = 0;
};

enum class AccessResult { Ok, LastOwner, Missing, Error };

class AuthStore {
public:
	virtual ~AuthStore() = default;

	virtual std::optional<Account> AccountByName(const std::string& name)  = 0; // case-insensitive
	virtual std::optional<Account> AccountById(uint32_t id)                 = 0;
	virtual std::vector<Account>   Accounts()                               = 0;
	virtual int                    CountOwners(bool enabled_only)           = 0;
	virtual std::optional<uint32_t> InsertAccount(const Account& account)  = 0; // nullopt: the name exists, or an error
	// Each write below changes only its own columns, so a write never puts back a stale copy of the lockout
	// counters, the last TOTP step or another admin's change made in between.
	// role, disabled and grants. LastOwner (nothing written) when the account is an enabled owner, the change makes
	// it not one, and no other enabled owner exists: checked and written atomically (two owners demoting each
	// other at once leave one).
	virtual AccessResult SetAccess(uint32_t id, Role role, bool disabled, uint32_t grants) = 0;
	// password_hash, must_change_password = false, password_changed_at.
	virtual bool SetPassword(uint32_t id, const std::string& hash, int64_t at) = 0;
	// An admin's reset: a temporary password (must be changed), no TOTP secret, pending secret or recovery codes,
	// failed_logins 0, no lock.
	virtual bool ResetCredentials(uint32_t id, const std::string& temp_hash, int64_t at) = 0;
	virtual bool SetTotpPending(uint32_t id, const std::string& sealed) = 0;
	// totp_secret = the pending secret, pending cleared, the recovery codes replaced, totp_last_step raised to
	// `step` (never lowered). Only while the pending secret still is `pending` (one confirmation wins a race).
	virtual bool ConfirmTotp(uint32_t id, const std::string& pending, int64_t step, const std::string& recovery_codes) = 0;
	// recovery_codes = `after` only while it still is `before` (a recovery code is used once, even by two racing
	// requests).
	virtual bool SwapRecoveryCodes(uint32_t id, const std::string& before, const std::string& after) = 0;
	// failed_logins 0, no lock, last_login_at.
	virtual bool LoginSucceeded(uint32_t id, int64_t at) = 0;
	// failed_logins + 1, atomically; the new count (-1 on an error).
	virtual int IncrementFailures(uint32_t id) = 0;
	virtual bool SetLock(uint32_t id, int failed_logins, int64_t locked_until) = 0;
	// totp_last_step = step only when it is below `step` (a code is accepted once, even by two racing requests).
	virtual bool AdvanceTotpStep(uint32_t id, int64_t step) = 0;

	virtual bool                   InsertSession(const Session& s)                                   = 0;
	virtual std::optional<Session> SessionByHash(const std::string& hash)                            = 0;
	virtual bool                   TouchSession(const std::string& hash, int64_t now)                = 0;
	virtual bool                   DeleteSession(const std::string& hash)                            = 0;
	virtual int                    DeleteSessionsOf(uint32_t admin_id, const std::string& except_hash) = 0;
	virtual int                    DeleteExpiredSessions(int64_t now, int64_t idle_seconds)          = 0;

	virtual std::optional<uint32_t> InsertToken(const Token& t)               = 0;
	virtual std::optional<Token>    TokenByHash(const std::string& hash)      = 0;
	virtual std::optional<Token>    TokenById(uint32_t id)                    = 0;
	virtual std::vector<Token>      TokensOf(uint32_t admin_id)               = 0;
	virtual bool                    RevokeToken(uint32_t id, int64_t now)     = 0;
	// Revokes every live token of an account; how many (-1 on an error).
	virtual int                     RevokeTokensOf(uint32_t admin_id, int64_t now) = 0;
	virtual bool                    TouchToken(uint32_t id, int64_t now)      = 0;

	virtual bool WriteAudit(const hs::audit::Entry& entry) = 0;
};

class MemoryAuthStore : public AuthStore {
public:
	std::optional<Account>  AccountByName(const std::string& name) override;
	std::optional<Account>  AccountById(uint32_t id) override;
	std::vector<Account>    Accounts() override;
	int                     CountOwners(bool enabled_only) override;
	std::optional<uint32_t> InsertAccount(const Account& account) override;
	AccessResult            SetAccess(uint32_t id, Role role, bool disabled, uint32_t grants) override;
	bool                    SetPassword(uint32_t id, const std::string& hash, int64_t at) override;
	bool                    ResetCredentials(uint32_t id, const std::string& temp_hash, int64_t at) override;
	bool                    SetTotpPending(uint32_t id, const std::string& sealed) override;
	bool ConfirmTotp(uint32_t id, const std::string& pending, int64_t step, const std::string& recovery_codes) override;
	bool SwapRecoveryCodes(uint32_t id, const std::string& before, const std::string& after) override;
	bool LoginSucceeded(uint32_t id, int64_t at) override;
	int                     IncrementFailures(uint32_t id) override;
	bool                    SetLock(uint32_t id, int failed_logins, int64_t locked_until) override;
	bool                    AdvanceTotpStep(uint32_t id, int64_t step) override;

	bool                   InsertSession(const Session& s) override;
	std::optional<Session> SessionByHash(const std::string& hash) override;
	bool                   TouchSession(const std::string& hash, int64_t now) override;
	bool                   DeleteSession(const std::string& hash) override;
	int                    DeleteSessionsOf(uint32_t admin_id, const std::string& except_hash) override;
	int                    DeleteExpiredSessions(int64_t now, int64_t idle_seconds) override;

	std::optional<uint32_t> InsertToken(const Token& t) override;
	std::optional<Token>    TokenByHash(const std::string& hash) override;
	std::optional<Token>    TokenById(uint32_t id) override;
	std::vector<Token>      TokensOf(uint32_t admin_id) override;
	bool                    RevokeToken(uint32_t id, int64_t now) override;
	int                     RevokeTokensOf(uint32_t admin_id, int64_t now) override;
	bool                    TouchToken(uint32_t id, int64_t now) override;

	bool WriteAudit(const hs::audit::Entry& entry) override;

	// For the tests.
	std::vector<hs::audit::Entry> audit;
	size_t                        SessionCount() const { return m_sessions.size(); }

private:
	std::recursive_mutex           m_mutex;
	std::map<uint32_t, Account>    m_accounts;
	std::map<std::string, Session> m_sessions;
	std::map<uint32_t, Token>      m_tokens;
	uint32_t                       m_next_account = 1;
	uint32_t                       m_next_token   = 1;
};

class SqlAuthStore : public AuthStore {
public:
	explicit SqlAuthStore(DBcore& db) : m_db(db) {}

	// Creates the three tables (and hs_audit_log) when missing. DDL, so never inside a transaction.
	static bool EnsureTables(DBcore& db, std::string& error);

	std::optional<Account>  AccountByName(const std::string& name) override;
	std::optional<Account>  AccountById(uint32_t id) override;
	std::vector<Account>    Accounts() override;
	int                     CountOwners(bool enabled_only) override;
	std::optional<uint32_t> InsertAccount(const Account& account) override;
	AccessResult            SetAccess(uint32_t id, Role role, bool disabled, uint32_t grants) override;
	bool                    SetPassword(uint32_t id, const std::string& hash, int64_t at) override;
	bool                    ResetCredentials(uint32_t id, const std::string& temp_hash, int64_t at) override;
	bool                    SetTotpPending(uint32_t id, const std::string& sealed) override;
	bool ConfirmTotp(uint32_t id, const std::string& pending, int64_t step, const std::string& recovery_codes) override;
	bool SwapRecoveryCodes(uint32_t id, const std::string& before, const std::string& after) override;
	bool LoginSucceeded(uint32_t id, int64_t at) override;
	int                     IncrementFailures(uint32_t id) override;
	bool                    SetLock(uint32_t id, int failed_logins, int64_t locked_until) override;
	bool                    AdvanceTotpStep(uint32_t id, int64_t step) override;

	bool                   InsertSession(const Session& s) override;
	std::optional<Session> SessionByHash(const std::string& hash) override;
	bool                   TouchSession(const std::string& hash, int64_t now) override;
	bool                   DeleteSession(const std::string& hash) override;
	int                    DeleteSessionsOf(uint32_t admin_id, const std::string& except_hash) override;
	int                    DeleteExpiredSessions(int64_t now, int64_t idle_seconds) override;

	std::optional<uint32_t> InsertToken(const Token& t) override;
	std::optional<Token>    TokenByHash(const std::string& hash) override;
	std::optional<Token>    TokenById(uint32_t id) override;
	std::vector<Token>      TokensOf(uint32_t admin_id) override;
	bool                    RevokeToken(uint32_t id, int64_t now) override;
	int                     RevokeTokensOf(uint32_t admin_id, int64_t now) override;
	bool                    TouchToken(uint32_t id, int64_t now) override;

	bool WriteAudit(const hs::audit::Entry& entry) override;

	DBcore& Db() { return m_db; }

private:
	std::vector<Account> SelectAccounts(const std::string& where);
	std::vector<Token>   SelectTokens(const std::string& where);

	DBcore& m_db;
};

} // namespace hs::control::auth
