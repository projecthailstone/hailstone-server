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
// GET audit (audit.read) and GET audit/verify (owner) (docs/server/management.md, "The audit log").

#include "hs-control/api/common.h"

#include "common/hs_audit.h"

namespace hs::control::api {

namespace {

using http::Reply;
using http::Request;
using http::Response;

json OptJson(const std::optional<std::string>& v)
{
	return v ? json(*v) : json(nullptr);
}

json OptNumber(const std::optional<std::string>& v)
{
	if (!v) {
		return nullptr;
	}
	try {
		return json(std::stoull(*v));
	}
	catch (...) {
		return json(*v);
	}
}

json RowJson(const hs::audit::Row& r)
{
	return json{
		{"id", r.id},
		{"at", OptJson(r.at)},
		{"source", OptJson(r.source)},
		{"admin_id", OptNumber(r.admin_id)},
		{"admin_name", OptJson(r.admin_name)},
		{"role", OptJson(r.role)},
		{"request_id", OptJson(r.request_id)},
		{"action", OptJson(r.action)},
		{"result", OptJson(r.result)},
		{"target_type", OptJson(r.target_type)},
		{"target_key", OptJson(r.target_key)},
		{"changeset_id", OptNumber(r.changeset_id)},
		{"content_version", OptNumber(r.content_version)},
		{"before", OptJson(r.before)},
		{"after", OptJson(r.after)},
		{"message", OptJson(r.message)},
		{"seal_seq", r.seal_seq ? json(*r.seal_seq) : json(nullptr)},
	};
}

// "1h" style (relative, seconds ago) or an absolute "YYYY-MM-DD[ HH:MM:SS]".
bool TimeParam(const std::optional<std::string>& v, std::string& absolute, int64_t& ago)
{
	if (!v || v->empty()) {
		return true;
	}
	if (auto d = auth::ParseDuration(*v)) {
		ago = *d;
		return true;
	}
	// Digits, '-', ':', ' ' and 'T' only (it goes into SQL quoted, but keep it plain).
	if (v->size() > 19) {
		return false;
	}
	for (char c : *v) {
		if (!((c >= '0' && c <= '9') || c == '-' || c == ':' || c == ' ' || c == 'T')) {
			return false;
		}
	}
	absolute = *v;
	for (auto& c : absolute) {
		if (c == 'T') {
			c = ' ';
		}
	}
	return true;
}

} // namespace

void RegisterAudit(http::Router& router, Services& s)
{
	router.AddSession("GET", "audit", auth::kAuditRead, [&s](Request& req, Reply reply) {
		hs::audit::Filter f;
		f.actor  = req.QueryParam("actor").value_or("");
		f.action = req.QueryParam("action").value_or("");
		f.target = req.QueryParam("target").value_or("");
		if (!TimeParam(req.QueryParam("since"), f.since, f.since_seconds_ago) ||
		    !TimeParam(req.QueryParam("until"), f.until, f.until_seconds_ago)) {
			reply(Response::Error(400, "invalid", "since and until are like 1h, 2d or 2026-12-12 10:00:00"));
			return;
		}
		if (auto limit = req.QueryParam("limit")) {
			auto n = auth::ParseDuration(*limit); // digits only: a plain number
			if (!n || limit->find_first_not_of("0123456789") != std::string::npos || *n > 500) {
				reply(Response::Error(400, "invalid", "limit is 1 to 500"));
				return;
			}
			f.limit = static_cast<int>(*n);
		}
		if (auto after = req.QueryParam("after"); after && !after->empty()) {
			if (after->find_first_not_of("0123456789") != std::string::npos || after->size() > 19) {
				reply(Response::Error(400, "invalid", "bad cursor"));
				return;
			}
			f.before_id = std::stoull(*after);
		}
		s.workers.Then<std::pair<bool, std::vector<hs::audit::Row>>>(
			s.loop,
			[f](WorkerContext& ctx) {
				std::vector<hs::audit::Row> rows;
				const bool ok = hs::audit::Query(ctx.db, f, rows);
				return std::make_pair(ok, std::move(rows));
			},
			[reply, limit = f.limit](std::pair<bool, std::vector<hs::audit::Row>> r) {
				if (!r.first) {
					reply(Response::Error(500, "internal", "cannot read the audit log"));
					return;
				}
				json items = json::array();
				for (const auto& row : r.second) {
					items.push_back(RowJson(row));
				}
				json next = nullptr;
				if (static_cast<int>(r.second.size()) == limit && !r.second.empty()) {
					next = std::to_string(r.second.back().id);
				}
				reply(Ok(json{{"items", items}, {"next", next}}));
			}
		);
	});

	router.AddSession("GET", "audit/verify", auth::kAuditVerify, [&s](Request&, Reply reply) {
		s.workers.Then<hs::audit::VerifyReport>(
			s.loop, [](WorkerContext& ctx) { return hs::audit::Verify(ctx.db); },
			[reply](hs::audit::VerifyReport v) {
				if (v.error) {
					reply(Response::Error(500, "internal", "cannot read the audit log: " + v.problem));
					return;
				}
				json brk = nullptr;
				if (v.break_seq) {
					brk = json{{"seal_seq", v.break_seq}, {"id", v.break_id}};
				}
				reply(Ok(json{
					{"ok", v.ok},
					{"checked", v.checked},
					{"head_seq", v.head_seq},
					{"break", brk},
					{"problem", v.problem},
					{"old_unsealed", v.old_unsealed},
				}));
			}
		);
	});
}

} // namespace hs::control::api
