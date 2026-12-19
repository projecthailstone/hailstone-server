#pragma once
// The Hailstone capability bits' negotiation (docs/server/hailstone-native.md sections 1 and 7), in one place so
// world (world/client.h GetHailstoneCaps, world/client.cpp SendHailstoneHandshake and TakeHailstoneSession) and
// hs-control's deploy plan (hs-control/deploy_plan.cpp ClientCaps) use the same rules, and the tests pin them.
#include "common/hailstone_protocol.h"
#include "common/types.h"

namespace hs::caps {

// What world's handshake offers: its own caps (HAILSTONE_SERVER_CAPS and the rules' bits, Client::HailstoneServerCaps)
// masked by hs-control's release.caps during a hot patch (WorldControlLink::ReleaseCapsMask; all bits otherwise).
constexpr uint32 Offered(uint32 server_caps, uint32 release_mask) { return server_caps & release_mask; }

// What a connection has: what the client advertised in its hello (0 for a stock RoF2 client, which sends none), what
// this connection's handshake offered (0 before it was sent) and what world still has now (a bit world gained after
// the handshake is not one the client was offered; a bit it lost is gone).
constexpr uint32 Negotiated(uint32 client_advertised, uint32 offered, uint32 server_caps)
{
	return client_advertised & offered & server_caps;
}

// The bits a live session holds for hs-control's caps.held (hot-patch-ops.md 4.1 rule 5): the negotiated bits less
// the ones used only on the world stream at character select (HAILSTONE_CAPS_SELECT_ONLY). A session in a zone never
// uses those, and a new login during a patch already has them masked by release.caps, so they never block a patch.
constexpr uint32 Held(uint32 negotiated) { return negotiated & ~HAILSTONE_CAPS_SELECT_ONLY; }

} // namespace hs::caps
