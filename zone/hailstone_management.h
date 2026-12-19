#pragma once

// The in-game Server Management window in a zone (docs/server/hailstone-native.md "Server Management", slice N8c;
// owner's answer 6): the zone answers OP_HailstoneManagementRequest (0x143a) in place of hailstone.lua. It counts and
// decodes the request (hs::management::ParseRequest), answers what it can on its own (a malformed request, an account
// status below 1, world not connected) and sends the rest to world (ServerOP_HailstoneManagement), which asks
// hs-control; the answer comes back the same way and goes to the client as OP_HailstoneManagement (0x143b).

class Client;
class EQApplicationPacket;
class ServerPacket;

namespace HsManagement {

void HandleRequest(Client *client, const EQApplicationPacket *app);

// ServerOP_HailstoneManagement from world: the answer for one of this zone's clients.
void HandleWorld(ServerPacket *pack);

} // namespace HsManagement
