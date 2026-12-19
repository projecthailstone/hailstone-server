#pragma once

// The zone's lease book for the unit fence (docs/server/world-ha.md 6.4, 6.10; slice W5-5c).
//
// hs::db::Fence asks, per character participant of a unit, whether this zone holds that character's lease. FenceBook
// answers from the (character, token) pairs this zone's clients hold: Hold() when the lease worker confirmed a lease,
// Drop() when the session gives it up (a logout or zoning: `own_release`; a ghost's retire: not). It keeps each held
// lease's unit_seq/save_seq after the last fenced commit (Get, for S5-16), and the tokens it gave up in the last 60 s,
// which the offline check accepts while the lease worker has not deleted their rows yet.
//
// The zone's state it does not own comes through the virtual hooks (zone/zone_fence.cpp fills them in: the rule, the
// lease worker's holder, the entity list, the clock), so tests can script them (tests/db_unit_fence_test.h).

#include "common/hs_db_unit.h"
#include "common/types.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hs::db {

class FenceBook : public Fence {
public:
	static constexpr uint64 kReleasedKeepMs = 60 * 1000; // a given-up lease the worker has not released yet

	struct Seqs {
		uint64 unit_seq = 0;
		uint64 save_seq = 0;
		bool   known    = false; // false until the first fenced commit of this session
	};
	struct HolderInfo {
		std::string holder_id;
		uint64      epoch = 0;
	};

	// ---- the hooks ----
	// This zone's lease holder (the lease worker's): empty or epoch 0 when it has none.
	virtual HolderInfo Holder() = 0;
	// The character is loaded here without a confirmed lease (LeaseMode 0, a gate that failed open, shadow with no
	// answer). A retired ghost or a client still waiting for its lease does not count.
	virtual bool LoadedWithoutLease(uint32 character_id) = 0;
	// A monotonic clock in milliseconds.
	virtual uint64 NowMs() = 0;

	// ---- the book ----
	// The lease of `character_id` with `token` is confirmed: its units are fenced on it from now on.
	void Hold(uint32 character_id, uint64 token);
	// The session with `token` gave its lease up. A token that is not the held one changes nothing (an old session's
	// late call never drops the new session's lease). `own_release`: the lease worker deletes the row a moment later,
	// and until it has, the offline check accepts that row. A ghost's retired lease is not one (the new session takes
	// it over).
	void Drop(uint32 character_id, uint64 token, bool own_release);
	Seqs   Get(uint32 character_id) const;
	uint64 HeldToken(uint32 character_id) const;

	// ---- hs::db::Fence ----
	HeldLease Held(uint32 character_id) override;
	bool OwnReleased(uint32 character_id, std::string_view holder_id, uint64 holder_epoch, uint64 token) override;
	void Committed(uint32 character_id, uint64 lease_token, uint64 unit_seq, uint64 save_seq) override;

private:
	struct HeldEntry {
		uint64 token = 0;
		Seqs   seqs;
	};
	struct Released {
		uint64 token = 0;
		uint64 at_ms = 0;
	};
	std::unordered_map<uint32, HeldEntry>             m_held;
	std::unordered_map<uint32, std::vector<Released>> m_released;
};

} // namespace hs::db
