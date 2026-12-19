#pragma once
// The /find path cull (zone/pathing.cpp, Client::SendPathPacket), on its own so the unit tests can run it with a
// stand-in for the zone's map (zone-hosts.md 3.9, slice H5-3a). It runs on a libuv pool thread: it takes no zone
// state and does not log; the caller passes the line-of-sight test (the zone's map, captured on the zone thread).
//
// While the path has 36 points or more, a point whose neighbours see each other is dropped. Returns how many were.

#include <cstddef>

namespace hs {

// Points is a std::vector of FindPerson_Point; has_los(a, b) is true when b can be seen from a
template <typename Points, typename LoS>
size_t CullFindPath(Points &points, LoS &&has_los)
{
	constexpr size_t kMaxPoints = 36; // the client's limit (SendCulledPathPacket)
	size_t culled = 0;
	for (size_t i = 0; i < points.size(); ++i) {
		for (;;) {
			if (i + 2 >= points.size() || points.size() < kMaxPoints) {
				return culled;
			}
			// index, not a reference kept across the erase
			if (!has_los(points[i], points[i + 2])) {
				break;
			}
			points.erase(points.begin() + i + 1);
			++culled;
		}
	}
	return culled;
}

} // namespace hs
