#pragma once

// Hailstone's session settings in a zone (docs/server/hailstone-native.md section 4, slice N8c): the flags and the
// account status the zone gives a client, as OP_HailstoneSettings (0x1433, the answer to 0x1432, for clients without
// capability bit 1) or OP_HailstoneSession (0x1442, pushed to clients with HAILSTONE_CAP_POLICY: at zone-in, when the
// account status changes, after a rules reload and when the policy's client form changes).
//
// Bit 1 (Server Management offered) follows the policy's [management] min_status (hs::management::MinStatus), read
// from hs_client_policy at boot and whenever content domain 6 changes. It only decides whether the window is shown:
// hs-control authorizes every open and save again.

#include "common/types.h"

#include <optional>

class Client;

namespace HsSession {

// At zone boot: the first read of min_status and the domain-6 hook.
void Register();

// [management] min_status as the zone read it last; nullopt: nobody (unreadable value or table).
std::optional<int> MinStatus();

// hailstone.lua's operator switch hailstone:enabled (data bucket, read at most every 10 s per zone process, as the
// script): false when it is 0, and then neither 0x1433 nor 0x1442 is sent (hs::settings::Answers).
bool Answers();

// The 0x1433 / 0x1442 flags for this client.
uint32 FlagsFor(Client *client);

// 0x1442 to this client when it negotiated HAILSTONE_CAP_POLICY and Answers(); false (nothing sent) otherwise.
bool Send(Client *client);

// 0x1442 to every client in the zone with HAILSTONE_CAP_POLICY (a rules reload, a policy change).
void SendAll();

} // namespace HsSession
