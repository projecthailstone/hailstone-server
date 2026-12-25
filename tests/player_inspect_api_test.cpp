#include "hs-control/api/api.h"
#include "hs-control/api/common.h"
#include "hs-control/api/live_inspect.h"
#include "hs-control/auth/crypto.h"
#include "hs-control/auth/roles.h"
#include "hs-control/ws_hub.h"
#include "common/event/event_loop.h"
#include "common/hs_live_ops.h"

#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace hs::control;

int main() try
{
	if (hs::live::ParsePlayerInspectStatus("ok") != hs::live::PlayerInspectStatus::Ok ||
	    hs::live::ParsePlayerInspectStatus("stale") != hs::live::PlayerInspectStatus::Stale ||
	    hs::live::ParsePlayerInspectStatus("busy") != hs::live::PlayerInspectStatus::Busy ||
	    hs::live::ParsePlayerInspectStatus("too_large") != hs::live::PlayerInspectStatus::TooLarge ||
	    hs::live::ParsePlayerInspectStatus("malformed") != hs::live::PlayerInspectStatus::Invalid)
		throw std::runtime_error("live player inspection result statuses are incorrect");
	if (!hs::live::ValidLiveNpcAction(1, 1, 2, "a live NPC", "heal") ||
	    hs::live::ValidLiveNpcAction(0, 1, 2, "NPC", "heal") ||
	    hs::live::ValidLiveNpcAction(UINT16_MAX + 1u, 1, 2, "NPC", "heal") ||
	    !hs::live::ValidLiveNpcAction(1, 2, 2, "NPC pet", "heal") ||
	    hs::live::ValidLiveNpcAction(1, 2, 2, "NPC pet", "kill") ||
	    hs::live::ValidLiveNpcAction(1, 1, 0, "NPC", "heal") ||
	    hs::live::ValidLiveNpcAction(1, 1, 2, "NPC\n", "heal") ||
	    !hs::live::ValidLiveNpcAction(1, 1, 2, "NPC", "depop") ||
	    !hs::live::ValidLiveNpcAction(1, 1, 2, "NPC", "kill"))
		throw std::runtime_error("live NPC heal selector bounds are incorrect");
	if (!hs::live::FinitePositionComponent(-100000.0) || hs::live::FinitePositionComponent(100000.01) ||
	    hs::live::FinitePositionComponent(std::numeric_limits<double>::infinity()) ||
	    hs::live::FinitePositionComponent(1e39) ||
	    hs::live::FinitePositionComponent(std::numeric_limits<double>::max()))
		throw std::runtime_error("live teleport coordinate bounds are incorrect");
	const auto actor = [](uint64_t id) {
		return nlohmann::json::array({id, 1, 1.0, 2.0, 3.0, 4.0, "actor", 0, 0, 1, 0, 0, 6.0, 0.0, 10, 0, 0});
	};
	const auto parsed_rows = ws::ParseLivePositionRows(nlohmann::json::array({actor(1), actor(UINT32_MAX)}));
	if (!parsed_rows || parsed_rows->size() != 2 || !parsed_rows->count(UINT32_MAX))
		throw std::runtime_error("valid live-position row IDs were rejected");
	auto selectable_actor = actor(3);
	selectable_actor[15] = 4567;
	if (!ws::ParseLivePositionRows(nlohmann::json::array({selectable_actor})))
		throw std::runtime_error("valid live actor incarnation token was rejected");
	auto invalid_selectable_player = actor(4);
	invalid_selectable_player[15] = 4567;
	invalid_selectable_player[1] = 0;
	if (ws::ParseLivePositionRows(nlohmann::json::array({invalid_selectable_player})))
		throw std::runtime_error("player actor unexpectedly received an NPC inspection token");
	auto combat_actor = actor(2);
	combat_actor.push_back(1);
	if (!ws::ParseLivePositionRows(nlohmann::json::array({combat_actor})))
		throw std::runtime_error("valid combat live-position row was rejected");
	const auto combat_only_rows = ws::ParseLivePositionRows(nlohmann::json::array({combat_actor}));
	if (!combat_only_rows || !ws::LivePositionRowsMatchRequest(*combat_only_rows, true, false) ||
	    !ws::LivePositionRowsMatchRequest(*combat_only_rows, true, true) ||
	    ws::LivePositionRowsMatchRequest(*combat_only_rows, false, false) ||
	    ws::LivePositionRowsMatchRequest(*combat_only_rows, false, true))
		throw std::runtime_error("combat-only row did not match its request");
	auto health_actor = combat_actor;
	health_actor.push_back(nlohmann::json{{"current", 40}, {"maximum", 100}});
	if (!ws::ParseLivePositionRows(nlohmann::json::array({health_actor})))
		throw std::runtime_error("valid health-extended live-position row was rejected");
	auto health_only_actor = actor(8);
	health_only_actor.push_back(nlohmann::json{{"current", 40}, {"maximum", 100}});
	const auto health_only_rows = ws::ParseLivePositionRows(nlohmann::json::array({health_only_actor}));
	if (!health_only_rows || !ws::LivePositionRowsMatchRequest(*health_only_rows, false, true) ||
	    ws::LivePositionRowsMatchRequest(*health_only_rows, false, false) ||
	    ws::LivePositionRowsMatchRequest(*health_only_rows, true, false) ||
	    ws::LivePositionRowsMatchRequest(*health_only_rows, true, true))
		throw std::runtime_error("health-only live-position row did not match its request");
	auto combat_health_actor = actor(9);
	combat_health_actor.push_back(1);
	combat_health_actor.push_back(nlohmann::json{{"current", 40}, {"maximum", 100}});
	const auto combat_health_rows = ws::ParseLivePositionRows(nlohmann::json::array({combat_health_actor}));
	if (!combat_health_rows || !ws::LivePositionRowsMatchRequest(*combat_health_rows, true, true) ||
	    ws::LivePositionRowsMatchRequest(*combat_health_rows, true, false))
		throw std::runtime_error("combat and health extensions did not match their request");
	const auto mixed_rows = ws::ParseLivePositionRows(nlohmann::json::array({actor(1), combat_health_actor}));
	if (!mixed_rows || ws::LivePositionRowsMatchRequest(*mixed_rows, false, true) ||
	    ws::LivePositionRowsMatchRequest(*mixed_rows, true, true))
		throw std::runtime_error("mixed-width legacy and extended rows were accepted");
	auto invalid_health_only_player = health_only_actor;
	invalid_health_only_player[1] = 0;
	if (ws::ParseLivePositionRows(nlohmann::json::array({invalid_health_only_player})))
		throw std::runtime_error("player health was accepted in a live NPC/pet-only extension");
	if (!ws::LivePositionRowsMatchRequest(*parsed_rows, false, true) ||
	    !ws::LivePositionRowsMatchRequest(*parsed_rows, false, false))
		throw std::runtime_error("legacy live-position row compatibility changed");
	auto invalid_health = health_actor;
	invalid_health[18] = nlohmann::json{{"current", 101}, {"maximum", 100}};
	auto player_health = health_actor;
	player_health[1] = 0;
	auto invalid_kind = actor(3); invalid_kind[1] = 99;
	auto invalid_coordinate = actor(4); invalid_coordinate[2] = nlohmann::json::object();
	auto invalid_name = actor(5); invalid_name[6] = 7;
	auto invalid_combat = combat_actor; invalid_combat[17] = 2;
	for (const auto& rows : {nlohmann::json::array({actor(0)}),
	                         nlohmann::json::array({actor(static_cast<uint64_t>(UINT32_MAX) + 1)}),
	                         nlohmann::json::array({actor(1), actor(1)}),
	                         nlohmann::json::array({nlohmann::json::array({-1})}),
	                         nlohmann::json::array({actor(1), "bad-row"}),
	                         nlohmann::json::array({invalid_kind}),
	                         nlohmann::json::array({invalid_coordinate}),
	                         nlohmann::json::array({invalid_name}),
	                         nlohmann::json::array({invalid_combat}),
	                         nlohmann::json::array({invalid_health}),
	                         nlohmann::json::array({player_health})}) {
		if (ws::ParseLivePositionRows(rows)) throw std::runtime_error("malformed live-position row was accepted");
	}
	const auto delta = ws::ParseLivePositionFrame(nlohmann::json{
		{"seq", 4}, {"full", false}, {"changes", nlohmann::json::array({actor(1)})}, {"removed", nlohmann::json::array({2})}
	});
	if (!delta || delta->seq != 4 || delta->full || delta->changes.size() != 1 || !delta->removed.count(2))
		throw std::runtime_error("valid live-position delta was rejected");
	if (ws::ParseLivePositionFrame(nlohmann::json{
		{"seq", 0}, {"full", false}, {"changes", nlohmann::json::array()}, {"removed", nlohmann::json::array()}
	})) throw std::runtime_error("zero-sequence live-position frame was accepted");
	if (ws::ParseLivePositionFrame(nlohmann::json{
		{"seq", 4}, {"full", true}, {"changes", nlohmann::json::array()}, {"removed", nlohmann::json::array({2})}
	})) throw std::runtime_error("full live-position baseline with removals was accepted");
	const auto routes = api::DumpRoutes();
	bool found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "players/inspect") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"players.inspect"});
	}
	if (!found) throw std::runtime_error("players/inspect route does not require its dedicated permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "GET" || route.value("path", std::string()) != "live/map-geometry") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.positions.read"});
	}
	if (!found) throw std::runtime_error("live/map-geometry does not require live positions read permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "live/map-pick") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.positions.read"});
	}
	if (!found) throw std::runtime_error("live/map-pick does not require live positions read permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "GET" || route.value("path", std::string()) != "live/inspect") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.inspect.read"});
	}
	if (!found || !(auth::RolePermissions(auth::Role::Gm) & auth::kLiveInspectRead) ||
	    (auth::RolePermissions(auth::Role::ReadOnly) & auth::kLiveInspectRead))
		throw std::runtime_error("live/inspect does not require its separate read permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "live/action") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.actions.manage"});
	}
	if (!found || !(auth::RolePermissions(auth::Role::Admin) & auth::kLiveActionsManage) ||
	    (auth::RolePermissions(auth::Role::ReadOnly) & auth::kLiveActionsManage))
		throw std::runtime_error("live/action does not require the live action permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "live/loot") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.actions.manage"});
	}
	if (!found) throw std::runtime_error("live/loot does not require its dedicated permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "players/heal") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.actions.manage"});
	}
	if (!found) throw std::runtime_error("players/heal route does not require its dedicated permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "players/teleport") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.actions.manage"});
	}
	if (!found) throw std::runtime_error("players/teleport route does not require its dedicated permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "players/summon") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.actions.manage"});
	}
	if (!found) throw std::runtime_error("players/summon route does not require its dedicated permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "players/kill") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.actions.manage"});
	}
	if (!found) throw std::runtime_error("players/kill route does not require its dedicated permission");
	found = false;
	for (const auto& route : routes) {
		if (route.value("method", std::string()) != "POST" || route.value("path", std::string()) != "players/ban") continue;
		found = route.value("access", std::string()) == "session" && route.contains("permissions") &&
			route["permissions"] == nlohmann::json::array({"live.actions.manage"});
	}
	if (!found) throw std::runtime_error("players/ban route does not require its dedicated permission");
	if (!(auth::RolePermissions(auth::Role::Gm) & auth::kPlayersInspect) ||
	    (auth::RolePermissions(auth::Role::ReadOnly) & auth::kPlayersInspect) ||
	    (auth::RolePermissions(auth::Role::Gm) & auth::kPlayersManage) ||
	    !(auth::RolePermissions(auth::Role::Gm) & auth::kLiveActionsManage))
		throw std::runtime_error("live inspection and action permissions are not independently assigned");
	const auto gm_permissions = auth::PermissionNames(auth::RolePermissions(auth::Role::Gm));
	if (std::find(gm_permissions.begin(), gm_permissions.end(), "players.inspect") == gm_permissions.end() ||
	    std::find(gm_permissions.begin(), gm_permissions.end(), "players.manage") != gm_permissions.end())
		throw std::runtime_error("GM permission names do not preserve read/write separation");
	{
		Workers workers(1, DbSettings{"127.0.0.1", "unavailable", "", "unavailable", 1});
		LoopQueue loop;
		auth::SecretKey secret{};
		auth::AuthService service(secret);
		auth::PasswordPool passwords(0, 0);
		api::Services services{workers, loop, service, passwords};
		http::Router router;
		api::RegisterOperations(router, services);
		api::RegisterLivePositions(router, services);
		api::RegisterLiveInspect(router, services);
		router.SetAuthenticator([](const std::string&, http::AuthDone done) {
			auth::Caller caller;
			caller.admin_id = 1;
			caller.role = auth::Role::Gm;
			caller.perms = auth::kPlayersInspect | auth::kLivePositionsRead | auth::kLiveActionsManage | auth::kLiveInspectRead;
			done(caller);
		});
		http::Request positions;
		positions.method = "GET";
		positions.path = "/api/v1/live/positions";
		positions.query = "host=zonehost-a&zone=qeynos&instance_id=0";
		positions.headers["authorization"] = "Bearer inspect-test";
		int denied_host_status = 0;
		router.Dispatch(positions, [&](http::Response response) { denied_host_status = response.status; });
		if (denied_host_status != 403) throw std::runtime_error("unconfigured live-position host was not denied");
		http::Request geometry;
		geometry.method = "GET";
		geometry.path = "/api/v1/live/map-geometry";
		geometry.query = "host=zonehost-a&zone=qeynos&instance_id=0&offset=0&count=3";
		geometry.headers["authorization"] = "Bearer inspect-test";
		int denied_geometry_host_status = 0;
		router.Dispatch(geometry, [&](http::Response response) { denied_geometry_host_status = response.status; });
		if (denied_geometry_host_status != 403) throw std::runtime_error("unconfigured map-geometry host was not denied");
		http::Request map_pick;
		map_pick.method = "POST";
		map_pick.path = "/api/v1/live/map-pick";
		map_pick.headers["authorization"] = "Bearer inspect-test";
		map_pick.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"from":[1,2,3],"to":[1,2,3]})";
		int denied_map_pick_status = 0;
		router.Dispatch(map_pick, [&](http::Response response) { denied_map_pick_status = response.status; });
		if (denied_map_pick_status != 403) throw std::runtime_error("unconfigured map-pick host was not denied");
		services.live_position_hosts.insert("zonehost-a");
		int invalid_map_pick_status = 0;
		router.Dispatch(map_pick, [&](http::Response response) { invalid_map_pick_status = response.status; });
		if (invalid_map_pick_status != 400) throw std::runtime_error("zero-length map-pick ray was accepted");
		map_pick.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"from":[1,2,3],"to":[4,5,6]})";
		int unavailable_map_pick_status = 0;
		router.Dispatch(map_pick, [&](http::Response response) { unavailable_map_pick_status = response.status; });
		if (unavailable_map_pick_status != 503) throw std::runtime_error("valid map-pick request did not reach listener check");
		geometry.query = "host=zonehost-a&zone=qeynos&instance_id=0&offset=0&count=3001";
		int invalid_geometry_status = 0;
		router.Dispatch(geometry, [&](http::Response response) { invalid_geometry_status = response.status; });
		if (invalid_geometry_status != 400) throw std::runtime_error("oversized map-geometry chunk was accepted");
		geometry.query = "host=zonehost-a&zone=qeynos&instance_id=0&offset=0&count=3";
		int unavailable_geometry_status = 0;
		router.Dispatch(geometry, [&](http::Response response) { unavailable_geometry_status = response.status; });
		if (unavailable_geometry_status != 503) throw std::runtime_error("valid map-geometry request did not reach the listener check");
		int allowed_host_status = 0;
		router.Dispatch(positions, [&](http::Response response) { allowed_host_status = response.status; });
		if (allowed_host_status != 503) throw std::runtime_error("configured live-position host did not reach the listener check");
	positions.query += "&health=maybe";
	int invalid_health_query_status = 0;
	router.Dispatch(positions, [&](http::Response response) { invalid_health_query_status = response.status; });
	if (invalid_health_query_status != 400) throw std::runtime_error("invalid health option was not rejected");
		http::Request inspect;
		inspect.method = "GET";
		inspect.path = "/api/v1/live/inspect";
		inspect.query = "host=zonehost-a&zone=qeynos&instance_id=0&id=7&kind=4&token=9&name=Actor";
		inspect.headers["authorization"] = "Bearer inspect-test";
		int invalid_inspect_status = 0;
		router.Dispatch(inspect, [&](http::Response response) { invalid_inspect_status = response.status; });
		if (invalid_inspect_status != 400) throw std::runtime_error("player corpse inspection request was not rejected");
		inspect.query = "host=zonehost-a&zone=qeynos&instance_id=0&id=7&kind=1&token=9&name=%FF";
		invalid_inspect_status = 0;
		router.Dispatch(inspect, [&](http::Response response) { invalid_inspect_status = response.status; });
		if (invalid_inspect_status != 400) throw std::runtime_error("invalid UTF-8 live actor name was not rejected");
		inspect.query = "host=zonehost-a&zone=qeynos&instance_id=0&id=7&kind=1&token=9&name=Actor";
		int unavailable_inspect_status = 0;
		router.Dispatch(inspect, [&](http::Response response) { unavailable_inspect_status = response.status; });
		if (unavailable_inspect_status != 503) throw std::runtime_error("valid live inspection did not reach the listener check");
		http::Request npc_action;
		npc_action.method = "POST";
		npc_action.path = "/api/v1/live/action";
		npc_action.headers["authorization"] = "Bearer inspect-test";
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":2,"token":9,"name":"Actor","action":"kill"})";
		int invalid_npc_action_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { invalid_npc_action_status = response.status; });
		if (invalid_npc_action_status != 400) throw std::runtime_error("live pet kill was accepted");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":2,"token":9,"name":"Actor","action":"heal"})";
		int unavailable_pet_heal_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { unavailable_pet_heal_status = response.status; });
		if (unavailable_pet_heal_status != 503) throw std::runtime_error("valid live pet heal did not reach the listener check");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","action":"kill"})";
		int unavailable_npc_kill_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { unavailable_npc_kill_status = response.status; });
		if (unavailable_npc_kill_status != 503) throw std::runtime_error("valid live NPC kill did not reach the listener check");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","action":"depop"})";
		int unavailable_npc_depop_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { unavailable_npc_depop_status = response.status; });
		if (unavailable_npc_depop_status != 503) throw std::runtime_error("valid live NPC depop did not reach the listener check");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","action":"move","position":{"x":1,"y":2,"z":3}})";
		int unavailable_npc_move_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { unavailable_npc_move_status = response.status; });
		if (unavailable_npc_move_status != 503) throw std::runtime_error("valid live NPC move did not reach the listener check");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","action":"move","position":{"x":1,"y":2}})";
		invalid_npc_action_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { invalid_npc_action_status = response.status; });
		if (invalid_npc_action_status != 400) throw std::runtime_error("live NPC move accepted an incomplete position");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","action":"move","position":{"x":1e999,"y":2,"z":3}})";
		invalid_npc_action_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { invalid_npc_action_status = response.status; });
		if (invalid_npc_action_status != 400) throw std::runtime_error("live NPC move accepted an out-of-range position");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","action":"invalid"})";
		invalid_npc_action_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { invalid_npc_action_status = response.status; });
		if (invalid_npc_action_status != 400) throw std::runtime_error("live NPC action route accepted an unsupported action");
		npc_action.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","action":"heal"})";
		int unavailable_npc_action_status = 0;
		router.Dispatch(npc_action, [&](http::Response response) { unavailable_npc_action_status = response.status; });
		if (unavailable_npc_action_status != 503) throw std::runtime_error("valid live NPC heal did not reach the listener check");
		http::Request live_loot;
		live_loot.method = "POST";
		live_loot.path = "/api/v1/live/loot";
		live_loot.headers["authorization"] = "Bearer inspect-test";
		live_loot.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","op":"remove","revision":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","index":0,"item_id":1001})";
		int unavailable_live_loot_status = 0;
		router.Dispatch(live_loot, [&](http::Response response) { unavailable_live_loot_status = response.status; });
		if (unavailable_live_loot_status != 503) throw std::runtime_error("valid live loot edit did not reach the listener check");
		live_loot.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":2,"token":9,"name":"Actor","op":"clear","revision":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"})";
		int invalid_live_loot_status = 0;
		router.Dispatch(live_loot, [&](http::Response response) { invalid_live_loot_status = response.status; });
		if (invalid_live_loot_status != 400) throw std::runtime_error("live loot edit accepted a pet selection");
		live_loot.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","op":"remove","revision":"not-a-revision","index":0,"item_id":1001})";
		invalid_live_loot_status = 0;
		router.Dispatch(live_loot, [&](http::Response response) { invalid_live_loot_status = response.status; });
		if (invalid_live_loot_status != 400) throw std::runtime_error("live loot edit accepted an invalid revision");
		auto status = std::make_shared<int>(0);
		http::Request teleport;
		teleport.method = "POST";
		teleport.path = "/api/v1/players/teleport";
		teleport.headers["authorization"] = "Bearer inspect-test";
		teleport.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"teleport","position":{"x":100001,"y":0,"z":0,"heading":0}})";
		int teleport_status = 0;
		router.Dispatch(teleport, [&](http::Response response) { teleport_status = response.status; });
		if (teleport_status != 400) throw std::runtime_error("out-of-bounds live teleport was not rejected");
		teleport.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"teleport","position":{"x":0,"y":0,"z":0,"heading":0}})";
		teleport_status = 0;
		router.Dispatch(teleport, [&](http::Response response) { teleport_status = response.status; });
		if (teleport_status != 400) throw std::runtime_error("live teleport accepted a non-beta heading field");
		teleport.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"teleport","position":{"x":0,"y":0,"z":-100001}})";
		teleport_status = 0;
		router.Dispatch(teleport, [&](http::Response response) { teleport_status = response.status; });
		if (teleport_status != 400) throw std::runtime_error("out-of-range live teleport Z was not rejected");
		http::Request summon;
		summon.method = "POST";
		summon.path = "/api/v1/players/summon";
		summon.headers["authorization"] = "Bearer inspect-test";
		summon.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"summon","position":{"x":100001,"y":0,"z":0}})";
		int summon_status = 0;
		router.Dispatch(summon, [&](http::Response response) { summon_status = response.status; });
		if (summon_status != 400) throw std::runtime_error("out-of-bounds live summon was not rejected");
		summon.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"summon","position":{"x":0,"y":0,"z":0,"heading":0}})";
		summon_status = 0;
		router.Dispatch(summon, [&](http::Response response) { summon_status = response.status; });
		if (summon_status != 400) throw std::runtime_error("live summon accepted a non-beta heading field");
		summon.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"summon","position":{"x":0,"y":0,"z":-100001}})";
		summon_status = 0;
		router.Dispatch(summon, [&](http::Response response) { summon_status = response.status; });
		if (summon_status != 400) throw std::runtime_error("out-of-range live summon Z was not rejected");
		summon.body = R"({"id":7,"selection":123,"action":"summon","position":{"x":0,"y":0,"z":0}})";
		summon_status = 0;
		router.Dispatch(summon, [&](http::Response response) { summon_status = response.status; });
		if (summon_status != 400) throw std::runtime_error("live summon accepted a non-string selector");
		summon.body = R"({"id":7,"selection":"","action":"summon","position":{"x":0,"y":0,"z":0}})";
		summon_status = 0;
		router.Dispatch(summon, [&](http::Response response) { summon_status = response.status; });
		if (summon_status != 400) throw std::runtime_error("live summon accepted an empty selector");
		auto valid_summon_status = std::make_shared<int>(0);
		summon.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"summon","position":{"x":0,"y":0,"z":0}})";
		router.Dispatch(summon, [valid_summon_status](http::Response response) { *valid_summon_status = response.status; });
		if (*valid_summon_status != 0 && *valid_summon_status != 503)
			throw std::runtime_error("valid live summon was rejected before its audit gate");
		http::Request kill;
		kill.method = "POST";
		kill.path = "/api/v1/players/kill";
		kill.headers["authorization"] = "Bearer inspect-test";
		kill.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"kill","reason":"unexpected"})";
		int kill_status = 0;
		router.Dispatch(kill, [&](http::Response response) { kill_status = response.status; });
		if (kill_status != 400) throw std::runtime_error("live kill accepted fields outside the beta request schema");
		http::Request ban;
		ban.method = "POST";
		ban.path = "/api/v1/players/ban";
		ban.headers["authorization"] = "Bearer inspect-test";
		ban.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"ban","reason":""})";
		int ban_status = 0;
		router.Dispatch(ban, [&](http::Response response) { ban_status = response.status; });
		if (ban_status != 400) throw std::runtime_error("live ban accepted an empty reason");
		ban.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"ban","reason":"line\nbreak"})";
		ban_status = 0;
		router.Dispatch(ban, [&](http::Response response) { ban_status = response.status; });
		if (ban_status != 400) throw std::runtime_error("live ban accepted a control character in its reason");
		ban.body = nlohmann::json{{"id",7},{"selection","aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},{"action","ban"},{"reason",std::string(201,'x')}}.dump();
		ban_status = 0;
		router.Dispatch(ban, [&](http::Response response) { ban_status = response.status; });
		if (ban_status != 400) throw std::runtime_error("live ban accepted an oversized reason");
		ban.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"ban","reason":"reason","unexpected":true})";
		ban_status = 0;
		router.Dispatch(ban, [&](http::Response response) { ban_status = response.status; });
		if (ban_status != 400) throw std::runtime_error("live ban accepted fields outside its request schema");
		http::Router denied_router;
		api::RegisterOperations(denied_router, services);
		api::RegisterLiveInspect(denied_router, services);
		denied_router.SetAuthenticator([](const std::string&, http::AuthDone done) {
			auth::Caller caller;
			caller.role = auth::Role::Gm;
			caller.perms = auth::kPlayersRead | auth::kPlayersInspect;
			done(caller);
		});
		teleport.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"teleport","position":{"x":0,"y":0,"z":0}})";
		int denied_teleport_status = 0;
		denied_router.Dispatch(teleport, [&](http::Response response) { denied_teleport_status = response.status; });
		if (denied_teleport_status != 403) throw std::runtime_error("live teleport bypassed its dedicated permission");
		summon.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"summon","position":{"x":0,"y":0,"z":0}})";
		int denied_summon_status = 0;
		denied_router.Dispatch(summon, [&](http::Response response) { denied_summon_status = response.status; });
		if (denied_summon_status != 403) throw std::runtime_error("live summon bypassed its dedicated permission");
		kill.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"kill"})";
		int denied_kill_status = 0;
		denied_router.Dispatch(kill, [&](http::Response response) { denied_kill_status = response.status; });
		if (denied_kill_status != 403) throw std::runtime_error("live kill bypassed its dedicated permission");
		ban.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","action":"ban","reason":"reason"})";
		int denied_ban_status = 0;
		denied_router.Dispatch(ban, [&](http::Response response) { denied_ban_status = response.status; });
		if (denied_ban_status != 403) throw std::runtime_error("live ban bypassed its dedicated permission");
		inspect.query = "host=zonehost-a&zone=qeynos&instance_id=0&id=7&kind=1&token=9&name=Actor";
		int denied_inspect_status = 0;
		denied_router.Dispatch(inspect, [&](http::Response response) { denied_inspect_status = response.status; });
		if (denied_inspect_status != 403) throw std::runtime_error("live inspect bypassed its separate read permission");
		live_loot.body = R"({"host":"zonehost-a","zone":"qeynos","instance_id":0,"id":7,"kind":1,"token":9,"name":"Actor","op":"clear","revision":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"})";
		int denied_live_loot_status = 0;
		denied_router.Dispatch(live_loot, [&](http::Response response) { denied_live_loot_status = response.status; });
		if (denied_live_loot_status != 403) throw std::runtime_error("live loot edit bypassed its dedicated permission");
		http::Request request;
		request.method = "POST";
		request.path = "/api/v1/players/inspect";
		request.headers["authorization"] = "Bearer inspect-test";
		request.body = R"({"id":0,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})";
		int invalid_status = 0;
		router.Dispatch(request, [&](http::Response response) { invalid_status = response.status; });
		if (invalid_status != 400) throw std::runtime_error("invalid inspection target was not rejected");
		request.body = R"({"id":7,"selection":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})";
		router.Dispatch(request, [status](http::Response response) {
			*status = response.status;
			EQ::EventLoop::Get().Shutdown();
		});
		if (*status != 0) throw std::runtime_error("valid inspection request was rejected synchronously");
		EQ::EventLoop::Get().Run();
		if (*status != 503) throw std::runtime_error("valid inspection request did not reach the audit gate");
		if (*valid_summon_status != 503) throw std::runtime_error("valid summon request did not reach the audit gate");
	}
	EQ::EventLoop::Get().Process();
	std::cout << "PASS player inspection route and permission separation\n";
	return 0;
}
catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
