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

// Helpers shared by the API sections (not a public interface).

#include "hs-control/api/api.h"
#include "hs-control/auth/password.h"
#include "hs-control/auth/service.h"
#include "hs-control/workers.h"

#include "common/json/json.hpp"

#include <optional>
#include <string>

namespace hs::control::api {

using json = nlohmann::json;

// JSON text, never throwing on bytes that are not UTF-8 (they become U+FFFD).
inline std::string Dump(const json& j)
{
	return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

inline http::Response Ok(const json& j, int status = 200)
{
	return http::Response::Json(status, Dump(j));
}

inline http::Response FromOutcome(const auth::Outcome& o)
{
	return http::Response::Error(o.status, o.error, o.message);
}

// The body as a JSON object; nullopt (and the 400 sent) otherwise.
inline std::optional<json> BodyObject(const http::Request& req, const http::Reply& reply)
{
	auto j = json::parse(req.body, nullptr, false);
	if (j.is_discarded() || !j.is_object()) {
		reply(http::Response::Error(400, "invalid", "the body must be a JSON object"));
		return std::nullopt;
	}
	return j;
}

// A string member: absent gives `fallback`; present and not a string gives nullopt.
inline std::optional<std::string> StringField(const json& j, const char* name, const std::string& fallback = "")
{
	auto it = j.find(name);
	if (it == j.end() || it->is_null()) {
		return fallback;
	}
	if (!it->is_string()) {
		return std::nullopt;
	}
	return it->get<std::string>();
}

inline auth::RequestInfo InfoOf(const http::Request& req)
{
	auth::RequestInfo info;
	info.request_id = req.request_id;
	info.user_agent = req.Header("user-agent").value_or("");
	info.remote_ip  = req.remote_ip;
	info.source     = req.caller ? req.caller->AuditSource() : "web";
	return info;
}

inline json CallerJson(const auth::Caller& c)
{
	return json{
		{"id", c.admin_id},
		{"name", c.name},
		{"role", auth::RoleName(c.role)},
		{"permissions", auth::PermissionNames(c.perms)},
		{"kind", c.kind},
		{"via_token", c.via_token},
		{"must_change_password", c.must_change_password},
	};
}

inline json TimeOrNull(int64_t t)
{
	return t ? json(t) : json(nullptr);
}

inline json AccountJson(const auth::Account& a)
{
	json grants = json::array();
	if (a.grants & auth::kGrantQuestsEdit) {
		grants.push_back("quests.edit");
	}
	return json{
		{"id", a.id},
		{"name", a.name},
		{"role", auth::RoleName(a.role)},
		{"grants", grants},
		{"disabled", a.disabled},
		{"must_change_password", a.must_change_password},
		{"totp_enrolled", !a.totp_secret.empty()},
		{"locked_until", TimeOrNull(a.locked_until)},
		{"created_at", TimeOrNull(a.created_at)},
		{"created_by", a.created_by},
		{"last_login_at", TimeOrNull(a.last_login_at)},
	};
}

inline json TokenJson(const auth::Token& t)
{
	return json{
		{"id", t.id},
		{"admin_id", t.admin_id},
		{"name", t.name},
		{"role", auth::RoleName(t.role)},
		{"created_at", TimeOrNull(t.created_at)},
		{"last_used_at", TimeOrNull(t.last_used_at)},
		{"expires_at", TimeOrNull(t.expires_at)},
		{"revoked_at", TimeOrNull(t.revoked_at)},
	};
}

// A temporary password: 24 base32 characters (120 bits).
std::string TemporaryPassword();

} // namespace hs::control::api
