#pragma once

// The policy's server keys in a zone (docs/server/hailstone-native.md section 1, "Server enforcement", slice
// N8b): [camping] client_fast_camp, enforced at OP_Logout (Client::LogoutAllowed). The zone renders
// hs_client_policy's server keys itself and takes them only when they match world's journal for content domain 24
// at the version world told it (hs::policy::LoadZoneServerPolicy); a mismatch keeps what it had (at boot: the
// defaults, as world's Restore serves then) and it reads again at the next version notice.

#include "common/hailstone/client_policy.h"

namespace HsServerPolicy {

// At zone boot: the first read, and the hooks (domain 24 changed; any version notice while not matching).
void Register();

// What the zone enforces now.
const hs::policy::ServerPolicy& Get();

} // namespace HsServerPolicy
