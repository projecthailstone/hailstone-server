#pragma once

// common/hs_lease (docs/server/world-ha.md section 5, slice W5-4a): character online leases and holder rows, on
// hs::lease::MemoryStore (several holders sharing one store are several processes sharing one DB; the store's clock is
// the DB's NOW(3)). Acquire when the row is free, dead, live or in transit; the ghost re-entry in one process, after
// which the old session's release runs and the new lease survives; a release with a wrong token is a no-op; reconcile
// removes a lease no loaded client has and keeps a pending one; MoveLeases returns exactly the moved pairs; the
// lease's session_id is world's hailstone_session (C5-1), the same across zoning and new per login; heartbeats; the
// settings; the SQL text; the migration.

#include "common/database/db_roles.h"
#include "common/hailstone/resume.h"
#include "common/hs_lease.h"
#include "common/json/json.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

class CharacterLeaseTest : public Test::Suite {
public:
	CharacterLeaseTest()
	{
		TEST_ADD(CharacterLeaseTest::DecideTest);
		TEST_ADD(CharacterLeaseTest::AcquireFreeTest);
		TEST_ADD(CharacterLeaseTest::AcquireLiveTest);
		TEST_ADD(CharacterLeaseTest::AcquireDeadTest);
		TEST_ADD(CharacterLeaseTest::AcquireRestartedHolderTest);
		TEST_ADD(CharacterLeaseTest::AcquireTransitTest);
		TEST_ADD(CharacterLeaseTest::SecondLoginTest);
		TEST_ADD(CharacterLeaseTest::GhostTest);
		TEST_ADD(CharacterLeaseTest::RetryOwnTest);
		TEST_ADD(CharacterLeaseTest::ShadowForceTest);
		TEST_ADD(CharacterLeaseTest::ReleaseTest);
		TEST_ADD(CharacterLeaseTest::ReconcileTest);
		TEST_ADD(CharacterLeaseTest::MoveLeasesTest);
		TEST_ADD(CharacterLeaseTest::SessionTest);
		TEST_ADD(CharacterLeaseTest::HeartbeatTest);
		TEST_ADD(CharacterLeaseTest::PruneTest);
		TEST_ADD(CharacterLeaseTest::FailureTest);
		TEST_ADD(CharacterLeaseTest::SettingsTest);
		TEST_ADD(CharacterLeaseTest::ModeTest);
		TEST_ADD(CharacterLeaseTest::IdsTest);
		TEST_ADD(CharacterLeaseTest::SqlTest);
		TEST_ADD(CharacterLeaseTest::PlayerSchemaTest);
		TEST_ADD(CharacterLeaseTest::GateGrantTest);
		TEST_ADD(CharacterLeaseTest::GateEnforceTest);
		TEST_ADD(CharacterLeaseTest::GateShadowTest);
		TEST_ADD(CharacterLeaseTest::GateInFlightTest);
		TEST_ADD(CharacterLeaseTest::GateGoneTest);
		TEST_ADD(CharacterLeaseTest::GateStoreTest);
		TEST_ADD(CharacterLeaseTest::RoundsTest);
		TEST_ADD(CharacterLeaseTest::RoundsAcrossZonesTest);
	}

	~CharacterLeaseTest() override { hs::db::Configure("", ""); }

private:
	using Store    = hs::lease::MemoryStore;
	using Holder   = hs::lease::Holder;
	using Request  = hs::lease::AcquireRequest;
	using Decision = hs::lease::Decision;

	static constexpr uint32_t kDead = 15; // holder_dead_s

	static bool Has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

	// A holder process: its row in the store, written at "start".
	static Holder Start(Store& db, const std::string& id, uint64_t epoch)
	{
		hs::lease::HolderRow row;
		row.holder_id = id;
		row.epoch     = epoch;
		db.WriteHolder(row);
		return {id, epoch};
	}

	static void Beat(Store& db, const Holder& h)
	{
		hs::lease::HolderRow row;
		row.holder_id = h.holder_id;
		row.epoch     = h.epoch;
		db.HeartbeatHolder(row);
	}

	static Request Req(uint32_t character, uint64_t token, uint32_t zone = 1, uint64_t session = 0xabc)
	{
		Request r;
		r.character_id = character;
		r.account_id   = character + 1000;
		r.zone_id      = zone;
		r.instance_id  = 0;
		r.session_id   = session;
		r.token        = token;
		return r;
	}

	void DecideTest()
	{
		using hs::lease::Decide;
		using hs::lease::Existing;
		TEST_ASSERT(Decide(std::nullopt, "a", 1, 5, 0, false) == Decision::TakeFree);

		Existing transit;
		transit.state = hs::lease::kStateTransit;
		transit.live  = false;
		TEST_ASSERT(Decide(transit, "a", 1, 5, 0, false) == Decision::TakeTransit);

		Existing live;
		live.holder_id    = "b";
		live.holder_epoch = 3;
		live.lease_token  = 77;
		live.live         = true;
		TEST_ASSERT(Decide(live, "a", 1, 5, 0, false) == Decision::Busy);
		TEST_ASSERT(Decide(live, "a", 1, 5, 77, false) == Decision::TakeGhost);
		TEST_ASSERT(Decide(live, "a", 1, 5, 78, false) == Decision::Busy);
		TEST_ASSERT(Decide(live, "a", 1, 5, 0, true) == Decision::TakeForced);
		TEST_ASSERT(Decide(live, "b", 3, 77, 0, false) == Decision::TakeOwn);
		TEST_ASSERT(Decide(live, "b", 4, 77, 0, false) == Decision::Busy); // same name, another epoch: not ours

		Existing dead = live;
		dead.live     = false;
		TEST_ASSERT(Decide(dead, "a", 1, 5, 0, false) == Decision::TakeDead);

		TEST_ASSERT(!hs::lease::Takes(Decision::Busy));
		for (auto d : {Decision::TakeFree, Decision::TakeTransit, Decision::TakeDead, Decision::TakeGhost,
			Decision::TakeOwn, Decision::TakeForced}) {
			TEST_ASSERT(hs::lease::Takes(d));
		}
		TEST_ASSERT_EQUALS(std::string(hs::lease::DecisionName(Decision::Busy)), std::string("busy"));
	}

	void AcquireFreeTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const auto   o = db.Acquire(a, Req(10, 111), kDead);
		TEST_ASSERT(!o.error);
		TEST_ASSERT(o.decision == Decision::TakeFree);
		TEST_ASSERT(!o.before);
		const auto& row = db.rows.at(10);
		TEST_ASSERT_EQUALS(row.state, hs::lease::kStateHeld);
		TEST_ASSERT_EQUALS(row.holder_id, std::string("zone-a"));
		TEST_ASSERT_EQUALS(row.holder_epoch, uint64_t{1});
		TEST_ASSERT_EQUALS(row.lease_token, uint64_t{111});
		TEST_ASSERT_EQUALS(row.account_id, uint32_t{1010});
		TEST_ASSERT(db.Read(10, kDead)->live);
	}

	// Live: a second process is refused while the first heartbeats, and gets it once the first releases.
	void AcquireLiveTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		TEST_ASSERT(db.Acquire(a, Req(10, 111), kDead).decision == Decision::TakeFree);

		db.now_ms += 10'000;
		Beat(db, a);
		const auto busy = db.Acquire(b, Req(10, 222, 2), kDead);
		TEST_ASSERT(busy.decision == Decision::Busy);
		TEST_ASSERT(busy.before.has_value());
		TEST_ASSERT_EQUALS(busy.before->holder_id, std::string("zone-a"));
		TEST_ASSERT_EQUALS(db.rows.at(10).lease_token, uint64_t{111}); // untouched

		TEST_ASSERT_EQUALS(*db.Release(a, 10, 111), 1u);
		const auto ok = db.Acquire(b, Req(10, 222, 2), kDead);
		TEST_ASSERT(ok.decision == Decision::TakeFree);
		TEST_ASSERT_EQUALS(db.rows.at(10).holder_id, std::string("zone-b"));
	}

	// Dead: the holder stopped heartbeating for holder_dead_s (owner answer 4.23: the refusal lasts at most 15 s).
	void AcquireDeadTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		db.Acquire(a, Req(10, 111), kDead);

		db.now_ms += 14'999;
		Beat(db, b);
		TEST_ASSERT(db.Acquire(b, Req(10, 222), kDead).decision == Decision::Busy);
		db.now_ms += 1;
		const auto o = db.Acquire(b, Req(10, 222), kDead);
		TEST_ASSERT(o.decision == Decision::TakeDead);
		TEST_ASSERT_EQUALS(db.rows.at(10).lease_token, uint64_t{222});

		// a holder row gone altogether (clean exit of a process that failed to release) is dead too
		Store db2;
		const Holder c = Start(db2, "zone-c", 5);
		db2.Acquire(c, Req(11, 1), kDead);
		db2.DeleteHolder(c);
		TEST_ASSERT(db2.Acquire(b, Req(11, 2), kDead).decision == Decision::TakeDead);
	}

	// A process restarted with the same holder id has a new epoch: the old process's leases are dead at once.
	void AcquireRestartedHolderTest()
	{
		Store db;
		const Holder old_a = Start(db, "zone-a", 1);
		db.Acquire(old_a, Req(10, 111), kDead);
		const Holder new_a = Start(db, "zone-a", 9);
		const auto   o     = db.Acquire(new_a, Req(10, 333), kDead);
		TEST_ASSERT(o.decision == Decision::TakeDead);
		// the old process's release names the old epoch: it matches nothing
		TEST_ASSERT_EQUALS(*db.Release(old_a, 10, 111), 0u);
		TEST_ASSERT_EQUALS(db.rows.at(10).holder_epoch, uint64_t{9});
	}

	// Zoning: A's lease turns into transit to B; B takes it at once even while A still heartbeats.
	void AcquireTransitTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		db.Acquire(a, Req(10, 111, 1), kDead);
		TEST_ASSERT_EQUALS(*db.Transit(a, 10, 111, 2, 0, 60), 1u);
		TEST_ASSERT_EQUALS(db.rows.at(10).state, hs::lease::kStateTransit);
		TEST_ASSERT_EQUALS(db.rows.at(10).zone_id, uint32_t{2});
		TEST_ASSERT(!db.Read(10, kDead)->live);

		const auto o = db.Acquire(b, Req(10, 222, 2), kDead);
		TEST_ASSERT(o.decision == Decision::TakeTransit);
		TEST_ASSERT_EQUALS(db.rows.at(10).state, hs::lease::kStateHeld);
		TEST_ASSERT_EQUALS(db.rows.at(10).transit_until, uint64_t{0});
		// A's late release (a second ~Client, say) names A's token: no-op
		TEST_ASSERT_EQUALS(*db.Release(a, 10, 111), 0u);
		TEST_ASSERT_EQUALS(*db.Transit(a, 10, 111, 3, 0, 60), 0u);
		TEST_ASSERT_EQUALS(db.rows.at(10).holder_id, std::string("zone-b"));
	}

	// Live test (a) in miniature: the first session is in zone A; world drops it (A kicks, saves, releases), while the
	// second session's zone-in on B asks every 100 ms. Busy until A's release, then taken.
	void SecondLoginTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		db.Acquire(a, Req(10, 111, 1, 0x1111), kDead);

		int tries = 0;
		bool taken = false;
		for (; tries < 50 && !taken; ++tries) { // 5 s of 100 ms retries
			if (tries == 7) {
				db.Release(a, 10, 111); // A's ~Client after the DropClient's kick and save
			}
			taken = hs::lease::Takes(db.Acquire(b, Req(10, 222, 2, 0x2222), kDead).decision);
			db.now_ms += 100;
		}
		TEST_ASSERT(taken);
		TEST_ASSERT_EQUALS(tries, 8);
		TEST_ASSERT_EQUALS(db.rows.at(10).session_id, uint64_t{0x2222});

		// A unreachable (no release), but alive: busy for the whole 5 s wait; refused (mode 2)
		Store db2;
		const Holder a2 = Start(db2, "zone-a", 1);
		const Holder b2 = Start(db2, "zone-b", 2);
		db2.Acquire(a2, Req(10, 111), kDead);
		bool any = false;
		for (int i = 0; i < 50; ++i) {
			Beat(db2, a2);
			any = any || hs::lease::Takes(db2.Acquire(b2, Req(10, 222), kDead).decision);
			db2.now_ms += 100;
		}
		TEST_ASSERT(!any);
	}

	// The ghost: the same character enters the same process again. The old session's save commits, it is retired and
	// its token handed to the new acquire; the old ~Client's release then names the old token and does nothing.
	void GhostTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		db.Acquire(a, Req(10, 111), kDead);

		Request again    = Req(10, 222);
		again.replace_token = 111;
		const auto o     = db.Acquire(a, again, kDead);
		TEST_ASSERT(o.decision == Decision::TakeGhost);
		TEST_ASSERT_EQUALS(db.rows.at(10).lease_token, uint64_t{222});

		TEST_ASSERT_EQUALS(*db.Release(a, 10, 111), 0u); // the old ~Client
		TEST_ASSERT(db.rows.count(10) == 1);
		TEST_ASSERT_EQUALS(db.rows.at(10).lease_token, uint64_t{222});
		TEST_ASSERT(db.Read(10, kDead)->live);

		// without the hand-over, a second session in the same process is busy like any other
		TEST_ASSERT(db.Acquire(a, Req(10, 333), kDead).decision == Decision::Busy);
		// and a stale replace token (not the row's) does not take it either
		Request stale       = Req(10, 444);
		stale.replace_token = 111;
		TEST_ASSERT(db.Acquire(a, stale, kDead).decision == Decision::Busy);
	}

	// An acquire whose answer was lost (it committed, the zone asked again) finds its own row.
	void RetryOwnTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		db.Acquire(a, Req(10, 111), kDead);
		TEST_ASSERT(db.Acquire(a, Req(10, 111), kDead).decision == Decision::TakeOwn);
	}

	void ShadowForceTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		db.Acquire(a, Req(10, 111, 1, 0x1111), kDead);
		Request r = Req(10, 222, 2, 0x2222);
		TEST_ASSERT(db.Acquire(b, r, kDead).decision == Decision::Busy);
		r.force      = true;
		const auto o = db.Acquire(b, r, kDead);
		TEST_ASSERT(o.decision == Decision::TakeForced);
		TEST_ASSERT(o.before.has_value());
		TEST_ASSERT_EQUALS(o.before->session_id, uint64_t{0x1111}); // for the "would be refused" log line
		TEST_ASSERT_EQUALS(db.rows.at(10).holder_id, std::string("zone-b"));
	}

	void ReleaseTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		db.Acquire(a, Req(10, 111), kDead);
		TEST_ASSERT_EQUALS(*db.Release(a, 10, 999), 0u);           // wrong token
		TEST_ASSERT_EQUALS(*db.Release(b, 10, 111), 0u);           // wrong holder
		TEST_ASSERT_EQUALS(*db.Release({"zone-a", 2}, 10, 111), 0u); // wrong epoch
		TEST_ASSERT_EQUALS(*db.Release(a, 11, 111), 0u);           // no row
		TEST_ASSERT(db.rows.count(10) == 1);
		TEST_ASSERT_EQUALS(*db.Release(a, 10, 111), 1u);
		TEST_ASSERT(db.rows.empty());
		// a transit row is not released by a logout statement (it is no longer held)
		db.Acquire(a, Req(12, 5), kDead);
		db.Transit(a, 12, 5, 3, 0, 60);
		TEST_ASSERT_EQUALS(*db.Release(a, 12, 5), 0u);
	}

	// Reconcile deletes this holder's rows (older than 5 s) that no loaded or pending client has, keeps the others,
	// leaves other holders' rows alone, and deletes expired transit rows of anyone.
	void ReconcileTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		db.Acquire(a, Req(10, 111), kDead); // loaded
		db.Acquire(a, Req(11, 112), kDead); // unloaded: its release failed
		db.Acquire(a, Req(12, 113), kDead); // pending: acquired, not loaded yet (the zone lists its token)
		db.Acquire(b, Req(20, 211), kDead); // another holder's
		db.Acquire(a, Req(13, 114), kDead);
		db.Transit(a, 13, 114, 5, 0, 60);   // zoning, not yet expired
		db.Acquire(b, Req(21, 212), kDead);
		db.Transit(b, 21, 212, 5, 0, 10);   // zoning, expires sooner

		// within 5 s of the acquire nothing of ours goes (it may be one the zone has not listed yet)
		db.now_ms += 4'000;
		TEST_ASSERT_EQUALS(*db.Reconcile(a, {{10, 111}, {12, 113}}), 0u);

		db.now_ms += 7'000; // 11 s: transit of 21 (10 s) has expired, 13's (60 s) has not
		const auto n = db.Reconcile(a, {{10, 111}, {12, 113}});
		TEST_ASSERT_EQUALS(*n, 2u);
		TEST_ASSERT(db.rows.count(10) == 1);
		TEST_ASSERT(db.rows.count(11) == 0);
		TEST_ASSERT(db.rows.count(12) == 1);
		TEST_ASSERT(db.rows.count(13) == 1);
		TEST_ASSERT(db.rows.count(20) == 1);
		TEST_ASSERT(db.rows.count(21) == 0);

		// the keep list names (character, token): the same character with an old token is not kept
		db.Acquire(a, Req(30, 1), kDead);
		db.now_ms += 6'000;
		TEST_ASSERT_EQUALS(*db.Reconcile(a, {{10, 111}, {12, 113}, {30, 2}}), 1u);
		TEST_ASSERT(db.rows.count(30) == 0);

		// an empty keep list: every held row of ours older than 5 s goes
		TEST_ASSERT_EQUALS(*db.Reconcile(a, {}), 2u);
		TEST_ASSERT(db.rows.count(10) == 0 && db.rows.count(12) == 0);
		TEST_ASSERT(db.rows.count(13) == 1); // transit is not held
	}

	// MoveLeases moves the zone's held rows of `from` to `to`, and returns exactly the pairs `to` holds there.
	void MoveLeasesTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder t = Start(db, "zone-t", 7);
		const Holder c = Start(db, "zone-c", 3);
		db.Acquire(a, Req(10, 111, 5), kDead);
		db.Acquire(a, Req(11, 112, 5), kDead);
		db.Acquire(a, Req(12, 113, 6), kDead); // another zone of A: stays
		db.Acquire(c, Req(13, 114, 5), kDead); // the same zone on another holder (logged in elsewhere): stays
		db.Acquire(a, Req(14, 115, 5), kDead);
		db.Transit(a, 14, 115, 9, 0, 60);      // left the zone: transit, stays

		const auto moved = db.MoveLeases(5, 0, a, t);
		TEST_ASSERT(moved.has_value());
		const std::vector<std::pair<uint32_t, uint64_t>> want = {{10, 111}, {11, 112}};
		TEST_ASSERT(*moved == want);
		TEST_ASSERT_EQUALS(db.rows.at(10).holder_id, std::string("zone-t"));
		TEST_ASSERT_EQUALS(db.rows.at(10).holder_epoch, uint64_t{7});
		TEST_ASSERT_EQUALS(db.rows.at(10).lease_token, uint64_t{111}); // the token does not change
		TEST_ASSERT_EQUALS(db.rows.at(12).holder_id, std::string("zone-a"));
		TEST_ASSERT_EQUALS(db.rows.at(13).holder_id, std::string("zone-c"));
		TEST_ASSERT_EQUALS(db.rows.at(14).holder_id, std::string("zone-a"));

		// the old holder's later release (a zombie) matches nothing
		TEST_ASSERT_EQUALS(*db.Release(a, 10, 111), 0u);
		// a second move from the same source moves nothing, and still returns what the target holds there
		const auto again = db.MoveLeases(5, 0, a, t);
		TEST_ASSERT(*again == want);
		// a source whose epoch is not the rows' moves nothing
		Store db2;
		const Holder a2 = Start(db2, "zone-a", 1);
		db2.Acquire(a2, Req(10, 111, 5), kDead);
		TEST_ASSERT(db2.MoveLeases(5, 0, {"zone-a", 2}, t)->empty());
	}

	// The lease's session_id is world's hailstone_session (C5-1, client-resume.md 5.2; step5-plan.md 1.3): the same
	// value across a zone change, a new one after a new login from character select.
	void SessionTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		auto draw = [] { return uint64_t{0x5e55'0001}; };
		const auto login = hs::resume::DecideSession(false, 0, 0, 10, +draw);
		TEST_ASSERT(login.session != 0);
		db.Acquire(a, Req(10, 111, 1, login.session), kDead);
		TEST_ASSERT_EQUALS(db.rows.at(10).session_id, login.session);

		// zoning: world keeps the session (the CLE holds it), the zone passes it to the acquire
		db.Transit(a, 10, 111, 2, 0, 60);
		TEST_ASSERT_EQUALS(db.rows.at(10).session_id, login.session); // transit keeps it
		const auto zoned = hs::resume::DecideSession(true, login.session, 10, 10, +draw);
		TEST_ASSERT(zoned.kept);
		db.Acquire(b, Req(10, 222, 2, zoned.session), kDead);
		TEST_ASSERT_EQUALS(db.rows.at(10).session_id, login.session);

		// camp and log in again: a new session, and the new lease carries it
		db.Release(b, 10, 222);
		auto draw2 = [] { return uint64_t{0x5e55'0002}; };
		const auto relog = hs::resume::DecideSession(false, login.session, 10, 10, +draw2);
		TEST_ASSERT(relog.session != login.session);
		db.Acquire(a, Req(10, 333, 1, relog.session), kDead);
		TEST_ASSERT_EQUALS(db.Read(10, kDead)->session_id, relog.session);
	}

	void HeartbeatTest()
	{
		Store db;
		hs::lease::HolderRow row;
		row.holder_id = "zone-a";
		row.epoch     = 4;
		TEST_ASSERT(db.WriteHolder(row));
		TEST_ASSERT(db.HeartbeatHolder(row) == hs::lease::Heartbeat::Ok);
		db.Acquire({"zone-a", 4}, Req(10, 1), kDead);

		// the lease lives as long as the heartbeats do
		for (int i = 0; i < 10; ++i) {
			db.now_ms += 2'000;
			TEST_ASSERT(db.HeartbeatHolder(row) == hs::lease::Heartbeat::Ok);
		}
		TEST_ASSERT(db.Read(10, kDead)->live);
		db.now_ms += 15'000; // no beat for holder_dead_s
		TEST_ASSERT(!db.Read(10, kDead)->live);
		TEST_ASSERT(db.HeartbeatHolder(row) == hs::lease::Heartbeat::Ok);
		TEST_ASSERT(db.Read(10, kDead)->live); // back (no other session took it meanwhile)

		// the row deleted by hand: written again with the same epoch, so our leases stay live
		db.holders.clear();
		TEST_ASSERT(!db.Read(10, kDead)->live);
		TEST_ASSERT(db.HeartbeatHolder(row) == hs::lease::Heartbeat::Missing);
		TEST_ASSERT_EQUALS(db.holders.at("zone-a").epoch, uint64_t{4});
		TEST_ASSERT(db.Read(10, kDead)->live);

		// another process started with this holder id: superseded (exit 76 in mode 2), and our leases are dead
		hs::lease::HolderRow other = row;
		other.epoch                = 5;
		db.WriteHolder(other);
		TEST_ASSERT(db.HeartbeatHolder(row) == hs::lease::Heartbeat::Superseded);
		TEST_ASSERT(!db.Read(10, kDead)->live);
		TEST_ASSERT_EQUALS(db.holders.at("zone-a").epoch, uint64_t{5}); // the beat did not take it back
	}

	void PruneTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		hs::lease::HolderRow world;
		world.holder_id = "world-a";
		world.kind      = hs::lease::kKindWorld;
		world.epoch     = 3;
		db.WriteHolder(world);
		db.Acquire(b, Req(10, 1), kDead);
		db.now_ms += 86'400'001;
		TEST_ASSERT(db.PruneHolders());
		TEST_ASSERT(db.holders.count("zone-a") == 0); // dead a day, no lease names it
		TEST_ASSERT(db.holders.count("zone-b") == 1); // a lease still names it
		TEST_ASSERT(db.holders.count("world-a") == 1); // world rows are W5-1b's
		(void) a;
	}

	void FailureTest()
	{
		Store db;
		const Holder a = Start(db, "zone-a", 1);
		db.fail = true;
		const auto o = db.Acquire(a, Req(10, 1), kDead);
		TEST_ASSERT(o.error);
		TEST_ASSERT(!db.Release(a, 10, 1));
		TEST_ASSERT(!db.Transit(a, 10, 1, 2, 0, 60));
		TEST_ASSERT(!db.Reconcile(a, {}));
		TEST_ASSERT(!db.MoveLeases(1, 0, a, a));
		hs::lease::HolderRow row;
		row.holder_id = "zone-a";
		row.epoch     = 1;
		TEST_ASSERT(db.HeartbeatHolder(row) == hs::lease::Heartbeat::Error);
		db.fail = false;
		TEST_ASSERT(db.rows.empty());
	}

	void SettingsTest()
	{
		const auto d = hs::lease::ParseSettings(Json::Value());
		TEST_ASSERT_EQUALS(d.holder_heartbeat_ms, 2000u);
		TEST_ASSERT_EQUALS(d.holder_dead_s, 15u);
		TEST_ASSERT_EQUALS(d.zone_in_wait_ms, 5000u);
		TEST_ASSERT_EQUALS(d.lease_reconcile_ms, 10000u);
		TEST_ASSERT_EQUALS(d.transit_s, 60u);

		Json::Value c(Json::objectValue);
		c["holder_heartbeat_ms"] = 1000;
		c["holder_dead_s"]       = 1;       // below 2: ignored
		c["zone_in_wait_ms"]     = 3000;
		c["lease_reconcile_ms"]  = "fast";  // not a number: ignored
		c["transit_s"]           = 30;
		const auto s = hs::lease::ParseSettings(c);
		TEST_ASSERT_EQUALS(s.holder_heartbeat_ms, 1000u);
		TEST_ASSERT_EQUALS(s.holder_dead_s, 15u);
		TEST_ASSERT_EQUALS(s.zone_in_wait_ms, 3000u);
		TEST_ASSERT_EQUALS(s.lease_reconcile_ms, 10000u);
		TEST_ASSERT_EQUALS(s.transit_s, 30u);
	}

	void ModeTest()
	{
		TEST_ASSERT(hs::lease::ModeFromRule(0) == hs::lease::Mode::Off);
		TEST_ASSERT(hs::lease::ModeFromRule(-1) == hs::lease::Mode::Off);
		TEST_ASSERT(hs::lease::ModeFromRule(1) == hs::lease::Mode::Shadow);
		TEST_ASSERT(hs::lease::ModeFromRule(2) == hs::lease::Mode::Enforce);
		TEST_ASSERT(hs::lease::ModeFromRule(9) == hs::lease::Mode::Enforce);
		TEST_ASSERT_EQUALS(std::string(hs::lease::ModeName(hs::lease::Mode::Shadow)), std::string("shadow"));
	}

	void IdsTest()
	{
		std::set<uint64_t> tokens;
		for (int i = 0; i < 1000; ++i) {
			const uint64_t t = hs::lease::NewToken();
			TEST_ASSERT(t != 0);
			tokens.insert(t);
		}
		TEST_ASSERT_EQUALS(tokens.size(), size_t{1000});

		TEST_ASSERT_EQUALS(hs::lease::ZoneHolderId("hst", 4242, 0xbeef), std::string("zone-hst-4242-0000beef"));
		TEST_ASSERT_EQUALS(hs::lease::ZoneHolderId("", 1, 0xffffffffu), std::string("zone-unknown-1-ffffffff"));
		const auto longest = hs::lease::ZoneHolderId(std::string(200, 'm'), 4294967295u, 0xffffffffu);
		TEST_ASSERT(longest.size() <= 64); // hs_holders.holder_id is varchar(64)
		// two processes with the same hostname and pid (other pid namespaces) still get different ids
		std::set<std::string> ids;
		for (int i = 0; i < 100; ++i) {
			ids.insert(hs::lease::ZoneHolderId("hst", 37, hs::lease::NewNonce()));
		}
		TEST_ASSERT(ids.size() >= 99);
#ifdef __linux__
		TEST_ASSERT(hs::lease::ProcStart() != 0);
#endif
		TEST_ASSERT(!hs::lease::MachineName().empty());
	}

	void SqlTest()
	{
		const std::string sel = hs::lease::AcquireSelectSql(10, 15);
		TEST_ASSERT(Has(sel, "FROM `hs_character_online` c WHERE c.`character_id` = 10 FOR UPDATE"));
		TEST_ASSERT(Has(sel, "h.`epoch` = c.`holder_epoch` AND h.`heartbeat_at` > NOW(3) - INTERVAL 15 SECOND"));
		TEST_ASSERT(Has(sel, "(SELECT h.`epoch`")); // the holder is read in a subquery, so it is not locked

		Request r            = Req(10, 18446744073709551615ull, 3, 0x0123456789abcdefull);
		const std::string w  = hs::lease::AcquireWriteSql({"zone-a", 7}, r, "zone-a");
		TEST_ASSERT(Has(w, "VALUES (10, 1010, 1, 'zone-a', 7, 18446744073709551615, 3, 0, 81985529216486895, NULL, NOW(3), NOW(3))"));
		TEST_ASSERT(Has(w, "`session_id` = VALUES(`session_id`)"));
		TEST_ASSERT(!Has(w, "unit_seq")); // kept across acquires

		TEST_ASSERT_EQUALS(hs::lease::ReleaseSql("zone-a", 7, 10, 5), std::string(
			"DELETE FROM `hs_character_online` WHERE `character_id` = 10 AND `state` = 1 AND `holder_id` = 'zone-a' AND "
			"`holder_epoch` = 7 AND `lease_token` = 5"));
		const std::string t = hs::lease::TransitSql("zone-a", 7, 10, 5, 22, 3, 60);
		TEST_ASSERT(Has(t, "SET `state` = 2, `zone_id` = 22, `instance_id` = 3, `transit_until` = NOW(3) + INTERVAL 60 SECOND"));
		TEST_ASSERT(Has(t, "AND `lease_token` = 5"));

		TEST_ASSERT(Has(hs::lease::ReconcileHeldSql("zone-a", 7, {{1, 2}, {3, 4}}),
			"`acquired_at` < NOW(3) - INTERVAL 5 SECOND AND (`character_id`, `lease_token`) NOT IN ((1, 2), (3, 4))"));
		TEST_ASSERT(!Has(hs::lease::ReconcileHeldSql("zone-a", 7, {}), "NOT IN"));
		TEST_ASSERT(Has(hs::lease::ReconcileTransitSql(), "`state` = 2 AND `transit_until` < NOW(3)"));
		TEST_ASSERT(Has(hs::lease::MoveUpdateSql(5, 0, "zone-a", 1, "zone-t", 7),
			"SET `holder_id` = 'zone-t', `holder_epoch` = 7"));
		TEST_ASSERT(Has(hs::lease::MoveSelectSql(5, 0, "zone-t", 7), "`holder_id` = 'zone-t' AND `holder_epoch` = 7"));

		hs::lease::HolderRow row;
		row.holder_id  = "zone-hst-1";
		row.epoch      = 3;
		row.pid        = 1;
		row.proc_start = 99;
		const std::string hw = hs::lease::HolderWriteSql(row, "zone-hst-1", "hst", "abc");
		TEST_ASSERT(Has(hw, "VALUES ('zone-hst-1', 2, 3, 0, 0, 0, 'hst', 1, 99, 'abc', NOW(3), NOW(3))"));
		TEST_ASSERT(Has(hw, "`epoch` = VALUES(`epoch`)"));
		// the heartbeat's re-write of a missing row is a plain INSERT: a row written meanwhile keeps its epoch
		const std::string hi = hs::lease::HolderInsertSql(row, "zone-hst-1", "hst", "abc");
		TEST_ASSERT(Has(hi, "VALUES ('zone-hst-1', 2, 3, 0, 0, 0, 'hst', 1, 99, 'abc', NOW(3), NOW(3))"));
		TEST_ASSERT(!Has(hi, "DUPLICATE"));
		TEST_ASSERT(Has(hw, hi)); // the start write is the same insert, plus the upsert
		TEST_ASSERT_EQUALS(hs::lease::HeartbeatSql("zone-hst-1", 3), std::string(
			"UPDATE `hs_holders` SET `heartbeat_at` = NOW(3) WHERE `holder_id` = 'zone-hst-1' AND `epoch` = 3"));
		TEST_ASSERT(Has(hs::lease::HolderPruneSql(), "`kind` = 2 AND `heartbeat_at` < NOW(3) - INTERVAL 1 DAY"));

		const std::string create = hs::lease::kCreateSql;
		for (const char* part : {
			"CREATE TABLE IF NOT EXISTS `hs_character_online`", "`lease_token` bigint unsigned NOT NULL",
			"`session_id` bigint unsigned NOT NULL", "`unit_seq` bigint unsigned NOT NULL DEFAULT 0",
			"`save_seq` bigint unsigned NOT NULL DEFAULT 0", "`transit_until` datetime(3) NULL",
			"PRIMARY KEY (`character_id`)", "KEY `by_holder` (`holder_id`, `holder_epoch`)",
			"KEY `by_zone` (`zone_id`, `instance_id`)", "KEY `by_account` (`account_id`)",
		}) {
			TEST_ASSERT_MSG(Has(create, part), part);
		}
	}

	// Both tables are player tables (world-ha.md 2.2): on a split server QualifyTables leaves the SQL alone.
	void PlayerSchemaTest()
	{
		TEST_ASSERT(hs::db::TableRole("hs_character_online") == hs::db::Role::Player);
		TEST_ASSERT(hs::db::TableRole("hs_holders") == hs::db::Role::Player);
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(!hs::db::QualifyTables(hs::lease::AcquireSelectSql(1, 15), out));
		TEST_ASSERT(!hs::db::QualifyTables(hs::lease::ReconcileTransitSql(), out));
		TEST_ASSERT(!hs::db::QualifyTables(hs::lease::HolderPruneSql(), out));
		hs::db::Configure("", "");
	}
	// ---- the zone side: hs::lease::ZoneGate and hs::lease::ReconcileRounds ------------------------------------------

	using Gate = hs::lease::ZoneGate;
	using Kind = hs::lease::ZoneGate::Step::Kind;
	using Mode = hs::lease::Mode;

	static hs::lease::AcquireOutcome Busy(const std::string& holder = "zone-b")
	{
		hs::lease::AcquireOutcome o;
		o.decision = Decision::Busy;
		hs::lease::Existing e;
		e.holder_id = holder;
		e.live      = true;
		o.before    = e;
		return o;
	}
	static hs::lease::AcquireOutcome Took(Decision d = Decision::TakeFree)
	{
		hs::lease::AcquireOutcome o;
		o.decision = d;
		return o;
	}
	static hs::lease::AcquireOutcome Failed()
	{
		hs::lease::AcquireOutcome o;
		o.error = true;
		return o;
	}
	static bool Always(uint32_t, uint64_t) { return true; }
	static bool Never(uint32_t, uint64_t) { return false; }

	// Free: granted on the first answer; the client keeps its token.
	void GateGrantTest()
	{
		Gate g(5000);
		const auto p = g.Begin(7, Req(10, 111), 0);
		TEST_ASSERT(p.kind == Kind::Post);
		TEST_ASSERT_EQUALS(p.request.token, uint64_t{111});
		TEST_ASSERT_EQUALS(p.entity_id, 7u);
		TEST_ASSERT(g.Tick(Mode::Enforce, 50, Always).empty()); // in flight: nothing to do
		const auto s = g.OnAnswer(111, Took(), Mode::Enforce, 60, Always);
		TEST_ASSERT_EQUALS(s.size(), size_t{1});
		TEST_ASSERT(s[0].kind == Kind::Grant);
		TEST_ASSERT(s[0].keep_token);
		TEST_ASSERT(!s[0].unanswered);
		TEST_ASSERT_EQUALS(s[0].tries, 1u);
		TEST_ASSERT_EQUALS(g.Size(), size_t{0});
		TEST_ASSERT(g.OnAnswer(111, Took(), Mode::Enforce, 70, Always).empty()); // a duplicate answer: nobody waits

		// the worker could not start: in without a lease (the gate fails open), in both modes
		g.Begin(8, Req(11, 222), 0);
		hs::lease::AcquireOutcome none;
		none.no_holder = true;
		const auto n   = g.OnAnswer(222, none, Mode::Enforce, 10, Always);
		TEST_ASSERT(n.size() == 1 && n[0].kind == Kind::Grant && !n[0].keep_token);
	}

	// Mode 2: busy is asked again every 100 ms until the wait is over, then refused with the holder it found.
	void GateEnforceTest()
	{
		Gate g(5000, 100);
		g.Begin(7, Req(10, 111), 0);
		TEST_ASSERT(g.OnAnswer(111, Busy(), Mode::Enforce, 20, Always).empty());
		TEST_ASSERT(g.Tick(Mode::Enforce, 100, Always).empty()); // next try at 120
		auto t = g.Tick(Mode::Enforce, 120, Always);
		TEST_ASSERT(t.size() == 1 && t[0].kind == Kind::Post && t[0].tries == 2);
		TEST_ASSERT(!t[0].request.force);
		// a DB error inside the wait is asked again like busy
		TEST_ASSERT(g.OnAnswer(111, Failed(), Mode::Enforce, 130, Always).empty());
		t = g.Tick(Mode::Enforce, 230, Always);
		TEST_ASSERT(t.size() == 1 && t[0].kind == Kind::Post);
		// the last busy answer after the deadline: refused, nothing more to send
		const auto r = g.OnAnswer(111, Busy("zone-old"), Mode::Enforce, 5001, Always);
		TEST_ASSERT_EQUALS(r.size(), size_t{1});
		TEST_ASSERT(r[0].kind == Kind::Refuse);
		TEST_ASSERT(!r[0].unanswered);
		TEST_ASSERT(r[0].outcome.before && r[0].outcome.before->holder_id == "zone-old");
		TEST_ASSERT_EQUALS(g.Size(), size_t{0});

		// the deadline also passes between answers (answered busy, the retry not yet sent): refused on the tick
		g.Begin(7, Req(10, 333), 10'000);
		g.OnAnswer(333, Busy(), Mode::Enforce, 14'990, Always);
		const auto e = g.Tick(Mode::Enforce, 15'000, Always);
		TEST_ASSERT(e.size() == 1 && e[0].kind == Kind::Refuse);
	}

	// Mode 1: one forced acquire at the end of the wait; a DB that never answered lets the player in without a lease.
	void GateShadowTest()
	{
		Gate g(5000);
		g.Begin(7, Req(10, 111), 0);
		auto s = g.OnAnswer(111, Busy(), Mode::Shadow, 5000, Always);
		TEST_ASSERT(s.size() == 1 && s[0].kind == Kind::Post && s[0].request.force);
		s = g.OnAnswer(111, Took(Decision::TakeForced), Mode::Shadow, 5010, Always);
		TEST_ASSERT(s.size() == 1 && s[0].kind == Kind::Grant && s[0].keep_token);
		TEST_ASSERT(s[0].outcome.decision == Decision::TakeForced);

		g.Begin(8, Req(11, 222), 0);
		s = g.OnAnswer(222, Failed(), Mode::Shadow, 5000, Always);
		TEST_ASSERT(s.size() == 1 && s[0].kind == Kind::Grant);
		TEST_ASSERT(s[0].unanswered && !s[0].keep_token); // no lease, and none is coming

		// the forced acquire fails too: in without one
		g.Begin(9, Req(12, 333), 0);
		g.OnAnswer(333, Busy(), Mode::Shadow, 5000, Always);
		s = g.OnAnswer(333, Failed(), Mode::Shadow, 5100, Always);
		TEST_ASSERT(s.size() == 1 && s[0].kind == Kind::Grant && s[0].unanswered && !s[0].keep_token);
	}

	// The deadline holds while an acquire is in flight (a hung DB connection, a stalled worker).
	void GateInFlightTest()
	{
		Gate g(5000);
		g.Begin(7, Req(10, 111), 0);
		TEST_ASSERT(g.Tick(Mode::Enforce, 5000, Always).empty());
		TEST_ASSERT(g.Tick(Mode::Enforce, 5999, Always).empty());
		auto s = g.Tick(Mode::Enforce, 6000, Always); // deadline + kInFlightGraceMs
		TEST_ASSERT_EQUALS(s.size(), size_t{2});
		TEST_ASSERT(s[0].kind == Kind::Refuse && s[0].unanswered);
		// the acquire may still write: its release is posted behind it, so the row does not outlive the refusal
		TEST_ASSERT(s[1].kind == Kind::Release && s[1].request.token == 111 && s[1].request.character_id == 10);
		TEST_ASSERT(g.OnAnswer(111, Took(), Mode::Enforce, 9000, Always).empty()); // the late answer: ignored

		// shadow: in after kShadowGraceMs, keeping the token (a late write is this session's lease)
		g.Begin(8, Req(11, 222), 0);
		TEST_ASSERT(g.Tick(Mode::Shadow, 6999, Always).empty());
		s = g.Tick(Mode::Shadow, 7000, Always);
		TEST_ASSERT(s.size() == 1 && s[0].kind == Kind::Grant && s[0].unanswered && s[0].keep_token);

		// end to end on a store: the late write and then the release leave no row
		Store        db;
		const Holder a = Start(db, "zone-a", 1);
		Gate         h(5000);
		const auto   p = h.Begin(7, Req(10, 444), 0);
		s              = h.Tick(Mode::Enforce, 6000, Always);
		db.Acquire(a, p.request, kDead); // the worker gets to the acquire only now
		TEST_ASSERT(db.rows.count(10) == 1);
		db.Release(a, s[1].request.character_id, s[1].request.token);
		TEST_ASSERT(db.rows.count(10) == 0);
	}

	// A client that went away (kicked, dropped, retired) or a zone that shut down gets no step.
	void GateGoneTest()
	{
		Gate g(5000);
		g.Begin(7, Req(10, 111), 0);
		TEST_ASSERT(g.OnAnswer(111, Took(), Mode::Enforce, 10, Never).empty());
		TEST_ASSERT_EQUALS(g.Size(), size_t{0});

		g.Begin(7, Req(10, 222), 0);
		g.OnAnswer(222, Busy(), Mode::Enforce, 10, Always);
		TEST_ASSERT(g.Tick(Mode::Enforce, 200, Never).empty());
		TEST_ASSERT_EQUALS(g.Size(), size_t{0});

		g.Begin(7, Req(10, 333), 0);
		g.Forget(333); // RetireLease, ~Client
		TEST_ASSERT(g.OnAnswer(333, Took(), Mode::Enforce, 10, Always).empty());

		// Zone::Shutdown: the answer that comes after it loads nobody
		g.Begin(7, Req(10, 444), 0);
		g.Begin(8, Req(11, 555), 0);
		g.Clear();
		TEST_ASSERT(g.OnAnswer(444, Took(), Mode::Enforce, 10, Always).empty());
		TEST_ASSERT(g.Tick(Mode::Enforce, 99'999, Always).empty());
	}

	// The gate against a MemoryStore, as the lease worker runs it: a second login waits on a live holder and is refused
	// after the wait (mode 2); once the old holder stops heartbeating the next try takes it.
	void GateStoreTest()
	{
		Store        db;
		const Holder a = Start(db, "zone-a", 1);
		const Holder b = Start(db, "zone-b", 2);
		db.Acquire(a, Req(10, 111), kDead);

		Gate     g(5000);
		uint64_t now = 0;
		auto     run = [&](std::vector<Gate::Step> steps, std::vector<Gate::Step>& done) {
			while (!steps.empty()) {
				auto s = steps.front();
				steps.erase(steps.begin());
				if (s.kind == Kind::Post) {
					const auto o    = db.Acquire(b, s.request, kDead);
					auto       more = g.OnAnswer(s.request.token, o, Mode::Enforce, now, Always);
					steps.insert(steps.end(), more.begin(), more.end());
				}
				else {
					done.push_back(s);
				}
			}
		};
		std::vector<Gate::Step> done;
		run({g.Begin(9, Req(10, 222), now)}, done);
		uint32_t posts = 1;
		while (done.empty() && now < 10'000) {
			now += 10;
			db.now_ms += 10;
			Beat(db, a); // the old session is alive
			auto t = g.Tick(Mode::Enforce, now, Always);
			for (const auto& s : t) {
				posts += s.kind == Kind::Post;
			}
			run(t, done);
		}
		TEST_ASSERT(done.size() == 1 && done[0].kind == Kind::Refuse);
		TEST_ASSERT(now >= 5000 && now <= 5200);
		TEST_ASSERT(posts >= 40 && posts <= 52); // every ~100 ms, not every tick
		TEST_ASSERT_EQUALS(db.rows.at(10).lease_token, uint64_t{111});

		// the old holder stops (paused host): after holder_dead_s the new login takes it
		db.now_ms += 15'001;
		done.clear();
		run({g.Begin(9, Req(10, 333), now)}, done);
		TEST_ASSERT(done.size() == 1 && done[0].kind == Kind::Grant);
		TEST_ASSERT(done[0].outcome.decision == Decision::TakeDead);
		TEST_ASSERT_EQUALS(db.rows.at(10).lease_token, uint64_t{333});
	}

	void RoundsTest()
	{
		hs::lease::ReconcileRounds r(10'000, 1'000, 2'000);
		r.Register(1, 0);
		TEST_ASSERT(!r.Due(1, 9'999));
		auto round = r.Due(1, 10'000);
		TEST_ASSERT(round.has_value());
		TEST_ASSERT(!r.Due(1, 10'001) || *r.Due(1, 10'001) == *round); // the same round until answered
		auto keep = r.Submit(1, *round, {{10, 111}});
		TEST_ASSERT(keep && keep->size() == 1);
		TEST_ASSERT(!r.Submit(1, *round, {{10, 111}})); // answered once
		TEST_ASSERT(!r.Due(1, 10'500));

		// soon (a DropClient for a login we do not have): at most once per soon gap
		r.Soon();
		TEST_ASSERT(!r.Due(1, 10'900)); // 900 ms after the last round
		round = r.Due(1, 11'000);
		TEST_ASSERT(round.has_value());
		TEST_ASSERT(r.Submit(1, *round, {}).has_value());
		TEST_ASSERT(!r.Due(1, 12'000)); // soon was used; the next periodic round is at 21'000
		TEST_ASSERT(r.Due(1, 21'000).has_value());
	}

	// Two zones of one holder: the reconcile deletes only what neither keeps; a zone that does not answer means no
	// reconcile at all, and a zone that leaves is no longer waited for.
	void RoundsAcrossZonesTest()
	{
		Store        db;
		const Holder h = Start(db, "zone-h", 1);
		db.Acquire(h, Req(10, 111, 1), kDead); // in zone 1
		db.Acquire(h, Req(20, 222, 2), kDead); // in zone 2
		db.Acquire(h, Req(30, 333, 1), kDead); // nobody has it any more
		db.now_ms += 6'000;
		Beat(db, h);

		hs::lease::ReconcileRounds r(10'000, 1'000, 2'000);
		r.Register(1, 0);
		r.Register(2, 0);
		const auto round = r.Due(1, 10'000);
		TEST_ASSERT(round.has_value());
		TEST_ASSERT(!r.Submit(1, *round, {{10, 111}})); // zone 2 has not answered
		const auto round2 = r.Due(2, 10'010);
		TEST_ASSERT(round2 && *round2 == *round);
		const auto keep = r.Submit(2, *round2, {{20, 222}});
		TEST_ASSERT(keep && keep->size() == 2);
		TEST_ASSERT_EQUALS(*db.Reconcile(h, *keep), 1u);
		TEST_ASSERT(db.rows.count(10) == 1);
		TEST_ASSERT(db.rows.count(20) == 1); // zone 1's list alone would have deleted zone 2's player
		TEST_ASSERT(db.rows.count(30) == 0);

		// zone 2 stalls: the round is dropped after 2 s, nothing is deleted
		const auto r3 = r.Due(1, 20'000);
		TEST_ASSERT(r3.has_value());
		TEST_ASSERT(!r.Submit(1, *r3, {}));
		TEST_ASSERT(!r.Due(1, 21'999));
		TEST_ASSERT(!r.Due(1, 22'000)); // dropped, and the next round is not due yet
		TEST_ASSERT_EQUALS(r.Dropped(), uint64_t{1});
		TEST_ASSERT(!r.Open());

		// zone 2 leaves while a round waits for it: the round completes with zone 1's list
		const auto r4 = r.Due(1, 30'000);
		TEST_ASSERT(!r.Submit(1, *r4, {{10, 111}}));
		const auto left = r.Unregister(2);
		TEST_ASSERT(left && left->size() == 1);
	}
};
