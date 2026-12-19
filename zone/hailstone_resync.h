#pragma once

// Same-session resync in a zone (docs/server/client-resume.md sections 10 and 11, slice C5-2). The bracket itself
// is Client::SendResync (zone/client.h); the pure parts (scopes, the rate limit, the order of the records, the
// bracket's packets) are common/hailstone/resync.h. Only a client with capability bit 3 (World:HailstoneResume on at
// its world login) is ever sent a resync; stock RoF2 and Hailstone clients without the bit see nothing new.
//
// Users in this slice: the client's request (OP_HailstoneResumeRequest kind 3, at most one per
// Zone:ResumeRequestMinIntervalS), #resync (reason GM), and the stock idle exit for clients with bit 3 (owner answer
// 4.13). The resume slices (C5-4b, C5-5, C5-6) send theirs after attaching the new stream.

class Client;
class EQApplicationPacket;

namespace HsResync {

// OP_HailstoneResumeRequest on a live zone stream. Nothing is answered to a client without bit 3. A resync request
// goes to Client::AskResync; an unknown kind or format is refused with reason 8; a hello (it opens a new session,
// C5-4a) and a fence (only after a move, C5-5) are dropped and logged.
void HandleRequest(Client* client, const EQApplicationPacket* app);

// The server-initiated AFK return (client-resume.md 11, slice C5-7): a resync of reason AFK return (spawns, objects,
// extended target) for a client with bit 3 whose updates were held back while it was away. Every caller goes through
// this one function: the stock idle exit today, and the performance work's interest-level AFK filter when it lands
// (it calls AfkReturn(c, AfkReturnFrom::InterestFilter) when it stops filtering a client, and keeps its own stock
// fallback for clients without bit 3). False (nothing sent) for a client without bit 3 or when the resync is refused.
enum class AfkReturnFrom { IdleExit, InterestFilter };
const char* AfkReturnFromName(AfkReturnFrom from);
bool        AfkReturn(Client* client, AfkReturnFrom from);

// The stock idle exit (Client::CheckAutoIdleAFK): for a client with bit 3, a resync of reason AFK return (spawns,
// objects, extended target) in place of SyncWorldPositionsToClient. False (nothing sent) for any other client, or
// when the resync is refused: the caller then syncs positions as stock does.
// It is AfkReturn(client, AfkReturnFrom::IdleExit).
bool IdleExit(Client* client);

} // namespace HsResync
