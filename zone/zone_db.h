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

// Database connections per thread in the zone program (docs/server/zone-hosts.md 4.6, slice H5-3c).
//
// Zone threads: each has its own `database` and `content_db` (thread_local, zone/zonedb.h). ThreadStart, first
// thing on a zone thread, runs Connector/C's per-thread init and constructs both, so they are destroyed after every
// per-zone object the thread makes later (a thread's thread_locals die in the reverse order they were made) and
// before its mysql_thread_end. ConnectZone then connects them, as main() did for the one zone of a process.
//
// The host part: its own connections, made once before any zone thread starts and alive until the process ends,
// for what serves every zone of the process: the migration check, the log settings and player event settings
// (EQEmuLogSys, PlayerEventLogs), the profanity list's boot load and the quest script store (whose snapshot reads
// script bodies through its connection from every zone thread, common/database/script_store.h). Rule: no object
// outside a zone thread holds a pointer to a zone thread's connection, which dies with that thread.
//
// In single-zone mode (today's `zone <shortname>`) the host part and the one zone thread are the same thread; the
// process then has the zone's connection and the host's (plus the content server's, when there is one).

#include "common/types.h"

class Database;
class EQEmuConfig;

namespace hs::zone_db {

// ---- host part ----

// Connects the host's connections: the host connection (player schema, runtime and logs through
// hs::db::QualifyTables) and the host content connection (its own when the config names a content server, else the
// host connection's session). Runs mysql_library_init first. Call once, before any zone thread starts.
bool ConnectHost(const EQEmuConfig& config);
bool HostConnected();

// The host connection: the migration check, log settings, player event settings, the profanity list at boot
Database& Host();
// The content schema for host-shared loads: the quest script store (ScriptStore::Load)
Database& HostContent();

// Keepalive for the host connections (the zone loop's interserver timer, next to the zone's own pings)
void PingHost();

// The host's sessions' timeouts (slice DBT, zone-state.md 16.17), from the host's rules, once the host's own boot
// loads are done (main(), before any zone thread starts): at Hailstorm:UnitMode 2 or more the strict timeouts and the
// down hold (DBcoreOptions::WithStrictTimeouts), since zone threads use them (the keepalive, log and player event
// writes) and a session without a read timeout would hold a zone cut from the DB for good; below 2 the library's
// defaults, as before. Reconnects them now. True when it changed them. Also from the rules reload (#reload rules) on
// each zone thread, so a mode that crosses 2 at run time reaches them; the first thread changes them, the others
// find them done.
bool ApplyHostOptions(int unit_mode);

// ---- zone thread ----

// Connector/C's per-thread init for the calling thread, then constructs its `database` and `content_db` (not
// connected). First thing on a zone thread, right after hs::zone_thread::Mark().
void ThreadStart();

// Connects the calling zone thread's `database` and `content_db` (ThreadStart first, if it has not run). With no
// content server in the config, `content_db` shares `database`'s session and mutex, as one zone process always did.
// It does not set the unit options: Hailstorm:UnitMode is a rule, and the zone thread's rules load through the
// connection this makes. Call ApplyUnitOptions right after the thread's rules load.
bool ConnectZone(const EQEmuConfig& config);

// The calling zone thread's unit options (world-ha.md 6.3, slices W5-5b, H5-3c): with unit_mode (the thread's
// Hailstorm:UnitMode) 1 or more, its `database` gets DBcoreOptions::ZoneUnits() (innodb_lock_wait_timeout 2 s by the
// init command, 10 s read and write timeouts) and the session is reconnected now so they apply to it (the library
// reads the timeouts only at connect), so a row lock never holds the zone for the server's default 50 s and a DB that
// stops answering fails the statement after 10 s. `content_db` is covered when it shares the session (no content server); a
// separate content session keeps the default (content tables are not written in units). Every zone thread calls
// it once its rules are loaded: main() for its zone, and each zone thread of a host (H5-4a); and the rules reload
// (#reload rules), so units turned on at run time get them too. True when it applied them now (false when off, or
// already applied).
//
// Slice DBT (zone-state.md 16.17): at 2 or more, while the thread's zone runs (SyncPhase), ZoneUnitsStrict instead:
// 2 s connect, 3 s read and write, no retry after a timeout and the 2 s down hold, so a zone cut from the DB ends its
// tick and reaches its owner check (S5-13b) within about 3 s; a separate content session gets the strict timeouts
// too. A boot (no zone loaded yet) keeps ZoneUnits' 10 s, so content loads are not cut short. A session that cannot
// be replaced now (a begun unit) is replaced at the next tick boundary.
bool ApplyUnitOptions(int unit_mode);

// Each tick boundary of a zone thread, outside any unit (main.cpp): `running` is whether its zone is loaded. A change
// of phase or of Hailstorm:UnitMode applies the options above (a reconnect); otherwise it only compares.
void SyncPhase(int unit_mode, bool running);

// Whether this zone thread's zone runs (as SyncPhase last saw it): a quest's own DB connection takes the strict
// timeouts too then (QuestDB)
bool ZoneRunning();

} // namespace hs::zone_db
