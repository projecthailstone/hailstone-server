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
#include "zone/zone_db.h"

#include "common/database.h"
#include "common/dbcore.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "zone/zone_thread.h"
#include "zone/zonedb.h"

#include <atomic>
#include <cstdlib>
#include <memory>
#include <mutex>

namespace hs::zone_db {
namespace {

// The host's connections. A function-local static, first made by ConnectHost (in main(), after the log system and
// before PlayerEventLogs and the script store are first used), so it is destroyed after those, and the
// connections close cleanly at exit.
struct HostConnections {
	Database          host;
	Database          content;
	std::atomic<bool> connected{false};
};

HostConnections& H()
{
	static HostConnections h;
	return h;
}

// H5-3c gives each zone process a second session (the host's; a third with a content server) and zone hosts one
// per zone thread, while the DB may still run the default max_connections 151 (hot-patch-ops.md D5-9 sets 500 at
// a DB restart). A zone that cannot connect exits at boot, so say it early: a warning once the server's sessions
// pass 80 % of its limit. Threads_connected counts every user's sessions and needs no privilege.
void WarnNearConnectionLimit(Database& db)
{
	auto r = db.QueryDatabase(
		"SELECT @@max_connections, (SELECT VARIABLE_VALUE FROM information_schema.GLOBAL_STATUS "
		"WHERE VARIABLE_NAME = 'THREADS_CONNECTED')"
	);
	if (!r.Success() || r.RowCount() != 1) {
		return;
	}
	auto       row  = r.begin();
	const auto max  = row[0] ? std::strtoull(row[0], nullptr, 10) : 0;
	const auto used = row[1] ? std::strtoull(row[1], nullptr, 10) : 0;
	if (max > 0 && used * 5 >= max * 4) {
		LogWarning(
			"[host] The DB server has [{}] sessions of max_connections [{}] (80 % or more): each zone process holds "
			"2 (3 with a content server) and a zone that cannot connect exits at boot; raise max_connections "
			"(hot-patch-ops.md D5-9: 500)", used, max
		);
	}
}

} // namespace

bool ConnectHost(const EQEmuConfig& config)
{
	if (!hs::db::LibraryInit()) {
		LogError("Connector/C did not initialise (mysql_library_init)");
		return false;
	}
	auto& h = H();
	if (h.connected.load()) {
		return true;
	}
	if (!h.host.Connect(
		config.DatabaseHost, config.DatabaseUsername, config.DatabasePassword, config.DatabaseDB,
		config.DatabasePort, "host"
	)) {
		return false;
	}
	if (!config.ContentDbHost.empty()) {
		if (!h.content.Connect(
			config.ContentDbHost, config.ContentDbUsername, config.ContentDbPassword, config.ContentDbName,
			config.ContentDbPort, "host content"
		)) {
			return false;
		}
	}
	else {
		// one session, as the zone's content_db shares the zone's: guarded by one mutex
		h.content.SetMySQL(h.host);
		auto shared = std::make_shared<DBcore::Mutex>();
		h.host.SetMutex(shared);
		h.content.SetMutex(shared);
	}
	h.connected.store(true);
	WarnNearConnectionLimit(h.host);
	return true;
}

bool HostConnected()
{
	return H().connected.load();
}

Database& Host()
{
	return H().host;
}

Database& HostContent()
{
	return H().content;
}

void PingHost()
{
	auto& h = H();
	if (!h.connected.load()) {
		return;
	}
	h.host.ping();
	h.content.ping(); // the same session when there is no content server: a second ping of it is cheap
}

void ThreadStart()
{
	hs::db::ThreadInit();
	// construct them now (not yet connected): after the guard above, before anything else of the thread's
	(void) database.GetStatus();
	(void) content_db.GetStatus();
}

bool ConnectZone(const EQEmuConfig& config)
{
	ThreadStart();
	if (!database.Connect(
		config.DatabaseHost, config.DatabaseUsername, config.DatabasePassword, config.DatabaseDB,
		config.DatabasePort
	)) {
		LogError("Cannot continue without a database connection");
		return false;
	}

	// Multi-tenancy: Content Database
	if (!config.ContentDbHost.empty()) {
		if (!content_db.Connect(
			config.ContentDbHost, config.ContentDbUsername, config.ContentDbPassword, config.ContentDbName,
			config.ContentDbPort, "content"
		)) {
			LogError("Cannot continue without a content database connection");
			return false;
		}
	}
	else {
		content_db.SetMySQL(database);

		// when database and content_db share the same underlying mysql connection
		// it needs to be protected by a shared mutex otherwise we produce concurrency issues
		// when database actions are occurring in different threads
		std::shared_ptr<DBcore::Mutex> sharedMutex = std::make_shared<DBcore::Mutex>();
		database.SetMutex(sharedMutex);
		content_db.SetMutex(sharedMutex);
	}
	return true;
}

namespace {
thread_local hs::db::ZoneSessionSync t_sync; // this zone thread's phase and owed reconnect (SyncPhase)
std::mutex                           g_host_options; // zone threads apply the host's options at a rules reload
} // namespace

bool ApplyUnitOptions(int unit_mode)
{
	return hs::db::SyncZoneSessions(database, content_db, unit_mode, t_sync);
}

void SyncPhase(int unit_mode, bool running)
{
	t_sync.running = running;
	if (ApplyUnitOptions(unit_mode)) {
		const auto& o = database.GetOptions();
		LogInfo(
			"[units] Zone connection options for Hailstorm:UnitMode [{}], zone {}: connect [{}] s, read and write "
			"[{}] s, down hold [{}] ms{}", unit_mode, running ? "running" : "not running (boot timeouts)",
			o.connect_timeout_s, o.read_timeout_s, o.down_hold_ms, t_sync.pending ? " (reconnect pending)" : ""
		);
	}
}

bool ZoneRunning()
{
	return t_sync.running;
}

bool ApplyHostOptions(int unit_mode)
{
	auto& h = H();
	if (!h.connected.load()) {
		return false;
	}
	std::scoped_lock lock(g_host_options);
	const auto r = hs::db::SyncPlainSessions(h.host, h.content, unit_mode);
	if (r == hs::db::PlainSync::Refused) {
		LogWarning("[units] Host connections: new DB timeouts for Hailstorm:UnitMode [{}] set, but a session could "
		           "not be replaced now (a transaction): they apply at its next connect", unit_mode);
	}
	return r != hs::db::PlainSync::Unchanged;
}

} // namespace hs::zone_db
