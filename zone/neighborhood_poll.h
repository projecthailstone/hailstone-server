/*
	Neighborhood polls for the RoF2 (Hailstone) client. Wire layouts follow the client's
	src/net/neighborhood_poll_packets.cpp; every text field is u32 length + bytes except OP_NeighborhoodPollList.
	Polls live in neighborhood_poll / neighborhood_poll_choice / neighborhood_poll_vote.
*/
#pragma once

#include "common/types.h"

#include <string>

class Client;

namespace NeighborhoodPoll {
	bool Enabled(Client *c);
	// Zone-in push: enabled, catalog, labels, eligibility, receipts (and results) for a neighborhood zone.
	void OnZoneIn(Client *c);
	// 0x15a8: u32 poll, u32 response, u8 active, u32 n, n x u32 other responses (exactly 13 + 4n bytes).
	void HandleVote(Client *c, const unsigned char *body, uint32 len);

	void SendEnabled(Client *c, bool enabled);
	void SendCatalog(Client *c, uint32 neighborhood_id);
	void SendUpdate(Client *c, uint32 poll_id);
	void SendLabels(Client *c, uint32 neighborhood_id);
	void SendEligibility(Client *c, uint32 neighborhood_id, bool may_vote);
	void SendResults(Client *c, uint32 poll_id);
	void SendVoteReceipts(Client *c, uint32 neighborhood_id);
	// 0x7a4d: u32 selected poll (0 = all listed) + NUL-terminated heading override.
	void SendPollList(Client *c, uint32 selected_poll_id, const std::string &heading);
}
