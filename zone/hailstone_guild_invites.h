#pragma once

// Guild invitations across zones, zone side (docs/server/hailstone-native.md section 6). The stock packets
// (OP_GuildInvite, OP_GuildInviteAccept) carried by world with ServerOP_HailstoneGuildInvite; world holds the pending
// invitation (world/world_guild_invites.h). Hailstone's own 0x1430 hello is answered 0 so the client keeps to the
// stock packets.

#include "common/types.h"

#include <string>

class Client;
class EQApplicationPacket;
class ServerPacket;

namespace HailstoneGuildInvites {

// Rule Guild:InviteAcrossZones.
bool AcrossZones();

// OP_HailstoneGuild (0x1430): action 0 (hello) answered with OP_HailstoneGuildReply value 0; others dropped.
void HandleHello(Client *c, const EQApplicationPacket *app);

// Handle_OP_GuildInvite for an invitee not in this zone, after the guild and permission checks. False when the rule
// is off (the caller gives the stock "must be in zone"); true when handled (sent, or refused with a message).
bool SendInvite(Client *inviter, const std::string &invitee, uint32 rank);

// Handle_OP_GuildInviteAccept for an invitation world holds (delivered by world, or none recorded here): the answer
// goes to world, which checks it. False when the rule is off.
bool SendAnswer(Client *invitee, const std::string &inviter, uint32 guild_id, uint32 response);

// ServerOP_HailstoneGuildInvite from world (actions 2, 4, 5).
void HandleWorldMessage(ServerPacket *pack);

} // namespace HailstoneGuildInvites
