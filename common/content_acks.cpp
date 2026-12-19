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
#include "common/content_acks.h"

#include <chrono>
#include <set>

namespace hs::content {

uint64 SteadyMs()
{
	return static_cast<uint64>(
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
	);
}

bool ZoneAcks::AtExpected(const Zone& z) const
{
	if (!z.heard || !z.ok || z.set != m_set || z.version < m_version) {
		return false;
	}
	// at the expected content version it must also play by the segments named with it, or (slice D5-2b) by the same
	// registry version in a build of another layout: a zone of another release maps its own build's segments
	return z.version > m_version || m_registry.build == 0 || z.registry == m_registry ||
		(m_reads && z.registry.build != 0 && !m_reads(z.registry.build) && z.registry.set == m_registry.set &&
		 z.registry.version == m_registry.version);
}

void ZoneAcks::Expect(
	uint64 set, uint32 version, const RegistryMark& registry, const std::vector<uint32>& zones, uint64 now_ms,
	uint64 ack_ms)
{
	m_set      = set;
	m_version  = version;
	m_registry = registry;
	const std::set<uint32> have(zones.begin(), zones.end());
	for (auto it = m_zones.begin(); it != m_zones.end();) {
		it = have.count(it->first) ? std::next(it) : m_zones.erase(it);
	}
	for (const auto id : zones) {
		auto& z = m_zones[id];
		if (!AtExpected(z)) {
			z.due_ms  = now_ms + ack_ms;
			z.resends = 0;
		}
	}
}

void ZoneAcks::Connected(uint32 zone, uint64 now_ms, uint64 ack_ms)
{
	Zone z;
	z.due_ms       = now_ms + ack_ms;
	m_zones[zone] = z;
}

void ZoneAcks::Gone(uint32 zone)
{
	m_zones.erase(zone);
}

void ZoneAcks::Taken(
	uint32 zone, uint64 set, uint32 version, const RegistryMark& registry, bool ok, const std::string& reason,
	uint64 now_ms, uint64 ack_ms)
{
	auto& z  = m_zones[zone];
	const bool first = !z.heard;
	z.heard  = true;
	z.ok     = ok;
	z.reason = ok ? std::string() : reason;
	if (ok || first) {
		z.set      = set;
		z.version  = version;
		z.registry = registry;
	}
	if (!AtExpected(z) && z.due_ms == 0) {
		z.due_ms = now_ms + ack_ms;
	}
}

std::vector<uint32> ZoneAcks::Due(uint64 now_ms, uint64 ack_ms)
{
	std::vector<uint32> out;
	for (auto& [id, z] : m_zones) {
		if (AtExpected(z) || now_ms < z.due_ms) {
			continue;
		}
		out.push_back(id);
		z.due_ms = now_ms + ack_ms;
		++z.resends;
	}
	return out;
}

bool ZoneAcks::Current(uint32 zone) const
{
	const auto it = m_zones.find(zone);
	return it != m_zones.end() && AtExpected(it->second);
}

size_t ZoneAcks::Took() const
{
	size_t n = 0;
	for (const auto& [id, z] : m_zones) {
		n += AtExpected(z) ? 1 : 0;
	}
	return n;
}

} // namespace hs::content
