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
// Releases and deploys (docs/server/hot-patch-ops.md 7.2 phases 1-2, 13.3 and 13.4; slice D5-6a):
//
//   GET  releases                 deploy.read  the release folders here and on the nodes, with their state (current,
//                                              rollback, present), the releases that run and world's caps mask
//   GET  source/status            deploy.read  configured source checkout branch, commit and dirty state (read only)
//   GET  source/branches          deploy.read  already-present local branches (read only; never fetches)
//   POST source/branch            deploy.run   {branch}: switch a clean configured checkout to an existing local ref
//   POST source/build             deploy.run   {sha, jobs?, clean?}: build the verified clean HEAD commit via
//                                              utils/release/hs-release (jobs: integer 1..64, clean: boolean)
//   GET  releases/{sha}           deploy.read  one release.json and its hs_releases row
//   POST releases/{sha}/verify    deploy.run   release.fetch on every node: files and signature checked there
//   POST deploys                  deploy.run   {sha, from?, zones_only, one_way, cold_ok, drop_caps, canary?, dry_run,
//                                              hold_publishes?, canary_minutes?, mode?}: the plan (4.7) and the stage
//                                              (release.fetch on every node). With dry_run both are recorded in hs_deploys
//                                              / hs_deploy_steps (state planned). Without it (slice D5-6b) a plan that
//                                              can start and a stage that passed start the deploy: its row (active) and
//                                              the run (hs-control/deploy_run.h) through the canary; 202 with its id. 409
//                                              when a deploy or a host roll runs, the plan cannot start, or the stage failed
//   GET  deploys?limit=           deploy.read  the newest deploys
//   GET  deploys/{id}             deploy.read  one deploy and its steps; with the running deploy's live picture
//                                              ("live") and the content publish holds ("publish_holds")
//   POST deploys/{id}/pause       deploy.run   no new step starts (D5-6b)
//   POST deploys/{id}/resume      deploy.run   steps start again
//   POST deploys/{id}/rollback    deploy.run and deploy.rollback: back to R (7.6, before commit); again after a
//                                              rollback step failed
//   POST deploys/{id}/commit      deploy.run   finish observation early
//   POST deploys/{id}/abort       deploy.run   the record ends (failed) and the publish hold goes; hosts and zones stay
//
// The plan reads both release.json files from <server>/releases, the node tables (GET processes), world's zone list
// and caps.held, and the database's migration state. R is "from", else <server>/current, else the release this
// hs-control runs from. A dry run is audited deploy.plan; a verify release.verify. The WebSocket topic deploy/<id>
// gets the record once written.

#include "hs-control/api/common.h"
#include "hs-control/deploy_run.h"
#include "hs-control/deploys.h"
#include "hs-control/host_roll.h"
#include "hs-control/node_links.h"
#include "hs-control/world_link.h"
#include "hs-control/quests/git.h"
#include "hs-control/source_builder.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_content_hold.h"
#include "common/hs_node_protocol.h"
#include "common/hs_release.h"

#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <utility>

namespace hs::control::api {

namespace {

namespace fs     = std::filesystem;
namespace dp     = hs::control::deploy;
namespace proto  = hs::control::protocol;
namespace nproto = hs::node::protocol;
using http::Reply;
using http::Request;
using http::Response;

bool IsLowerHex40(const std::string& s)
{
	if (s.size() != 40) return false;
	for (char c : s) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
	}
	return true;
}

int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void Audit(Services& s, hs::audit::Entry e)
{
	s.workers.Run([e = std::move(e)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(e)) {
			LogError("Audit row [{}] by [{}] not written", e.action, e.admin_name);
		}
	});
}

hs::audit::Entry AuditOf(const Request& req, const char* action, const std::string& target_type, const std::string& key)
{
	hs::audit::Entry e;
	e.source      = req.caller->AuditSource();
	e.admin_id    = req.caller->admin_id;
	e.admin_name  = req.caller->name;
	e.role        = auth::RoleName(req.caller->role);
	e.request_id  = req.request_id;
	e.action      = action;
	e.target_type = target_type;
	e.target_key  = key;
	return e;
}

fs::path ServerDir(const Services& s)
{
	return s.server_dir.empty() ? fs::current_path() : fs::path(s.server_dir);
}

fs::path ReleasesDir(const Services& s)
{
	return ServerDir(s) / "releases";
}

json ProcessesJson(const Services& s)
{
	return s.nodes ? s.nodes->Json() : json{{"nodes", json::array()}};
}

json HailstormJson(const Services& s)
{
	std::ifstream in(ServerDir(s) / "hailstorm.json");
	if (!in) {
		return json::object();
	}
	std::stringstream ss;
	ss << in.rdbuf();
	auto j = json::parse(ss.str(), nullptr, false, true);
	return j.is_discarded() ? json::object() : j;
}

std::string ThisReleaseName()
{
	const auto& r = hs::release::ThisRelease();
	return r ? r->filename().string() : std::string();
}

// The release a request names: among the folders here.
std::optional<std::string> Resolve(const Services& s, const std::string& prefix, Response& error)
{
	std::string why;
	auto        name = dp::ResolveRelease(dp::ReleaseNames(ReleasesDir(s)), prefix, why);
	if (!name) {
		error = Response::Error(404, "not_found", why);
	}
	return name;
}

// release.fetch on every node this hs-control may command; `done` once with [{node, ok, message}] and whether every
// one passed (false when there is none).
using StageDone = std::function<void(json nodes, bool ok)>;
void StageOnNodes(Services& s, const std::string& release, StageDone done)
{
	const auto nodes = s.nodes ? s.nodes->CommandableNodes() : std::vector<std::string>();
	if (nodes.empty()) {
		done(json::array(), false);
		return;
	}
	struct State {
		json      results = json::array();
		size_t    left    = 0;
		bool      ok      = true;
		StageDone done;
	};
	auto st  = std::make_shared<State>();
	st->left = nodes.size();
	st->done = std::move(done);
	for (const auto& node : nodes) {
		const int64_t t0 = NowMs();
		s.nodes->Request(node, nproto::op::kReleaseFetch, json{{"sha", release}}, [st, node, t0](NodeLinks::Result r) {
			const bool ok = r.answered && r.status == proto::Status::Ok;
			std::string message = r.answered ? r.body.value("message", std::string()) : (r.error.empty() ? std::string("unanswered") : r.error);
			if (ok && message.empty()) {
				message = "present, signature and files checked";
			}
			st->results.push_back(json{{"node", node}, {"ok", ok}, {"message", message}, {"started_ms", t0}, {"ended_ms", NowMs()}});
			st->ok = st->ok && ok;
			if (--st->left == 0) {
				st->done(st->results, st->ok);
			}
		}, 120000);
	}
}

bool BoolField(const json& body, const char* name, bool& out, const Reply& reply)
{
	if (!body.contains(name)) {
		return true;
	}
	if (!body[name].is_boolean()) {
		reply(Response::Error(400, "invalid", fmt::format("{} must be true or false", name)));
		return false;
	}
	out = body[name].get<bool>();
	return true;
}

// Everything a plan needs from the loop's side; the DB state is added on a worker.
struct PlanInputs {
	json         r, t;
	dp::Live     live;
	dp::Options  options;
	dp::Settings settings;
	std::vector<std::string> problems;
	bool         dry_run = false;
};

void RegisterReleases(http::Router& router, Services& s)
{
	router.AddSession("GET", "source/branches", auth::kDeployRead, [&s](Request&, Reply reply) {
		if (!s.source_builder) {
			reply(Response::Error(503, "builder_unavailable", "source checkout service is unavailable"));
			return;
		}
		auto* builder = s.source_builder;
		s.workers.Then<SourceBranchStatus>(s.loop, [builder](WorkerContext&) { return builder->Branches(); },
			[reply](SourceBranchStatus status) mutable {
				reply(Ok(json{{"configured", status.configured}, {"available", status.available},
				              {"dirty", status.dirty}, {"detached", status.detached}, {"busy", status.busy},
				              {"branch", status.branch}, {"branches", status.branches}}));
			});
	});

	router.AddSession("POST", "source/branch", auth::kDeployRun, [&s](Request& req, Reply reply) {
		if (!s.source_builder) {
			auto audit = AuditOf(req, "source.branch.select", "branch", "");
			audit.result = "failed";
			audit.message = "source checkout service is unavailable";
			Audit(s, std::move(audit));
			reply(Response::Error(503, "builder_unavailable", "source checkout service is unavailable"));
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) return;
		const auto branch = StringField(*body, "branch");
		if (!branch || branch->empty() || branch->size() > 255) {
			auto audit = AuditOf(req, "source.branch.select", "branch", branch ? branch->substr(0, 255) : std::string());
			audit.result = "denied";
			audit.message = "branch must be a nonempty local branch name";
			Audit(s, std::move(audit));
			reply(Response::Error(400, "invalid", "branch must be a nonempty local branch name"));
			return;
		}
		struct BranchResult {
			bool selected = false;
			bool failed = false;
			std::string previous;
			std::string error;
		};
		auto* builder = s.source_builder;
		auto audit = AuditOf(req, "source.branch.select", "branch", *branch);
		s.workers.Then<BranchResult>(s.loop,
			[builder, branch = *branch](WorkerContext&) {
				BranchResult out;
				out.selected = builder->SelectBranch(branch, out.error, &out.previous, &out.failed);
				return out;
			},
			[&s, reply, audit = std::move(audit), branch = *branch](BranchResult result) mutable {
				if (!result.previous.empty()) {
					audit.before = Dump(json{{"branch", result.previous}});
				}
				if (!result.selected) {
					audit.result = result.failed ? "failed" : "denied";
					audit.message = result.error.substr(0, 1000);
					Audit(s, std::move(audit));
					reply(Response::Error(409, "branch_refused", result.error));
					return;
				}
				audit.result = "ok";
				audit.after = Dump(json{{"branch", branch}});
				audit.message = result.previous.empty()
					? fmt::format("selected {}", branch)
					: fmt::format("{} -> {}", result.previous, branch);
				Audit(s, std::move(audit));
				reply(Ok(json{{"branch", branch}, {"selected", true}}));
			});
	});

	router.AddSession("POST", "source/build", auth::kDeployRun, [&s](Request& req, Reply reply) {
		if (!s.source_builder) {
			reply(Response::Error(503, "builder_unavailable", "source build service is unavailable"));
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) return;
		const auto sha = StringField(*body, "sha");
		if (!sha || !IsLowerHex40(*sha)) {
			reply(Response::Error(400, "invalid", "sha must be a 40-character lowercase hex commit SHA"));
			return;
		}
		SourceBuildOptions options;
		std::string option_error;
		if (!ParseSourceBuildOptions(*body, options, option_error)) {
			reply(Response::Error(400, "invalid", option_error));
			return;
		}
		std::string error;
		const auto id = s.source_builder->Start(req.caller->admin_id, req.caller->name, *sha, options, error);
		if (!id) {
			reply(Response::Error(409, "busy", error.empty() ? "source build could not be started" : error));
			return;
		}
		auto audit = AuditOf(req, "source.build", "job", std::to_string(id));
		json after{{"sha", *sha}};
		if (options.jobs) after["jobs"] = *options.jobs;
		if (options.clean) after["clean"] = true;
		audit.after = Dump(after);
		audit.message = "sha " + *sha;
		Audit(s, std::move(audit));
		reply(Ok(json{{"job", id}, {"state", "queued"}}, 202));
	});

	router.AddSession("POST", "jobs/{id}/cancel", auth::kDeployRun, [&s](Request& req, Reply reply) {
		const auto it = req.params.find("id");
		if (it == req.params.end() || it->second.empty() || it->second.size() > 19 ||
			it->second.find_first_not_of("0123456789") != std::string::npos) {
			reply(Response::Error(400, "invalid", "the job id is a whole number"));
			return;
		}
		const auto id = std::stoull(it->second);
		if (!s.source_builder || !s.source_builder->Cancel(id, req.caller->admin_id)) {
			reply(Response::Error(404, "not_found", "no cancellable source build owned by this operator"));
			return;
		}
		Audit(s, AuditOf(req, "source.build.cancel", "job", std::to_string(id)));
		reply(Ok(json{{"job", id}, {"cancel_requested", true}}));
	});

	router.AddSession("GET", "source/status", auth::kDeployRead, [&s](Request&, Reply reply) {
		if (s.source_dir.empty()) {
			reply(Ok(json{{"configured", false}, {"available", false}, {"detached", false}, {"dirty", false},
			              {"branch", ""}, {"sha", ""}}));
			return;
		}
		const auto dir = s.source_dir;
		s.workers.Then<json>(s.loop, [dir](WorkerContext&) {
			const hs::control::quests::git::Repo repo(dir);
			const auto status = repo.WorkingTree();
			if (!status.available) {
				return json{{"configured", true}, {"available", false}, {"detached", false}, {"dirty", false},
				            {"branch", ""}, {"sha", ""}};
			}
			return json{{"configured", true}, {"available", true}, {"detached", status.detached},
			            {"dirty", status.dirty}, {"branch", status.branch}, {"sha", status.sha}};
		}, [reply](json status) mutable { reply(Ok(std::move(status))); });
	});

	router.AddSession("GET", "releases", auth::kDeployRead, [&s](Request&, Reply reply) {
		const auto server    = ServerDir(s);
		const auto names     = dp::ReleaseNames(ReleasesDir(s));
		const auto committed = dp::CommittedRelease(server);
		const auto rollback  = dp::RollbackRelease(server);
		const auto processes = ProcessesJson(s);
		const auto running   = dp::RunningReleases(processes, committed);

		std::map<std::string, std::vector<std::string>> on_nodes;
		for (const auto& n : processes["nodes"]) {
			if (n.contains("releases") && n["releases"].is_array()) {
				for (const auto& r : n["releases"]) {
					if (r.is_string()) {
						on_nodes[r.get<std::string>()].push_back(n.value("node", std::string()));
					}
				}
			}
		}
		std::set<std::string> all(names.begin(), names.end());
		for (const auto& [r, _] : on_nodes) {
			all.insert(r);
		}
		auto manifests = std::make_shared<std::map<std::string, json>>();
		json list      = json::array();
		for (const auto& name : all) {
			const bool  local = std::find(names.begin(), names.end(), name) != names.end();
			std::string error;
			json        m = json{{"release", name}};
			if (local) {
				if (auto read = dp::ReadManifest(ReleasesDir(s), name, error)) {
					m = *read;
					(*manifests)[name] = m;
				}
			}
			const auto state = name == committed ? "current" : name == rollback ? "rollback" : "present";
			auto       row   = dp::ReleaseSummary(m, state, on_nodes[name], local);
			row["running"]   = std::find(running.begin(), running.end(), name) != running.end();
			if (!error.empty()) {
				row["error"] = error;
			}
			list.push_back(row);
		}
		json head{{"current", committed.empty() ? json(nullptr) : json(committed)},
			{"rollback", rollback.empty() ? json(nullptr) : json(rollback)},
			{"this", ThisReleaseName().empty() ? json(nullptr) : json(ThisReleaseName())}, {"running", running}};
		// hs_releases is the list of releases hs-control knows: refreshed here (worker), and its rows joined in
		s.workers.Then<json>(s.loop, [manifests, committed, rollback](WorkerContext& ctx) -> json {
			if (!ctx.connected) {
				return json::object();
			}
			for (const auto& [name, m] : *manifests) {
				std::string error;
				const auto  state = name == committed ? "current" : name == rollback ? "rollback" : "present";
				if (!dp::SaveRelease(ctx.db, name, m, state, error)) {
					LogWarning("hs_releases row [{}] not written: {}", name, error);
				}
			}
			return dp::ReleaseRows(ctx.db);
		}, [reply, list, head](json rows) mutable {
			for (auto& r : list) {
				const auto name = r.value("release", std::string());
				if (rows.contains(name)) {
					r.update(rows[name]);
				}
			}
			head["releases"] = list;
			reply(Ok(head));
		});
	});

	router.AddSession("GET", "releases/{sha}", auth::kDeployRead, [&s](Request& req, Reply reply) {
		Response error;
		auto     name = Resolve(s, req.params["sha"], error);
		if (!name) {
			reply(error);
			return;
		}
		std::string why;
		auto        m = dp::ReadManifest(ReleasesDir(s), *name, why);
		if (!m) {
			reply(Response::Error(409, "bad_release", why));
			return;
		}
		const auto server = ServerDir(s);
		const auto state  = *name == dp::CommittedRelease(server) ? "current" : *name == dp::RollbackRelease(server) ? "rollback" : "present";
		s.workers.Then<json>(s.loop, [](WorkerContext& ctx) -> json {
			return ctx.connected ? dp::ReleaseRows(ctx.db) : json::object();
		}, [reply, m = *m, name = *name, state](json rows) {
			json out{{"release", name}, {"state", state}, {"manifest", m}};
			if (rows.contains(name)) {
				out.update(rows[name]);
			}
			reply(Ok(out));
		});
	});

	router.AddSession("POST", "releases/{sha}/verify", auth::kDeployRun, [&s](Request& req, Reply reply) {
		Response error;
		auto     name = Resolve(s, req.params["sha"], error);
		if (!name) {
			reply(error);
			return;
		}
		std::string why;
		auto        m = dp::ReadManifest(ReleasesDir(s), *name, why);
		if (!m) {
			reply(Response::Error(409, "bad_release", why));
			return;
		}
		auto e = AuditOf(req, "release.verify", "release", *name);
		StageOnNodes(s, *name, [&s, reply, e, name = *name, m = *m](json nodes, bool ok) mutable {
			e.result  = ok ? "ok" : "failed";
			e.message = nodes.empty() ? std::string("no node connected") : Dump(nodes).substr(0, 1000);
			Audit(s, e);
			const auto server = ServerDir(s);
			const auto state  = name == dp::CommittedRelease(server) ? "current" : name == dp::RollbackRelease(server) ? "rollback" : "present";
			s.workers.Run([name, m, ok, nodes, state](WorkerContext& ctx) {
				std::string error;
				if (!ctx.connected || !dp::SaveRelease(ctx.db, name, m, state, error) || !dp::MarkVerified(ctx.db, name, ok, nodes, error)) {
					LogWarning("hs_releases row [{}] not updated: {}", name, ctx.connected ? error : "no database");
				}
			});
			LogInfo("Release [{}] verified on {} node(s): {}", name, nodes.size(), ok ? "ok" : "failed");
			json body{{"release", name}, {"ok", ok}, {"nodes", nodes}};
			if (nodes.empty()) {
				body["message"] = "no node is connected (hs-node's link to control.host_port)";
			}
			reply(Ok(body, ok ? 200 : 409));
		});
	});
}

void FinishStart(Services& s, const Request& req, Reply reply, std::shared_ptr<PlanInputs> in, int64_t t0);

// After the plan: the stage (dry run), then the records, then the answer.
void Finish(Services& s, const Request& req, Reply reply, std::shared_ptr<PlanInputs> in, int64_t t0)
{
	if (!in->dry_run) {
		FinishStart(s, req, reply, in, t0);
		return;
	}
	auto       plan    = std::make_shared<dp::Plan>(dp::MakePlan(in->r, in->t, in->live, in->options, in->settings));
	const auto t_plan  = NowMs();
	auto       e       = AuditOf(req, "deploy.plan", "release", plan->to);
	const auto by      = req.caller->name;
	const auto source  = req.caller->AuditSource();
	LogInfo("Deploy plan [{}] -> [{}] by [{}]: {}{}", plan->from, plan->to, by, plan->verdict,
		plan->refusals.empty() ? std::string() : " (" + plan->refusals.front() + (plan->refusals.size() > 1 ? ", ..." : "") + ")");

	StageOnNodes(s, plan->to, [&s, reply, in, plan, e, by, source, t0, t_plan](json nodes, bool ok) mutable {
		dp::DeployRecord rec;
		rec.from       = plan->from;
		rec.to         = plan->to;
		rec.state      = "planned";
		rec.dry_run    = true;
		rec.options    = in->options.Json();
		rec.started_by = by;
		rec.source     = source;
		rec.started_ms = t0;
		rec.ended_ms   = NowMs();
		auto plan_detail = plan->Json();
		plan_detail["settings"] = in->settings.Json();
		if (!in->problems.empty()) {
			plan_detail["problems"] = in->problems;
		}
		rec.steps.push_back(dp::StepRecord{"plan", "", plan->verdict == "refused" ? "failed" : "done", t0, t_plan, plan_detail});
		if (nodes.empty()) {
			rec.steps.push_back(dp::StepRecord{"stage", "", "failed", t_plan, NowMs(),
				json{{"message", "no node is connected: nothing staged (hs-node's link to control.host_port)"}}});
		}
		for (const auto& n : nodes) {
			rec.steps.push_back(dp::StepRecord{"stage", n.value("node", std::string()), n.value("ok", false) ? "done" : "failed",
				n.value("started_ms", int64_t(0)), n.value("ended_ms", int64_t(0)), json{{"message", n.value("message", std::string())}}});
		}
		const json stage{{"ok", ok}, {"nodes", nodes}};

		e.result  = plan->verdict == "refused" || !ok ? "failed" : "ok";
		e.message = fmt::format("dry run {} -> {}: plan {}, stage {}", plan->from, plan->to, plan->verdict,
			nodes.empty() ? "no node" : ok ? "ok" : "failed");
		e.after   = Dump(json{{"options", in->options.Json()}, {"refusals", plan->refusals}}).substr(0, 4000);

		auto       r_manifest = in->r, t_manifest = in->t;
		const auto server     = ServerDir(s);
		const auto committed  = dp::CommittedRelease(server);
		const auto rollback   = dp::RollbackRelease(server);
		s.workers.Then<std::pair<uint64_t, std::string>>(s.loop, [rec, r_manifest, t_manifest, ok, nodes, committed, rollback](WorkerContext& ctx) {
			std::string error;
			if (!ctx.connected) {
				return std::make_pair(uint64_t(0), std::string("no database connection"));
			}
			// both releases are known now; the target's stage is its latest verify
			for (const auto* m : {&r_manifest, &t_manifest}) {
				std::string why;
				const auto  name  = m->value("release", std::string());
				const auto  state = name == committed ? "current" : name == rollback ? "rollback" : "present";
				if (!dp::SaveRelease(ctx.db, name, *m, state, why)) {
					LogWarning("hs_releases row not written: {}", why);
				}
			}
			if (!nodes.empty()) {
				dp::MarkVerified(ctx.db, t_manifest.value("release", std::string()), ok, nodes, error);
			}
			const auto id = dp::SaveDeploy(ctx.db, rec, error);
			return std::make_pair(id, error);
		}, [&s, reply, plan_j = plan->Json(), stage, e](std::pair<uint64_t, std::string> saved) mutable {
			if (saved.first) {
				e.target_type = "deploy";
				e.target_key  = std::to_string(saved.first);
			}
			Audit(s, e);
			json body{{"id", saved.first ? json(saved.first) : json(nullptr)}, {"dry_run", true}, {"state", "planned"},
				{"plan", plan_j}, {"stage", stage}};
			if (!saved.first) {
				body["warning"] = "not recorded: " + saved.second;
				LogError("Deploy dry run not recorded: {}", saved.second);
			}
			else {
				PublishEvent(s, fmt::format("deploy/{}", saved.first), json{{"id", saved.first}, {"state", "planned"},
					{"verdict", plan_j["verdict"]}, {"stage", stage["ok"]}});
			}
			reply(Ok(body, saved.first ? 201 : 200));
		});
	});
}


// A real start (slice D5-6b): the plan must start, the stage must pass; then the row (active), the steps, the run.
void FinishStart(Services& s, const Request& req, Reply reply, std::shared_ptr<PlanInputs> in, int64_t t0)
{
	auto       plan   = std::make_shared<dp::Plan>(dp::MakePlan(in->r, in->t, in->live, in->options, in->settings));
	const auto t_plan = NowMs();
	auto       e      = AuditOf(req, "deploy.start", "release", plan->to);
	const auto by     = req.caller->name;
	const auto source = req.caller->AuditSource();
	const auto refuse = [&s, e](Reply& reply, int status, const char* code, const std::string& why, json extra) {
		if (s.deploy) {
			s.deploy->SetStarting(false);
		}
		auto entry    = e;
		entry.result  = "refused";
		entry.message = why.substr(0, 1000);
		Audit(s, entry);
		json j;
		j["error"]["code"]    = code;
		j["error"]["message"] = why;
		j.update(extra);
		auto r       = Ok(j, status);
		r.error_code = code;
		reply(r);
	};
	if (!plan->Startable()) {
		refuse(reply, 409, "refused", fmt::format("the plan cannot start ({}): {}", plan->verdict,
			plan->refusals.empty() ? std::string("see the plan") : plan->refusals.front()), json{{"plan", plan->Json()}});
		return;
	}
	if (plan->control_first) {
		refuse(reply, 409, "control_first",
			"T has another control_api or node_protocol, so hs-control would have to move to T first (7.3); hs-node cannot "
			"start hs-control from another release yet: not supported", json{{"plan", plan->Json()}});
		return;
	}
	LogInfo("Deploy [{}] -> [{}] by [{}]: the plan starts; staging", plan->from, plan->to, by);
	StageOnNodes(s, plan->to, [&s, reply, in, plan, e, by, source, t0, t_plan, refuse](json nodes, bool ok) mutable {
		if (!ok) {
			refuse(reply, 409, "stage_failed", nodes.empty() ? std::string("no node is connected: nothing staged")
				: "the release did not stage on every node", json{{"plan", plan->Json()}, {"stage", json{{"ok", ok}, {"nodes", nodes}}}});
			return;
		}
		dp::DeployRecord rec;
		rec.from       = plan->from;
		rec.to         = plan->to;
		rec.state      = "running";
		rec.options    = in->options.Json();
		rec.started_by = by;
		rec.source     = source;
		rec.started_ms = t0;
		const auto spec = dp::SpecOf(0, *plan, in->t, in->settings, by, source);
		auto plan_detail = plan->Json();
		plan_detail["settings"] = in->settings.Json();
		plan_detail["run"]      = spec.Json();
		if (!in->problems.empty()) {
			plan_detail["problems"] = in->problems;
		}
		rec.steps.push_back(dp::StepRecord{"plan", "", "done", t0, t_plan, plan_detail});
		for (const auto& n : nodes) {
			rec.steps.push_back(dp::StepRecord{"stage", n.value("node", std::string()), "done", n.value("started_ms", int64_t(0)),
				n.value("ended_ms", int64_t(0)), json{{"message", n.value("message", std::string())}}});
		}
		const auto steps = rec.steps.size();
		auto r_manifest = in->r, t_manifest = in->t;
		const auto server    = ServerDir(s);
		const auto committed = dp::CommittedRelease(server);
		const auto rollback  = dp::RollbackRelease(server);
		struct Saved {
			uint64_t    id = 0;
			bool        busy = false;
			std::string error;
		};
		s.workers.Then<Saved>(s.loop, [rec, r_manifest, t_manifest, nodes, committed, rollback](WorkerContext& ctx) {
			Saved out;
			if (!ctx.connected) {
				out.error = "no database connection";
				return out;
			}
			for (const auto* m : {&r_manifest, &t_manifest}) {
				std::string why;
				const auto  name  = m->value("release", std::string());
				const auto  state = name == committed ? "current" : name == rollback ? "rollback" : "present";
				if (!dp::SaveRelease(ctx.db, name, *m, state, why)) {
					LogWarning("hs_releases row not written: {}", why);
				}
			}
			std::string why;
			dp::MarkVerified(ctx.db, t_manifest.value("release", std::string()), true, nodes, why);
			out.id = dp::StartDeploy(ctx.db, rec, out.error, out.busy);
			return out;
		}, [&s, reply, plan, spec, steps, e, refuse](Saved saved) mutable {
			if (!saved.id) {
				refuse(reply, 409, saved.busy ? "busy" : "database", "the deploy was not started: " + saved.error, json::object());
				return;
			}
			auto run_spec = spec;
			run_spec.id   = saved.id;
			e.target_type = "deploy";
			e.target_key  = std::to_string(saved.id);
			e.result      = "ok";
			e.message     = fmt::format("deploy {} -> {} started{}", plan->from, plan->to,
				plan->canary ? fmt::format(", canary {} for {} min", plan->canary->Key(), run_spec.canary_minutes) : std::string());
			Audit(s, e);
			const auto now = NowMs();
			s.deploy->Begin(run_spec, static_cast<int>(steps) + 1, now);
			auto* run = s.deploy->Current();
			json  body{{"id", saved.id}, {"dry_run", false}, {"state", run ? run->State() : std::string("running")},
				{"plan", plan->Json()}, {"live", s.deploy->Last() ? s.deploy->Last()->Json(now) : json(nullptr)}};
			reply(Ok(body, 202));
		});
	});
}

// Pause, resume, rollback, commit, abort of the running deploy (slice D5-6b).
void Control(Services& s, Request& req, Reply reply, const std::string& what)
{
	const auto& p = req.params["id"];
	if (p.empty() || p.size() > 19 || p.find_first_not_of("0123456789") != std::string::npos) {
		reply(Response::Error(400, "invalid", "a deploy id is a number"));
		return;
	}
	const uint64_t id  = std::stoull(p);
	auto*          run = s.deploy ? s.deploy->Current() : nullptr;
	if (!run || run->Id() != id) {
		reply(Response::Error(409, "not_running", run ? fmt::format("deploy {} is not the running deploy ({} is)", id, run->Id())
			: fmt::format("no deploy is running here (deploy {} is not)", id)));
		return;
	}
	auto e        = AuditOf(req, ("deploy." + what).c_str(), "deploy", std::to_string(id));
	int  status   = 409;
	std::string error;
	bool ok       = false;
	const auto now = NowMs();
	std::string why;
	if (auto body = req.body.empty() ? std::optional<json>(json::object()) : BodyObject(req, reply)) {
		why = body->value("reason", std::string()).substr(0, 200);
	}
	else {
		return;
	}
	if (what == "pause") {
		ok = run->Pause(req.caller->name, now, status, error);
	}
	else if (what == "resume") {
		ok = run->Continue(req.caller->name, now, status, error);
	}
	else if (what == "rollback") {
		ok = run->Rollback(req.caller->name, why, now, status, error);
	}
	else if (what == "abort") {
		ok = run->Abort(req.caller->name, now, status, error);
	}
	else {
		ok = run->Commit(now, status, error);
	}
	if (!ok) {
		e.result  = "refused";
		e.message = error;
		Audit(s, e);
		reply(Response::Error(status, status == 501 ? "not_implemented" : "conflict", error));
		return;
	}
	auto* last = s.deploy->Last();
	reply(Ok(last ? last->Json(NowMs()) : json::object()));
}

void StartDeploy(Services& s, Request& req, Reply reply)
{
	auto body = BodyObject(req, reply);
	if (!body) {
		return;
	}
	const auto sha  = StringField(*body, "sha");
	const auto from = StringField(*body, "from");
	const auto can  = StringField(*body, "canary");
	if (!sha || sha->empty() || !from || !can) {
		reply(Response::Error(400, "invalid", "sha (a release) is required; from and canary are strings"));
		return;
	}
	auto in = std::make_shared<PlanInputs>();
	if (!BoolField(*body, "zones_only", in->options.zones_only, reply) || !BoolField(*body, "one_way", in->options.one_way, reply) ||
		!BoolField(*body, "cold_ok", in->options.cold_ok, reply) || !BoolField(*body, "drop_caps", in->options.drop_caps, reply) ||
		!BoolField(*body, "dry_run", in->dry_run, reply)) {
		return;
	}
	in->options.canary = *can;
	if (!BoolField(*body, "hold_publishes", in->options.hold_publishes, reply)) {
		return;
	}
	if (body->contains("canary_minutes") && !(*body)["canary_minutes"].is_null()) {
		const auto& m = (*body)["canary_minutes"];
		if (!m.is_number_integer() || m.get<int64_t>() < 0 || m.get<int64_t>() > 1440) {
			reply(Response::Error(400, "invalid", "canary_minutes is a whole number from 0 to 1440"));
			return;
		}
		in->options.canary_minutes = m.get<int>();
	}
	if (body->contains("mode") && !(*body)["mode"].is_null()) {
		const auto& m = (*body)["mode"];
		if (!m.is_string() || (m.get<std::string>() != "shadow" && m.get<std::string>() != "bytes")) {
			reply(Response::Error(400, "invalid", "mode is shadow or bytes (S5-17's move)"));
			return;
		}
		in->options.mode = m.get<std::string>();
	}
	if (!in->dry_run) {
		if (!s.deploy) {
			reply(Response::Error(503, "unavailable",
				"no zone host links on this hs-control (control.host_port): a deploy cannot run; send dry_run: true to plan"));
			return;
		}
		if (auto* run = s.deploy->Current()) {
			reply(Response::Error(409, "busy", fmt::format("deploy {} is running ({}): one at a time", run->Id(), run->State())));
			return;
		}
		if (s.deploy->Starting()) {
			reply(Response::Error(409, "busy", "another deploy is being started"));
			return;
		}
		if (s.roll && (s.roll->Running() || s.roll->Recovering())) {
			reply(Response::Error(409, "busy", "a rolling restart of the zone hosts runs (hosts/roll): wait for it or abort it"));
			return;
		}
		s.deploy->SetStarting(true);
	}

	const auto server = ServerDir(s);
	const auto names  = dp::ReleaseNames(ReleasesDir(s));
	std::string why;
	const auto  starting = !in->dry_run;
	const auto  stop = [&s, starting](Reply& r, Response resp) {
		if (starting && s.deploy) {
			s.deploy->SetStarting(false);
		}
		r(resp);
	};
	auto t_name = dp::ResolveRelease(names, *sha, why);
	if (!t_name) {
		stop(reply, Response::Error(404, "not_found", why));
		return;
	}
	std::string r_pick = !from->empty() ? *from : dp::CommittedRelease(server);
	if (r_pick.empty()) {
		r_pick = ThisReleaseName();
	}
	if (r_pick.empty()) {
		stop(reply, Response::Error(409, "no_running_release",
			"no committed release (<server>/current) and this hs-control does not run from one: name R with \"from\""));
		return;
	}
	auto r_name = dp::ResolveRelease(names, r_pick, why);
	if (!r_name) {
		stop(reply, Response::Error(404, "not_found", "the running release: " + why));
		return;
	}
	auto r = dp::ReadManifest(ReleasesDir(s), *r_name, why);
	auto t = r ? dp::ReadManifest(ReleasesDir(s), *t_name, why) : std::nullopt;
	if (!r || !t) {
		stop(reply, Response::Error(409, "bad_release", why));
		return;
	}
	in->r        = *r;
	in->t        = *t;
	in->settings = dp::ParseSettings(HailstormJson(s), &in->problems);
	in->live.control_api   = hs::release::kControlApi;
	in->live.node_protocol = hs::release::kNodeProtocol;
	dp::AddCluster(in->live, ProcessesJson(s), s.world ? s.world->GetState().zones : json::array());
	const int64_t t0 = NowMs();

	auto after_caps = [&s, req, reply, in, t0]() mutable {
		s.workers.Then<std::string>(s.loop, [in](WorkerContext& ctx) -> std::string {
			if (!ctx.connected) {
				return "no database connection";
			}
			std::string error;
			dp::ReadDbState(ctx.db, in->live, error);
			return error;
		}, [&s, req, reply, in, t0](std::string error) mutable {
			if (!error.empty()) {
				in->problems.push_back("database: " + error);
			}
			Finish(s, req, reply, in, t0);
		});
	};
	if (!s.world || !s.world->Connected()) {
		after_caps();
		return;
	}
	s.world->Request(proto::op::kCapsHeld, json::object(), [in, after_caps](WorldLink::Result r) mutable {
		if (r.answered && r.status == proto::Status::Ok && r.body.contains("bits") && r.body["bits"].is_object()) {
			in->live.caps_known = true;
			in->live.sessions   = r.body.value("sessions", 0);
			in->live.caps_unknown = r.body.value("unknown", 0);
			for (const auto& item : r.body["bits"].items()) {
				try {
					in->live.caps_held[std::stoi(item.key())] = item.value().get<int>();
				}
				catch (...) {
				}
			}
		}
		after_caps();
	}, 10000);
}

void RegisterDeployRoutes(http::Router& router, Services& s)
{
	router.AddSession("POST", "deploys", auth::kDeployRun, [&s](Request& req, Reply reply) {
		if (!BeginManual(s, reply)) return;
		StartDeploy(s, req, std::move(reply));
	});

	router.AddSession("GET", "deploys", auth::kDeployRead, [&s](Request& req, Reply reply) {
		int limit = 50;
		if (auto l = req.QueryParam("limit")) {
			limit = std::atoi(l->c_str());
			if (limit < 1 || limit > 500) {
				reply(Response::Error(400, "invalid", "limit is 1 to 500"));
				return;
			}
		}
		s.workers.Then<json>(s.loop, [limit](WorkerContext& ctx) -> json {
			if (!ctx.connected) {
				return json{{"error", "no database connection"}};
			}
			std::string error;
			auto        list = dp::ListDeploys(ctx.db, limit, error);
			return error.empty() ? json{{"deploys", list}} : json{{"error", error}};
		}, [reply](json out) {
			if (out.contains("error")) {
				reply(Response::Error(503, "database", out["error"].get<std::string>()));
				return;
			}
			reply(Ok(out));
		});
	});

	router.AddSession("GET", "deploys/{id}", auth::kDeployRead, [&s](Request& req, Reply reply) {
		const auto& p = req.params["id"];
		if (p.empty() || p.size() > 19 || p.find_first_not_of("0123456789") != std::string::npos) {
			reply(Response::Error(400, "invalid", "a deploy id is a number"));
			return;
		}
		const uint64_t id = std::stoull(p);
		s.workers.Then<json>(s.loop, [id](WorkerContext& ctx) -> json {
			if (!ctx.connected) {
				return json{{"error", "no database connection"}};
			}
			std::string error;
			auto        d = dp::GetDeploy(ctx.db, id, error);
			if (!error.empty()) {
				return json{{"error", error}};
			}
			// the content publish holds (slice D5-6b), from the content database
			json holds = json::array();
			if (ctx.ContentReady()) {
				std::vector<hs::content_hold::Hold> rows;
				std::string                         why;
				if (hs::content_hold::Read(ctx.Content(), rows, why)) {
					for (const auto& h : rows) {
						holds.push_back(json{{"name", h.name}, {"reason", h.reason}, {"deploy_id", h.deploy_id}, {"since", h.since},
							{"message", hs::content_hold::HeldMessage(h)}});
					}
				}
			}
			return json{{"deploy", d}, {"holds", holds}};
		}, [&s, reply, id](json out) {
			if (out.contains("error")) {
				reply(Response::Error(503, "database", out["error"].get<std::string>()));
				return;
			}
			if (out["deploy"].is_null()) {
				reply(Response::Error(404, "not_found", fmt::format("no deploy {}", id)));
				return;
			}
			auto d = out["deploy"];
			d["publish_holds"] = out["holds"];
			if (auto* last = s.deploy ? s.deploy->Last() : nullptr; last && last->Id() == id) {
				d["live"] = last->Json(NowMs());
			}
			reply(Ok(d));
		});
	});

	for (const auto* what : {"pause", "resume", "rollback", "commit", "abort"}) {
		const std::string w = what;
		const uint32_t    perm = w == "rollback" ? (auth::kDeployRun | auth::kDeployRollback) : auth::kDeployRun;
		router.AddSession("POST", "deploys/{id}/" + w, perm, [&s, w](Request& req, Reply reply) {
			Control(s, req, std::move(reply), w);
		});
	}
}

} // namespace

void IngameDeploy(Services& s, http::Request req, const std::string& command, bool zones_only, http::Reply reply)
{
	auto* run = s.deploy ? s.deploy->Current() : nullptr;
	if (command == "status") {
		reply(Ok(json{{"message", run ? fmt::format("deploy {} is {}", run->Id(), run->State()) :
			(s.deploy && s.deploy->Starting() ? "deploy starting" : "no deployment running")}}));
	} else if (command == "pause" || command == "resume" || command == "rollback" || command == "commit") {
		if (!run) {
			reply(http::Response::Error(409, "not_running", "no deployment running"));
			return;
		}
		req.params["id"] = std::to_string(run->Id());
		Control(s, req, std::move(reply), command);
	} else {
		req.body = json{{"sha", command}, {"zones_only", zones_only}}.dump();
		if (!BeginManual(s, reply)) return;
		StartDeploy(s, req, std::move(reply));
	}
}

void RegisterDeploys(http::Router& router, Services& s)
{
	RegisterReleases(router, s);
	RegisterDeployRoutes(router, s);
}

void SendReleaseCaps(Services& s)
{
	if (!s.world || !s.world->Connected()) {
		return;
	}
	const auto names    = dp::ReleaseNames(ReleasesDir(s));
	const auto running  = dp::RunningReleases(ProcessesJson(s), dp::CommittedRelease(ServerDir(s)));
	std::vector<json> manifests;
	std::vector<std::string> used;
	for (const auto& r : running) {
		std::string why;
		if (auto m = dp::ReadManifest(ReleasesDir(s), r, why)) {
			manifests.push_back(*m);
			used.push_back(r);
		}
		else {
			LogWarning("release.caps: {} is running but its release.json cannot be read here: {}", r, why);
		}
	}
	if (manifests.empty()) {
		return; // no release known: world keeps offering what its build offers
	}
	const auto caps = dp::CapsIntersection(manifests);
	s.world->Request(proto::op::kReleaseCaps, json{{"caps", caps}, {"releases", used}}, [caps, used](WorldLink::Result r) {
		if (!(r.answered && r.status == proto::Status::Ok)) {
			LogWarning("release.caps [{:#x}] not taken by world: {}", caps, r.answered ? r.body.value("message", std::string()) : r.error);
			return;
		}
		LogInfo("release.caps [{:#x}] sent to world ({} release(s) running)", caps, used.size());
	});
}

} // namespace hs::control::api
