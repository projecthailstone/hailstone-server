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
// Every section's routes in one place (hs-control/main.cpp, `hs-control routes:dump`, and the GUI's route-coverage
// test, tests/hs_control_routes_test.h).

#include "hs-control/api/common.h"
#include "hs-control/auth/crypto.h"
#include "hs-control/auth/roles.h"

namespace hs::control::api {

void RegisterAll(http::Router& router, Services& services)
{
	RegisterHealth(router, services.build);
	RegisterAuth(router, services);
	RegisterAdmins(router, services);
	RegisterAudit(router, services);
	RegisterWorld(router, services);
	RegisterChangeSets(router, services);
	RegisterQuests(router, services);
	RegisterQuestData(router, services);
	RegisterQuestTests(router, services);
	RegisterContent(router, services);
	RegisterResume(router, services);
	RegisterOperations(router, services);
	RegisterProcesses(router, services);
	RegisterCluster(router, services);
	RegisterPlacement(router, services);
	RegisterZoneMove(router, services);
	RegisterHostRoll(router, services);
	RegisterWorldHandover(router, services);
	RegisterDeploys(router, services);
	RegisterBackups(router, services);
	// The WebSocket is an upgrade (http/server.cpp, WebSocketGate); a plain GET of its path is told so. Open: the
	// upgrade takes a ticket, not a bearer token.
	router.Add("GET", "ws", http::Access::Open, [](http::Request&, http::Reply reply) {
		auto r = http::Response::Error(
			426, "upgrade_required", "GET /api/v1/ws is a WebSocket: upgrade with ?ticket= from POST /api/v1/auth/ws-ticket"
		);
		r.SetHeader("Upgrade", "websocket");
		reply(std::move(r));
	});
}

json RouteTable(const http::Router& router)
{
	json out = json::array();
	for (const auto& r : router.Routes()) {
		out.push_back(json{
			{"method", r.method},
			{"path", r.pattern},
			{"access", r.access == http::Access::Open ? "open" : "session"},
			{"permissions", auth::PermissionNames(r.need)},
		});
	}
	return out;
}

json DumpRoutes()
{
	// Nothing runs: the handlers are only stored. No threads, no database.
	Workers            workers(0, DbSettings{});
	LoopQueue          loop;
	auth::SecretKey    key{};
	auth::AuthService  auth(key);
	auth::PasswordPool passwords(0, 0);
	Services           services{workers, loop, auth, passwords};
	http::Router       router;
	RegisterAll(router, services);
	return RouteTable(router);
}

} // namespace hs::control::api
