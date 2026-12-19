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
// Backups (docs/server/hot-patch-ops.md 12.3.1 and 13.4; slice D5-10):
//
//   GET  backups?kind=&limit=&after=   backups.read  {summary, items, next}: the summary (stream, last dumps and LAN
//                                                    copies, pending runs, alerts) and hs_backup_runs newest first
//   POST backups/run {kind, from}      backups.run   202 {id, kind, state: "requested"}: a dump, a LAN copy
//                                                    ("archive") or a restore test ("restore_test", slice D5-11;
//                                                    `from` "disk", the default, or "lan") now. The backup container
//                                                    claims the row within 15 s. 409 busy when one of that kind is
//                                                    requested or running
//
// A request is audited backup.run (refusals too).

#include "hs-control/api/common.h"
#include "hs-control/backups.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"

#include <ctime>

namespace hs::control::api {

namespace {

namespace bk = hs::control::backups;
using http::Reply;
using http::Request;
using http::Response;

hs::audit::Entry AuditOf(const Request& req, const std::string& kind)
{
	hs::audit::Entry e;
	e.source      = req.caller->AuditSource();
	e.admin_id    = req.caller->admin_id;
	e.admin_name  = req.caller->name;
	e.role        = auth::RoleName(req.caller->role);
	e.request_id  = req.request_id;
	e.action      = "backup.run";
	e.target_type = "backup";
	e.target_key  = kind;
	return e;
}

void AuditRun(Services& s, hs::audit::Entry e, const std::string& result, const std::string& message)
{
	e.result  = result;
	e.message = message;
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

bool Digits(const std::string& v, size_t max)
{
	return !v.empty() && v.size() <= max && v.find_first_not_of("0123456789") == std::string::npos;
}

} // namespace

void RegisterBackups(http::Router& router, Services& s)
{
	router.AddSession("GET", "backups", auth::kBackupsRead, [&s](Request& req, Reply reply) {
		const std::string kind = req.QueryParam("kind").value_or("");
		if (!kind.empty() && !bk::KnownKind(kind)) {
			reply(Response::Error(400, "invalid", "kind is stream, dump, archive or restore_test"));
			return;
		}
		int limit = 50;
		if (auto l = req.QueryParam("limit"); l && !l->empty()) {
			if (!Digits(*l, 3) || std::stoi(*l) < 1 || std::stoi(*l) > 500) {
				reply(Response::Error(400, "invalid", "limit is 1 to 500"));
				return;
			}
			limit = std::stoi(*l);
		}
		uint64_t before = 0;
		if (auto a = req.QueryParam("after"); a && !a->empty()) {
			if (!Digits(*a, 19)) {
				reply(Response::Error(400, "invalid", "bad cursor"));
				return;
			}
			before = std::stoull(*a);
		}
		struct Out {
			bool                 ok = false;
			std::string          error;
			std::vector<bk::Run> summary_rows, items;
		};
		s.workers.Then<Out>(
			s.loop,
			[kind, limit, before](WorkerContext& ctx) {
				Out o;
				if (!ctx.connected) {
					o.error = "no database connection";
					return o;
				}
				o.ok = bk::SummaryRows(ctx.db, o.summary_rows, o.error) &&
				       bk::ListRuns(ctx.db, kind, limit, before, o.items, o.error);
				return o;
			},
			[reply, limit](Out o) {
				if (!o.ok) {
					reply(Response::Error(
						500, "internal", "cannot read hs_backup_runs (is custom migration 27 applied?): " + o.error));
					return;
				}
				json items = json::array();
				for (const auto& r : o.items) {
					items.push_back(bk::RunJson(r));
				}
				json next = nullptr;
				if (static_cast<int>(o.items.size()) == limit && !o.items.empty()) {
					next = std::to_string(o.items.back().id);
				}
				reply(Ok(json{
					{"summary", bk::Summary(o.summary_rows, static_cast<int64_t>(std::time(nullptr)))},
					{"items", items},
					{"next", next},
				}));
			}
		);
	});

	router.AddSession("POST", "backups/run", auth::kBackupsRun, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto kind = StringField(*body, "kind");
		if (!kind || !bk::RunnableKind(*kind)) {
			reply(Response::Error(400, "invalid", "kind is dump, archive or restore_test"));
			return;
		}
		std::string from;
		if (body->contains("from") && !(*body)["from"].is_null()) {
			auto f = StringField(*body, "from");
			if (*kind != "restore_test" || !f || !bk::RestoreSource(*f)) {
				reply(Response::Error(400, "invalid", "from is disk or lan, for a restore_test only"));
				return;
			}
			from = *f;
		}
		struct Out {
			bk::RequestResult result = bk::RequestResult::Error;
			uint64_t          id = 0, existing = 0;
			std::string       error;
		};
		json detail = json{{"source", req.caller->AuditSource()}, {"request_id", req.request_id}};
		if (*kind == "restore_test") {
			detail["from"] = from.empty() ? "disk" : from;
		}
		const std::string who = req.caller->name;
		s.workers.Then<Out>(
			s.loop,
			[k = *kind, who, detail](WorkerContext& ctx) {
				Out o;
				if (!ctx.connected) {
					o.error = "no database connection";
					return o;
				}
				o.result = bk::Request(ctx.db, k, who, detail, o.id, o.existing, o.error);
				return o;
			},
			[&s, audit = AuditOf(req, *kind), reply, k = *kind](Out o) {
				switch (o.result) {
				case bk::RequestResult::Ok:
					AuditRun(s, audit, "ok", "run " + std::to_string(o.id));
					reply(Ok(json{{"id", o.id}, {"kind", k}, {"state", "requested"}}, 202));
					return;
				case bk::RequestResult::Busy: {
					const auto msg = "a " + k + " is already requested or running" +
					                 (o.existing ? " (run " + std::to_string(o.existing) + ")" : std::string());
					AuditRun(s, audit, "refused", msg);
					reply(Response::Error(409, "busy", msg));
					return;
				}
				case bk::RequestResult::Error:
					AuditRun(s, audit, "error", o.error);
					reply(Response::Error(500, "internal", "cannot write hs_backup_runs (is custom migration 27 applied?): " + o.error));
					return;
				}
			}
		);
	});
}

} // namespace hs::control::api
