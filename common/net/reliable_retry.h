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

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace EQ::Net {

// Queued packets have no transmission deadline or RTT sample until first sent.
// Keep sequence order across 65535 -> 0 and only fill the oldest window.
inline constexpr std::size_t kUnsent = std::numeric_limits<std::size_t>::max();

// Limit the entire sequence span, including holes left by selective ACKs.
inline constexpr std::uint16_t kSequenceLimit = 10000;

template <typename Map>
auto OldestPending(Map &pending, std::uint16_t next)
{
	auto oldest = pending.lower_bound(next);
	return oldest == pending.end() ? pending.begin() : oldest;
}

template <typename Map>
bool CanEnqueue(const Map &pending, std::uint16_t next)
{
	auto oldest = OldestPending(pending, next);
	return oldest == pending.end() || (oldest->first != next &&
		static_cast<std::uint16_t>(next - oldest->first) < kSequenceLimit);
}

// A cumulative ACK must lie within this queue's modular span. A selective
// ACK may already have erased its key. Never acknowledge an unsent suffix.
template <typename Map, typename Sample>
void AcknowledgeThrough(Map &pending, std::uint16_t next, std::uint16_t seq, Sample sample)
{
	auto it = OldestPending(pending, next);
	if (it == pending.end()) {
		return;
	}
	const auto base = it->first;
	const auto distance = static_cast<std::uint16_t>(seq - base);
	if (distance >= static_cast<std::uint16_t>(next - base)) {
		return;
	}
	auto target = pending.find(seq);
	if (target != pending.end() && target->second.times_resent == kUnsent) {
		return;
	}
	while (!pending.empty() && static_cast<std::uint16_t>(it->first - base) <= distance &&
		it->second.times_resent != kUnsent) {
		sample(it->second);
		it = pending.erase(it);
		if (it == pending.end()) {
			it = pending.begin();
		}
	}
}

template <typename Map, typename Send>
void FillWindow(Map &pending, std::uint16_t next, std::size_t limit,
	std::chrono::steady_clock::time_point now, Send send)
{
	auto it = pending.lower_bound(next);
	for (std::size_t i = 0; i < limit && i < pending.size(); ++i) {
		if (it == pending.end()) {
			it = pending.begin();
		}
		auto &packet = (it++)->second;
		if (packet.times_resent == kUnsent) {
			packet.times_resent = 0;
			packet.first_sent = packet.last_sent = now;
			send(packet.packet);
		}
	}
}

// Sent packets form a prefix in sequence order. The oldest first send owns
// the earliest deadline. Never walk the queued suffix during a retry tick.
template <typename Map, typename Send>
auto RetryWindow(Map &pending, std::uint16_t next, std::chrono::steady_clock::time_point now,
	std::chrono::milliseconds timeout, Send send) -> typename Map::iterator
{
	auto it = pending.lower_bound(next);
	for (std::size_t i = 0; i < pending.size(); ++i, ++it) {
		if (it == pending.end()) {
			it = pending.begin();
		}
		auto &packet = it->second;
		if (packet.times_resent == kUnsent) {
			break;
		}
		if (now - packet.first_sent >= timeout) {
			return it;
		}
		if (now - packet.last_sent >= std::chrono::milliseconds(packet.resend_delay) && !send(packet)) {
			break;
		}
	}
	return pending.end();
}

} // namespace EQ::Net
