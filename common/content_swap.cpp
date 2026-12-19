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
#include "common/content_swap.h"

#include "common/content_feed.h"

#include <fmt/format.h>

#include <algorithm>

namespace hs::content {

uint32 ZoneSwap::PairDomains(const VersionNotice& n, uint32 served_version)
{
	const bool known = served_version != 0;
	const bool moved = served_version != n.version;
	return (known && moved && n.domains == 0 && n.version != 0) ? kEveryDomain : n.domains;
}

bool ZoneSwap::NeedsRegistry() const
{
	if (m_pending.build_hash == 0) {
		return false; // world named no segments
	}
	const auto current = m_registry.Current();
	return !current || current->SetId() != m_pending.registry_set || current->Number() != m_pending.registry_version ||
		current->BuildHash() != m_registry.BuildFor(m_pending.build_hash);
}

void ZoneSwap::DropPrepared()
{
	for (const auto i : m_pairs_prepared) {
		if (m_pairs[i].drop) {
			m_pairs[i].drop();
		}
	}
	m_pairs_prepared.clear();
	m_registry.DropPrepared();
	m_prepared = false;
}

bool ZoneSwap::TryPrepare(uint32 served_version, uint64 now_ms, uint64 retry_ms)
{
	DropPrepared();
	m_retry_at = 0;

	std::string error;
	bool        ok = true;
	if (NeedsRegistry()) {
		// slice D5-2b: world may be another release whose segments this layout cannot read; then this build's own
		// segments of the same version (written by `world content:build-segments` of this release)
		const uint64 build = m_registry.BuildFor(m_pending.build_hash);
		ok = m_registry.Prepare(m_pending.registry_set, m_pending.registry_version, build, error);
		if (!ok) {
			error = build == m_pending.build_hash
				? fmt::format("the segments of registry version {} did not prepare: {}", m_pending.registry_version, error)
				: fmt::format(
					"world named the segments of registry version {} of build {}, another content layout; this build's "
					"({}) did not prepare: {}",
					m_pending.registry_version, Hex16(m_pending.build_hash), Hex16(build), error
				);
		}
	}
	if (ok) {
		const uint32 domains = PairDomains(m_pending, served_version);
		for (size_t i = 0; i < m_pairs.size(); ++i) {
			const auto& p = m_pairs[i];
			if (!(p.domains & domains) || !p.prepare) {
				continue;
			}
			std::string why;
			if (!p.prepare(why)) {
				ok    = false;
				error = why.empty() ? "a domain's prepare failed" : why;
				break;
			}
			m_pairs_prepared.push_back(i);
		}
	}
	if (!ok) {
		DropPrepared();
		m_error    = error;
		m_retry_at = now_ms + std::max<uint64>(retry_ms, 1);
		return false;
	}
	m_error.clear();
	m_prepared = true;
	return true;
}

bool ZoneSwap::Offer(const VersionNotice& notice, uint32 served_version, uint64 now_ms, uint64 retry_ms)
{
	if (m_have) {
		// one still waits (its prepare failed, or the tick has not come): the newer one replaces it, and the domains
		// either named are reloaded
		const uint32 domains = m_pending.domains | notice.domains;
		m_pending            = notice;
		m_pending.domains    = domains;
	}
	else {
		m_pending = notice;
		m_have    = true;
	}
	return TryPrepare(served_version, now_ms, retry_ms);
}

std::optional<ZoneSwap::Swapped> ZoneSwap::Swap(uint32 served_version, uint64 now_ms, uint64 retry_ms, bool* retry_failed)
{
	if (retry_failed) {
		*retry_failed = false;
	}
	if (!m_have) {
		return std::nullopt;
	}
	if (!m_prepared) {
		if (m_retry_at == 0 || now_ms < m_retry_at) {
			return std::nullopt;
		}
		if (!TryPrepare(served_version, now_ms, retry_ms)) {
			if (retry_failed) {
				*retry_failed = true;
			}
			return std::nullopt;
		}
	}

	Swapped out;
	out.outgoing         = m_registry.Current();
	out.registry_swapped = m_registry.HasPrepared() && m_registry.SwapPrepared();
	for (const auto i : m_pairs_prepared) {
		if (m_pairs[i].swap) {
			m_pairs[i].swap();
		}
	}
	m_pairs_prepared.clear();

	if (out.registry_swapped) {
		const auto& outgoing = out.outgoing;
		const auto  incoming = m_registry.Current();
		if (!outgoing || outgoing->SetId() != incoming->SetId() || outgoing->BuildHash() != incoming->BuildHash() ||
			outgoing->Number() > incoming->Number()) {
			out.all_spells = true;
			out.all_items  = true;
		}
		else {
			for (const auto id : incoming->SpellsChangedSince(outgoing->Number(), &out.all_spells)) {
				out.changed_spells.insert(id);
			}
			for (const auto id : incoming->ItemsChangedSince(outgoing->Number(), &out.all_items)) {
				out.changed_items.insert(id);
			}
		}
	}

	out.notice = m_pending;
	m_have     = false;
	m_prepared = false;
	m_retry_at = 0;
	return out;
}

} // namespace hs::content
