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

// The audit chain's one sealer (docs/server/management.md, "The audit log"): every 5 s, on a worker, it seals the
// unsealed rows older than 60 s in id order (common/hs_audit SealPending). hs-control runs one instance (its
// instance lock), so there is one sealer. While hs-control is down, rows stay unsealed and are sealed when it
// starts. The same timer drops expired sessions every 10 minutes.
//
// Slice D5-9 (hot-patch-ops.md 12.6): with `sealer` set the sealing runs on a connection of its own as the sealer user
// (hs_sealer: SELECT and UPDATE (seal_seq, hash) on hs_audit_log, nothing else), because the game user may only add
// rows. The connection is made on the first tick that needs it and used by one worker at a time (m_busy).

#include "common/event/timer.h"
#include "hs-control/workers.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace hs::control {

class Workers;
class LoopQueue;
namespace auth {
class AuthService;
}

class AuditSealer {
public:
	// `sealer`: the sealer user's connection settings; an empty user seals on the worker's own (game user) connection.
	AuditSealer(Workers& workers, auth::AuthService& auth, DbSettings sealer = {}, int interval_ms = 5000,
		int min_age_seconds = 60);

private:
	struct SealerLink {
		DbSettings settings;
		Database   db;
		bool       connected = false;
		int64_t    last_try  = -1000000;
	};

	void Tick();

	Workers&                          m_workers;
	std::shared_ptr<SealerLink>       m_sealer; // null: the worker's connection
	auth::AuthService&                m_auth;
	int                               m_min_age;
	std::shared_ptr<std::atomic_bool> m_busy;
	int64_t                           m_last_cleanup = 0;
	EQ::Timer                         m_timer;
};

} // namespace hs::control
