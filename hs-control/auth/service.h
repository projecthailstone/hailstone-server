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

// Accounts, login, sessions and API tokens (docs/server/management.md, "Admin accounts and auth"). The rules
// live here, synchronous and with an injectable clock; the API (hs-control/api/auth.cpp, admins.cpp) runs them on
// workers, each with its own AuthStore. Argon2id checks are the caller's (on the password pool), so a login is:
//
//   BeginLogin (worker) -> VerifyPassword (password pool) -> FinishLogin (worker) -> {"stage": "totp", ticket}
//   CompleteTotp (worker) -> session token
//
// Login and WebSocket tickets are kept in memory (they live 2 minutes and 30 seconds); sessions in
// hs_admin_sessions; tokens in hs_admin_tokens. Thread safe: the ticket books have their own lock and everything
// else goes through the store given to each call.

#include "hs-control/auth/crypto.h"
#include "hs-control/auth/roles.h"
#include "hs-control/auth/store.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace hs::control::auth {

struct AuthLimits {
	int64_t session_idle_seconds = 30 * 60;
	int64_t session_max_seconds  = 12 * 3600;
	int64_t login_ticket_seconds = 120;
	int     ticket_tries         = 5;   // codes per login ticket
	int64_t ws_ticket_seconds    = 30;
	int     slow_after           = 5;   // failures before every further try waits
	int64_t slow_seconds         = 30;
	int     lock_after           = 10;  // failures before the account is locked
	int64_t lock_seconds         = 15 * 60;
	int64_t touch_every_seconds  = 30;  // last_seen_at / last_used_at are written at most this often
};

// Who made the request.
struct Caller {
	uint32_t    admin_id = 0;
	std::string name;
	Role        role  = Role::ReadOnly; // effective (the lower of the token's and the admin's)
	Permissions perms = 0;
	bool        via_token = false;
	uint32_t    token_id  = 0;
	std::string session_hash;     // sessions only
	std::string token_hash;       // API tokens only (the WebSocket's re-check, Revalidate)
	std::string kind = "web";     // web, cli (sessions) or token
	bool        must_change_password = false;

	// The audit's source: a GUI session is "web", hsctl and tokens "cli".
	std::string AuditSource() const { return kind == "ingame" ? "ingame" : kind == "web" ? "web" : "cli"; }
	// The rate limit and WebSocket key.
	std::string Key() const;
};

struct RequestInfo {
	std::string request_id;
	std::string source = "web"; // the audit source for requests made before a session exists
	std::string user_agent;
	std::string remote_ip;
};

// The answer to an action: status 0 means success; otherwise an HTTP status, an error code and a message.
struct Outcome {
	int         status = 0;
	std::string error;
	std::string message;
	bool        ok() const { return status == 0; }
	static Outcome Fail(int status, std::string error, std::string message)
	{
		return Outcome{status, std::move(error), std::move(message)};
	}
};

// "30d", "12h", "45m", "90s" or a plain number of seconds; nullopt when malformed or not positive.
std::optional<int64_t> ParseDuration(const std::string& text);

// 1 to 64 of A-Z a-z 0-9 _ . - (account and token names).
bool ValidName(const std::string& name);

class AuthService {
public:
	using Clock = std::function<int64_t()>;

	AuthService(const SecretKey& key, AuthLimits limits = AuthLimits(), Clock clock = nullptr);

	int64_t           Now() const { return m_clock(); }
	const AuthLimits& Limits() const { return m_limits; }

	// --- Login ---
	struct LoginStart {
		uint32_t    account_id = 0; // 0: unknown name (the dummy hash is checked)
		std::string name;
		std::string verify_hash;
		bool        refused = false; // disabled or locked: the check runs, the answer is the same as a wrong password
		std::string refused_why;
	};
	LoginStart BeginLogin(AuthStore& store, const std::string& name);

	struct LoginResult {
		Outcome     outcome;
		std::string stage;  // "totp", or "enroll" when the account has no TOTP yet
		std::string ticket;
		std::string otpauth; // enroll only
		std::string secret;  // enroll only, base32
	};
	// `kind` is the session kind the login asks for (web or cli).
	LoginResult FinishLogin(
		AuthStore& store, const LoginStart& start, bool password_ok, const std::string& kind, const RequestInfo& info
	);

	struct TotpResult {
		Outcome                  outcome;
		std::string              token;
		int64_t                  expires = 0;
		Caller                   caller;
		std::vector<std::string> recovery_codes; // after an enrollment: shown once
		bool                     ticket_void = false;
	};
	// A 6-digit code, or a recovery code (not while enrolling).
	TotpResult CompleteTotp(AuthStore& store, const std::string& ticket, const std::string& code, const RequestInfo& info);

	// --- Every request ---
	// The bearer token: a session token, or an API token ("hst_..."). nullopt (with `why`) when unknown, expired,
	// revoked or its admin is disabled.
	std::optional<Caller> Authenticate(AuthStore& store, const std::string& bearer, std::string* why = nullptr);
	void Logout(AuthStore& store, const Caller& caller, const RequestInfo& info);

	// The caller again, as its session or token stands now (role, permissions), without touching last_seen_at or
	// last_used_at: an open WebSocket is not activity. nullopt when the session or token ended (logout, expiry,
	// revoked, the account disabled). The WebSocket re-checks its caller with it (slice M7).
	std::optional<Caller> Revalidate(AuthStore& store, const Caller& caller, std::string* why = nullptr);

	// WebSocket tickets: random, valid for 30 s, usable once, bound to the caller's session or token. The ticket
	// carries the caller as it was when issued; the socket re-checks it with Revalidate (at once when it opens, then
	// every 15 s). Logout drops the session's or token's unused tickets (DropWsTickets, by Caller::Key()).
	std::string           IssueWsTicket(const Caller& caller);
	std::optional<Caller> UseWsTicket(const std::string& ticket);
	void                  DropWsTickets(const std::string& key);
	size_t                WsTicketCount(); // for tests

	// --- The caller's own account ---
	// After the old password was checked (on the password pool) and the new one hashed. Ends the other sessions.
	Outcome ChangePassword(
		AuthStore& store, const Caller& caller, bool old_ok, const std::string& new_hash, const RequestInfo& info
	);
	struct Enrollment {
		Outcome     outcome;
		std::string secret; // base32
		std::string otpauth;
	};
	// A new secret, kept in totp_pending; the old one stays until the new one is confirmed.
	Enrollment StartEnroll(AuthStore& store, const Caller& caller, const RequestInfo& info);
	struct Confirmed {
		Outcome                  outcome;
		std::vector<std::string> recovery_codes;
	};
	Confirmed ConfirmEnroll(AuthStore& store, const Caller& caller, const std::string& code, const RequestInfo& info);

	// --- Admin accounts (admins.manage) ---
	struct Created {
		Outcome  outcome;
		uint32_t id = 0;
	};
	// A new account with a temporary password (hashed by the caller), which must be changed and TOTP enrolled at
	// the first login.
	Created CreateAccount(
		AuthStore& store, const Caller& actor, const std::string& name, Role role, const std::string& temp_hash,
		const RequestInfo& info
	);
	struct AccountChange {
		std::optional<Role>     role;
		std::optional<bool>     disabled;
		std::optional<uint32_t> grants;
	};
	Outcome ChangeAccount(
		AuthStore& store, const Caller& actor, uint32_t id, const AccountChange& change, const RequestInfo& info
	);
	// A new temporary password; TOTP enrollment again at the next login; the account's sessions end and its API
	// tokens are revoked. (Disabling ends the sessions and revokes the tokens too.)
	Outcome ResetAccount(
		AuthStore& store, const Caller& actor, uint32_t id, const std::string& temp_hash, const RequestInfo& info
	);
	// Whether `actor` may reset or change `id` (checked before hashing a temporary password).
	// Refused to API tokens (they could make a login that outlives them). The account read goes to `target`.
	Outcome MayManage(AuthStore& store, const Caller& actor, uint32_t id, Account* target = nullptr);

	// hs-control admin:create-owner: only while no owner exists. TOTP is enrolled at once.
	struct Bootstrap {
		Outcome                  outcome;
		uint32_t                 id = 0;
		std::string              secret; // base32
		std::string              otpauth;
		std::vector<std::string> recovery_codes;
	};
	Bootstrap CreateOwner(AuthStore& store, const std::string& name, const std::string& password_hash);

	// --- API tokens ---
	struct NewToken {
		Outcome     outcome;
		std::string token; // shown once
		Token       row;
	};
	// `role` defaults to the account's. A token cannot be made with another token (only from a login session) or
	// from hs-control admin:token (`source` "cli-local", `actor` built from the account).
	NewToken CreateToken(
		AuthStore& store, const Caller& actor, const std::string& name, std::optional<Role> role,
		int64_t expires_seconds, const RequestInfo& info
	);
	// The caller's own token, or (admins.manage) a token of an account the caller may manage.
	Outcome RevokeToken(AuthStore& store, const Caller& actor, uint32_t id, const RequestInfo& info);
	struct TokenList {
		Outcome            outcome;
		std::vector<Token> items;
	};
	// The caller's tokens, or (admins.manage) those of account `of` when the caller may manage it.
	TokenList ListTokens(AuthStore& store, const Caller& actor, std::optional<uint32_t> of);

	// A Caller for an account, as a session of it would be (hs-control admin:token).
	static Caller CallerFor(const Account& account, const std::string& kind);

	// The audit helper every action uses.
	static void Audit(
		AuthStore& store, const RequestInfo& info, const std::string& source, std::optional<uint32_t> admin_id,
		const std::string& admin_name, const std::string& role, const std::string& action, const std::string& result,
		const std::string& target_type, const std::string& target_key, const std::string& message
	);

	size_t LoginTicketCount();

private:
	// One more failure: from `slow_after` on every try waits `slow_seconds`; at `lock_after` the account is locked
	// for `lock_seconds` and the count starts again.
	void RecordFailure(AuthStore& store, uint32_t account_id);
	std::string NewSecretSealed(std::string& plain);
	static Outcome TokenRefused();

	struct LoginTicket {
		uint32_t    account_id = 0;
		int64_t     expires    = 0;
		int         tries      = 0;
		bool        enroll     = false;
		std::string kind;
	};
	struct WsTicket {
		Caller  caller;
		int64_t expires = 0;
	};
	// Authenticate's work on a credential's hash. `touch`: write last_seen_at / last_used_at when due.
	std::optional<Caller> FromHash(AuthStore& store, const std::string& hash, bool token, bool touch, std::string* why);

	SecretKey  m_key;
	AuthLimits m_limits;
	Clock      m_clock;

	std::mutex                         m_tickets_mutex;
	std::map<std::string, LoginTicket> m_login_tickets;
	std::map<std::string, WsTicket>    m_ws_tickets;
};

} // namespace hs::control::auth
