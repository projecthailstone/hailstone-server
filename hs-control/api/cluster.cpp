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
// POST cluster/cold-start (cluster.manage; docs/server/world-ha.md 4.1, step5-plan.md 1.10, slice W5-4b).
//
// Body {"yes": true, "restart": true, "force": false}. With "restart" and nodes, a node that is not connected (or not
// compatible) and may run zones refuses the request first (409 unreachable; nothing written). The request row is
// written next (hs_counters 'cold_start'; the next world leader takes it at boot, within 10 minutes). Then, with
// "restart" and nodes that run world: every running zone process is stopped; only when every stop succeeded is world
// restarted and the zone processes started again, each step waiting for the nodes' answers. A failed stop aborts:
// the request is withdrawn, the zones that stopped are started again, and world is not touched. "force" skips both
// checks. Answers 200 {requested, restarted, aborted, zones_stopped, worlds_restarted, zones_started, errors[]}; 202
// with restarted false when there was nothing to restart (the next world start is cold). Audited cluster.cold_start.

#include "hs-control/api/common.h"
#include "hs-control/cold_start.h"
#include "hs-control/node_links.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_node_protocol.h"
#include "common/hs_world_handover.h"
#include "common/hs_world_warm.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <memory>

namespace hs::control::api {

namespace {

namespace cs     = hs::control::cold_start;
namespace proto  = hs::control::protocol;
namespace nproto = hs::node::protocol;
using http::Reply;
using http::Request;
using http::Response;

constexpr uint64_t kStopWaitMs = 120000; // a zone stop answers once the process is gone

struct Run {
	Services&           s;
	Reply               reply;
	hs::audit::Entry    audit;
	cs::Plan            plan;
	size_t              pending = 0;
	size_t              stopped = 0, restarted = 0, started = 0;
	bool                force   = false;
	bool                aborted = false;
	std::vector<cs::Target>  stopped_ok; // the zone stops that succeeded (started again on an abort)
	std::vector<std::string> errors;

	Run(Services& services, Reply r, hs::audit::Entry e, cs::Plan p)
		: s(services), reply(std::move(r)), audit(std::move(e)), plan(std::move(p)) {}
};

void Audit(Services& s, hs::audit::Entry e)
{
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

bool Good(const NodeLinks::Result& r)
{
	return r.answered && r.status == proto::Status::Ok;
}

std::string Why(const NodeLinks::Result& r)
{
	return r.answered ? r.body.value("message", std::string(proto::StatusName(r.status))) : r.error;
}

void Finish(const std::shared_ptr<Run>& run)
{
	const json out{
		{"requested", !run->aborted},
		{"restarted", !run->aborted},
		{"aborted", run->aborted},
		{"zones_stopped", run->stopped},
		{"worlds_restarted", run->restarted},
		{"zones_started", run->started},
		{"errors", run->errors},
	};
	run->audit.result  = run->errors.empty() ? "ok" : "failed";
	run->audit.message = fmt::format("{}{} zone processes stopped, {} worlds restarted, {} zone processes started{}",
		run->aborted ? "aborted (a zone stop failed; the request was withdrawn, world not restarted): " : "",
		run->stopped, run->restarted, run->started, run->errors.empty() ? "" : "; " + fmt::format("{}", fmt::join(run->errors, "; ")));
	LogInfo("[cluster.cold_start] by [{}]: {}", run->audit.admin_name, run->audit.message);
	Audit(run->s, run->audit);
	run->reply(Ok(out));
}

// Sends `op` to every target; `then` runs once every node answered (or timed out). `ok`: the targets that succeeded.
void Each(const std::shared_ptr<Run>& run, const std::vector<cs::Target>& targets, const char* op, size_t Run::*count,
	uint64_t timeout_ms, std::function<void()> then, std::vector<cs::Target> Run::*ok = nullptr)
{
	if (targets.empty()) {
		then();
		return;
	}
	run->pending = targets.size();
	for (const auto& t : targets) {
		run->s.nodes->Request(t.node, op, json{{"name", t.name}}, [run, t, op, count, then, ok](NodeLinks::Result r) {
			if (Good(r)) {
				++((*run).*count);
				if (ok) {
					((*run).*ok).push_back(t);
				}
			}
			else {
				run->errors.push_back(fmt::format("{} {}/{}: {}", op, t.node, t.name, Why(r)));
			}
			if (--run->pending == 0) {
				then();
			}
		}, timeout_ms);
	}
}

} // namespace

void RegisterCluster(http::Router& router, Services& s)
{
	router.AddSession("POST", "cluster/cold-start", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!BeginManual(s, reply)) return;
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		bool        restart = true, force = false;
		std::string error;
		if (!cs::ParseRequest(*body, restart, force, error)) {
			reply(Response::Error(400, "invalid", error));
			return;
		}
		hs::audit::Entry e;
		e.source      = req.caller->AuditSource();
		e.admin_id    = req.caller->admin_id;
		e.admin_name  = req.caller->name;
		e.role        = auth::RoleName(req.caller->role);
		e.request_id  = req.request_id;
		e.action      = "cluster.cold_start";
		e.target_type = "cluster";
		e.target_key  = restart ? (force ? "restart-force" : "restart") : "request";

		// zones world cannot stop would keep their players while the new world clears: refuse before writing anything
		if (restart && s.nodes && !force) {
			const auto unreachable = cs::PlanFrom(s.nodes->Json()).unreachable;
			if (!unreachable.empty()) {
				e.result  = "refused";
				e.message = fmt::format("nodes not connected (or not compatible) that may run zones: {}",
					fmt::join(unreachable, ", "));
				Audit(s, e);
				reply(Response::Error(409, "unreachable", fmt::format(
					"Not every zone process can be stopped: {}. Nothing was written. Bring those nodes back, or send "
					"\"force\": true (their zones keep players while the new world clears).", e.message)));
				return;
			}
		}

		s.workers.Then<std::string>(
			s.loop,
			[](WorkerContext& ctx) -> std::string {
				if (!ctx.connected) {
					return "no database connection";
				}
				auto r = ctx.db.QueryDatabase(hs::warm::ColdRequestSetSql());
				if (!r.Success()) {
					return "cannot write hs_counters (is custom migration 17 applied?)";
				}
				// D5-5: a planned handover's mark not yet taken must not keep the content version over a cold start
				ctx.db.QueryDatabase(hs::world_handover::ClearSql());
				return std::string();
			},
			[&s, e, reply, restart, force](std::string failed) mutable {
				if (!failed.empty()) {
					e.result  = "error";
					e.message = failed;
					Audit(s, e);
					reply(Response::Error(500, "internal", failed));
					return;
				}
				auto plan = s.nodes && restart ? cs::PlanFrom(s.nodes->Json()) : cs::Plan{};
				if (!restart || plan.worlds.empty()) {
					const auto why = !restart ? "restart was false" : !s.nodes ? "this hs-control has no node listener"
						: "no connected node runs world";
					e.result  = "ok";
					e.message = fmt::format("request written; nothing restarted ({}): the next world start is cold", why);
					Audit(s, e);
					reply(Ok(json{
						{"requested", true},
						{"restarted", false},
						{"message", fmt::format("The next world start (within {} minutes) is cold; {}. Stop the zones, "
							"then restart world.", hs::warm::kColdRequestMaxAgeS / 60, why)},
					}, 202));
					return;
				}
				auto run   = std::make_shared<Run>(s, reply, e, std::move(plan));
				run->force = force;
				LogInfo("[cluster.cold_start] by [{}]: stopping [{}] zone processes, then restarting [{}] worlds{}",
					e.admin_name, run->plan.zones.size(), run->plan.worlds.size(), force ? " (forced)" : "");
				Each(run, run->plan.zones, nproto::op::kStop, &Run::stopped, kStopWaitMs, [run] {
					if (!run->errors.empty() && !run->force) {
						// a zone still runs: a cold world would clear under its players. Withdraw the request, start what
						// stopped again, leave world alone.
						run->aborted = true;
						LogWarning("[cluster.cold_start] by [{}]: a zone stop failed; aborting", run->audit.admin_name);
						run->s.workers.Then<bool>(
							run->s.loop,
							[](WorkerContext& ctx) {
								return ctx.connected && ctx.db.QueryDatabase(hs::warm::ColdRequestDropSql()).Success();
							},
							[run](bool dropped) {
								if (!dropped) {
									run->errors.push_back("the cold-start request could not be withdrawn: the next world "
										"start within 10 minutes is cold");
								}
								Each(run, run->stopped_ok, nproto::op::kStart, &Run::started, 0, [run] { Finish(run); });
							}
						);
						return;
					}
					Each(run, run->plan.worlds, nproto::op::kRestart, &Run::restarted, kStopWaitMs, [run] {
						Each(run, run->plan.zones, nproto::op::kStart, &Run::started, 0, [run] { Finish(run); });
					});
				}, &Run::stopped_ok);
			}
		);
	});
}

} // namespace hs::control::api
