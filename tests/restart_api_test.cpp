// Offline router and checkpoint test. The optional Linux supervisor exercise
// signals only private sleep children created by this test.
#include "hs-control/api/common.h"
#include "hs-control/api/restarts.h"
#include "hs-control/auth/crypto.h"
#include "hs-node/supervisor.h"
#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/hs_installation.h"

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace hs::control;
using json = nlohmann::json;
namespace fs = std::filesystem;

void Check(bool ok, const char* name)
{
	if (!ok) throw std::runtime_error(name);
	std::cout << "PASS " << name << '\n';
}

void ReplyClassificationTest()
{
	using namespace hs::control::api;
	using hs::control::protocol::Status;
	Check(ClassifyNodeRestartReply(true, false, false, Status::Ok, json{{"state", "running"}}) == NodeRestartReply::Lost,
		"lost guarded restart reply is interrupted");
	Check(ClassifyNodeRestartReply(false, false, false, Status::Failed, json::object()) == NodeRestartReply::NotSent,
		"pre-send refusal is not reported as a lost reply");
	Check(ClassifyNodeRestartReply(false, true, false, Status::Failed, json::object()) == NodeRestartReply::IncompatibleProtocol,
		"protocol mismatch is an upgrade skip before send");
	Check(ClassifyNodeRestartReply(true, false, true, Status::UnknownOp, json::object()) == NodeRestartReply::UnknownOperation,
		"older node unknown guarded op requests upgrade without fallback");
	Check(ClassifyNodeRestartReply(true, false, true, Status::Refused, json{{"state", "running"}}) == NodeRestartReply::Failed,
		"refusal cannot count as restart success");
	Check(ClassifyNodeRestartReply(true, false, true, Status::Ok, json{{"state", "stopped"}}) == NodeRestartReply::Failed,
		"non-running response cannot count as restart success");
	Check(ClassifyNodeRestartReply(true, false, true, Status::Ok, json{{"state", 1}}) == NodeRestartReply::Failed,
		"malformed state type fails closed");
	Check(ClassifyNodeRestartReply(true, false, true, Status::Ok, json{{"state", "running"}}) == NodeRestartReply::Running,
		"only confirmed running response counts as success");
}

void RouterTest(const fs::path& root)
{
	Workers workers(0, DbSettings{});
	LoopQueue loop;
	auth::SecretKey key{};
	auth::AuthService auth_service(key);
	auth::PasswordPool passwords(0, 0);
	api::Services services{workers, loop, auth_service, passwords};
	services.server_dir = root.string();
	bool owner = true;
	auto open = [&] { return api::OpenRestarts(services, [&] { return owner; }); };
	auto scheduler = open();
	services.restarts = scheduler.get();
	http::Router router;
	api::RegisterRestarts(router, services);
	router.SetAuthenticator([](const std::string& token, http::AuthDone done) {
		auth::Caller caller;
		caller.role = token == "writer" ? auth::Role::Admin : token == "reader" ? auth::Role::Gm : auth::Role::ReadOnly;
		caller.perms = auth::RolePermissions(caller.role);
		caller.name = "fixture";
		caller.admin_id = 1;
		done(caller);
	});
	auto call = [&](std::string token, const json& body) {
		http::Request request;
		request.method = body.is_null() ? "GET" : "POST";
		request.path = "/api/v1/cluster/restarts";
		if (!token.empty()) request.headers["authorization"] = "Bearer " + token;
		request.body = body.dump();
		http::Response response;
		router.Dispatch(request, [&](http::Response r) { response = std::move(r); });
		return response;
	};
	const auto file = root / "state" / "zone-restarts.json";
	const json save{{"revision", 0}, {"action", "save"}, {"schedule", {
		{"name","Test"}, {"id",0}, {"node","node-a"}, {"process","zones"}, {"warning_minutes",1},
		{"enabled",false}, {"once_at",nullptr}, {"days",{1,2}}, {"time","08:00"}, {"timezone","UTC"}
	}}};
	Check(call("", nullptr).status == 401, "anonymous read denied");
	Check(call("no-cluster", nullptr).status == 403, "cluster.read required");
	Check(call("reader", nullptr).status == 200, "authorized read");
	Check(call("reader", save).status == 403 && !fs::exists(file), "reader denied without writing");
	Check(call("writer", save).status == 200 && fs::exists(file), "authorized save");
	Check(call("writer", save).status == 409, "stale mutation refused");
	scheduler = open();
	services.restarts = scheduler.get();
	const auto response = call("reader", nullptr);
	Check(response.status == 200 && json::parse(response.body).at("schedules").size() == 1, "load saved schedule");
	http::Reply reply = [](auto) {};
	Check(api::BeginManual(services, reply) && services.manual_operations == 1, "manual operation reserved");
	reply(http::Response{});
	Check(!services.manual_operations, "manual operation released");
	{
		http::Reply dropped = [](auto) {};
		Check(api::BeginManual(services, dropped), "reserve abandoned operation");
	}
	Check(!services.manual_operations, "abandoned operation released");
	owner = false;
	const json remove{{"revision",1}, {"action","delete"}, {"id",1}};
	Check(call("writer", remove).status == 503 && !scheduler->Healthy(), "lost ownership suspends automation");
	owner = true;
	scheduler = open();
	services.restarts = scheduler.get();
	Check(call("writer", remove).status == 200, "prior state preserved on failed write");
	std::ofstream(file) << "bad state";
	scheduler = open();
	services.restarts = scheduler.get();
	Check(call("reader", nullptr).status == 503 && call("writer", save).status == 503, "malformed file fails closed");
}

#ifdef __linux__
void NodeTest(const fs::path& root)
{
	hs::node::Supervisor::Options options;
	options.server_dir = root.string();
	options.state_dir = (root / "state").string();
	options.log_dir = (root / "logs").string();
	options.config.id = options.config.machine = "test";
	hs::node::ProcessSpec spec;
	spec.name = "fixture";
	spec.bin = "/bin/sleep";
	spec.args = {"20"};
	spec.kind = "zonehost";
	spec.autostart = false;
	spec.restart = hs::node::RestartMode::Never;
	options.config.processes = {spec};
	// Test role detection by executable basename independently of process name.
	for (const auto* bin : {"world", "loginserver", "ucs", "helper"}) {
		auto service = spec;
		service.kind.clear();
		service.name = std::string("test-") + bin;
		service.bin = (root / bin).string();
		// A script, not a symlink: a multi-call sleep (Ubuntu 26.04) refuses to run under another name.
		std::ofstream(service.bin) << "#!/bin/sh\nexec /bin/sleep \"$@\"\n";
		fs::permissions(service.bin, fs::perms::owner_all);
		options.config.processes.push_back(service);
	}
	auto idle = spec;
	idle.name = "idle";
	options.config.processes.push_back(idle);
	hs::node::Supervisor node(options);
	std::string error;
	Check(node.Start(false, error), "isolated node");
	json request{{"name", spec.name}, {"pid", 42}, {"started_at", 1}, {"restart_at", std::time(nullptr)}};
	auto refused = [&] {
		bool rejected = false;
		node.RestartZone(request, [&](auto r) { rejected = r.refused && !r.ok; });
		return rejected;
	};
	Check(refused() && !node.Pid(spec.name), "stopped host remains stopped");
	auto start = node.StartProcess({{"name", spec.name}});
	Check(start.ok, "start disposable process");
	const int pid = node.Pid(spec.name);
	request["started_at"] = start.body.at("started_at");
	request["pid"] = pid;
	Check(refused(), "no hello refused");
	Check(node.MarkHostReady(request).ok, "mark disposable host ready");
	request["pid"] = pid + 1;
	Check(refused(), "stale pid refused");
	request["pid"] = pid;
	request["restart_at"] = std::time(nullptr) - 31;
	Check(refused(), "stale deadline refused");
	request["restart_at"] = std::time(nullptr);
	const auto start_child = [&](const char* name) {
		auto r = node.StartProcess({{"name", name}});
		Check(r.ok && node.Pid(name) > 0, name);
		return node.Pid(name);
	};
	const int world = start_child("test-world");
	const int login = start_child("test-loginserver");
	const int ucs = start_child("test-ucs");
	const int helper = start_child("test-helper");
	auto installation = [&] {
		return json{{"name", "@installation"}, {"restart_at", std::time(nullptr)},
			{"members", hs::node::InstallationMembers(node.TableJson().at("processes"))}};
	};
	const auto snapshot = installation();
	Check(snapshot.at("members").size() == 4, "only running game children selected");
	const json links{{"hosts", json::array({json{{"node", "test"}, {"connected", true}, {"accepting", true},
		{"node_ready", "ok"}, {"process", spec.name}, {"pid", pid}}})}};
	const json nodes{{"nodes", json::array({json{{"node", "test"}, {"connected", true}, {"compatible", true},
		{"processes", node.TableJson().at("processes")}}})}};
	const auto targets = api::RestartTargets(nodes, links, 123);
	Check(targets.size() == 2 && targets.at(1).at("name") == "@installation" &&
		targets.at(1).at("members") == snapshot.at("members") && targets.at(1).at("world_since") == 123,
		"connected host and all game children offered");
	auto old_protocol = nodes;
	old_protocol["nodes"][0]["compatible"] = false;
	Check(api::RestartTargets(old_protocol, links, 0).empty(), "incompatible mixed-release node is not restartable");
	auto cluster = nodes;
	cluster["nodes"].push_back({{"node", "remote"}, {"connected", false}});
	Check(api::RestartTargets(cluster, links, 0).size() == 1, "second known node prevents partial installation restart");
	auto stale_links = links;
	stale_links["hosts"][0]["pid"] = pid + 1;
	Check(api::RestartTargets(nodes, stale_links, 0).empty(), "stale host hello prevents both targets");
	for (const auto& [field, value] : std::vector<std::pair<std::string, json>>{
		{"connected", false}, {"accepting", false}, {"node_ready", "pending"},
		{"node", "other"}, {"process", "other"}
	}) {
		auto invalid_link = links;
		invalid_link["hosts"][0][field] = value;
		const auto label = "host link " + field + " mismatch is not a restart target";
		Check(api::RestartTargets(nodes, invalid_link, 0).empty(), label.c_str());
	}
	auto disconnected_node = nodes;
	disconnected_node["nodes"][0]["connected"] = false;
	Check(api::RestartTargets(disconnected_node, links, 0).empty(), "disconnected node process table is not a target");
	auto unavailable_host_process = nodes;
	for (auto& process : unavailable_host_process["nodes"][0]["processes"]) {
		if (process.value("name", std::string()) == spec.name) process["host_ready"] = false;
	}
	Check(api::RestartTargets(unavailable_host_process, links, 0).empty(), "host not ready in node table is not a target");
	auto stopped_host_process = nodes;
	for (auto& process : stopped_host_process["nodes"][0]["processes"]) {
		if (process.value("name", std::string()) == spec.name) process["state"] = "stopped";
	}
	Check(api::RestartTargets(stopped_host_process, links, 0).empty(), "stopped host process is not a target");
	auto two_hosts = nodes;
	json second_process;
	for (const auto& process : nodes["nodes"][0]["processes"]) {
		if (process.value("name", std::string()) == spec.name) second_process = process;
	}
	Check(!second_process.is_null(), "node table contains the first host process");
	second_process["name"] = "fixture2";
	second_process["pid"] = pid + 100000;
	two_hosts["nodes"][0]["processes"].push_back(second_process);
	auto two_links = links;
	auto second_link = links["hosts"][0];
	second_link["process"] = "fixture2";
	second_link["pid"] = pid + 100000;
	two_links["hosts"].push_back(second_link);
	const auto two_targets = api::RestartTargets(two_hosts, two_links, 123);
	Check(two_targets.size() == 3 && two_targets.back().at("name") == "@installation",
		"two exact ready host links permit the matching installation target");
	two_links["hosts"][1] = links["hosts"][0];
	const auto duplicate_link_targets = api::RestartTargets(two_hosts, two_links, 123);
	Check(duplicate_link_targets.size() == 1 && duplicate_link_targets[0].at("name") == spec.name,
		"duplicate host link cannot stand in for the missing second host");
	auto extra = links;
	extra["hosts"].push_back({{"connected", true}, {"node", "remote"}});
	Check(api::RestartTargets(nodes, extra, 0).size() == 1, "extra connected zone prevents installation restart");
	auto stale = snapshot;
	stale["members"].at(0)["pid"] = stale.at("members").at(0).at("pid").get<int>() + 1;
	bool stale_refused = false;
	node.RestartInstallation(stale, [&](auto r) { stale_refused = r.refused && !r.ok; });
	Check(stale_refused && installation().at("members") == snapshot.at("members"), "stale installation refused before any stop");
	fs::rename(root / "ucs", root / "unavailable");
	bool missing = false;
	node.RestartInstallation(snapshot, [&](auto r) { missing = r.refused && !r.ok; });
	Check(missing && installation().at("members") == snapshot.at("members"), "missing binary refused before any stop");
	fs::rename(root / "unavailable", root / "ucs");
	bool replaced = false, restarted = false, preserved = false, blocked = false, partial = false;
	auto stop = [&] { node.Shutdown([] { EQ::EventLoop::Get().Shutdown(); }); };
	EQ::Timer timeout(8000, false, [&](EQ::Timer*) { stop(); });
	node.RestartZone(request, [&](auto r) {
		replaced = r.ok && node.Pid(spec.name) > 0 && node.Pid(spec.name) != pid &&
			node.Pid("test-world") == world && node.Pid("test-loginserver") == login && node.Pid("test-ucs") == ucs;
		const int second = node.Pid(spec.name);
		if (!replaced || !node.MarkHostReady({{"name", spec.name}, {"pid", second}}).ok) {
			stop();
			return;
		}
		node.RestartInstallation(installation(), [&, second](auto result) {
			auto changed = [&](const std::string& name, int before) {
				return node.Pid(name) > 0 && node.Pid(name) != before;
			};
			restarted = result.ok && changed(spec.name, second) && changed("test-world", world) &&
				changed("test-loginserver", login) && changed("test-ucs", ucs);
			preserved = !node.Pid("idle") && node.Pid("test-helper") == helper;
			const auto third = node.Pid(spec.name);
			if (!restarted || !node.MarkHostReady({{"name", spec.name}, {"pid", third}}).ok) {
				stop();
				return;
			}
			node.RestartInstallation(installation(), [&, third](auto failure) {
				partial = !failure.ok && !failure.refused && node.Pid("test-ucs") == 0 &&
					node.Pid("test-world") > 0 && node.Pid(spec.name) > 0 && node.Pid(spec.name) != third &&
					!node.Pid("idle") && node.Pid("test-helper") == helper;
				stop();
			});
			// A file disappearing after the first signal must not block restoration of siblings.
			fs::rename(root / "ucs", root / "unavailable");
		});
		blocked = node.StartProcess({{"name", "idle"}}).refused;
	});
	EQ::EventLoop::Get().Run();
	Check(replaced, "node restarted only the selected dummy child");
	Check(restarted, "installation restarted the running game children");
	Check(blocked, "manual process start blocked during installation restart");
	Check(partial, "failed replacement reported and remaining children restored");
	Check(preserved, "stopped host and unrelated running child preserved");
}
#endif
} // namespace

int main(int argc, char** argv) try
{
	if (argc != 2 || !fs::create_directory(argv[1])) throw std::runtime_error("provide a new scratch directory");
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
	const auto root = fs::absolute(argv[1]);
	ReplyClassificationTest();
	RouterTest(root);
#ifdef __linux__
	NodeTest(root);
#endif
	return 0;
} catch (const std::exception& e) {
	std::cerr << "FAIL " << e.what() << '\n';
	return 1;
}
