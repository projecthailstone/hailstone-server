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

// The zone's prepare and swap of a content version (docs/server/content-registry.md 8.3, slice R3c), without the
// zone around it, so the unit tests drive it with their own Registry and pairs. zone/zone_content_registry.cpp owns
// the one the zone uses and runs the follow-ups (the feed's Take, the interim spell rule, the ack to world).
//
// A version message is Offered: it replaces one still waiting (the domains both name are kept) and is prepared at
// once: the registry maps the segments it names beside the current ones, then every prepare/swap pair whose domains
// it changes prepares. Any failure drops everything prepared and schedules a retry (retry_ms later). Swap, at the
// tick boundary, retries a failed prepare when due and, once all is prepared, swaps the registry and then the pairs
// in the order they were added, and hands back the notice and the spells and items that changed between the two
// versions.

#include "common/content_registry.h"
#include "common/types.h"

#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace hs::content {

// What world's ServerOP_HailstoneContentVersion says (common/servertalk.h).
struct VersionNotice {
	uint64 set_id           = 0;
	uint32 version          = 0;
	bool   feed_on          = false;
	uint32 domains          = 0; // the domains the apply changed (0: none named)
	uint64 registry_set     = 0; // the segments it plays by; build_hash 0: none named
	uint32 registry_version = 0;
	uint64 build_hash       = 0;
};

class ZoneSwap {
public:
	struct Pair {
		uint32                                  domains = 0;
		std::function<bool(std::string& error)> prepare;
		std::function<void()>                   swap;
		std::function<void()>                   drop;
	};

	struct Swapped {
		VersionNotice              notice;
		bool                       registry_swapped = false;
		std::unordered_set<uint32> changed_spells;   // between the outgoing and the incoming registry version
		bool                       all_spells = false; // every spell (a new base, another set or another build)
		std::unordered_set<uint32> changed_items;    // the same for items (slice R4: items in play follow)
		bool                       all_items = false;
		Pin                        outgoing;         // kept until the caller's follow-ups are done
	};

	explicit ZoneSwap(Registry& registry) : m_registry(registry) {}

	void AddPair(Pair pair) { m_pairs.push_back(std::move(pair)); }

	// A version message. served_version: the content version the zone plays by (0: none yet). False when the
	// prepare failed (Error() says why; a retry is due retry_ms after now_ms).
	bool Offer(const VersionNotice& notice, uint32 served_version, uint64 now_ms, uint64 retry_ms);

	// The tick boundary. Retries a failed prepare when due (*retry_failed set when that retry failed too); swaps when
	// everything is prepared.
	std::optional<Swapped> Swap(uint32 served_version, uint64 now_ms, uint64 retry_ms, bool* retry_failed = nullptr);

	bool                 Waiting() const { return m_have; }
	bool                 Prepared() const { return m_prepared; }
	uint64               RetryAt() const { return m_retry_at; }
	const VersionNotice& Pending() const { return m_pending; }
	const std::string&   Error() const { return m_error; }

	// The domains a notice changes for the pairs: every domain when it names none but moves the version (as the
	// feed's Take reads it).
	static uint32 PairDomains(const VersionNotice& n, uint32 served_version);

private:
	bool NeedsRegistry() const;
	void DropPrepared();
	bool TryPrepare(uint32 served_version, uint64 now_ms, uint64 retry_ms);

	Registry&           m_registry;
	std::vector<Pair>   m_pairs;
	VersionNotice       m_pending;
	bool                m_have     = false; // a notice waits for its swap
	bool                m_prepared = false; // everything it needs is prepared
	std::vector<size_t> m_pairs_prepared;
	uint64              m_retry_at = 0;     // ms; 0: no retry pending
	std::string         m_error;
};

} // namespace hs::content
