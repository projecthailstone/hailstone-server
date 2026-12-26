// Writes to a character who must not be in the game. A zone holds its players in memory and saves over the rows
// later, so such a write is refused while world holds the character in a zone or its online lease is live
// (docs/server/world-ha.md 5.6). With Hailstorm:LeaseMode 0 there are no leases and world's answer is the only one.
#pragma once

#include "hs-control/api/common.h"

#include <cstdint>
#include <functional>
#include <optional>

namespace hs::control::api {

// Loop thread. Asks world whether the character is in a zone (op players.online) and calls then(online) on the loop.
// Replies 503 and does not call it when world cannot say.
void AskWorldOnline(Services& services, uint32_t character_id, http::Reply reply, std::function<void(bool online)> then);

// Worker thread, inside the write's transaction, after the character_data row is locked. Locks the lease row.
// Returns the refusal (409 online, 503 unreadable), or nothing when the write may go ahead. online_in_world is
// AskWorldOnline's answer; action completes "Log them out before ...".
std::optional<http::Response> RefuseOnline(WorkerContext& ctx, uint32_t character_id, uint32_t holder_dead_s,
	bool online_in_world, const char* action);

} // namespace hs::control::api
