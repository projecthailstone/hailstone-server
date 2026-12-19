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
// auth/*: login with password and TOTP, sessions, WebSocket tickets, password change and TOTP re-enrollment
// (docs/server/management.md, "Login").

#include "hs-control/api/common.h"
#include "hs-control/ws_hub.h"
#include "hs-control/auth/totp.h"

namespace hs::control::api {

namespace {

using auth::AuthService;
using http::Reply;
using http::Request;
using http::Response;

constexpr size_t kMaxPasswordBytes = 1024; // the check refuses anything over 256; this only bounds the work

} // namespace

std::string TemporaryPassword()
{
	return auth::Base32Encode(auth::RandomBytes(15));
}

http::Authenticator MakeAuthenticator(Services& s)
{
	return [&s](const std::string& bearer, http::AuthDone done) {
		s.workers.Then<std::optional<auth::Caller>>(
			s.loop,
			[&s, bearer](WorkerContext& ctx) { return s.auth.Authenticate(*ctx.store, bearer); },
			std::move(done)
		);
	};
}

void RegisterAuth(http::Router& router, Services& s)
{
	router.Add("POST", "auth/login", http::Access::Open, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto name     = StringField(*body, "name");
		auto password = StringField(*body, "password");
		auto kind     = StringField(*body, "kind", "web");
		if (!name || !password || !kind || name->empty() || password->empty() || password->size() > kMaxPasswordBytes ||
		    (*kind != "web" && *kind != "cli")) {
			reply(Response::Error(400, "invalid", "send {\"name\": ..., \"password\": ..., \"kind\": \"web\"|\"cli\"}"));
			return;
		}
		auto info   = InfoOf(req);
		info.source = *kind;
		s.workers.Then<AuthService::LoginStart>(
			s.loop,
			[&s, name = *name](WorkerContext& ctx) { return s.auth.BeginLogin(*ctx.store, name); },
			[&s, reply, password = *password, kind = *kind, info](AuthService::LoginStart start) {
				const bool queued = s.passwords.Submit([&s, reply, password, kind, info, start] {
					const bool ok = auth::VerifyPassword(start.verify_hash, password);
					s.workers.Then<AuthService::LoginResult>(
						s.loop,
						[&s, start, ok, kind, info](WorkerContext& ctx) {
							return s.auth.FinishLogin(*ctx.store, start, ok, kind, info);
						},
						[reply](AuthService::LoginResult r) {
							if (!r.outcome.ok()) {
								reply(FromOutcome(r.outcome));
								return;
							}
							json j{{"stage", r.stage}, {"ticket", r.ticket}};
							if (r.stage == "enroll") {
								j["otpauth"] = r.otpauth;
								j["secret"]  = r.secret;
							}
							reply(Ok(j));
						}
					);
				});
				if (!queued) {
					auto r = Response::Error(429, "busy", "too many logins are being checked; try again in a second");
					r.SetHeader("Retry-After", "1");
					reply(std::move(r));
				}
			}
		);
	});

	router.Add("POST", "auth/totp", http::Access::Open, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto ticket = StringField(*body, "ticket");
		auto code   = StringField(*body, "code");
		if (!ticket || !code || ticket->empty() || code->empty() || code->size() > 64) {
			reply(Response::Error(400, "invalid", "send {\"ticket\": ..., \"code\": ...}"));
			return;
		}
		auto info = InfoOf(req);
		s.workers.Then<AuthService::TotpResult>(
			s.loop,
			[&s, ticket = *ticket, code = *code, info](WorkerContext& ctx) {
				return s.auth.CompleteTotp(*ctx.store, ticket, code, info);
			},
			[reply](AuthService::TotpResult r) {
				if (!r.outcome.ok()) {
					auto resp = FromOutcome(r.outcome);
					if (r.ticket_void) {
						auto j = json::parse(resp.body, nullptr, false);
						if (j.is_object()) {
							j["error"]["ticket_void"] = true;
							resp.body                 = Dump(j);
						}
					}
					reply(std::move(resp));
					return;
				}
				json j{
					{"token", r.token},
					{"expires", r.expires},
					{"admin", CallerJson(r.caller)},
					{"role", auth::RoleName(r.caller.role)},
					{"must_change_password", r.caller.must_change_password},
				};
				if (!r.recovery_codes.empty()) {
					j["recovery_codes"] = r.recovery_codes;
				}
				reply(Ok(j));
			}
		);
	});

	router.AddSession("POST", "auth/logout", 0, [&s](Request& req, Reply reply) {
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<bool>(
			s.loop,
			[&s, caller, info](WorkerContext& ctx) {
				s.auth.Logout(*ctx.store, caller, info);
				return true;
			},
			[&s, reply, key = caller.Key()](bool) {
				// the session's sockets close with it
				if (s.hub) {
					s.hub->CloseKey(key, ws::kCloseSessionEnded, "logged out");
				}
				reply(Ok(json{{"ok", true}}));
			}
		);
	}, true);

	router.AddSession("GET", "auth/me", 0, [&s](Request& req, Reply reply) {
		auto caller = *req.caller;
		s.workers.Then<std::optional<auth::Account>>(
			s.loop,
			[caller](WorkerContext& ctx) { return ctx.store->AccountById(caller.admin_id); },
			[reply, caller](std::optional<auth::Account> account) {
				auto j = CallerJson(caller);
				if (account) {
					j["account"]             = AccountJson(*account);
					j["recovery_codes_left"] = auth::RecoveryCodesLeft(account->recovery_codes);
				}
				reply(Ok(j));
			}
		);
	}, true);

	router.AddSession("POST", "auth/ws-ticket", 0, [&s](Request& req, Reply reply) {
		reply(Ok(json{
			{"ticket", s.auth.IssueWsTicket(*req.caller)}, {"expires_in", s.auth.Limits().ws_ticket_seconds}
		}));
	});

	router.AddSession("POST", "auth/password", 0, [&s](Request& req, Reply reply) {
		if (req.caller->via_token) {
			reply(Response::Error(403, "forbidden", "log in to change a password; an API token cannot"));
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto old_pw = StringField(*body, "old");
		auto new_pw = StringField(*body, "new");
		if (!old_pw || !new_pw || old_pw->size() > kMaxPasswordBytes) {
			reply(Response::Error(400, "invalid", "send {\"old\": ..., \"new\": ...}"));
			return;
		}
		if (auto why = auth::PasswordProblem(*new_pw); !why.empty()) {
			reply(Response::Error(400, "invalid", why));
			return;
		}
		if (*new_pw == *old_pw) {
			reply(Response::Error(400, "invalid", "the new password must differ from the old one"));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<std::string>(
			s.loop,
			[caller](WorkerContext& ctx) {
				auto a = ctx.store->AccountById(caller.admin_id);
				return a ? a->password_hash : std::string();
			},
			[&s, reply, caller, info, old_pw = *old_pw, new_pw = *new_pw](std::string hash) {
				const bool queued = s.passwords.Submit([&s, reply, caller, info, old_pw, new_pw, hash] {
					const bool ok       = auth::VerifyPassword(hash, old_pw);
					const auto new_hash = ok ? auth::HashPassword(new_pw) : std::string();
					s.workers.Then<auth::Outcome>(
						s.loop,
						[&s, caller, info, ok, new_hash](WorkerContext& ctx) {
							return s.auth.ChangePassword(*ctx.store, caller, ok, new_hash, info);
						},
						[reply](auth::Outcome o) { reply(o.ok() ? Ok(json{{"ok", true}}) : FromOutcome(o)); }
					);
				});
				if (!queued) {
					reply(Response::Error(429, "busy", "too many password checks waiting; try again in a second"));
				}
			}
		);
	}, true);

	router.AddSession("POST", "auth/totp/enroll", 0, [&s](Request& req, Reply reply) {
		if (req.caller->via_token) {
			reply(Response::Error(403, "forbidden", "log in to enroll TOTP; an API token cannot"));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<AuthService::Enrollment>(
			s.loop,
			[&s, caller, info](WorkerContext& ctx) { return s.auth.StartEnroll(*ctx.store, caller, info); },
			[reply](AuthService::Enrollment e) {
				reply(e.outcome.ok() ? Ok(json{{"secret", e.secret}, {"otpauth", e.otpauth}}) : FromOutcome(e.outcome));
			}
		);
	});

	router.AddSession("POST", "auth/totp/confirm", 0, [&s](Request& req, Reply reply) {
		if (req.caller->via_token) {
			reply(Response::Error(403, "forbidden", "log in to enroll TOTP; an API token cannot"));
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto code = StringField(*body, "code");
		if (!code || code->empty() || code->size() > 16) {
			reply(Response::Error(400, "invalid", "send {\"code\": ...}"));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<AuthService::Confirmed>(
			s.loop,
			[&s, caller, info, code = *code](WorkerContext& ctx) {
				return s.auth.ConfirmEnroll(*ctx.store, caller, code, info);
			},
			[reply](AuthService::Confirmed c) {
				reply(c.outcome.ok() ? Ok(json{{"ok", true}, {"recovery_codes", c.recovery_codes}}) : FromOutcome(c.outcome));
			}
		);
	});
}

} // namespace hs::control::api
