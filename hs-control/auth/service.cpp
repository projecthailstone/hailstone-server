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
#include "hs-control/auth/service.h"
#include "hs-control/auth/password.h"
#include "hs-control/auth/totp.h"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>
#include <chrono>

namespace hs::control::auth {

namespace {

constexpr const char* kIssuer = "hailstone-server";
constexpr const char* kLoginFailed = "wrong name or password (after repeated failures, wait and try again)";

std::string TargetKeyId(uint32_t id)
{
	return fmt::format("{{\"id\":{}}}", id);
}

void PruneExpired(auto& book, int64_t now)
{
	for (auto it = book.begin(); it != book.end();) {
		it = it->second.expires <= now ? book.erase(it) : std::next(it);
	}
}

} // namespace

std::string Caller::Key() const
{
	return via_token ? fmt::format("t:{}", token_id) : "s:" + Hex(session_hash);
}

std::optional<int64_t> ParseDuration(const std::string& text)
{
	if (text.empty() || text.size() > 12) {
		return std::nullopt;
	}
	int64_t mult = 1;
	std::string digits = text;
	switch (text.back()) {
		case 'd': mult = 86400; digits.pop_back(); break;
		case 'h': mult = 3600; digits.pop_back(); break;
		case 'm': mult = 60; digits.pop_back(); break;
		case 's': digits.pop_back(); break;
		default: break;
	}
	if (digits.empty()) {
		return std::nullopt;
	}
	int64_t n = 0;
	for (char c : digits) {
		if (c < '0' || c > '9') {
			return std::nullopt;
		}
		n = n * 10 + (c - '0');
	}
	if (n <= 0) {
		return std::nullopt;
	}
	return n * mult;
}

bool ValidName(const std::string& name)
{
	if (name.empty() || name.size() > 64) {
		return false;
	}
	for (unsigned char c : name) {
		if (!(std::isalnum(c) || c == '_' || c == '.' || c == '-')) {
			return false;
		}
	}
	return true;
}

AuthService::AuthService(const SecretKey& key, AuthLimits limits, Clock clock)
	: m_key(key), m_limits(limits), m_clock(std::move(clock))
{
	if (!m_clock) {
		m_clock = [] {
			return static_cast<int64_t>(
				std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
					.count()
			);
		};
	}
}

void AuthService::Audit(
	AuthStore& store, const RequestInfo& info, const std::string& source, std::optional<uint32_t> admin_id,
	const std::string& admin_name, const std::string& role, const std::string& action, const std::string& result,
	const std::string& target_type, const std::string& target_key, const std::string& message
)
{
	hs::audit::Entry e;
	e.source      = source;
	e.admin_id    = admin_id;
	e.admin_name  = admin_name;
	e.role        = role;
	e.request_id  = info.request_id;
	e.action      = action;
	e.result      = result;
	e.target_type = target_type;
	e.target_key  = target_key;
	e.message     = message;
	store.WriteAudit(e);
}

Caller AuthService::CallerFor(const Account& a, const std::string& kind)
{
	Caller c;
	c.admin_id             = a.id;
	c.name                 = a.name;
	c.role                 = a.role;
	c.perms                = AccountPermissions(a.role, a.grants);
	c.kind                 = kind;
	c.must_change_password = a.must_change_password;
	return c;
}

void AuthService::RecordFailure(AuthStore& store, uint32_t account_id)
{
	const int n = store.IncrementFailures(account_id);
	if (n < 0) {
		return;
	}
	if (n >= m_limits.lock_after) {
		store.SetLock(account_id, 0, Now() + m_limits.lock_seconds);
	}
	else if (n >= m_limits.slow_after) {
		store.SetLock(account_id, n, Now() + m_limits.slow_seconds);
	}
}

std::string AuthService::NewSecretSealed(std::string& plain)
{
	plain = RandomBytes(kTotpSecretBytes);
	return Seal(m_key, plain);
}

size_t AuthService::LoginTicketCount()
{
	std::lock_guard<std::mutex> lock(m_tickets_mutex);
	return m_login_tickets.size();
}

// --- Login ---

AuthService::LoginStart AuthService::BeginLogin(AuthStore& store, const std::string& name)
{
	LoginStart start;
	start.name        = hs::audit::CleanText(name, 64); // audited as typed, so never invalid UTF-8
	start.verify_hash = DummyHash();
	if (!ValidName(name)) {
		return start;
	}
	auto account = store.AccountByName(name);
	if (!account) {
		return start;
	}
	start.account_id  = account->id;
	start.name        = account->name;
	start.verify_hash = account->password_hash;
	if (account->disabled) {
		start.refused     = true;
		start.refused_why = "account disabled";
	}
	else if (account->locked_until > Now()) {
		start.refused     = true;
		start.refused_why = "account locked after failed logins";
	}
	return start;
}

AuthService::LoginResult AuthService::FinishLogin(
	AuthStore& store, const LoginStart& start, bool password_ok, const std::string& kind, const RequestInfo& info
)
{
	LoginResult result;
	const auto  fail = [&](const std::string& why) {
		Audit(
			store, info, info.source, start.account_id ? std::optional<uint32_t>(start.account_id) : std::nullopt,
			start.name, "", "auth.login_failed", "denied", "hs_admin_accounts", "", why
		);
		result.outcome = Outcome::Fail(401, "login_failed", kLoginFailed);
		return result;
	};
	if (!start.account_id) {
		return fail("unknown name");
	}
	if (start.refused) {
		return fail(start.refused_why); // not counted: a locked account stays locked for its time, no longer
	}
	if (!password_ok) {
		RecordFailure(store, start.account_id);
		return fail("wrong password");
	}
	auto account = store.AccountById(start.account_id);
	if (!account || account->disabled) {
		return fail("account disabled");
	}
	LoginTicket t;
	t.account_id = account->id;
	t.expires    = Now() + m_limits.login_ticket_seconds;
	t.kind       = kind == "cli" ? "cli" : "web";
	if (account->totp_secret.empty()) {
		// No TOTP yet (a new or reset account): enroll now, confirmed by the code.
		std::string plain;
		if (!store.SetTotpPending(account->id, NewSecretSealed(plain))) {
			result.outcome = Outcome::Fail(500, "internal", "cannot store the TOTP secret");
			return result;
		}
		t.enroll       = true;
		result.stage   = "enroll";
		result.secret  = Base32Encode(plain);
		result.otpauth = OtpauthUri(kIssuer, account->name, plain);
	}
	else {
		result.stage = "totp";
	}
	result.ticket = Base64Url(RandomBytes(24));
	{
		std::lock_guard<std::mutex> lock(m_tickets_mutex);
		PruneExpired(m_login_tickets, Now());
		m_login_tickets[result.ticket] = t;
	}
	return result;
}

AuthService::TotpResult AuthService::CompleteTotp(
	AuthStore& store, const std::string& ticket, const std::string& code, const RequestInfo& info
)
{
	TotpResult  result;
	LoginTicket t;
	bool        last_try = false;
	{
		std::lock_guard<std::mutex> lock(m_tickets_mutex);
		auto it = m_login_tickets.find(ticket);
		if (it == m_login_tickets.end() || it->second.expires <= Now()) {
			if (it != m_login_tickets.end()) {
				m_login_tickets.erase(it);
			}
			result.outcome     = Outcome::Fail(401, "ticket_invalid", "the login ticket is unknown or expired; log in again");
			result.ticket_void = true;
			return result;
		}
		if (it->second.tries >= m_limits.ticket_tries) {
			m_login_tickets.erase(it);
			result.outcome     = Outcome::Fail(401, "ticket_void", "too many wrong codes on this ticket; log in again");
			result.ticket_void = true;
			return result;
		}
		++it->second.tries;
		last_try = it->second.tries >= m_limits.ticket_tries;
		t        = it->second;
	}
	auto erase_ticket = [&] {
		std::lock_guard<std::mutex> lock(m_tickets_mutex);
		m_login_tickets.erase(ticket);
	};

	auto account = store.AccountById(t.account_id);
	if (!account || account->disabled) {
		erase_ticket();
		result.outcome = Outcome::Fail(401, "login_failed", kLoginFailed);
		return result;
	}
	const auto audit_as = [&](const std::string& action, const std::string& res, const std::string& msg) {
		Audit(
			store, info, t.kind, account->id, account->name, RoleName(account->role), action, res,
			"hs_admin_accounts", TargetKeyId(account->id), msg
		);
	};
	if (account->locked_until > Now()) {
		audit_as("auth.totp_failed", "denied", "account locked after failed logins");
		result.outcome = Outcome::Fail(401, "login_failed", kLoginFailed);
		return result;
	}

	const std::string sealed = t.enroll ? account->totp_pending : account->totp_secret;
	if (sealed.empty()) {
		// Reset, or enrolled by another request, since the password step.
		erase_ticket();
		result.outcome     = Outcome::Fail(401, "ticket_invalid", "the account changed since the password step; log in again");
		result.ticket_void = true;
		return result;
	}
	const auto secret = Open(m_key, sealed);
	if (!secret) {
		erase_ticket();
		result.outcome = Outcome::Fail(500, "internal", "the TOTP secret cannot be opened (wrong secret key file?)");
		return result;
	}

	std::optional<int64_t> step;
	bool                   used_recovery = false;
	if (t.enroll) {
		// A new secret: none of its codes was used yet. ConfirmTotp raises totp_last_step to this step.
		step = TotpAccept(*secret, code, Now(), 0);
	}
	else {
		step = TotpAccept(*secret, code, Now(), account->totp_last_step);
		if (step && !store.AdvanceTotpStep(account->id, *step)) {
			step.reset(); // another request took this step first
		}
		if (!step) {
			if (auto left = UseRecoveryCode(account->recovery_codes, code)) {
				// Only while the list is still the one read: two requests with the same code, one wins.
				used_recovery = store.SwapRecoveryCodes(account->id, account->recovery_codes, *left);
				if (used_recovery) {
					account->recovery_codes = *left;
				}
			}
		}
	}
	if (!step && !used_recovery) {
		RecordFailure(store, account->id);
		audit_as("auth.totp_failed", "denied", fmt::format("wrong code (try {} of {})", t.tries, m_limits.ticket_tries));
		if (last_try) {
			erase_ticket();
			result.ticket_void = true;
			result.outcome     = Outcome::Fail(401, "wrong_code", "wrong code; that was the last try on this ticket, log in again");
		}
		else {
			result.outcome = Outcome::Fail(401, "wrong_code", "wrong code");
		}
		return result;
	}
	erase_ticket();

	if (t.enroll) {
		auto codes = MakeRecoveryCodes();
		if (!store.ConfirmTotp(account->id, sealed, *step, codes.stored_json)) {
			result.outcome     = Outcome::Fail(401, "ticket_invalid", "the account changed since the password step; log in again");
			result.ticket_void = true;
			return result;
		}
		result.recovery_codes = codes.shown;
	}
	if (!store.LoginSucceeded(account->id, Now())) {
		result.outcome = Outcome::Fail(500, "internal", "cannot update the account");
		return result;
	}
	// Fresh copy for the caller (role and flags as they are now).
	if (auto fresh = store.AccountById(account->id)) {
		*account = *fresh;
	}
	else {
		result.outcome = Outcome::Fail(500, "internal", "cannot read the account");
		return result;
	}

	Session s;
	result.token   = Base64Url(RandomBytes(32));
	s.token_hash   = Sha256(result.token);
	s.admin_id     = account->id;
	s.kind         = t.kind;
	s.created_at   = Now();
	s.last_seen_at = s.created_at;
	s.expires_at   = s.created_at + m_limits.session_max_seconds;
	s.user_agent   = info.user_agent.substr(0, 255);
	if (!store.InsertSession(s)) {
		result.outcome = Outcome::Fail(500, "internal", "cannot store the session");
		return result;
	}
	result.expires             = s.expires_at;
	result.caller              = CallerFor(*account, t.kind);
	result.caller.session_hash = s.token_hash;
	if (used_recovery) {
		audit_as("auth.recovery_code", "ok", fmt::format("{} recovery codes left", RecoveryCodesLeft(account->recovery_codes)));
	}
	if (t.enroll) {
		audit_as("auth.totp_enroll", "ok", "TOTP enrolled at login");
	}
	audit_as("auth.login", "ok", fmt::format("{} session", t.kind));
	return result;
}

// --- Every request ---

std::optional<Caller> AuthService::Authenticate(AuthStore& store, const std::string& bearer, std::string* why)
{
	if (bearer.empty() || bearer.size() > 128) {
		if (why) {
			*why = "no token";
		}
		return std::nullopt;
	}
	return FromHash(store, Sha256(bearer), bearer.rfind("hst_", 0) == 0, true, why);
}

std::optional<Caller> AuthService::Revalidate(AuthStore& store, const Caller& caller, std::string* why)
{
	const auto& hash = caller.via_token ? caller.token_hash : caller.session_hash;
	if (hash.empty()) {
		if (why) {
			*why = "no credential";
		}
		return std::nullopt;
	}
	return FromHash(store, hash, caller.via_token, false, why);
}

std::optional<Caller> AuthService::FromHash(
	AuthStore& store, const std::string& hash, bool is_token, bool touch, std::string* why
)
{
	auto refuse = [&](const char* reason) -> std::optional<Caller> {
		if (why) {
			*why = reason;
		}
		return std::nullopt;
	};
	const auto now = Now();
	if (is_token) {
		auto token = store.TokenByHash(hash);
		if (!token) {
			return refuse("unknown token");
		}
		if (token->revoked_at) {
			return refuse("token revoked");
		}
		if (token->expires_at <= now) {
			return refuse("token expired");
		}
		auto account = store.AccountById(token->admin_id);
		if (!account || account->disabled) {
			return refuse("account disabled");
		}
		Caller c;
		c.admin_id             = account->id;
		c.name                 = account->name;
		c.role                 = LowerRole(token->role, account->role);
		c.perms                = TokenPermissions(token->role, account->role, account->grants);
		c.via_token            = true;
		c.token_id             = token->id;
		c.token_hash           = hash;
		c.kind                 = "token";
		c.must_change_password = false; // a token is made by a session that already changed it
		if (touch && now - token->last_used_at >= m_limits.touch_every_seconds) {
			store.TouchToken(token->id, now);
		}
		return c;
	}
	auto session = store.SessionByHash(hash);
	if (!session) {
		return refuse("unknown session");
	}
	if (session->expires_at <= now || session->last_seen_at + m_limits.session_idle_seconds <= now) {
		store.DeleteSession(hash);
		return refuse("session expired");
	}
	auto account = store.AccountById(session->admin_id);
	if (!account || account->disabled) {
		store.DeleteSession(hash);
		return refuse("account disabled");
	}
	if (touch && now - session->last_seen_at >= m_limits.touch_every_seconds) {
		store.TouchSession(hash, now);
	}
	Caller c       = CallerFor(*account, session->kind);
	c.session_hash = hash;
	return c;
}

void AuthService::Logout(AuthStore& store, const Caller& caller, const RequestInfo& info)
{
	if (!caller.via_token) {
		store.DeleteSession(caller.session_hash);
	}
	DropWsTickets(caller.Key());
	Audit(
		store, info, caller.AuditSource(), caller.admin_id, caller.name, RoleName(caller.role), "auth.logout", "ok",
		"hs_admin_accounts", TargetKeyId(caller.admin_id), ""
	);
}

std::string AuthService::IssueWsTicket(const Caller& caller)
{
	std::lock_guard<std::mutex> lock(m_tickets_mutex);
	PruneExpired(m_ws_tickets, Now());
	auto ticket          = Base64Url(RandomBytes(24));
	m_ws_tickets[ticket] = WsTicket{caller, Now() + m_limits.ws_ticket_seconds};
	return ticket;
}

void AuthService::DropWsTickets(const std::string& key)
{
	std::lock_guard<std::mutex> lock(m_tickets_mutex);
	for (auto it = m_ws_tickets.begin(); it != m_ws_tickets.end();) {
		if (it->second.caller.Key() == key) {
			it = m_ws_tickets.erase(it);
		}
		else {
			++it;
		}
	}
}

size_t AuthService::WsTicketCount()
{
	std::lock_guard<std::mutex> lock(m_tickets_mutex);
	return m_ws_tickets.size();
}

std::optional<Caller> AuthService::UseWsTicket(const std::string& ticket)
{
	std::lock_guard<std::mutex> lock(m_tickets_mutex);
	auto it = m_ws_tickets.find(ticket);
	if (it == m_ws_tickets.end()) {
		return std::nullopt;
	}
	auto t = it->second;
	m_ws_tickets.erase(it);
	if (t.expires <= Now()) {
		return std::nullopt;
	}
	return t.caller;
}

// --- The caller's own account ---

Outcome AuthService::ChangePassword(
	AuthStore& store, const Caller& caller, bool old_ok, const std::string& new_hash, const RequestInfo& info
)
{
	auto account = store.AccountById(caller.admin_id);
	if (!account) {
		return Outcome::Fail(404, "not_found", "no such account");
	}
	const auto audit = [&](const std::string& res, const std::string& msg) {
		Audit(
			store, info, caller.AuditSource(), caller.admin_id, caller.name, RoleName(caller.role), "auth.password", res,
			"hs_admin_accounts", TargetKeyId(caller.admin_id), msg
		);
	};
	if (!old_ok) {
		RecordFailure(store, account->id);
		audit("denied", "wrong old password");
		return Outcome::Fail(403, "wrong_password", "the old password is wrong");
	}
	if (new_hash.empty()) {
		return Outcome::Fail(500, "internal", "cannot hash the new password");
	}
	if (!store.SetPassword(account->id, new_hash, Now())) {
		return Outcome::Fail(500, "internal", "cannot update the account");
	}
	const int ended = store.DeleteSessionsOf(account->id, caller.session_hash);
	audit("ok", fmt::format("{} other session(s) ended", std::max(ended, 0)));
	return {};
}

AuthService::Enrollment AuthService::StartEnroll(AuthStore& store, const Caller& caller, const RequestInfo& info)
{
	Enrollment out;
	auto       account = store.AccountById(caller.admin_id);
	if (!account) {
		out.outcome = Outcome::Fail(404, "not_found", "no such account");
		return out;
	}
	std::string plain;
	if (!store.SetTotpPending(account->id, NewSecretSealed(plain))) {
		out.outcome = Outcome::Fail(500, "internal", "cannot store the TOTP secret");
		return out;
	}
	out.secret  = Base32Encode(plain);
	out.otpauth = OtpauthUri(kIssuer, account->name, plain);
	Audit(
		store, info, caller.AuditSource(), caller.admin_id, caller.name, RoleName(caller.role), "auth.totp_enroll_start",
		"ok", "hs_admin_accounts", TargetKeyId(caller.admin_id), ""
	);
	return out;
}

AuthService::Confirmed AuthService::ConfirmEnroll(
	AuthStore& store, const Caller& caller, const std::string& code, const RequestInfo& info
)
{
	Confirmed out;
	auto      account = store.AccountById(caller.admin_id);
	if (!account) {
		out.outcome = Outcome::Fail(404, "not_found", "no such account");
		return out;
	}
	if (account->totp_pending.empty()) {
		out.outcome = Outcome::Fail(409, "conflict", "no enrollment is pending; start one with auth/totp/enroll");
		return out;
	}
	const auto audit = [&](const std::string& res, const std::string& msg) {
		Audit(
			store, info, caller.AuditSource(), caller.admin_id, caller.name, RoleName(caller.role), "auth.totp_enroll",
			res, "hs_admin_accounts", TargetKeyId(caller.admin_id), msg
		);
	};
	// A new secret: none of its codes was used yet, so the old secret's last step does not apply (a code of the
	// step the user just logged in with confirms it). ConfirmTotp raises totp_last_step to this step.
	const auto secret = Open(m_key, account->totp_pending);
	auto       step   = secret ? TotpAccept(*secret, code, Now(), 0) : std::nullopt;
	if (!step) {
		RecordFailure(store, account->id);
		audit("denied", "wrong code");
		out.outcome = Outcome::Fail(400, "wrong_code", "wrong code; the old TOTP secret stays");
		return out;
	}
	auto codes = MakeRecoveryCodes();
	if (!store.ConfirmTotp(account->id, account->totp_pending, *step, codes.stored_json)) {
		out.outcome = Outcome::Fail(409, "conflict", "the pending enrollment changed meanwhile; start it again");
		return out;
	}
	out.recovery_codes = codes.shown;
	audit("ok", "TOTP secret replaced");
	return out;
}

// --- Admin accounts ---

Outcome AuthService::MayManage(AuthStore& store, const Caller& actor, uint32_t id, Account* out)
{
	if (!(actor.perms & kAdminsManage)) {
		return Outcome::Fail(403, "forbidden", "needs admins.manage");
	}
	if (actor.via_token) {
		return TokenRefused();
	}
	auto target = store.AccountById(id);
	if (!target) {
		return Outcome::Fail(404, "not_found", "no such account");
	}
	if (!CanManage(actor.role, target->role)) {
		return Outcome::Fail(403, "forbidden", fmt::format("a {} cannot manage a {} account", RoleName(actor.role), RoleName(target->role)));
	}
	if (out) {
		*out = std::move(*target);
	}
	return {};
}

Outcome AuthService::TokenRefused()
{
	// A token that could make or reset accounts would outlive its own expiry and revocation (it could make a login).
	return Outcome::Fail(403, "forbidden", "accounts are managed from a login session, not with an API token");
}

AuthService::Created AuthService::CreateAccount(
	AuthStore& store, const Caller& actor, const std::string& name, Role role, const std::string& temp_hash,
	const RequestInfo& info
)
{
	Created out;
	const auto audit = [&](const std::string& res, const std::string& msg, uint32_t id) {
		Audit(
			store, info, actor.AuditSource(), actor.admin_id, actor.name, RoleName(actor.role), "admin.create", res,
			"hs_admin_accounts", id ? TargetKeyId(id) : fmt::format("{{\"name\":\"{}\"}}", name), msg
		);
	};
	if (!(actor.perms & kAdminsManage)) {
		out.outcome = Outcome::Fail(403, "forbidden", "needs admins.manage");
		return out;
	}
	if (actor.via_token) {
		out.outcome = TokenRefused();
		return out;
	}
	if (!ValidName(name)) {
		out.outcome = Outcome::Fail(400, "invalid", "a name is 1 to 64 of A-Z a-z 0-9 _ . -");
		return out;
	}
	if (!CanAssign(actor.role, role)) {
		audit("denied", fmt::format("may not create a {} account", RoleName(role)), 0);
		out.outcome = Outcome::Fail(403, "forbidden", fmt::format("a {} cannot create a {} account", RoleName(actor.role), RoleName(role)));
		return out;
	}
	if (temp_hash.empty()) {
		out.outcome = Outcome::Fail(500, "internal", "cannot hash the password");
		return out;
	}
	Account a;
	a.name                 = name;
	a.password_hash        = temp_hash;
	a.role                 = role;
	a.must_change_password = true;
	a.created_at           = Now();
	a.created_by           = actor.name;
	a.password_changed_at  = Now();
	auto id = store.InsertAccount(a);
	if (!id) {
		out.outcome = Outcome::Fail(409, "conflict", fmt::format("an account named {} exists", name));
		return out;
	}
	out.id = *id;
	audit("ok", fmt::format("role {}", RoleName(role)), *id);
	return out;
}

Outcome AuthService::ChangeAccount(
	AuthStore& store, const Caller& actor, uint32_t id, const AccountChange& change, const RequestInfo& info
)
{
	Account target;
	if (auto o = MayManage(store, actor, id, &target); !o.ok()) {
		return o;
	}
	const auto audit = [&](const std::string& action, const std::string& res, const std::string& before,
	                       const std::string& after, const std::string& message) {
		hs::audit::Entry e;
		e.source      = actor.AuditSource();
		e.admin_id    = actor.admin_id;
		e.admin_name  = actor.name;
		e.role        = RoleName(actor.role);
		e.request_id  = info.request_id;
		e.action      = action;
		e.result      = res;
		e.target_type = "hs_admin_accounts";
		e.target_key  = TargetKeyId(id);
		e.before      = before;
		e.after       = after;
		e.message     = message;
		store.WriteAudit(e);
	};
	const bool self     = id == actor.admin_id;
	Role       role     = target.role;
	bool       disabled = target.disabled;
	uint32_t   grants   = target.grants;
	if (change.role && *change.role != target.role) {
		if (self) {
			return Outcome::Fail(403, "forbidden", "you cannot change your own role");
		}
		if (!CanAssign(actor.role, *change.role)) {
			return Outcome::Fail(403, "forbidden", fmt::format("a {} cannot give the role {}", RoleName(actor.role), RoleName(*change.role)));
		}
		role = *change.role;
		if (!GrantAllowed(role, grants)) {
			grants = 0;
		}
	}
	if (change.disabled && *change.disabled != target.disabled) {
		if (self) {
			return Outcome::Fail(403, "forbidden", "you cannot disable your own account");
		}
		disabled = *change.disabled;
	}
	if (change.grants && *change.grants != target.grants) {
		if (!CanGrant(actor.role)) {
			return Outcome::Fail(403, "forbidden", "only an owner gives grants");
		}
		if (!GrantAllowed(role, *change.grants)) {
			return Outcome::Fail(
				400, "invalid",
				"quests.edit is owner and admin only until the Lua sandbox (step 5); no grant can be given yet"
			);
		}
		grants = *change.grants;
	}
	switch (store.SetAccess(id, role, disabled, grants)) {
		case AccessResult::Ok:
			break;
		case AccessResult::LastOwner:
			return Outcome::Fail(409, "conflict", "the last enabled owner cannot be demoted or disabled");
		case AccessResult::Missing:
			return Outcome::Fail(404, "not_found", "no such account");
		case AccessResult::Error:
			return Outcome::Fail(500, "internal", "cannot update the account");
	}
	if (role != target.role) {
		audit("admin.role", "ok", RoleName(target.role), RoleName(role), target.name);
	}
	if (disabled != target.disabled) {
		std::string message = target.name;
		if (disabled) {
			// Its tokens are revoked, not just refused: enabling the account again does not bring them back.
			const int sessions = store.DeleteSessionsOf(id, "");
			const int tokens   = store.RevokeTokensOf(id, Now());
			message += fmt::format("; {} session(s) ended, {} token(s) revoked", std::max(sessions, 0), std::max(tokens, 0));
		}
		audit(disabled ? "admin.disable" : "admin.enable", "ok", target.disabled ? "1" : "0", disabled ? "1" : "0", message);
	}
	if (grants != target.grants) {
		audit("admin.grants", "ok", GrantsText(target.grants), GrantsText(grants), target.name);
	}
	return {};
}

Outcome AuthService::ResetAccount(
	AuthStore& store, const Caller& actor, uint32_t id, const std::string& temp_hash, const RequestInfo& info
)
{
	Account target;
	if (auto o = MayManage(store, actor, id, &target); !o.ok()) {
		return o;
	}
	if (id == actor.admin_id) {
		return Outcome::Fail(403, "forbidden", "reset someone else; change your own password with auth/password");
	}
	if (temp_hash.empty()) {
		return Outcome::Fail(500, "internal", "cannot hash the password");
	}
	if (!store.ResetCredentials(id, temp_hash, Now())) {
		return Outcome::Fail(500, "internal", "cannot update the account");
	}
	// Everything that logged in as the account ends: its sessions, and its API tokens (revoked for good).
	const int sessions = store.DeleteSessionsOf(id, "");
	const int tokens   = store.RevokeTokensOf(id, Now());
	Audit(
		store, info, actor.AuditSource(), actor.admin_id, actor.name, RoleName(actor.role), "admin.reset", "ok",
		"hs_admin_accounts", TargetKeyId(id),
		fmt::format("{}; {} session(s) ended, {} token(s) revoked", target.name, std::max(sessions, 0), std::max(tokens, 0))
	);
	return {};
}

AuthService::Bootstrap AuthService::CreateOwner(AuthStore& store, const std::string& name, const std::string& password_hash)
{
	Bootstrap out;
	RequestInfo info;
	info.source = "cli-local";
	if (!ValidName(name)) {
		out.outcome = Outcome::Fail(400, "invalid", "a name is 1 to 64 of A-Z a-z 0-9 _ . -");
		return out;
	}
	const int owners = store.CountOwners(false);
	if (owners != 0) {
		out.outcome = Outcome::Fail(
			409, "conflict", owners < 0 ? "cannot read the accounts" : "an owner exists; use hsctl admin add from it"
		);
		return out;
	}
	if (password_hash.empty()) {
		out.outcome = Outcome::Fail(500, "internal", "cannot hash the password");
		return out;
	}
	std::string plain;
	Account     a;
	a.name                = name;
	a.password_hash       = password_hash;
	a.role                = Role::Owner;
	a.totp_secret         = NewSecretSealed(plain);
	auto codes            = MakeRecoveryCodes();
	a.recovery_codes      = codes.stored_json;
	a.created_at          = Now();
	a.created_by          = "cli-local";
	a.password_changed_at = Now();
	auto id = store.InsertAccount(a);
	if (!id) {
		out.outcome = Outcome::Fail(409, "conflict", fmt::format("an account named {} exists", name));
		return out;
	}
	out.id             = *id;
	out.secret         = Base32Encode(plain);
	out.otpauth        = OtpauthUri(kIssuer, name, plain);
	out.recovery_codes = codes.shown;
	Audit(store, info, "cli-local", *id, name, "owner", "admin.create", "ok", "hs_admin_accounts", TargetKeyId(*id), "first owner");
	return out;
}

// --- API tokens ---

AuthService::NewToken AuthService::CreateToken(
	AuthStore& store, const Caller& actor, const std::string& name, std::optional<Role> role, int64_t expires_seconds,
	const RequestInfo& info
)
{
	NewToken out;
	const auto source = info.source == "cli-local" ? std::string("cli-local") : actor.AuditSource();
	if (actor.via_token) {
		out.outcome = Outcome::Fail(403, "forbidden", "tokens are made from a login session, not with another token");
		return out;
	}
	if (!ValidName(name)) {
		out.outcome = Outcome::Fail(400, "invalid", "a token name is 1 to 64 of A-Z a-z 0-9 _ . -");
		return out;
	}
	auto account = store.AccountById(actor.admin_id);
	if (!account || account->disabled) {
		out.outcome = Outcome::Fail(403, "forbidden", "account disabled");
		return out;
	}
	const Role r = role.value_or(account->role);
	if (!TokenRoleAllowed(account->role, r)) {
		out.outcome = Outcome::Fail(
			403, "forbidden", fmt::format("a {} account cannot make a {} token", RoleName(account->role), RoleName(r))
		);
		return out;
	}
	if (expires_seconds <= 0 || expires_seconds > MaxTokenSeconds(r)) {
		out.outcome = Outcome::Fail(
			400, "invalid", fmt::format("a {} token expires within {} days", RoleName(r), MaxTokenSeconds(r) / 86400)
		);
		return out;
	}
	out.token          = "hst_" + Base64Url(RandomBytes(32));
	out.row.admin_id   = account->id;
	out.row.name       = name;
	out.row.token_hash = Sha256(out.token);
	out.row.role       = r;
	out.row.created_at = Now();
	out.row.expires_at = Now() + expires_seconds;
	auto id = store.InsertToken(out.row);
	if (!id) {
		out.token.clear();
		out.outcome = Outcome::Fail(500, "internal", "cannot store the token");
		return out;
	}
	out.row.id = *id;
	Audit(
		store, info, source, account->id, account->name, RoleName(account->role), "token.create", "ok", "hs_admin_tokens",
		TargetKeyId(*id), fmt::format("{} ({}, expires in {} s)", name, RoleName(r), expires_seconds)
	);
	return out;
}

Outcome AuthService::RevokeToken(AuthStore& store, const Caller& actor, uint32_t id, const RequestInfo& info)
{
	auto token = store.TokenById(id);
	if (!token) {
		return Outcome::Fail(404, "not_found", "no such token");
	}
	std::string owner = actor.name;
	if (token->admin_id != actor.admin_id) {
		// Another account's token: whoever may manage that account may revoke it (revoking only takes access away,
		// so an API token with admins.manage may too).
		Caller   manager = actor;
		manager.via_token = false;
		Account  account;
		if (!(actor.perms & kAdminsManage) || !MayManage(store, manager, token->admin_id, &account).ok()) {
			return Outcome::Fail(404, "not_found", "no such token you may revoke");
		}
		owner = account.name;
	}
	if (token->revoked_at) {
		return Outcome::Fail(409, "conflict", "already revoked");
	}
	store.RevokeToken(id, Now());
	Audit(
		store, info, actor.AuditSource(), actor.admin_id, actor.name, RoleName(actor.role), "token.revoke", "ok",
		"hs_admin_tokens", TargetKeyId(id), owner == actor.name ? token->name : fmt::format("{} of {}", token->name, owner)
	);
	return {};
}

AuthService::TokenList AuthService::ListTokens(AuthStore& store, const Caller& actor, std::optional<uint32_t> of)
{
	TokenList out;
	if (of && *of != actor.admin_id) {
		Caller manager    = actor;
		manager.via_token = false; // reading another account's tokens is not managing it
		if (auto o = MayManage(store, manager, *of); !o.ok()) {
			out.outcome = o;
			return out;
		}
		out.items = store.TokensOf(*of);
		return out;
	}
	out.items = store.TokensOf(actor.admin_id);
	return out;
}

} // namespace hs::control::auth
