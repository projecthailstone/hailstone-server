#pragma once

// Bookkeeping for invites (docs/server/hailstone-native.md section 6), pure so the tests link it.
//
// InviteBook: the group invites an invitee holds open. The zone records the inviter's name when it delivers an
// OP_GroupInvite (Client::DeliverGroupInvite) and takes it back when the invitee declines (OP_GroupCancelInvite) or
// accepts (OP_GroupFollow); an answer naming no recorded inviter is dropped. Four slots, because RoF2 auto-declines
// a second invite while the first is open and both declines must pass; each lasts kInviteLifetimeMs. Names compare
// without regard to case.
//
// RateCounter: how many sends, or how many different targets, one sender had in a sliding window.
//
// Every call takes the time explicitly (milliseconds on any monotonic clock; SteadyMs() is the zone's).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>

namespace hailstone {

// Milliseconds on the steady clock.
int64_t SteadyMs();

class InviteBook {
public:
	static constexpr size_t  kSlots            = 4;
	static constexpr int64_t kInviteLifetimeMs = 5 * 60 * 1000;
	static constexpr size_t  kMaxName          = 63; // the packets' char[64]

	// Records an invite from `inviter`. Again from the same inviter refreshes its expiry; with every slot in use the
	// one closest to expiring is replaced. An empty name records nothing.
	void Record(std::string_view inviter, int64_t now_ms);

	// Whether an unexpired invite from `inviter` is held.
	bool Has(std::string_view inviter, int64_t now_ms) const;

	// Takes the invite from `inviter`: true and clears it when one is held and unexpired, else false.
	bool Take(std::string_view inviter, int64_t now_ms);

	// Unexpired invites held.
	size_t Count(int64_t now_ms) const;

	void Clear();

private:
	struct Slot {
		std::string inviter; // lower case; empty when free
		int64_t     expires = 0;
	};

	static std::string Key(std::string_view name);
	Slot*              Find(const std::string& key, int64_t now_ms);

	Slot m_slots[kSlots];
};

class RateCounter {
public:
	explicit RateCounter(int64_t window_ms) : m_window_ms(window_ms) {}

	// One send: true when fewer than `limit` were counted in the window (and counts this one), else false. A limit
	// of 0 or less allows everything without counting.
	bool Allow(int64_t now_ms, int limit);

	// One send to `target`: a target already counted in the window passes without counting again; a new one passes
	// when fewer than `limit` different targets were counted in the window. A limit of 0 or less allows everything.
	bool AllowTarget(uint64_t target, int64_t now_ms, int limit);

	// Refusals since the last pass: 1 on the first refusal of a run, so a caller can log once.
	int Refused() const { return m_refused; }

	int64_t Window() const { return m_window_ms; }

private:
	struct Entry {
		int64_t  at;
		uint64_t target;
	};

	void Expire(int64_t now_ms);

	int64_t           m_window_ms;
	std::deque<Entry> m_entries;
	int               m_refused = 0;
};

} // namespace hailstone
