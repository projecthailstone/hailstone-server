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
#include "hs-control/audit_sealer.h"
#include "hs-control/auth/service.h"
#include "hs-control/workers.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"

namespace hs::control {

AuditSealer::AuditSealer(
	Workers& workers, auth::AuthService& auth, DbSettings sealer, int interval_ms, int min_age_seconds
)
	: m_workers(workers),
	  m_sealer(sealer.user.empty() ? nullptr : std::make_shared<SealerLink>()),
	  m_auth(auth),
	  m_min_age(min_age_seconds),
	  m_busy(std::make_shared<std::atomic_bool>(false)),
	  m_timer(interval_ms, true, [this](EQ::Timer*) { Tick(); })
{
	if (m_sealer) {
		m_sealer->settings = std::move(sealer);
	}
}

void AuditSealer::Tick()
{
	if (m_busy->exchange(true)) {
		return; // the last run has not finished
	}
	const int64_t now     = m_auth.Now();
	const bool    cleanup = now - m_last_cleanup >= 600;
	if (cleanup) {
		m_last_cleanup = now;
	}
	m_workers.Run([busy = m_busy, min_age = m_min_age, cleanup, &auth = m_auth, link = m_sealer](WorkerContext& ctx) {
		std::string error;
		int         total = 0;
		Database*   db    = &ctx.db;
		if (link) {
			const int64_t at = auth.Now();
			if (!link->connected && at - link->last_try >= 60) { // a refused login is retried once a minute
				link->last_try  = at;
				const auto& s   = link->settings;
				link->connected = link->db.Connect(s.host, s.user, s.password, s.database, s.port, "hs-control-sealer");
				if (!link->connected) {
					LogWarning("Audit sealer: cannot connect as [{}]; rows stay unsealed until it can", s.user);
				}
			}
			db = link->connected ? &link->db : nullptr;
		}
		while (db) {
			const int n = hs::audit::SealPending(*db, min_age, 500, &error);
			if (n < 0) {
				LogWarning("Audit sealer: {}", error);
				break;
			}
			total += n;
			if (n < 500) {
				break;
			}
		}
		if (total > 0) {
			LogInfo("Audit sealer: sealed [{}] row(s)", total);
		}
		if (cleanup) {
			ctx.store->DeleteExpiredSessions(auth.Now(), auth.Limits().session_idle_seconds);
		}
		busy->store(false);
	});
}

} // namespace hs::control
