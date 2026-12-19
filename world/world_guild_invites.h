#pragma once

// Guild invitations across zones, world side (docs/server/hailstone-native.md section 6): world holds every
// pending invitation for an inviter in another zone (common/hailstone/guild_invite_table.h), 30 s each, and checks
// the invitee's answer against it, so an invitee who zones with the prompt open can still answer and an accept can
// only give the recorded guild and rank. Zones talk to it with ServerOP_HailstoneGuildInvite
// (zone/hailstone_guild_invites.h).

class ServerPacket;
class ZoneServer;

namespace WorldGuildInvites {

// ServerOP_HailstoneGuildInvite from a zone: actions 1 (invite), 3 (answer) and 4 (a result to relay to the inviter).
void HandleZoneMessage(ZoneServer *from, ServerPacket *pack);

// Main loop: once a second, expired invitations (the inviter is told) and invitees who logged out.
void Process();

} // namespace WorldGuildInvites
