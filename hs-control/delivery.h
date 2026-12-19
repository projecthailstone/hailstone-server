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

// Merged delivery of published change sets (docs/server/management.md "Delivery is persisted", slice M4b). A
// change set stays live_state 'pending' from its publish's commit until world answers a content.published naming
// it. Kick() reads every pending change set, merges them into as few content.published requests as fit
// (hs::content::changes::MergePending) and sends them; an ok answer marks the named change sets live. It is kicked
// at world's hello (hs-control's start and every reconnect of world) and after each publish; a kick while a delivery
// runs is run again when it ends. A failed one is retried at the next kick, and by a 60 s timer while any wait.
// Re-sending is harmless: world adopts a version it already serves as a no-op, and the reloads are idempotent.
//
// `hold` (hailstorm.json control.debug_hold_delivery, for the live test delivery.sh): publishes commit but nothing
// is sent, so the change sets stay pending until hs-control restarts without it.

#include <cstddef>
#include <memory>

namespace EQ {
class Timer;
}

namespace hs::control {

namespace api {
struct Services;
}

class Delivery {
public:
	Delivery(api::Services& services, bool hold);
	~Delivery();

	void Kick();
	bool Holding() const { return m_hold; }

private:
	void Run();
	void Answered(); // one request of the running delivery answered (and, when ok, its change sets marked live)
	void Done();

	api::Services&             m_services;
	bool                       m_hold    = false;
	bool                       m_running = false;
	bool                       m_again   = false;
	size_t                     m_waiting = 0; // requests of the running delivery still unanswered
	std::unique_ptr<EQ::Timer> m_timer;
};

} // namespace hs::control
