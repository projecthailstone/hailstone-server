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
#include "hs-control/api/offline_character.h"

#include "hs-control/world_link.h"
#include "common/hs_world_warm.h"
#include "fmt/format.h"

namespace hs::control::api {

void AskWorldOnline(Services& s, uint32_t character_id, http::Reply reply, std::function<void(bool online)> then)
{
	const auto unknown = http::Response::Error(503, "unavailable",
		"World cannot say whether the character is online. Nothing was changed.");
	if (!s.world || !s.world->Connected()) return reply(unknown);
	s.world->Request("players.online", {{"id", character_id}},
		[reply, unknown, then = std::move(then)](WorldLink::Result r) {
			if (!r.answered || r.status != protocol::Status::Ok || !r.body.is_object() ||
			    !r.body.contains("online") || !r.body.at("online").is_boolean()) return reply(unknown);
			then(r.body.at("online").get<bool>());
		}, 5000);
}

std::optional<http::Response> RefuseOnline(WorkerContext& ctx, uint32_t character_id, uint32_t holder_dead_s,
	bool online_in_world, const char* action)
{
	const auto lease = hs::warm::ReadLease(ctx.db, character_id, holder_dead_s, true);
	if (lease.error) {
		return http::Response::Error(503, "unavailable",
			"Whether the character is online cannot be read. Nothing was changed.");
	}
	if (online_in_world || lease.Live()) {
		return http::Response::Error(409, "conflict",
			fmt::format("The character is online. Log them out before {}.", action));
	}
	return std::nullopt;
}

} // namespace hs::control::api
