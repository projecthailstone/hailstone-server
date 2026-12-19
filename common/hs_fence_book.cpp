#include "common/hs_fence_book.h"

namespace hs::db {

void FenceBook::Hold(uint32 character_id, uint64 token)
{
	if (!character_id || !token) {
		return;
	}
	m_held[character_id] = HeldEntry{token, Seqs{}};
}

void FenceBook::Drop(uint32 character_id, uint64 token, bool own_release)
{
	if (!character_id || !token) {
		return;
	}
	auto it = m_held.find(character_id);
	if (it == m_held.end() || it->second.token != token) {
		return;
	}
	m_held.erase(it);
	if (!own_release) {
		return;
	}
	const uint64 now  = NowMs();
	auto&        list = m_released[character_id];
	std::erase_if(list, [now](const Released& r) { return now - r.at_ms >= kReleasedKeepMs; });
	list.push_back({token, now});
	// keep the map small: forget characters whose given-up leases are all old
	if (m_released.size() > 256) {
		std::erase_if(m_released, [now](const auto& kv) {
			for (const auto& r : kv.second) {
				if (now - r.at_ms < kReleasedKeepMs) {
					return false;
				}
			}
			return true;
		});
	}
}

FenceBook::Seqs FenceBook::Get(uint32 character_id) const
{
	auto it = m_held.find(character_id);
	return it == m_held.end() ? Seqs{} : it->second.seqs;
}

uint64 FenceBook::HeldToken(uint32 character_id) const
{
	auto it = m_held.find(character_id);
	return it == m_held.end() ? 0 : it->second.token;
}

HeldLease FenceBook::Held(uint32 character_id)
{
	HeldLease out;
	if (auto it = m_held.find(character_id); it != m_held.end()) {
		const HolderInfo h = Holder();
		if (h.holder_id.empty() || h.epoch == 0) {
			out.kind = HeldLease::Kind::NoLease; // no holder (cannot happen with a confirmed lease)
			return out;
		}
		out.kind         = HeldLease::Kind::Held;
		out.holder_id    = h.holder_id;
		out.holder_epoch = h.epoch;
		out.lease_token  = it->second.token;
		return out;
	}
	out.kind = LoadedWithoutLease(character_id) ? HeldLease::Kind::NoLease : HeldLease::Kind::NotHere;
	return out;
}

bool FenceBook::OwnReleased(uint32 character_id, std::string_view holder_id, uint64 holder_epoch, uint64 token)
{
	const HolderInfo h = Holder();
	if (h.holder_id.empty() || holder_id != h.holder_id || holder_epoch != h.epoch) {
		return false;
	}
	auto it = m_released.find(character_id);
	if (it == m_released.end()) {
		return false;
	}
	const uint64 now = NowMs();
	for (const auto& r : it->second) {
		if (r.token == token && now - r.at_ms < kReleasedKeepMs) {
			return true;
		}
	}
	return false;
}

void FenceBook::Committed(uint32 character_id, uint64 lease_token, uint64 unit_seq, uint64 save_seq)
{
	auto it = m_held.find(character_id);
	if (it == m_held.end() || it->second.token != lease_token) {
		return;
	}
	it->second.seqs = Seqs{unit_seq, save_seq, true};
}

} // namespace hs::db
