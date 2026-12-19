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
#include "client.h"

#include "common/event/task.h"
#include "zone/find_path_cull.h"
#include "zone/water_map.h"
#include "zone/zone.h"
#include "zone/zone_globals.h"

#include <any>
#include <memory>

// CullFindPath runs on a libuv pool thread (EQ::Task): it must not touch per-zone state, which is thread_local there
// (a null zone, an empty entity list), nor log (a log line can reach the GM-say hook, which reads the entity list). It
// gets the zone's map from the zone thread (zone-hosts.md 3.9, slice H5-3a).
static size_t CullPoints(const Map &map, std::vector<FindPerson_Point> &points) {
	return hs::CullFindPath(points, [&map](const FindPerson_Point &a, const FindPerson_Point &b) {
		return map.CheckLoS(glm::vec3(a.x, a.y, a.z), glm::vec3(b.x, b.y, b.z));
	});
}

void Client::SendPathPacket(const std::vector<FindPerson_Point> &points) {
	struct Work {
		std::vector<FindPerson_Point> points;
		size_t                        culled = 0;
	};
	// taken here, on the zone thread: the task keeps the map alive even if #reload maps replaces it meanwhile
	std::shared_ptr<const Map> map = zone ? zone->zonemap : nullptr;
	std::any data(Work{points, 0});
	const uint16 client_id = GetID();
	EQ::Task([data, map](EQ::Task::ResolveFn resolve, EQ::Task::RejectFn reject) {
		auto work = std::any_cast<Work>(data);
		if (map) {
			work.culled = CullPoints(*map, work.points);
		}
		resolve(work);
	})
	.Then([client_id](const std::any &result) {
		// back on the zone thread; the client may have gone while the task ran
		Client *c = entity_list.GetClientByID(client_id);
		if (c) {
			c->SendCulledPathPacket(std::any_cast<const Work &>(result).points, std::any_cast<const Work &>(result).culled);
		}
	})
	.Run();
}

void Client::SendCulledPathPacket(const std::vector<FindPerson_Point> &points, size_t culled) {
	if (culled > 0) {
		LogInfo("Culled [{}] find path points", culled);
	}

	if (points.size() < 2) {
		if (Admin() > AccountStatus::Steward) {
			Message(Chat::System, "Too few points");
		}

		EQApplicationPacket outapp(OP_FindPersonReply, 0);
		QueuePacket(&outapp);
		return;
	}

	if (points.size() > 36) {
		if (Admin() > AccountStatus::Steward) {
			Message(Chat::System, "Too many points %u", points.size());
		}

		EQApplicationPacket outapp(OP_FindPersonReply, 0);
		QueuePacket(&outapp);
		return;
	}

	if (Admin() > AccountStatus::Steward) {
		Message(Chat::System, "Total points %u", points.size());
	}

	int len = sizeof(FindPersonResult_Struct) + (points.size() + 1) * sizeof(FindPerson_Point);
	auto outapp = new EQApplicationPacket(OP_FindPersonReply, len);
	FindPersonResult_Struct* fpr = (FindPersonResult_Struct*)outapp->pBuffer;

	auto cur = points.begin();
	auto end = points.end();
	unsigned int r;
	for (r = 0; cur != end; ++cur, r++) {
		fpr->path[r] = *cur;
	}
	//put the last element into the destination field
	--cur;
	fpr->path[r] = *cur;
	fpr->dest = *cur;

	FastQueuePacket(&outapp);
}
