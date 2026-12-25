#pragma once

// The zone process's side of character online leases (docs/server/world-ha.md 5.1-5.5; slice W5-4a).
//
// One lease worker per holder (the process today, a zone host later), shared by its zones under its own lock: a
// thread with its own DB connection that writes the holder's hs_holders row (a new epoch from hs_counters) and runs
// every lease statement (acquire, release, transit, reconcile) in the order they were posted, and a heartbeat thread
// with a second connection, so a slow acquire never delays the heartbeat. The worker connects in the background and
// tries again every 30 s while it can't; the zone thread never waits for it.
//
// Each zone has its own side (class Z in utils/scripts/hs_globals_allow.txt, thread_local from H5-3a): an id the
// worker routes its answers by, and an hs::lease::ZoneGate with the acquires its clients wait on.
// Handle_Connect_OP_ZoneEntry posts an acquire and returns with the client pending; ZoneLeases::Process (each tick)
// hands the answer back. A busy answer is asked again every 100 ms until cluster.zone_in_wait_ms; then
// Hailstorm:LeaseMode 2 refuses the entry and 1 (shadow) takes the lease anyway and logs it. Reconcile runs in rounds
// across all zones of the holder (hs::lease::ReconcileRounds), so one zone never deletes another zone's leases.
//
// Until zone hosts (zone-hosts.md) give hosts a configured name, the holder id is per process:
// zone-<machine>-<pid>-<random>.

#include "common/hs_audit.h"
#include "common/hs_lease.h"
#include "common/types.h"

#include <cstdint>

class Client;

namespace ZoneLeases {

bool CurrencyDelivery(); // opt-in strict admission while queued adjustments can be delivered
hs::lease::Mode Mode();                  // Hailstorm:LeaseMode
const hs::lease::Settings& Settings();   // hailstorm.json cluster

// Starts the worker if the mode is on and it is not running (it connects in the background).
void Ensure();
// The holder, once the worker has one (an empty holder before).
hs::lease::Holder Holder();

// Zone-in: posts the acquire for `client` (its new token is request.token). The answer comes back through Process as
// Client::OnLeaseGranted or Client::OnLeaseRefused, on this zone's thread. False when no lease can be taken now (the
// mode is off, or the worker could not start and waits to try again): the client enters without one (logged).
bool BeginAcquire(Client* client, const hs::lease::AcquireRequest& request);
// The client is going away (or was retired by a ghost hand-over): no answer is delivered to it.
void Forget(uint64 token);
// Logout and zoning out (~Client). Posted after everything this client posted before, so they run in order.
void PostRelease(uint32 character_id, uint64 token);
void PostTransit(uint32 character_id, uint64 token, uint32 zone_id, uint32 instance_id);
// A ServerOP_DropClient named a login this process does not have: reconcile soon (world-ha.md 5.5).
void ReconcileSoon();

// W5-5d (world-ha.md 6.5): a poisoned unit's hs_audit_log row, written by the worker on its own connection after the
// rollback (and tried again every second for 10 minutes while the DB refuses it). False when there is no ready worker
// (Hailstorm:LeaseMode 0): the caller logs the row instead.
bool PostAudit(const hs::audit::Entry& entry);
// The last heartbeat of this holder failed, or the worker could not start (the DB is not answering): W5-5d's busy
// refusal of trades, looting and merchants (owner answer 4.24). False without a worker.
bool DbUnhealthy();

// Each tick, on the zone thread: answers to clients, retries, deadlines, this zone's part of a reconcile round.
void Process();
// Zone::Shutdown: nobody of this zone waits for a lease any more (each client's ~Client releases its token).
void ZoneShutdown();
// A zone's teardown, after its clients are gone: this zone leaves the worker (its answers dropped, its part of a
// reconcile round handed on). The worker runs on for the process's other zones (a zone host, H5-5a).
void ZoneEnd();
// At process exit, on the host thread after every zone thread has ended: runs what is posted, deletes this process's
// holder row.
void Stop();

} // namespace ZoneLeases
