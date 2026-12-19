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

// Which content version each zone server plays by (docs/server/content-registry.md 8.2, slice R3c). World sends
// ServerOP_HailstoneContentVersion; a zone answers ServerOP_HailstoneContentTaken once it has swapped to it (or with
// ok 0 when it could not). A zone that has not taken the current version within Content:ZoneAckSeconds gets the
// version message again, every Content:ZoneAckSeconds, until it does. A zone is at the expected version when it
// plays by the content version and by the registry's segments world named with it (an apply can publish new segments
// for the same content version, after an earlier one could not). No clock of its own: the caller passes SteadyMs().

#include "common/types.h"

#include <map>
#include <functional>
#include <string>
#include <vector>

namespace hs::content {

// Milliseconds of a monotonic clock that does not wrap (Timer::GetCurrentTime wraps after 49.7 days).
uint64 SteadyMs();

// The registry's segments a version message names, or a zone plays by. build 0: none.
struct RegistryMark {
	uint64 set     = 0;
	uint32 version = 0;
	uint64 build   = 0;

	bool operator==(const RegistryMark& o) const { return set == o.set && version == o.version && build == o.build; }
	bool operator!=(const RegistryMark& o) const { return !(*this == o); }
};

class ZoneAcks {
public:
	struct Zone {
		uint64       set     = 0;     // what the zone last said it plays by
		uint32       version = 0;
		RegistryMark registry;
		bool        ok      = true;  // false: its last answer was a failure (reason)
		std::string reason;
		bool        heard   = false; // it answered at least once
		uint64      due_ms  = 0;     // when it is sent the version again if still behind
		uint32      resends = 0;
	};

	// A new version went out to these zones (every zone world has): each has ack_ms to take it. Zones not named are
	// forgotten (they left).
	void Expect(
		uint64 set, uint32 version, const RegistryMark& registry, const std::vector<uint32>& zones, uint64 now_ms,
		uint64 ack_ms);
	// A zone connected and was sent the current version.
	void Connected(uint32 zone, uint64 now_ms, uint64 ack_ms);
	void Gone(uint32 zone);
	// A zone's ServerOP_HailstoneContentTaken. False when the zone is not known (it is then added).
	void Taken(
		uint32 zone, uint64 set, uint32 version, const RegistryMark& registry, bool ok, const std::string& reason,
		uint64 now_ms, uint64 ack_ms);

	// The zones that are behind and whose time ran out; each is due again ack_ms later (and counted as resent).
	std::vector<uint32> Due(uint64 now_ms, uint64 ack_ms);

	// Slice D5-2b: whether world's layout reads a build hash (LayoutReads). Once set, a zone that answers with the
	// expected registry version in a build world does not read (a zone of another release, side by side) is current.
	// Unset: only the build named counts.
	void SetReads(std::function<bool(uint64)> reads) { m_reads = std::move(reads); }

	bool   Current(uint32 zone) const; // the zone plays by the expected version
	size_t Took() const;               // zones at the expected version
	size_t Count() const { return m_zones.size(); }
	uint64 Set() const { return m_set; }
	uint32 Version() const { return m_version; }
	const RegistryMark& Registry() const { return m_registry; }
	const std::map<uint32, Zone>& Zones() const { return m_zones; }

private:
	bool AtExpected(const Zone& z) const;

	uint64                 m_set     = 0;
	uint32                 m_version = 0;
	RegistryMark           m_registry;
	std::map<uint32, Zone> m_zones;
	std::function<bool(uint64)> m_reads;
};

} // namespace hs::content
