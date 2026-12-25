#pragma once

#include "common/hs_lease.h"

#include <algorithm>
#include <cstdint>
#include <map>

class Database;

namespace hs::currency {

// Gameplay deltas are signed, but the persisted balance spans all of uint32.
constexpr uint32_t ApplyDelta(uint32_t balance, int32_t delta)
{
	return static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(balance) + delta, 0, UINT32_MAX));
}

// Run on the lease worker after a new lease commits and before publishing
// the acquire answer. The currency definitions belong to this job alone.
// A failed delivery never changes a pending receipt independently of its balance.
bool Deliver(
	Database& db, const lease::Holder& holder, const lease::AcquireRequest& request,
	const std::map<uint32_t, uint32_t>& definitions, uint32_t holder_dead_s = 15
);

} // namespace hs::currency
