/*
	Guild war and peace for the RoF2 client, and the cross-zone relay that also carries the guild
	neighborhood notice (zone/housing.cpp).

	A guild leader's /guildwar or /guildpeace (OP_GuildWar 0x1ffb / OP_GuildPeace 0x67e3, 140 bytes)
	names a member of the other guild. The offer goes, through world (ServerOP_HousingGuildRelay), to
	that guild's leader, who answers on OP_GuildWarResult 0x6718 / OP_GuildPeaceResult 0x2f3e (0 accept,
	-2 refuse). The result goes back to the requester the same way (-2 refused, -5 failed). An accepted
	war is stored in guild_relations with its end (1-14 days); an accepted peace deletes it.
*/
#pragma once

#include "common/types.h"

#include <string>

class Client;
class ServerPacket;

namespace GuildWar {
	void HandleRequest(Client *c, const unsigned char *body, uint32 len, bool war); // OP_GuildWar / OP_GuildPeace
	void HandleAnswer(Client *c, const unsigned char *body, uint32 len, bool war);  // OP_GuildWarResult / OP_GuildPeaceResult
	void HandleRelay(const ServerPacket *pack);                                      // ServerOP_HousingGuildRelay

	// True while the two guilds are at war (an unexpired guild_relations row).
	bool AtWar(uint32 guild_a, uint32 guild_b);

	// OP_GuildNeighborhoodCreated (0x1d3c) to every online member of the guild, in every zone.
	void BroadcastNeighborhoodCreated(uint32 guild_id, const std::string &creator, const std::string &neighborhood);
}
