/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#pragma once

// World routing per zone owner and epoch (docs/server/zone-state.md 13, slice S5-14; common/hs_zone_routing.h),
// with synthetic epochs: two registrations for one zone and the lookups return the owner; the newest wins on equal
// epochs; an older epoch's registration is ignored; shadows and held sources are never routed to; the owner going
// away promotes a standby; the zone.owner and zone.owner_changed JSON through the HSCL envelope.

#include "common/hs_cluster.h"
#include "common/hs_zone_routing.h"
#include "cppunit/cpptest.h"

#include <string>

class ZonelistOwnerTest : public Test::Suite {
public:
	ZonelistOwnerTest()
	{
		TEST_ADD(ZonelistOwnerTest::SingleTest);
		TEST_ADD(ZonelistOwnerTest::NewestWinsTest);
		TEST_ADD(ZonelistOwnerTest::OwnerLeavesTest);
		TEST_ADD(ZonelistOwnerTest::OlderEpochIgnoredTest);
		TEST_ADD(ZonelistOwnerTest::UnclaimedTest);
		TEST_ADD(ZonelistOwnerTest::HigherEpochTakesTest);
		TEST_ADD(ZonelistOwnerTest::ShadowAndHeldTest);
		TEST_ADD(ZonelistOwnerTest::SameAgainTest);
		TEST_ADD(ZonelistOwnerTest::OtherZoneTest);
		TEST_ADD(ZonelistOwnerTest::InstanceTest);
		TEST_ADD(ZonelistOwnerTest::JsonTest);
		TEST_ADD(ZonelistOwnerTest::JsonErrorsTest);
	}

private:
	using Registry = hs::zone_routing::Registry;
	using Role     = hs::zone_routing::Role;
	using State    = hs::zone_routing::State;
	using Key      = hs::zone_routing::Key;

	static constexpr Key kZone{2, 0};  // qeynos2
	static constexpr Key kOther{4, 0}; // qeytoqrg

	void SingleTest()
	{
		Registry r;
		TEST_ASSERT_EQUALS(r.Owner(kZone), 0u);
		TEST_ASSERT(r.IsRoutable(7)); // not registered: idle or booting
		auto out = r.Register(7, kZone, 0, Role::Owner);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(out.owner, 7u);
		TEST_ASSERT_EQUALS(out.changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(out.changes[0].previous, 0u);
		TEST_ASSERT_EQUALS(out.changes[0].owner, 7u);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 7u);
		TEST_ASSERT(r.IsRoutable(7));
		TEST_ASSERT_EQUALS(r.RouteFrom(7), 7u);
		TEST_ASSERT_EQUALS(r.Owner(kOther), 0u);
	}

	// epoch 0 everywhere until S5-13: the newest registration wins
	void NewestWinsTest()
	{
		Registry r;
		r.Register(1, kZone, 0, Role::Owner);
		auto out = r.Register(2, kZone, 0, Role::Owner);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(out.changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(out.changes[0].previous, 1u);
		TEST_ASSERT_EQUALS(out.changes[0].owner, 2u);
		TEST_ASSERT_EQUALS(out.changes[0].epoch, uint64_t{0});
		TEST_ASSERT_EQUALS(r.Owner(kZone), 2u);
		TEST_ASSERT(r.Find(1)->state == State::Standby);
		TEST_ASSERT(!r.IsRoutable(1));
		TEST_ASSERT(r.IsRoutable(2));
		// a character whose zone server is the standby is routed to the owner
		TEST_ASSERT_EQUALS(r.RouteFrom(1), 2u);
		const auto regs = r.ForKey(kZone);
		TEST_ASSERT_EQUALS(regs.size(), size_t{2});
		TEST_ASSERT_EQUALS(regs[0].server_id, 2u); // newest first
		TEST_ASSERT_EQUALS(regs[1].server_id, 1u);
	}

	void OwnerLeavesTest()
	{
		Registry r;
		r.Register(1, kZone, 0, Role::Owner);
		r.Register(2, kZone, 0, Role::Owner);
		r.Register(3, kZone, 0, Role::Owner);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 3u);
		// the owner goes: the newest standby takes over
		auto changes = r.Unregister(3);
		TEST_ASSERT_EQUALS(changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(changes[0].previous, 3u);
		TEST_ASSERT_EQUALS(changes[0].owner, 2u);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 2u);
		// a standby going changes nothing
		TEST_ASSERT(r.Unregister(1).empty());
		TEST_ASSERT_EQUALS(r.Owner(kZone), 2u);
		// the last one: no owner
		changes = r.Unregister(2);
		TEST_ASSERT_EQUALS(changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(changes[0].owner, 0u);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 0u);
		TEST_ASSERT_EQUALS(r.Size(), size_t{0});
		TEST_ASSERT(r.Unregister(2).empty()); // unknown: nothing
	}

	// an older epoch's registration is ignored: never the owner, never routed to, never promoted
	void OlderEpochIgnoredTest()
	{
		Registry r;
		r.Register(1, kZone, 5, Role::Owner);
		auto out = r.Register(2, kZone, 4, Role::Owner);
		TEST_ASSERT(out.state == State::Stale);
		TEST_ASSERT(out.changes.empty());
		TEST_ASSERT_EQUALS(out.owner, 1u);
		TEST_ASSERT_EQUALS(out.highest, uint64_t{5});
		TEST_ASSERT(out.reason.find("older") != std::string::npos);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 1u);
		TEST_ASSERT(!r.IsRoutable(2));
		TEST_ASSERT_EQUALS(r.RouteFrom(2), 1u);
		// the owner goes: the stale one is not promoted, the zone has no owner
		auto changes = r.Unregister(1);
		TEST_ASSERT_EQUALS(changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(changes[0].owner, 0u);
		TEST_ASSERT_EQUALS(changes[0].epoch, uint64_t{5});
		TEST_ASSERT(r.Find(2)->state == State::Stale);
		TEST_ASSERT_EQUALS(r.RouteFrom(2), 2u); // no owner to route to
		// while the stale one is still registered the zone keeps epoch 5: a registration at 4 is stale, at 5 it owns
		TEST_ASSERT(r.Register(3, kZone, 4, Role::Owner).state == State::Stale);
		TEST_ASSERT(r.Register(4, kZone, 5, Role::Owner).state == State::Owner);
		TEST_ASSERT_EQUALS(r.HighestEpoch(kZone), uint64_t{5});
		// the zone keeps epoch 5 also once nobody runs it: an older epoch registering after the newer owner went
		// (a partitioned epoch-4 process reconnecting) is still stale
		r.Unregister(2);
		r.Unregister(3);
		r.Unregister(4);
		TEST_ASSERT_EQUALS(r.Size(), size_t{0});
		TEST_ASSERT_EQUALS(r.HighestEpoch(kZone), uint64_t{5});
		out = r.Register(5, kZone, 4, Role::Owner);
		TEST_ASSERT(out.state == State::Stale);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 0u);
	}

	// a registration with no claim (a SetZone with no zone.owner since its boot): epoch 0 beside an owner, the
	// zone's highest epoch when it has none, so a zone left with only stale registrations is taken by the next boot
	void UnclaimedTest()
	{
		Registry r;
		// before S5-13: nothing claims, everything is epoch 0 and the newest wins
		auto out = r.RegisterUnclaimed(1, kZone);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(r.Find(1)->epoch, uint64_t{0});
		out = r.RegisterUnclaimed(2, kZone);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT(r.Find(1)->state == State::Standby);
		// a hand-made epoch 5 on 2: 1 is stale; 2 goes; the zone has no owner and 1 stays stale
		r.Register(2, kZone, 5, Role::Owner);
		TEST_ASSERT(r.Find(1)->state == State::Stale);
		auto changes = r.Unregister(2);
		TEST_ASSERT_EQUALS(changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(changes[0].owner, 0u);
		TEST_ASSERT_EQUALS(r.HighestEpoch(kZone), uint64_t{5});
		// a zone-in boots process 3 (world's Route finds no owner): unclaimed, it adopts epoch 5 and owns the zone
		out = r.RegisterUnclaimed(3, kZone);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(out.owner, 3u);
		TEST_ASSERT_EQUALS(r.Find(3)->epoch, uint64_t{5});
		TEST_ASSERT_EQUALS(out.changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(out.changes[0].owner, 3u);
		TEST_ASSERT_EQUALS(out.changes[0].epoch, uint64_t{5});
		TEST_ASSERT(out.changes[0].reason.find("adopted") != std::string::npos);
		TEST_ASSERT(r.Find(1)->state == State::Stale);
		TEST_ASSERT_EQUALS(r.RouteFrom(1), 3u);
		// its SetZone again changes nothing (it keeps the adopted epoch)
		out = r.RegisterUnclaimed(3, kZone);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT(out.changes.empty());
		TEST_ASSERT_EQUALS(r.Find(3)->epoch, uint64_t{5});
		// another unclaimed one beside the owner is epoch 0: stale, it never takes the zone
		out = r.RegisterUnclaimed(4, kZone);
		TEST_ASSERT(out.state == State::Stale);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 3u);
		// everyone gone: the next unclaimed boot adopts the kept epoch; a claim above it takes the zone
		r.Unregister(1);
		r.Unregister(3);
		r.Unregister(4);
		out = r.RegisterUnclaimed(6, kZone);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(r.Find(6)->epoch, uint64_t{5});
		out = r.Register(7, kZone, 6, Role::Owner);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT(r.Find(6)->state == State::Stale);
		// a dead move target with the source held: the next unclaimed boot owns the zone, the held source does not
		r.Register(6, kZone, 5, Role::Held);
		r.Unregister(7);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 0u);
		out = r.RegisterUnclaimed(8, kZone);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(r.Find(8)->epoch, uint64_t{6});
		TEST_ASSERT(r.Find(6)->state == State::Held);
	}

	// a higher epoch takes the zone even from a newer registration; the old owner is then stale
	void HigherEpochTakesTest()
	{
		Registry r;
		r.Register(1, kZone, 5, Role::Owner);
		r.Register(2, kZone, 5, Role::Owner);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 2u);
		auto out = r.Register(1, kZone, 6, Role::Owner); // the take: epoch E -> E+1 (zone-state.md 9.2)
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(out.changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(out.changes[0].previous, 2u);
		TEST_ASSERT_EQUALS(out.changes[0].owner, 1u);
		TEST_ASSERT_EQUALS(out.changes[0].epoch, uint64_t{6});
		TEST_ASSERT(r.Find(2)->state == State::Stale);
		// the old owner registering again at its epoch stays stale
		TEST_ASSERT(r.Register(3, kZone, 5, Role::Owner).state == State::Stale);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 1u);
	}

	void ShadowAndHeldTest()
	{
		Registry r;
		r.Register(1, kZone, 1, Role::Owner);
		// a planned move: the target's shadow registers first, at the next epoch; it is never routed to
		auto out = r.Register(2, kZone, 2, Role::Shadow);
		TEST_ASSERT(out.state == State::Shadow);
		TEST_ASSERT(out.changes.empty());
		TEST_ASSERT_EQUALS(r.Owner(kZone), 1u);
		TEST_ASSERT(!r.IsRoutable(2));
		TEST_ASSERT_EQUALS(r.RouteFrom(2), 1u);
		TEST_ASSERT_EQUALS(r.HighestEpoch(kZone), uint64_t{1}); // a shadow's epoch is not an owner claim
		// step 5: the target takes the zone at epoch 2
		out = r.Register(2, kZone, 2, Role::Owner);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(out.changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(out.changes[0].previous, 1u);
		TEST_ASSERT_EQUALS(out.changes[0].owner, 2u);
		// the source holds the frozen zone: held, not routed to; a character still on it is routed to the target
		out = r.Register(1, kZone, 1, Role::Held);
		TEST_ASSERT(out.state == State::Held);
		TEST_ASSERT(out.changes.empty());
		TEST_ASSERT_EQUALS(r.RouteFrom(1), 2u);
		// the source frees the zone: nothing changes
		TEST_ASSERT(r.Unregister(1).empty());
		// a held source is never promoted
		r.Register(3, kZone, 2, Role::Held);
		auto changes = r.Unregister(2);
		TEST_ASSERT_EQUALS(changes.size(), size_t{1});
		TEST_ASSERT_EQUALS(changes[0].owner, 0u);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 0u);
	}

	// the same registration again does not make it newer
	void SameAgainTest()
	{
		Registry r;
		r.Register(1, kZone, 0, Role::Owner);
		r.Register(2, kZone, 0, Role::Owner);
		auto out = r.Register(1, kZone, 0, Role::Owner);
		TEST_ASSERT(out.state == State::Standby);
		TEST_ASSERT(out.changes.empty());
		TEST_ASSERT_EQUALS(r.Owner(kZone), 2u);
		out = r.Register(2, kZone, 0, Role::Owner);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT(out.changes.empty());
	}

	// a zone server runs one zone: registering for another drops the first
	void OtherZoneTest()
	{
		Registry r;
		r.Register(1, kZone, 0, Role::Owner);
		r.Register(2, kZone, 0, Role::Owner);
		auto out = r.Register(2, kOther, 0, Role::Owner);
		TEST_ASSERT(out.state == State::Owner);
		TEST_ASSERT_EQUALS(out.changes.size(), size_t{2});
		TEST_ASSERT(out.changes[0].key == kZone);
		TEST_ASSERT_EQUALS(out.changes[0].previous, 2u);
		TEST_ASSERT_EQUALS(out.changes[0].owner, 1u);
		TEST_ASSERT(out.changes[1].key == kOther);
		TEST_ASSERT_EQUALS(out.changes[1].owner, 2u);
		TEST_ASSERT_EQUALS(r.Owner(kZone), 1u);
		TEST_ASSERT_EQUALS(r.Owner(kOther), 2u);
		TEST_ASSERT_EQUALS(r.Size(), size_t{2});
	}

	void InstanceTest()
	{
		Registry r;
		const Key base{2, 0};
		const Key inst{2, 1001};
		r.Register(1, base, 0, Role::Owner);
		r.Register(2, inst, 0, Role::Owner);
		r.Register(3, inst, 0, Role::Owner);
		TEST_ASSERT_EQUALS(r.Owner(base), 1u);
		TEST_ASSERT_EQUALS(r.Owner(inst), 3u);
		TEST_ASSERT_EQUALS(r.OwnerOfInstance(1001), 3u);
		TEST_ASSERT_EQUALS(r.OwnerOfInstance(1002), 0u);
		TEST_ASSERT_EQUALS(r.OwnerOfInstance(0), 0u);
		TEST_ASSERT_EQUALS(r.RouteFrom(2), 3u);
	}

	void JsonTest()
	{
		namespace zr = hs::zone_routing;
		zr::ZoneOwner z;
		z.zone_id     = 2;
		z.instance_id = 7;
		z.epoch       = 0x1'0000'0001ull;
		z.role        = Role::Held;
		// through the HSCL envelope, with a request id
		hs::cluster::Envelope e;
		e.request_id = 9;
		e.json       = zr::ZoneOwnerJson(z).dump();
		std::string bytes, error, op;
		TEST_ASSERT(hs::cluster::Encode(e, bytes, &error));
		hs::cluster::Envelope back;
		nlohmann::json        body;
		TEST_ASSERT(hs::cluster::Decode(bytes.data(), bytes.size(), back, body, op, error));
		TEST_ASSERT_EQUALS(op, std::string(zr::op::kZoneOwner));
		TEST_ASSERT_EQUALS(back.request_id, 9u);
		zr::ZoneOwner parsed;
		TEST_ASSERT(zr::ParseZoneOwner(body, parsed, error));
		TEST_ASSERT_EQUALS(parsed.zone_id, 2u);
		TEST_ASSERT_EQUALS(parsed.instance_id, 7u);
		TEST_ASSERT_EQUALS(parsed.epoch, z.epoch);
		TEST_ASSERT(parsed.role == Role::Held);

		zr::OwnerReply reply;
		reply.accepted = false;
		reply.state    = State::Stale;
		reply.owner    = 3;
		reply.epoch    = 5;
		reply.reason   = "epoch [4] is older than the zone's [5]";
		zr::OwnerReply rb;
		TEST_ASSERT(zr::ParseOwnerReply(zr::OwnerReplyJson(reply), rb, error));
		TEST_ASSERT(!rb.accepted);
		TEST_ASSERT(rb.state == State::Stale);
		TEST_ASSERT_EQUALS(rb.owner, 3u);
		TEST_ASSERT_EQUALS(rb.epoch, uint64_t{5});
		TEST_ASSERT_EQUALS(rb.reason, reply.reason);

		zr::Change c;
		c.key      = {2, 0};
		c.previous = 1;
		c.owner    = 2;
		c.epoch    = 6;
		c.reason   = "zone server [2] registered as [owner] at epoch [6]";
		const auto cj = zr::OwnerChangedJson(c);
		TEST_ASSERT_EQUALS(cj.value("op", std::string()), std::string(zr::op::kOwnerChanged));
		zr::Change cb;
		TEST_ASSERT(zr::ParseOwnerChanged(cj, cb, error));
		TEST_ASSERT(cb.key == c.key);
		TEST_ASSERT_EQUALS(cb.previous, 1u);
		TEST_ASSERT_EQUALS(cb.owner, 2u);
		TEST_ASSERT_EQUALS(cb.epoch, uint64_t{6});
		TEST_ASSERT_EQUALS(cb.reason, c.reason);

		// the role defaults to owner, the instance to 0
		TEST_ASSERT(zr::ParseZoneOwner(nlohmann::json{{"op", "zone.owner"}, {"zone_id", 4}, {"epoch", 0}}, parsed, error));
		TEST_ASSERT(parsed.role == Role::Owner);
		TEST_ASSERT_EQUALS(parsed.instance_id, 0u);
	}

	void JsonErrorsTest()
	{
		namespace zr = hs::zone_routing;
		zr::ZoneOwner z;
		std::string   error;
		TEST_ASSERT(!zr::ParseZoneOwner(nlohmann::json{{"op", "zone.owner"}, {"epoch", 1}}, z, error));
		TEST_ASSERT(error.find("zone_id") != std::string::npos);
		TEST_ASSERT(!zr::ParseZoneOwner(nlohmann::json{{"zone_id", 0}, {"epoch", 1}}, z, error));
		TEST_ASSERT(!zr::ParseZoneOwner(nlohmann::json{{"zone_id", 2}}, z, error)); // epoch required
		TEST_ASSERT(!zr::ParseZoneOwner(nlohmann::json{{"zone_id", 2}, {"epoch", -1}}, z, error));
		TEST_ASSERT(!zr::ParseZoneOwner(nlohmann::json{{"zone_id", 2}, {"epoch", 1}, {"role", "boss"}}, z, error));
		TEST_ASSERT(error.find("boss") != std::string::npos);
		TEST_ASSERT(!zr::ParseZoneOwner(nlohmann::json{{"zone_id", 5000000000ull}, {"epoch", 1}}, z, error));
		zr::OwnerReply r;
		TEST_ASSERT(!zr::ParseOwnerReply(nlohmann::json{{"state", "owner"}}, r, error));
		TEST_ASSERT(!zr::ParseOwnerReply(nlohmann::json{{"accepted", true}, {"state", "boss"}}, r, error));
		zr::Change c;
		TEST_ASSERT(!zr::ParseOwnerChanged(nlohmann::json{{"owner", 1}}, c, error));
	}
};
