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
// admins (admins.manage) and tokens (a caller's own API tokens) (docs/server/management.md, "Endpoints").

#include "hs-control/api/common.h"

#include "common/strings.h"

namespace hs::control::api {

namespace {

using auth::AuthService;
using http::Reply;
using http::Request;
using http::Response;

std::optional<uint32_t> IdParam(const Request& req)
{
	auto it = req.params.find("id");
	if (it == req.params.end() || it->second.empty() || it->second.size() > 10) {
		return std::nullopt;
	}
	for (char c : it->second) {
		if (c < '0' || c > '9') {
			return std::nullopt;
		}
	}
	const auto v = std::stoull(it->second);
	if (v == 0 || v > 0xffffffffull) {
		return std::nullopt;
	}
	return static_cast<uint32_t>(v);
}

// Hashes a fresh temporary password on the pool, then runs `apply(hash)` on a worker; answers with the password.
void WithTemporaryPassword(
	Services& s, Reply reply, std::function<auth::Outcome(WorkerContext&, const std::string& hash)> apply,
	std::function<json()> extra = nullptr
)
{
	auto password     = TemporaryPassword();
	const bool queued = s.passwords.Submit([&s, reply, apply, extra, password] {
		auto hash = auth::HashPassword(password);
		s.workers.Then<auth::Outcome>(
			s.loop, [apply, hash](WorkerContext& ctx) { return apply(ctx, hash); },
			[reply, password, extra](auth::Outcome o) {
				if (!o.ok()) {
					reply(FromOutcome(o));
					return;
				}
				json j = extra ? extra() : json::object();
				j["temporary_password"] = password;
				reply(Ok(j, 200));
			}
		);
	});
	if (!queued) {
		reply(Response::Error(429, "busy", "too many password checks waiting; try again in a second"));
	}
}

} // namespace

void RegisterAdmins(http::Router& router, Services& s)
{
	router.AddSession("GET", "admins", auth::kAdminsManage, [&s](Request&, Reply reply) {
		s.workers.Then<std::vector<auth::Account>>(
			s.loop, [](WorkerContext& ctx) { return ctx.store->Accounts(); },
			[reply](std::vector<auth::Account> accounts) {
				json items = json::array();
				for (const auto& a : accounts) {
					items.push_back(AccountJson(a));
				}
				reply(Ok(json{{"items", items}, {"next", nullptr}}));
			}
		);
	});

	router.AddSession("POST", "admins", auth::kAdminsManage, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto name = StringField(*body, "name");
		auto role = StringField(*body, "role");
		auto r    = role ? auth::ParseRole(*role) : std::nullopt;
		if (!name || !r) {
			reply(Response::Error(
				400, "invalid", "send {\"name\": ..., \"role\": \"admin\"|\"gm\"|\"content_developer\"|\"read_only\"|\"owner\"}"
			));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		// Refuse before hashing what would be refused anyway.
		if (!auth::ValidName(*name)) {
			reply(Response::Error(400, "invalid", "a name is 1 to 64 of A-Z a-z 0-9 _ . -"));
			return;
		}
		if (!auth::CanAssign(caller.role, *r)) {
			reply(Response::Error(403, "forbidden", "your role cannot create that role"));
			return;
		}
		if (caller.via_token) {
			reply(Response::Error(403, "forbidden", "accounts are managed from a login session, not with an API token"));
			return;
		}
		auto id = std::make_shared<uint32_t>(0);
		WithTemporaryPassword(
			s, reply,
			[&s, caller, info, name = *name, role = *r, id](WorkerContext& ctx, const std::string& hash) {
				auto c = s.auth.CreateAccount(*ctx.store, caller, name, role, hash, info);
				*id    = c.id;
				return c.outcome;
			},
			[id, name = *name, role = *role] { return json{{"id", *id}, {"name", name}, {"role", role}}; }
		);
	});

	router.AddSession("PATCH", "admins/{id}", auth::kAdminsManage, [&s](Request& req, Reply reply) {
		auto id = IdParam(req);
		if (!id) {
			reply(Response::Error(400, "invalid", "bad account id"));
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		AuthService::AccountChange change;
		if (auto it = body->find("role"); it != body->end()) {
			auto r = it->is_string() ? auth::ParseRole(it->get<std::string>()) : std::nullopt;
			if (!r) {
				reply(Response::Error(400, "invalid", "role must be owner, admin, gm, content_developer or read_only"));
				return;
			}
			change.role = r;
		}
		if (auto it = body->find("disabled"); it != body->end()) {
			if (!it->is_boolean()) {
				reply(Response::Error(400, "invalid", "disabled must be true or false"));
				return;
			}
			change.disabled = it->get<bool>();
		}
		if (auto it = body->find("grants"); it != body->end()) {
			// Only [] (clearing) is accepted until step 5: quests.edit is owner and admin only (step4-plan.md answer 34).
			if (!it->is_array()) {
				reply(Response::Error(400, "invalid", "grants must be a list"));
				return;
			}
			uint32_t g = 0;
			for (const auto& v : *it) {
				if (!v.is_string() || v.get<std::string>() != "quests.edit") {
					reply(Response::Error(400, "invalid", "the only grant is quests.edit"));
					return;
				}
				g |= auth::kGrantQuestsEdit;
			}
			change.grants = g;
		}
		if (!change.role && !change.disabled && !change.grants) {
			reply(Response::Error(400, "invalid", "send at least one of role, disabled, grants"));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<std::pair<auth::Outcome, std::optional<auth::Account>>>(
			s.loop,
			[&s, caller, info, id = *id, change](WorkerContext& ctx) {
				auto o = s.auth.ChangeAccount(*ctx.store, caller, id, change, info);
				return std::make_pair(o, o.ok() ? ctx.store->AccountById(id) : std::nullopt);
			},
			[reply](std::pair<auth::Outcome, std::optional<auth::Account>> r) {
				if (!r.first.ok()) {
					reply(FromOutcome(r.first));
					return;
				}
				reply(Ok(r.second ? AccountJson(*r.second) : json{{"ok", true}}));
			}
		);
	});

	router.AddSession("POST", "admins/{id}/reset", auth::kAdminsManage, [&s](Request& req, Reply reply) {
		auto id = IdParam(req);
		if (!id) {
			reply(Response::Error(400, "invalid", "bad account id"));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<auth::Outcome>(
			s.loop, [&s, caller, id = *id](WorkerContext& ctx) { return s.auth.MayManage(*ctx.store, caller, id); },
			[&s, reply, caller, info, id = *id](auth::Outcome o) {
				if (!o.ok()) {
					reply(FromOutcome(o));
					return;
				}
				WithTemporaryPassword(
					s, reply,
					[&s, caller, info, id](WorkerContext& ctx, const std::string& hash) {
						return s.auth.ResetAccount(*ctx.store, caller, id, hash, info);
					},
					[id] { return json{{"id", id}}; }
				);
			}
		);
	});

	// GET tokens: the caller's own; GET tokens?admin=ID: that account's (admins.manage, an account the caller manages).
	router.AddSession("GET", "tokens", 0, [&s](Request& req, Reply reply) {
		std::optional<uint32_t> of;
		if (auto admin = req.QueryParam("admin")) {
			Request probe;
			probe.params["id"] = *admin;
			of = IdParam(probe);
			if (!of) {
				reply(Response::Error(400, "invalid", "admin is an account id"));
				return;
			}
		}
		auto caller = *req.caller;
		s.workers.Then<AuthService::TokenList>(
			s.loop, [&s, caller, of](WorkerContext& ctx) { return s.auth.ListTokens(*ctx.store, caller, of); },
			[reply](AuthService::TokenList list) {
				if (!list.outcome.ok()) {
					reply(FromOutcome(list.outcome));
					return;
				}
				json items = json::array();
				for (const auto& t : list.items) {
					items.push_back(TokenJson(t));
				}
				reply(Ok(json{{"items", items}, {"next", nullptr}}));
			}
		);
	});

	router.AddSession("POST", "tokens", 0, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto name    = StringField(*body, "name");
		auto role    = StringField(*body, "role");
		auto expires = StringField(*body, "expires", "30d");
		if (!name || !role || !expires) {
			reply(Response::Error(400, "invalid", "send {\"name\": ..., \"role\"?: ..., \"expires\"?: \"30d\"}"));
			return;
		}
		std::optional<auth::Role> r;
		if (!role->empty()) {
			r = auth::ParseRole(*role);
			if (!r) {
				reply(Response::Error(400, "invalid", "role must be owner, admin, gm, content_developer or read_only"));
				return;
			}
		}
		auto seconds = auth::ParseDuration(*expires);
		if (!seconds) {
			reply(Response::Error(400, "invalid", "expires is like 30d, 12h or 90m"));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<AuthService::NewToken>(
			s.loop,
			[&s, caller, info, name = *name, r, seconds = *seconds](WorkerContext& ctx) {
				return s.auth.CreateToken(*ctx.store, caller, name, r, seconds, info);
			},
			[reply](AuthService::NewToken t) {
				if (!t.outcome.ok()) {
					reply(FromOutcome(t.outcome));
					return;
				}
				auto j     = TokenJson(t.row);
				j["token"] = t.token;
				reply(Ok(j, 201));
			}
		);
	});

	router.AddSession("DELETE", "tokens/{id}", 0, [&s](Request& req, Reply reply) {
		auto id = IdParam(req);
		if (!id) {
			reply(Response::Error(400, "invalid", "bad token id"));
			return;
		}
		auto caller = *req.caller;
		auto info   = InfoOf(req);
		s.workers.Then<auth::Outcome>(
			s.loop,
			[&s, caller, info, id = *id](WorkerContext& ctx) { return s.auth.RevokeToken(*ctx.store, caller, id, info); },
			[reply](auth::Outcome o) { reply(o.ok() ? Ok(json{{"ok", true}}) : FromOutcome(o)); }
		);
	});
}

} // namespace hs::control::api
