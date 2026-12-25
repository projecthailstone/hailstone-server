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
// POST world/handover (cluster.manage; docs/server/hot-patch-ops.md 8.2 and 13.4, step5-plan.md 1.10, slice D5-5):
// the planned world handover as one operation with a result (hs-control/world_restart.h has the steps).
//
// Body (all optional): {"force": bool, "standby": "<entry>", "node": "<node>", "release": "<release folder>",
// "any_build": bool, "restart_ucs": bool, "restart_login": bool, "standby_wait_s", "leader_wait_s", "serving_wait_s"}. "release" (the
// deploy's world phase by hand: the new leader runs that release's world) needs deploy.run as well.
//
// Answers 200 with the result when another world leads ({"result": "done", "old_leader", "new_leader", "leader_ms",
// "serving_ms", "within_target", ...}), 409 with it when refused (no world leads, no standby and nothing to start,
// world's own refusal), 502 when a step failed or timed out; 409 "busy" while another handover runs; 503 without a link
// to world. Audited world.handover (target the old and new leader, the timings in the message).

#include "hs-control/api/common.h"
#include "hs-control/node_links.h"
#include "hs-control/world_link.h"
#include "hs-control/world_restart.h"

#include "common/eqemu_logsys.h"
#include "common/event/timer.h"
#include "common/hs_audit.h"
#include "common/hs_cluster.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <list>
#include <memory>

namespace hs::control::api {

namespace {

namespace wr    = hs::control::world_restart;
namespace proto = hs::control::protocol;
using http::Reply;
using http::Request;
using http::Response;

bool g_running = false; // one handover at a time (on the event loop)

wr::Env::Answer FromResult(const protocol::PendingRequests::Result& r)
{
	wr::Env::Answer a;
	a.answered = r.answered;
	a.ok       = r.answered && r.status == proto::Status::Ok;
	a.body     = r.body.is_object() ? r.body : json::object();
	a.error    = r.error;
	return a;
}

// The steps' Env on hs-control: the workers' DB connections, the node links, the world link and the event loop.
class LiveEnv : public wr::Env {
public:
	explicit LiveEnv(Services& s) : m_s(s) {}

	uint64_t NowMs() override { return SteadyMs(); }

	void After(uint64_t ms, std::function<void()> fn) override
	{
		m_timers.push_back(std::make_unique<EQ::Timer>(ms, false, [fn = std::move(fn)](EQ::Timer*) { fn(); }));
	}

	void ReadWorlds(std::function<void(std::optional<std::vector<wr::WorldRow>>)> done) override
	{
		m_s.workers.Then<std::optional<std::vector<wr::WorldRow>>>(
			m_s.loop,
			[](WorkerContext& ctx) -> std::optional<std::vector<wr::WorldRow>> {
				if (!ctx.connected) {
					return std::nullopt;
				}
				auto r = ctx.db.QueryDatabase(wr::WorldRowsSql());
				if (!r.Success()) {
					return std::nullopt;
				}
				std::vector<wr::WorldRow> rows;
				for (auto row : r) {
					wr::WorldRow w;
					w.holder_id = row[0] ? row[0] : "";
					w.role      = row[1] ? std::atoi(row[1]) : 0;
					w.age_ms    = row[2] ? std::strtoll(row[2], nullptr, 10) : -1;
					w.machine   = row[3] ? row[3] : "";
					w.pid       = row[4] ? static_cast<uint32_t>(std::strtoul(row[4], nullptr, 10)) : 0;
					w.build     = row[5] ? row[5] : "";
					w.epoch     = row[6] ? std::strtoull(row[6], nullptr, 10) : 0;
					rows.push_back(std::move(w));
				}
				return rows;
			},
			std::move(done)
		);
	}

	json Nodes() override { return m_s.nodes ? m_s.nodes->Json() : json::object(); }

	void NodeRequest(const std::string& node, const std::string& op, json fields, std::function<void(Answer)> done,
		uint64_t timeout_ms) override
	{
		if (!m_s.nodes) {
			Answer a;
			a.error = "this hs-control has no node listener (control.host_port)";
			done(a);
			return;
		}
		m_s.nodes->Request(node, op, std::move(fields), [done = std::move(done)](NodeLinks::Result r) {
			done(FromResult(r));
		}, timeout_ms);
	}

	void Handover(json body, std::function<void(Answer)> done, uint64_t timeout_ms) override
	{
		body.erase("op");
		m_s.world->Request(hs::cluster::op::kWorldHandover, std::move(body), [done = std::move(done)](WorldLink::Result r) {
			done(FromResult(r));
		}, timeout_ms);
	}

	bool WorldConnected() override { return m_s.world && m_s.world->Connected(); }

	void Note(const std::string& line) override { LogInfo("{}", line); }

private:
	Services&                              m_s;
	std::list<std::unique_ptr<EQ::Timer>> m_timers;
};

void Audit(Services& s, hs::audit::Entry e)
{
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

} // namespace

void DeployHandover(Services& s, const std::string& release, const std::string& by,
	std::function<void(bool, const std::string&)> done)
{
	if (!s.world || g_running) {
		done(false, "world link unavailable or handover in progress");
		return;
	}
	wr::Options o;
	o.release = release;
	o.admin = by;
	o.source = "deploy";
	o.restart_login = o.restart_ucs = true;
	g_running = true;
	auto env = std::make_shared<LiveEnv>(s);
	wr::Run(*env, o, [&s, env, done](wr::Result r) {
		g_running = false;
		done(r.result == "done" && r.errors.empty(), r.message);
		s.loop.Post([env] {});
	});
}

void RegisterWorldHandover(http::Router& router, Services& s)
{
	router.AddSession("POST", "world/handover", auth::kClusterManage, [&s](Request& req, Reply reply) {
		if (!BeginManual(s, reply)) return;
		json body = json::object();
		if (req.body.find_first_not_of(" \t\r\n") != std::string::npos) {
			auto b = BodyObject(req, reply);
			if (!b) {
				return;
			}
			body = std::move(*b);
		}
		wr::Options o;
		std::string error;
		if (!wr::ParseOptions(body, o, error)) {
			reply(Response::Error(400, "invalid", error));
			return;
		}
		if (!o.release.empty() && !(req.caller->perms & auth::kDeployRun)) {
			reply(Response::Error(403, "forbidden", "a handover to a release's world needs deploy.run"));
			return;
		}
		if (!s.world) {
			reply(Response::Error(503, "world_not_connected", "this hs-control has no link to world"));
			return;
		}
		if (g_running) {
			reply(Response::Error(409, "busy", "a world handover is running already"));
			return;
		}
		o.admin  = req.caller->name;
		o.source = req.caller->AuditSource();

		hs::audit::Entry e;
		e.source      = req.caller->AuditSource();
		e.admin_id    = req.caller->admin_id;
		e.admin_name  = req.caller->name;
		e.role        = auth::RoleName(req.caller->role);
		e.request_id  = req.request_id;
		e.action      = "world.handover";
		e.target_type = "world";

		g_running = true;
		auto env  = std::make_shared<LiveEnv>(s);
		LogInfo("[world.handover] by [{}]{}", e.admin_name, o.release.empty() ? "" : " to release [" + o.release + "]");
		wr::Run(*env, o, [&s, env, reply, e](wr::Result r) mutable {
			g_running     = false;
			e.result      = r.result == "done" ? "ok" : r.result;
			e.target_key  = r.new_leader.empty() ? r.old_leader : r.old_leader + " -> " + r.new_leader;
			e.message     = fmt::format("{} (standby ready {} ms, leader {} ms, serving {} ms){}", r.message,
				r.standby_ready_ms, r.leader_ms, r.serving_ms,
				r.errors.empty() ? "" : "; " + fmt::format("{}", fmt::join(r.errors, "; ")));
			Audit(s, e);
			const int status = r.result == "done" ? 200 : r.result == "refused" ? 409 : 502;
			reply(Ok(r.ToJson(), status));
			// the env (and its timers) go after this callback, which may run inside one of them
			s.loop.Post([env] {});
		});
	});
}

} // namespace hs::control::api
