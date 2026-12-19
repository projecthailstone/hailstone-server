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

// Resume offers and the keepalive, slice C5-3 (docs/server/client-resume.md 2, 3.4, 4.1 kind 1, 5 and 6): the rule
// values and their ranges (the keepalive capped at half the silence), the owner target, the offer's encoding (a token
// that verifies and names who it is for, at most 250 bytes), the refresh timer (zone-in at once, every refresh_s, a
// request at once, a failure retried), the generation (rising, seeded from the clock, never 0), the key reload (a
// rotated resume.key signs the next offer), and the stream keepalive rule (a connection's own delay is a ceiling, the
// manager's stays stock). The zone half is `zone tests:client-resume-offer`.

#include "common/hailstone/resume.h"
#include "common/hailstone/resume_offer.h"
#include "common/hailstone_resume.h"
#include "common/net/reliable_stream_connection.h"

#include "cppunit/cpptest.h"

#include <cstring>
#include <filesystem>
#include <string>
#include <uv.h>
#include <vector>

class HailstoneResumeOfferTest : public Test::Suite {
public:
	HailstoneResumeOfferTest()
	{
		TEST_ADD(HailstoneResumeOfferTest::SettingsTest);
		TEST_ADD(HailstoneResumeOfferTest::SettingsWarningTest);
		TEST_ADD(HailstoneResumeOfferTest::OwnerTargetTest);
		TEST_ADD(HailstoneResumeOfferTest::OfferEncodeTest);
		TEST_ADD(HailstoneResumeOfferTest::OfferRefusedTest);
		TEST_ADD(HailstoneResumeOfferTest::ScheduleTest);
		TEST_ADD(HailstoneResumeOfferTest::ScheduleRequestTest);
		TEST_ADD(HailstoneResumeOfferTest::ScheduleRetryTest);
		TEST_ADD(HailstoneResumeOfferTest::GenerationTest);
		TEST_ADD(HailstoneResumeOfferTest::KeyReloadTest);
		TEST_ADD(HailstoneResumeOfferTest::KeepAliveDueTest);
	}

private:
	using Bytes = std::vector<uint8>;
	static constexpr uint32 kNow = 1800000000;

	static hs::resume::KeyRing Ring(uint8 id, uint8 fill)
	{
		hs::resume::KeyRing r;
		hs::resume::Key     k;
		k.id      = id;
		k.created = kNow - 10;
		k.bytes.fill(fill);
		r.current = k;
		return r;
	}

	static hs::resume::OfferIdentity Who()
	{
		hs::resume::OfferIdentity w;
		w.session      = 0x0123456789abcdefULL;
		w.character_id = 4242;
		w.account_id   = 77;
		w.zone_id      = 2;
		w.instance_id  = 5;
		w.entity_id    = 311;
		w.caps         = 0xf; // bits 0-3
		w.protocol     = 9;
		w.issuer       = 7031;
		return w;
	}

	static std::vector<hs::resume::Target> Owner(const std::string& host = "192.0.2.10", uint16 port = 7031)
	{
		hs::resume::Target t;
		t.role = HAILSTONE_RESUME_ROLE_OWNER;
		t.host = host;
		t.port = port;
		return {t};
	}

	void SettingsTest()
	{
		using hs::resume::MakeOfferSettings;
		// Hailstorm's values (3.3, 3.4; owner answer 4.31): 2 s silence, 500 ms keepalive, 90 s window.
		auto s = MakeOfferSettings(2000, 90000, 30, 120, 500);
		TEST_ASSERT_EQUALS(s.silence_ms, 2000);
		TEST_ASSERT_EQUALS(s.window_s, 90);
		TEST_ASSERT_EQUALS(s.refresh_s, 30);
		TEST_ASSERT_EQUALS(s.lifetime_s, 120u);
		TEST_ASSERT_EQUALS(s.keepalive_ms, 500u);
		TEST_ASSERT(!s.keepalive_capped);

		// The stock keepalive (9000) is capped at half the silence: an idle client must not look dead.
		s = MakeOfferSettings(2000, 90000, 30, 120, 9000);
		TEST_ASSERT_EQUALS(s.keepalive_ms, 1000u);
		TEST_ASSERT(s.keepalive_capped);
		s = MakeOfferSettings(10000, 90000, 30, 120, 9000);
		TEST_ASSERT_EQUALS(s.keepalive_ms, 5000u);

		// Each value to its range.
		s = MakeOfferSettings(10, 0, 0, 0, 0);
		TEST_ASSERT_EQUALS(s.silence_ms, 1000);
		TEST_ASSERT_EQUALS(s.window_s, 1);
		TEST_ASSERT_EQUALS(s.refresh_s, 5);
		TEST_ASSERT_EQUALS(s.lifetime_s, 30u);
		TEST_ASSERT_EQUALS(s.keepalive_ms, 100u);
		s = MakeOfferSettings(999999, 2000000000, 999999, 999999999, 999999);
		TEST_ASSERT_EQUALS(s.silence_ms, 10000);
		TEST_ASSERT_EQUALS(s.window_s, 65535);
		TEST_ASSERT_EQUALS(s.refresh_s, 3600);
		TEST_ASSERT_EQUALS(s.lifetime_s, 86400u);
		TEST_ASSERT_EQUALS(s.keepalive_ms, 5000u); // 9000 at most, then half of 10000
		s = MakeOfferSettings(-5, -5, -5, -5, -5);
		TEST_ASSERT_EQUALS(s.silence_ms, 1000);
		TEST_ASSERT_EQUALS(s.window_s, 1);
	}

	void SettingsWarningTest()
	{
		using hs::resume::MakeOfferSettings;
		TEST_ASSERT(hs::resume::OfferSettingsWarning(MakeOfferSettings(2000, 90000, 30, 120, 500)).empty());
		// 60 s tokens refreshed every 30 s with a 90 s window: a token can expire inside the window.
		TEST_ASSERT(!hs::resume::OfferSettingsWarning(MakeOfferSettings(2000, 90000, 30, 60, 500)).empty());
	}

	void OwnerTargetTest()
	{
		using hs::resume::OwnerTarget;
		auto t = OwnerTarget(true, "192.0.2.10", "203.0.113.7", 7031);
		TEST_ASSERT(t.has_value());
		TEST_ASSERT_EQUALS(t->host, std::string("192.0.2.10"));
		TEST_ASSERT_EQUALS(t->port, 7031);
		TEST_ASSERT_EQUALS(t->role, HAILSTONE_RESUME_ROLE_OWNER);
		TEST_ASSERT_EQUALS(OwnerTarget(false, "192.0.2.10", "203.0.113.7", 7031)->host, std::string("203.0.113.7"));
		// Each falls back to the other when unset.
		TEST_ASSERT_EQUALS(OwnerTarget(true, "", "203.0.113.7", 7031)->host, std::string("203.0.113.7"));
		TEST_ASSERT_EQUALS(OwnerTarget(false, "192.0.2.10", "", 7031)->host, std::string("192.0.2.10"));
		// Neither, no port, too long: none.
		TEST_ASSERT(!OwnerTarget(true, "", "", 7031).has_value());
		TEST_ASSERT(!OwnerTarget(true, "192.0.2.10", "", 0).has_value());
		TEST_ASSERT(!OwnerTarget(false, std::string(64, 'a'), std::string(64, 'b'), 7031).has_value());
		TEST_ASSERT(OwnerTarget(false, "", std::string(63, 'b'), 7031).has_value());
	}

	void OfferEncodeTest()
	{
		namespace hr = hs::resume;
		const auto ring     = Ring(3, 0x5a);
		const auto settings = hr::MakeOfferSettings(2000, 90000, 30, 120, 500);
		Bytes                out;
		HailstoneResumeToken made{};
		TEST_ASSERT(hr::BuildOffer(Who(), kNow + 7, settings, ring, kNow, Owner(), out, &made) == hr::OfferBuild::Ok);
		TEST_ASSERT_EQUALS(out.size(), sizeof(HailstoneResumeOffer) + 4 + std::string("192.0.2.10").size());
		TEST_ASSERT(out.size() <= HAILSTONE_RESUME_OFFER_MAX);

		const auto o = hr::DecodeOffer(out.data(), out.size());
		TEST_ASSERT(o.has_value());
		TEST_ASSERT_EQUALS(o->fields.header.magic, HAILSTONE_RESUME_MAGIC);
		TEST_ASSERT_EQUALS(o->fields.header.kind, HAILSTONE_RESUME_KIND_OFFER);
		TEST_ASSERT_EQUALS(o->fields.flags, 0u);
		TEST_ASSERT_EQUALS(o->fields.silence_ms, 2000);
		TEST_ASSERT_EQUALS(o->fields.window_s, 90);
		TEST_ASSERT_EQUALS(o->fields.refresh_s, 30);
		TEST_ASSERT_EQUALS(o->fields.target_count, 1);
		TEST_ASSERT_EQUALS(o->targets.size(), size_t(1));
		TEST_ASSERT_EQUALS(o->targets[0].host, std::string("192.0.2.10"));
		TEST_ASSERT_EQUALS(o->targets[0].port, 7031);

		HailstoneResumeToken t{};
		TEST_ASSERT(hr::VerifyToken(o->fields.token, 96, ring, kNow + 1, &t) == hr::TokenStatus::Ok);
		TEST_ASSERT_EQUALS(std::memcmp(&t, &made, sizeof(t)), 0);
		TEST_ASSERT_EQUALS(t.key_id, 3);
		TEST_ASSERT_EQUALS(t.flags, 0);
		TEST_ASSERT(t.session == 0x0123456789abcdefULL);
		TEST_ASSERT_EQUALS(t.character_id, 4242u);
		TEST_ASSERT_EQUALS(t.account_id, 77u);
		TEST_ASSERT_EQUALS(t.zone_id, 2u);
		TEST_ASSERT_EQUALS(t.instance_id, 5);
		TEST_ASSERT_EQUALS(t.entity_id, 311);
		TEST_ASSERT_EQUALS(t.generation, kNow + 7);
		TEST_ASSERT_EQUALS(t.issued_at, kNow);
		TEST_ASSERT_EQUALS(t.expires_at, kNow + 120);
		TEST_ASSERT_EQUALS(t.caps, 0xfu);
		TEST_ASSERT_EQUALS(t.protocol, 9);
		TEST_ASSERT_EQUALS(t.issuer, 7031u);
		TEST_ASSERT(t.reserved2 == 0);
		// Expired after the lifetime.
		TEST_ASSERT(hr::VerifyToken(o->fields.token, 96, ring, kNow + 121) == hr::TokenStatus::Expired);

		// Two targets (owner and backup, zone hosts) fit too.
		auto two = Owner();
		two.push_back({HAILSTONE_RESUME_ROLE_BACKUP, 7032, std::string(63, 'b')});
		two[0].host = std::string(63, 'a');
		TEST_ASSERT(hr::BuildOffer(Who(), 1, settings, ring, kNow, two, out) == hr::OfferBuild::Ok);
		TEST_ASSERT(out.size() <= HAILSTONE_RESUME_OFFER_MAX);
		TEST_ASSERT_EQUALS(hr::DecodeOffer(out.data(), out.size())->targets.size(), size_t(2));
	}

	void OfferRefusedTest()
	{
		namespace hr = hs::resume;
		const auto ring     = Ring(3, 0x5a);
		const auto settings = hr::MakeOfferSettings(2000, 90000, 30, 120, 500);
		Bytes      out{1, 2, 3};

		auto who    = Who();
		who.session = 0;
		TEST_ASSERT(hr::BuildOffer(who, 1, settings, ring, kNow, Owner(), out) == hr::OfferBuild::NoSession);
		TEST_ASSERT(out.empty());
		who              = Who();
		who.character_id = 0;
		TEST_ASSERT(hr::BuildOffer(who, 1, settings, ring, kNow, Owner(), out) == hr::OfferBuild::NoSession);

		TEST_ASSERT(hr::BuildOffer(Who(), 1, settings, hr::KeyRing{}, kNow, Owner(), out) == hr::OfferBuild::NoKey);
		TEST_ASSERT(out.empty());

		TEST_ASSERT(hr::BuildOffer(Who(), 1, settings, ring, kNow, {}, out) == hr::OfferBuild::BadTarget);
		TEST_ASSERT(hr::BuildOffer(Who(), 1, settings, ring, kNow, Owner(""), out) == hr::OfferBuild::BadTarget);
		auto three = Owner();
		three.push_back(three[0]);
		three.push_back(three[0]);
		TEST_ASSERT(hr::BuildOffer(Who(), 1, settings, ring, kNow, three, out) == hr::OfferBuild::BadTarget);
		TEST_ASSERT(out.empty());
	}

	void ScheduleTest()
	{
		using hs::resume::OfferSchedule;
		using hs::resume::OfferWhy;
		OfferSchedule s;
		TEST_ASSERT(!s.Due(0, 30).has_value()); // not armed: nothing, ever
		TEST_ASSERT(!s.Due(999999999, 30).has_value());
		s.Request(OfferWhy::BackupChanged);       // ignored while not armed
		TEST_ASSERT(!s.Due(5000, 30).has_value());

		s.Arm();
		TEST_ASSERT(s.Due(5000, 30) == OfferWhy::ZoneIn);
		s.Sent(5000);
		TEST_ASSERT_EQUALS(s.SentCount(), 1u);
		TEST_ASSERT(!s.Due(5000, 30).has_value());
		TEST_ASSERT(!s.Due(34999, 30).has_value());
		TEST_ASSERT(s.Due(35000, 30) == OfferWhy::Refresh);
		s.Sent(35010);
		TEST_ASSERT(!s.Due(65009, 30).has_value());
		TEST_ASSERT(s.Due(65010, 30) == OfferWhy::Refresh);
		// A shorter refresh (a rule change) takes effect at once.
		TEST_ASSERT(s.Due(45010, 10) == OfferWhy::Refresh);

		s.Disarm();
		TEST_ASSERT(!s.Due(999999, 30).has_value());
	}

	void ScheduleRequestTest()
	{
		using hs::resume::OfferSchedule;
		using hs::resume::OfferWhy;
		OfferSchedule s;
		s.Arm();
		// A request before the zone-in offer went out keeps zone-in as the reason.
		s.Request(OfferWhy::BackupChanged);
		TEST_ASSERT(s.Due(1000, 30) == OfferWhy::ZoneIn);
		s.Sent(1000);
		s.Request(OfferWhy::BackupChanged);
		TEST_ASSERT(s.Due(1001, 30) == OfferWhy::BackupChanged);
		s.Request(OfferWhy::Accepted);
		TEST_ASSERT(s.Due(1001, 30) == OfferWhy::Accepted);
		s.Sent(1001);
		TEST_ASSERT(!s.Due(1002, 30).has_value());
		// The refresh counts from the last offer, whatever its reason.
		TEST_ASSERT(!s.Due(31000, 30).has_value());
		TEST_ASSERT(s.Due(31001, 30) == OfferWhy::Refresh);
	}

	void ScheduleRetryTest()
	{
		using hs::resume::kOfferRetryMs;
		using hs::resume::OfferSchedule;
		using hs::resume::OfferWhy;
		OfferSchedule s;
		s.Arm();
		s.Failed(1000); // no key yet
		TEST_ASSERT(!s.Due(1000, 30).has_value());
		TEST_ASSERT(!s.Due(1000 + kOfferRetryMs - 1, 30).has_value());
		TEST_ASSERT(s.Due(1000 + kOfferRetryMs, 30) == OfferWhy::ZoneIn); // still the zone-in offer
		s.Sent(7000);
		s.Failed(37000); // the refresh failed
		TEST_ASSERT(!s.Due(40000, 30).has_value());
		TEST_ASSERT(s.Due(37000 + kOfferRetryMs, 30) == OfferWhy::Refresh);
		// A request clears the wait.
		s.Request(OfferWhy::Gm);
		TEST_ASSERT(s.Due(38000, 30) == OfferWhy::Gm);
		// Arm (a new zone-in) clears it too.
		s.Failed(50000);
		s.Arm();
		TEST_ASSERT(s.Due(50001, 30) == OfferWhy::ZoneIn);
	}

	void GenerationTest()
	{
		using hs::resume::OfferSchedule;
		OfferSchedule a;
		// Seeded from the clock.
		TEST_ASSERT_EQUALS(a.TakeGeneration(kNow), kNow);
		// Several in one second still rise.
		TEST_ASSERT_EQUALS(a.TakeGeneration(kNow), kNow + 1);
		TEST_ASSERT_EQUALS(a.TakeGeneration(kNow), kNow + 2);
		// The clock catches up.
		TEST_ASSERT_EQUALS(a.TakeGeneration(kNow + 30), kNow + 30);
		// A clock that went back does not make it fall.
		TEST_ASSERT_EQUALS(a.TakeGeneration(kNow - 100), kNow + 31);
		TEST_ASSERT_EQUALS(a.LastGeneration(), kNow + 31);

		// A zone change: a new Client, a new schedule, seconds later: above every generation of the zone before.
		OfferSchedule b;
		TEST_ASSERT(b.TakeGeneration(kNow + 40) > a.LastGeneration());

		// Never 0, even with no clock.
		OfferSchedule c;
		TEST_ASSERT_EQUALS(c.TakeGeneration(0), 1u);
		TEST_ASSERT_EQUALS(c.TakeGeneration(0), 2u);
	}

	void KeyReloadTest()
	{
		namespace hr = hs::resume;
		const auto dir = std::filesystem::temp_directory_path() / ("hs_resume_offer_unit_" + std::to_string(uv_os_getpid()));
		std::filesystem::create_directories(dir);
		const std::string path = (dir / "resume.key").string();
		hr::KeyRing       ring;
		std::string       error;
		TEST_ASSERT(hr::LoadOrCreateKeyRing(path, kNow, ring, error));

		hr::KeyRingFile file(path);
		TEST_ASSERT(file.Refresh());
		const auto settings = hr::MakeOfferSettings(2000, 90000, 30, 120, 500);
		Bytes      out;
		HailstoneResumeToken t1{}, t2{};
		TEST_ASSERT(hr::BuildOffer(Who(), 1, settings, file.Ring(), kNow, Owner(), out, &t1) == hr::OfferBuild::Ok);
		TEST_ASSERT_EQUALS(t1.key_id, ring.current->id);

		// hs-control rotates: the zone's next offer is signed with the new key, and the old token still verifies (the
		// previous key) on the new ring.
		const auto rotated = hr::Rotated(ring, kNow + 1);
		TEST_ASSERT(hr::SaveKeyRing(path, rotated, error));
		TEST_ASSERT(file.Refresh());
		TEST_ASSERT(hr::BuildOffer(Who(), 2, settings, file.Ring(), kNow + 1, Owner(), out, &t2) == hr::OfferBuild::Ok);
		TEST_ASSERT_EQUALS(t2.key_id, rotated.current->id);
		TEST_ASSERT(t2.key_id != t1.key_id);
		TEST_ASSERT(hr::VerifyToken(reinterpret_cast<const uint8*>(&t1), 96, file.Ring(), kNow + 2) == hr::TokenStatus::Ok);
		TEST_ASSERT(hr::VerifyToken(reinterpret_cast<const uint8*>(&t2), 96, file.Ring(), kNow + 2) == hr::TokenStatus::Ok);
		// The ring before the rotation does not know the new key.
		TEST_ASSERT(hr::VerifyToken(reinterpret_cast<const uint8*>(&t2), 96, ring, kNow + 2) == hr::TokenStatus::UnknownKey);

		std::filesystem::remove_all(dir);
	}

	void KeepAliveDueTest()
	{
		using EQ::Net::KeepAliveDue;
		// The manager's delay, stock: strictly past it; 0 is off.
		TEST_ASSERT(!KeepAliveDue(9000, 9000, 0, 16));
		TEST_ASSERT(KeepAliveDue(9001, 9000, 0, 16));
		TEST_ASSERT(!KeepAliveDue(999999, 0, 0, 16));
		// A connection's own delay (500 ms with a resume offer) wins, and is a ceiling: at 60 ticks a second (16 ms)
		// it sends on the last tick that keeps the gap within 500 ms.
		TEST_ASSERT(!KeepAliveDue(484, 9000, 500, 16));
		TEST_ASSERT(KeepAliveDue(485, 9000, 500, 16));
		TEST_ASSERT(KeepAliveDue(500, 9000, 500, 16));
		TEST_ASSERT(KeepAliveDue(600, 0, 500, 16)); // also when the manager's is off
		TEST_ASSERT(!KeepAliveDue(100, 0, 500, 16));
	}
};
