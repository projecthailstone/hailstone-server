#include "hs-control/api/restarts.h"
#include "hs-control/api/common.h"
#include "hs-control/deploy_run.h"
#include "hs-control/host_links.h"
#include "hs-control/host_roll.h"
#include "hs-control/node_links.h"
#include "hs-control/world_link.h"

#include "common/content_build.h"
#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_node_protocol.h"
#include "common/hs_installation.h"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <utility>

namespace hs::control::api {

NodeRestartReply ClassifyNodeRestartReply(bool request_sent, bool incompatible_protocol, bool answered,
	protocol::Status status, const json& body)
{
	if (!request_sent) return incompatible_protocol ? NodeRestartReply::IncompatibleProtocol : NodeRestartReply::NotSent;
	if (!answered) return NodeRestartReply::Lost;
	if (status == protocol::Status::UnknownOp) return NodeRestartReply::UnknownOperation;
	if (status != protocol::Status::Ok || !body.is_object() || !body.contains("state") ||
	    !body.at("state").is_string() || body.at("state") != "running") {
		return NodeRestartReply::Failed;
	}
	return NodeRestartReply::Running;
}

namespace {

void Audit(Services& s, hs::audit::Entry e)
{
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Could not audit restart action [{}]", e.action);
		}
	});
}

} // namespace

// Join node and host hellos. A process name alone never identifies a run.
json RestartTargets(const json& nodes, const json& hosts, int64_t world_since)
{
	json out = json::array();
	for (const auto& node : nodes.at("nodes")) {
		if (!node.value("connected", false) || !node.value("compatible", false)) continue;
		for (const auto& p : node.at("processes")) {
			if (!p.is_object() || p.value("kind", "") != "zonehost" || p.value("state", "") != "running" ||
			    !p.contains("started_at") || !p.at("started_at").is_number_integer() || p.at("started_at") <= 0 ||
			    !p.contains("pid") || !p.at("pid").is_number_integer() || p.at("pid") <= 0 ||
			    !p.value("host_ready", false) || !p.contains("name") || !p.at("name").is_string()) continue;
			for (const auto& h : hosts.at("hosts")) {
				if (h.at("connected") == true && h.at("accepting") == true && h.at("node_ready") == "ok" &&
				    h.at("node") == node.at("node") && h.at("process") == p.at("name") && h.at("pid") == p.at("pid")) {
					out.push_back({{"node", node.at("node")}, {"name", p.at("name")}, {"pid", p.at("pid")},
						{"started_at", p.at("started_at")}});
					break;
				}
			}
		}
		// Installation restarts require a single known node and an exact
		// match between running zone children and connected, ready hosts.
		if (nodes.at("nodes").size() != 1 || out.empty()) continue;
		const auto members = hs::node::InstallationMembers(node.at("processes"));
		if (members.is_null()) continue;
		const auto zones = std::count_if(members.begin(), members.end(), [](const auto& m) { return m.at("role") == "zonehost"; });
		const auto& links = hosts.at("hosts");
		const auto connected = std::count_if(links.begin(), links.end(), [](const auto& h) { return h.at("connected") == true; });
		if (connected != zones || out.size() != static_cast<size_t>(zones)) continue;
		const auto& world = *std::find_if(members.begin(), members.end(), [](const auto& m) { return m.at("role") == "world"; });
		out.push_back({{"node", node.at("node")}, {"name", hs::node::InstallationTarget}, {"members", members},
			{"world_since", world_since},
			{"pid", world.at("pid")}, {"started_at", world.at("started_at")}});
	}
	return out;
}

namespace {

json Read(const std::filesystem::path& path)
{
	std::error_code ec;
	if (!std::filesystem::exists(path, ec) && !ec) return nullptr;
	if (ec || std::filesystem::file_size(path, ec) > 1024 * 1024 || ec) return false;
	std::ifstream file(path, std::ios::binary);
	if (!file) return false;
	auto state = json::parse(file, nullptr, false);
	return state.is_object() ? state : json(false);
}

} // namespace

std::unique_ptr<restarts::Scheduler> OpenRestarts(Services& s, std::function<bool()> owns_lock)
{
	const auto path = std::filesystem::path(s.server_dir) / "state" / "zone-restarts.json";
	const auto saved = Read(path);
	restarts::IO io;
	io.save = [path, owns_lock, previous = saved](const json& state) mutable {
		// A lost instance lock or a state file changed by another instance
		// fences this scheduler, including a pending dispatch.
		std::string error;
		if (!owns_lock() || Read(path) != previous ||
		    !hs::content::WriteFileAtomic(path.string(), state.dump(), true, error)) {
			LogError("Restart scheduling suspended: check instance lock and zone-restarts.json [{}]", error);
			return false;
		}
		previous = state;
		return true;
	};
	io.targets = [&s] {
		if (!s.nodes || !s.hosts) return json::array();
		return RestartTargets(s.nodes->Json(), s.hosts->Json(), s.world && s.world->Connected() ? s.world->GetState().since : 0);
	};
	io.busy = [&s] {
		return s.manual_operations || (s.roll && (s.roll->Running() || s.roll->Recovering())) ||
			(s.deploy && (s.deploy->Starting() || s.deploy->Current()));
	};
	io.warn = [&s](int minutes) {
		if (!s.world || !s.world->Connected()) {
			LogWarning("Scheduled restart announcement unavailable: world offline");
			return;
		}
		s.world->Request("restart.warning", {{"minutes", minutes}}, [](const auto& r) {
			if (!r.answered || r.status != protocol::Status::Ok)
				LogWarning("Scheduled restart announcement was not confirmed by world");
		}, 5000);
	};
	io.audit = [&s](const json& run) {
		hs::audit::Entry e;
		e.action = "restart." + run.at("status").get<std::string>();
		e.target_type = run.at("process") == hs::node::InstallationTarget ? "installation_restart" : "zone_restart";
		e.target_key = run.at("id").dump();
		e.after = run.dump();
		e.message = run.at("message").get<std::string>();
		if (run.at("status") == "failed" || run.at("status") == "interrupted") e.result = "failed";
		Audit(s, std::move(e));
	};
	io.restart = [&s](const json& run) {
		const auto id = run.at("id").get<int64_t>();
		const bool installation = run.at("process") == hs::node::InstallationTarget;
		auto fields = json{{"name", run.at("process")}, {"pid", run.at("pid")},
			{"started_at", run.at("started_at")}, {"restart_at", run.at("restart_at")}};
		if (installation) fields["members"] = run.at("members");
		const auto op = installation ? hs::node::protocol::op::kRestartInstallation : hs::node::protocol::op::kRestartZone;
		s.nodes->Request(run.at("node"), op, fields, [&s, id, installation, alive = s.restarts->Lifetime()](NodeLinks::Result r) {
			if (alive.expired()) return;
			const auto outcome = ClassifyNodeRestartReply(r.request_sent, r.incompatible_protocol, r.answered,
				r.status, r.body);
			if (outcome == NodeRestartReply::IncompatibleProtocol) {
				s.restarts->Complete(id, "skipped", "Upgrade hs-node for guarded restarts");
			} else if (outcome == NodeRestartReply::NotSent) {
				s.restarts->Complete(id, "skipped", "Restart request was not sent. Check node connection and protocol compatibility.");
			} else if (outcome == NodeRestartReply::Lost) {
				s.restarts->Complete(id, "interrupted", "Node reply lost. Check process status before retrying.");
			} else if (outcome == NodeRestartReply::UnknownOperation) {
				s.restarts->Complete(id, "skipped", "Upgrade hs-node for guarded restarts");
			} else if (outcome == NodeRestartReply::Failed) {
				s.restarts->Complete(id, "failed", "Node refused or did not confirm a running replacement");
			} else if (installation) {
				s.restarts->AwaitReadiness(id, std::time(nullptr));
			} else {
				s.restarts->Complete(id, "succeeded", "Node started the replacement. Check zone readiness separately.");
			}
		}, installation ? 300000 : 150000);
	};
	auto scheduler = std::make_unique<restarts::Scheduler>(std::move(io));
	if (!scheduler->Restore(saved.is_null() ? json{{"version", 1}, {"revision", 0}, {"sequence", 0},
			{"schedules", json::array()}, {"active", nullptr}, {"history", json::array()}} : saved, std::time(nullptr))) {
		LogError("Restart state could not be recovered. Scheduling is disabled.");
	}
	return scheduler;
}

bool BeginZoneControl(Services& s, http::Reply& reply)
{
	if ((s.roll && (s.roll->Running() || s.roll->Recovering())) ||
	    (s.deploy && (s.deploy->Starting() || s.deploy->Current()))) {
		reply(http::Response::Error(409, "busy", "A deploy or host roll is moving zones. Wait for it to finish."));
		return false;
	}
	return BeginManual(s, reply);
}

bool BeginManual(Services& s, http::Reply& reply)
{
	if (!s.restarts) return true;
	if (s.restarts->Reserved()) {
		reply(http::Response::Error(409, "busy", "A scheduled restart is active. Cancel its countdown or wait for completion."));
		return false;
	}
	// Release on a reply or when the last copy of an abandoned handler goes
	// away. The scheduler and its Services may be gone during loop teardown.
	struct Lease {
		std::weak_ptr<void> alive;
		unsigned& count;
		http::Reply send;
		Lease(Services& s, http::Reply fn) : alive(s.restarts->Lifetime()), count(s.manual_operations), send(std::move(fn)) { ++count; }
		~Lease() { if (send && !alive.expired()) --count; }
	};
	auto lease = std::make_shared<Lease>(s, std::move(reply));
	reply = [lease](http::Response response) {
		if (lease->alive.expired() || !lease->send) return;
		auto send = std::exchange(lease->send, {});
		--lease->count;
		send(std::move(response));
	};
	return true;
}

void RegisterRestarts(http::Router& router, Services& s)
{
	for (const bool write : {false, true}) {
		router.AddSession(write ? "POST" : "GET", "cluster/restarts", write ? auth::kClusterManage : auth::kClusterRead,
			[&s, write](http::Request& req, http::Reply reply) {
				if (!s.restarts || !s.restarts->Healthy()) {
					reply(http::Response::Error(503, "unavailable", "Restart scheduler unavailable. Check the control log."));
					return;
				}
				const auto now = std::time(nullptr);
				if (write) {
					auto body = BodyObject(req, reply);
					if (!body) return;
					hs::audit::Entry e;
					e.source = req.caller->AuditSource();
					e.admin_id = req.caller->admin_id;
					e.admin_name = req.caller->name;
					e.role = auth::RoleName(req.caller->role);
					e.request_id = req.request_id;
					e.action = "restart.change";
					e.target_type = "restart_schedule";
					const auto result = s.restarts->Change(*body, now);
					if (result.status != 200) {
						e.result = "refused";
						e.message = result.message;
						Audit(s, std::move(e));
						reply(http::Response::Error(result.status, result.status == 409 ? "conflict" : "invalid", result.message));
						return;
					}
					e.target_key = body->at("action").get<std::string>();
					e.after = body->dump();
					Audit(s, std::move(e));
				}
				reply(Ok(s.restarts->View(now)));
			});
	}
}

} // namespace hs::control::api
