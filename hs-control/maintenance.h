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

#include "common/database.h"
#include "common/hs_named_lock.h"

#include <string>
#include <string_view>

namespace hs::control {

// Only use after the operator confirms a clean shutdown with restarts
// inhibited. Database ownership records alone cannot prove that every
// zone process has exited. Keep the guard alive through commit.
// The character lease table can be empty even with players online
// (LeaseMode 0). Hold the Player database's world admission lock *before*
// the transaction reads player state. A clean zone
// release sets both timestamps to NOW(3). Expiry alone is insufficient:
// an unfenced zone can keep serving after a missed heartbeat.
struct MaintenanceGuard {
	Database& db;
	hs::db::NamedLock gate{db, hs::db::kWorldLeaderLock, false};

	~MaintenanceGuard()
	{
		// Never return a session with an uncertain leadership lock to the pool.
		if (gate.Held() && !gate.Release()) db.Reconnect();
	}

	bool Acquire()
	{
		return gate.Take() == hs::db::LockResult::Taken && Drained(false);
	}

	bool Drained(bool lock)
	{
		if (gate.Check() != hs::db::LockResult::Taken) return false;
		for (const char* table : {"hs_character_online", "hs_zone_owner"}) {
			auto sql = std::string("SELECT 1 FROM ") + table;
			if (std::string_view(table) == "hs_zone_owner") sql += " WHERE epoch>0 AND lease_until<>updated_at";
			sql += lock ? " LIMIT 1 FOR UPDATE" : " LIMIT 1";
			auto active = db.QueryDatabase(sql, false);
			if (!active.Success() || active.RowCount()) return false;
		}
		return true;
	}
};

} // namespace hs::control
