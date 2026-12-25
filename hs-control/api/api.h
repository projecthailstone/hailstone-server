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

// The API's sections, one file each (docs/server/management.md, "Endpoints"). Each registers its routes.

#include "hs-control/http/router.h"
#include "hs-control/http/server.h"

#include "common/hailstone/resume.h"
#include "common/hs_control_protocol.h"
#include "common/json/json.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <set>
#include <string>

class EQEmuConfig;

namespace hs::control {
namespace restarts { class Scheduler; }
class Cluster;
class Delivery;
class HostLinks;
class HostRoll;
class Jobs;
class SourceBuilder;
class BackupExport;
class LoopQueue;
class NodeLinks;
class Takeovers;
class Workers;
class WorldLink;
namespace quests::git {
class Repo;
}
namespace quests::tests {
class Runner;
}
namespace ws {
class Hub;
}
namespace deploy {
class Engine;
}
namespace auth {
class AuthService;
class PasswordPool;
}
} // namespace hs::control

namespace hs::control::api {

// What the sections run on: workers (with their own DB connections) and the password pool; answers come back to
// the event loop through `loop`.
struct Services {
	Workers&            workers;
	LoopQueue&          loop;
	auth::AuthService&  auth;
	auth::PasswordPool& passwords;
	WorldLink*          world = nullptr; // the link to world (slice M3); null in tests without one
	std::string         build;           // hs-control's build id
	Delivery*           delivery = nullptr; // merged delivery of published change sets (slice M4b)
	quests::git::Repo*  git      = nullptr; // the quests git repository (slice M4c); null: no export, no history
	Jobs*               jobs     = nullptr; // job records (slice M5)
	SourceBuilder*      source_builder = nullptr; // source build jobs (ServerUpdate parity)
	BackupExport*       backup_export = nullptr;
	quests::tests::Runner* tests = nullptr; // the quest test runner (slice M5); null: tests answer 503
	ws::Hub*            hub      = nullptr; // the WebSocket's subscribers (slice M7); null: no events
	std::shared_ptr<std::atomic_bool> hub_alive; // guards queued publications during shutdown
	std::string         resume_key_file;   // resume.key (slice C5-1); empty: POST resume/rotate answers 503
	NodeLinks*          nodes = nullptr;   // the node links on control.host_port (slice D5-4a); null: no listener
	HostLinks*          hosts = nullptr;   // the zone hosts' links on the same listener (slice H5-6); null: none
	std::string         server_dir;        // the server folder: releases/, current, state/, hailstorm.json (D5-6a)
	std::string         crash_alert_destination_file; // private operator webhook file; empty disables dashboard management
	Cluster*            cluster = nullptr; // placement (slice H5-7); null without the host listener
	HostRoll*           roll    = nullptr; // the hosts' rolling restart (slice H5-8); null without the host listener
	Takeovers*          takeovers = nullptr; // crash takeover (slice S5-20); null without the host listener
	deploy::Engine*     deploy  = nullptr; // the running deploy (slice D5-6b); null: POST deploys can only dry-run
	restarts::Scheduler* restarts = nullptr;
	unsigned             manual_operations = 0; // event loop only
	bool                 offline_maintenance = false;
	std::string quest_source_helper;  // empty = disabled
	std::string source_dir;           // empty = no local source checkout configured
	std::set<std::string> live_position_hosts; // exact configured ZoneHost names; empty denies live-position access
};

void RegisterRestarts(http::Router& router, Services& services);
// Hold an exclusion against scheduled restarts until this operation replies.
bool BeginManual(Services& services, http::Reply& reply);
// BeginManual for zone start, stop, restart and keep, which a deploy or host roll also excludes.
bool BeginZoneControl(Services& services, http::Reply& reply);

// An event to the WebSocket's subscribers of `topic` (nothing without a hub). On the event loop.
void PublishEvent(Services& services, const std::string& topic, const nlohmann::json& data);

// The "world" topic's data: {connected, since, build, zones} (zones: how many zone servers world reported).
nlohmann::json WorldEventData(const WorldLink& link);

// Every section's routes, in the order hs-control registers them (hs-control/main.cpp).
void RegisterAll(http::Router& router, Services& services, const EQEmuConfig* config = nullptr);

// The route table as JSON: [{"method", "path", "access": "open"|"session", "permissions": [...]}], from a router
// that `RegisterAll` filled. `hs-control routes:dump` prints it; the GUI's route-coverage test compares it with
// hs-control/web/src/lib/api-types.ts.
nlohmann::json RouteTable(const http::Router& router);
// RouteTable of every route, without a database or a loop running (throwaway services).
nlohmann::json DumpRoutes();

// The WebSocket (slice M7, management.md "WebSocket"): GET /api/v1/ws?ticket=... takes a ticket from POST
// auth/ws-ticket (30 s, used once) and joins the hub. Its timers: job output every 250 ms; every socket's caller
// re-checked every 15 s (AuthService::Revalidate on a worker: a session that ended closes its sockets, lost
// permissions drop their topics); the "audit" topic's newest id every 5 s while someone listens.
class WebSocketGate : public http::WebSocketHandler {
public:
	WebSocketGate(Services& services, ws::Hub& hub);
	~WebSocketGate() override;

	uint64_t Accept(const http::Request& request, Peer peer, int& status, std::string& error_code) override;
	void     OnText(uint64_t id, const std::string& text) override;
	void     OnClosed(uint64_t id) override;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

// GET health: {"ok": true, "build": "<build id>"}. Open (no login).
void RegisterHealth(http::Router& router, const std::string& build);

// auth/login, auth/totp (open); auth/logout, auth/me, auth/ws-ticket, auth/password, auth/totp/enroll,
// auth/totp/confirm.
void RegisterAuth(http::Router& router, Services& services);

// admins (admins.manage) and tokens (own tokens).
void RegisterAdmins(http::Router& router, Services& services);

// GET audit (audit.read), GET audit/verify (owner).
void RegisterAudit(http::Router& router, Services& services);

// GET status (status.read), POST content/apply (content.apply), POST quests/reload (quests.reload): the world link
// (management.md "Talking to world", slice M3). 503 world_not_connected when the link is down.
void RegisterWorld(http::Router& router, Services& services);

// Change sets (slice M4b): GET/POST changesets, GET changesets/{id}, PUT/DELETE changesets/{id}/rows, POST
// changesets/{id}/validate|submit|approve|reject|publish|abandon|revert.
void RegisterChangeSets(http::Router& router, Services& services);

// Content (slice M6): GET content/tables, GET content/{table} (search), GET content/{table}/row?key=, GET
// content/{table}/refs?key= (content.read). Slice M6b: GET policy?changeset= (content.read). After RegisterWorld (POST content/apply, content/published).
void RegisterContent(http::Router& router, Services& services);

// Quests (slice M4b): GET quests, GET quests/file, POST quests/check. Slice M4c: GET quests/history?path=,
// GET quests/history/{sha}?path=, POST quests/restore.
void RegisterQuests(http::Router& router, Services& services);

// Quest data editors (slice M9, hs-control/quest_data.h): GET quest-data, GET quest-data/schema, POST
// quest-data/check (content.read). Edits are hs_quest change set rows.
void RegisterQuestData(http::Router& router, Services& services);

// Quest tests (slice M5): POST quests/tests {changeset?, paths[]} (quests.test; a change set holding scripts also
// needs quests.edit) answers 202 {job}; GET jobs/{id}?after=N (the job's owner, or audit.read) its state, output from
// byte N on, and its result when finished.
void RegisterQuestTests(http::Router& router, Services& services);

// POST resume/rotate (cluster.manage, slice C5-1; docs/server/client-resume.md 5.3): rotates resume.key.
// GET cluster/resume[?zone=Z] (cluster.read, slice C5-8; client-resume.md 18): the zones' resume metrics and their sum.
void RegisterOperations(http::Router& router, Services& services);
void RegisterResume(http::Router& router, Services& services);

// GET processes (cluster.read), POST processes/{name}/start|stop|restart (cluster.manage): hs-node's process tables
// and commands over the node link (slice D5-4a; docs/server/hot-patch-ops.md 6.3, 13.4).
void RegisterProcesses(http::Router& router, Services& services);
// GET processes' body (H5-6 adds "hosts", the zone hosts' links, and "host" on each zonehost process); null pointers
// give empty lists
nlohmann::json ProcessesJson(const NodeLinks* nodes, const HostLinks* hosts);
// NodeLinks::Json() with the hosts' list (HostLinks::Json()["hosts"]) merged in
nlohmann::json MergeHosts(nlohmann::json processes, const nlohmann::json& hosts);

// The stop or restart of a zone host whose ZoneHost link is up (slice H5-6), apart from the links so the unit tests
// drive it. Taken when the caller is not this hs-control, the body has no "signal", and the host is linked.
bool UsesHostShutdown(bool self, bool has_signal, bool host_connected);
struct HostStopIo {
	// a request on the node link: (op, fields, done, timeout_ms); done may be null
	std::function<void(const std::string& op, nlohmann::json fields,
	                   std::function<void(protocol::PendingRequests::Result)> done, uint64_t timeout_ms)> node;
	// a request on the host's link: (op, body, done, timeout_ms)
	std::function<void(const std::string& op, nlohmann::json body,
	                   std::function<void(protocol::PendingRequests::Result)> done, uint64_t timeout_ms)> host;
};
// 1. proc.stop {signal NONE, ack, pid: the host hello's pid, timeout_s 120 unless given}: hs-node marks that run
//    stopping (it is not restarted when it exits) and answers at once;
// 2. on the ack: proc.stop (or proc.restart) NONE, answered when the host has gone, to `finish`; then host.shutdown on
//    the host's link, and when the host refuses it or does not answer in 10 s, proc.stop TERM;
// 3. when hs-node refuses the ack (another run, none) or does not answer it: the plain stop or restart, as asked.
// `stop` holds name and the asker's timeout_s; `finish` gets the answer that ends the request and an audit prefix.
void StopLinkedHost(const HostStopIo& io, const std::string& action, const std::string& host, int pid, const nlohmann::json& stop,
	std::function<void(protocol::PendingRequests::Result, const std::string& prefix)> finish);

// Releases and deploys (slice D5-6a; docs/server/hot-patch-ops.md 7.2 phases 1-2 and 13.4): GET releases, GET
// releases/{sha} (deploy.read), POST releases/{sha}/verify (deploy.run); POST deploys (deploy.run: a dry run plans and
// stages; starting one comes with D5-6b), GET deploys, GET deploys/{id} (deploy.read).
void IngameDeploy(Services& s, http::Request req, const std::string& command, bool zones_only, http::Reply reply);
void RegisterDeploys(http::Router& router, Services& services);

// POST cluster/cold-start (cluster.manage, slice W5-4b; docs/server/world-ha.md 4.1): the next world boot is cold;
// with nodes running world, the zone processes stop, world restarts and the zones start again.
void RegisterCluster(http::Router& router, Services& services);
void RegisterLivePositions(http::Router& router, Services& services);

// Placement and the zone hosts (slice H5-7; docs/server/zone-hosts.md 6.3, 7.4): GET cluster (cluster.read), POST
// hosts/{name}/drain|undrain|shutdown|log_level and POST zones/{zone}/{instance}/stop|isolate|clear (cluster.manage).
void RegisterPlacement(http::Router& router, Services& services);

// POST zones/{zone}/{instance}/move (cluster.manage, slice S5-17; docs/server/zone-state.md 7): a planned move of a
// running zone to another zone host (hs-control/api/zone_move.cpp).
void RegisterZoneMove(http::Router& router, Services& services);
// POST hosts/roll, GET hosts/roll, POST hosts/roll/abort (slice H5-8; docs/server/zone-hosts.md H5-8): the
// rolling restart of zone hosts onto a release, pairwise on the spare block, by planned moves
// (hs-control/api/host_roll.cpp, hs-control/host_roll.h).
void RegisterHostRoll(http::Router& router, Services& services);

// POST world/handover (cluster.manage; "release" also deploy.run; slice D5-5, docs/server/hot-patch-ops.md 8.2):
// the planned handover to a standby world with its result and timings (hs-control/world_restart.h).
void DeployHandover(Services& services, const std::string& release, const std::string& by,
	std::function<void(bool, const std::string&)> done);
void RegisterWorldHandover(http::Router& router, Services& services);

// Backups (slice D5-10; docs/server/hot-patch-ops.md 12.3.1, 13.4): GET backups (backups.read) the summary and
// hs_backup_runs; POST backups/run {kind: dump|archive} (backups.run) a requested run the backup container claims.
void RegisterBackups(http::Router& router, Services& services);

// release.caps to world (hot-patch-ops.md 4.1 rule 3): the intersection of hailstone.caps over the releases that run
// (every node process's release and the committed one). Nothing is sent when no release is known. At world's hello.
void SendReleaseCaps(Services& services);

// resume.key's rotation: a new current key, the old current the previous one (a missing file gets its first key; a
// broken file is an error and left alone). On the event loop: POST resume/rotate and hs-control's 7-day timer.
bool RotateResumeKey(const std::string& path, uint32_t now, hs::resume::KeyRing& ring, std::string& error);

// hs-control's 7-day rotation (checked at start and every hour): rotates resume.key when its current key is
// kKeyRotateSeconds old, logs it and writes a `resume.rotate` audit row of source `system` (as POST resume/rotate does
// for a caller), the failure too.
void RotateResumeKeyIfDue(Services& services, uint32_t now);

// The quests git export (slice M4c): on a worker, exports quest_scripts and commits every change set waiting for it
// (hs::control::quests::git::ExportWaiting). After each publish holding scripts, and at hs-control's start.
void KickGitExport(Services& services);

// The bearer check every session route goes through, run on a worker.
http::Authenticator MakeAuthenticator(Services& services);

} // namespace hs::control::api
