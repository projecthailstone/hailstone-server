#pragma once

// The zone's side of the unit fence (docs/server/world-ha.md 6.4; slice W5-5c, Hailstorm:UnitMode 2).
//
// common/hs_db_unit.h runs the fence just before a begun unit commits; it asks this zone, per character
// participant, whether the zone holds that character's lease. The zone keeps the leases its clients hold (class Z:
// per zone, thread_local): a client is added when the lease worker confirms its lease (Client::OnLeaseGranted) and
// removed when it gives the lease up (~Client after its final unit, Client::RetireLease). A character loaded here
// without a confirmed lease (Hailstorm:LeaseMode 0, or the gate failed open) is not fenced; a character not loaded
// here must have no live held lease anywhere. The fence also keeps each held lease's unit_seq and save_seq as they
// were after the last commit, for zone-state's save match (zone-state.md 7.5, 9.4).
//
// The book itself is common/hs_fence_book.{h,cpp} (unit-tested in tests/db_unit_fence_test.h); this file gives it the
// zone's hooks. Install() puts the fence on the calling zone thread (zone main today; each zone thread of a host later, H5-5a).

#include "common/types.h"

class Client;

namespace ZoneFence {

// Puts this zone's fence on the calling thread (hs::db::SetFence). Its checks run only with Hailstorm:UnitMode 2 or
// more, read at each commit.
void Install();
// Hailstorm:UnitMode is 2 or more.
bool On();

// The lease of `character_id` with `token` is confirmed: its units are fenced on it from now on.
void Held(uint32 character_id, uint64 token);
// The session with `token` gave its lease up. A token that is not the held one changes nothing (an old session's late
// call never drops the new session's lease). `own_release` (logout, zoning): the lease worker releases the row a
// moment later, and until it has, a unit writing for the character passes the offline check against that row. A
// ghost's retired lease is not one: the new session takes it over.
void Drop(uint32 character_id, uint64 token, bool own_release = true);

struct Seqs {
	uint64 unit_seq = 0;
	uint64 save_seq = 0;
	bool   known    = false; // false until the first fenced commit of this session
};
// The lease's sequences after the last fenced commit of the session that holds it here.
Seqs Get(uint32 character_id);
// The token this zone holds for the character (0: none).
uint64 HeldToken(uint32 character_id);

// ---- poison (W5-5d; world-ha.md 6.5, 6.12) ----

// Hailstorm:UnitMode is 3: failed units poison their characters.
bool PoisonOn();
// A session retired by a ghost hand-over writes nothing more with poison on (its character's new session holds the
// lease): refuses its character's writes in the unit open now (the ghost's client tick, OnDisconnect, ~Client).
void RefuseRetired(Client* client);
// The client's last action could not be saved (poisoned): tells it, kicks it and returns true. Client::Process calls
// it first and then disconnects the client at once. False for a client that is not poisoned.
bool KickPoisoned(Client* client);
// Owner answer 4.24: while the DB is unhealthy (the lease worker's last heartbeat failed) and Hailstorm:BusyRefusal is
// on, trades, looting and merchants are refused: tells the client "The server is busy, try again in a moment." and
// returns true. `what` names the request in the log line.
bool RefuseBusy(Client* client, const char* what);

} // namespace ZoneFence
