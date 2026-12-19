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

// The resume hello, slice C5-4a (docs/server/client-resume.md 5.4 and 7.1): the checks of 5.4 in order, table
// driven (each reason, and that a step's callback is not asked before its step), the generation floor (a replay is
// refused 6, a newer token passes, refusals never raise it, it is forgotten once every token it could refuse has
// expired), the answers' encoding, and the signatures: RoF2_resume recognises a 136-byte hello and not 135, the zone
// signature does not take a hello, and RegisterAllPatches (what world calls) registers no resume signature.

#include "common/eq_packet.h"
#include "common/eq_stream_ident.h"
#include "common/eq_stream_intf.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_hello.h"
#include "common/hailstone_resume.h"
#include "common/patches/patches.h"
#include "common/patches/rof2.h"

#include "cppunit/cpptest.h"

#include <cstring>
#include <deque>
#include <optional>
#include <string>
#include <vector>

class HailstoneResumeHelloTest : public Test::Suite {
public:
	HailstoneResumeHelloTest()
	{
		TEST_ADD(HailstoneResumeHelloTest::OrderTableTest);
		TEST_ADD(HailstoneResumeHelloTest::StepOneTest);
		TEST_ADD(HailstoneResumeHelloTest::FloodGuardTest);
		TEST_ADD(HailstoneResumeHelloTest::PerCharacterTest);
		TEST_ADD(HailstoneResumeHelloTest::GenerationFloorTest);
		TEST_ADD(HailstoneResumeHelloTest::UndoTest);
		TEST_ADD(HailstoneResumeHelloTest::KeysTest);
		TEST_ADD(HailstoneResumeHelloTest::AnswerEncodingTest);
		TEST_ADD(HailstoneResumeHelloTest::SignatureTest);
		TEST_ADD(HailstoneResumeHelloTest::StreamsTest);
		TEST_ADD(HailstoneResumeHelloTest::AnsweredTest);
	}

private:
	using Bytes = std::vector<uint8>;
	static constexpr uint32 kNow     = 1800000000; // unix seconds
	static constexpr uint64 kNowMs   = 5000000;    // a steady clock, second 5000
	static constexpr uint32 kIp      = 0x0100007f;
	static constexpr uint64 kSession = 0x0123456789abcdefULL;
	static constexpr uint32 kChar    = 4242;

	static hs::resume::Key MakeKey(uint8 id, uint8 fill)
	{
		hs::resume::Key k;
		k.id      = id;
		k.created = kNow - 10;
		k.bytes.fill(fill);
		return k;
	}

	static hs::resume::KeyRing Ring()
	{
		hs::resume::KeyRing r;
		r.current = MakeKey(7, 0x5a);
		return r;
	}

	static HailstoneResumeToken Token(uint32 generation, uint32 issued = kNow, uint32 character = kChar)
	{
		HailstoneResumeToken t{};
		t.session      = kSession;
		t.character_id = character;
		t.account_id   = 77;
		t.zone_id      = 2;
		t.instance_id  = 0;
		t.entity_id    = 311;
		t.generation   = generation;
		t.caps         = 0xf;
		t.protocol     = 1;
		t.issuer       = 7000;
		const auto ring = Ring();
		hs::resume::IssueToken(t, ring, issued, 120);
		return t;
	}

	static Bytes Hello(const HailstoneResumeToken& t)
	{
		HailstoneResumeHello h{};
		h.flags   = HAILSTONE_RESUME_HELLO_SILENCE;
		h.attempt = 1;
		std::memcpy(h.token, &t, sizeof(t));
		return hs::resume::EncodeHello(h);
	}

	// A host whose answers the test sets, counting how often each step asked.
	struct Host {
		hs::resume::HelloZoneAnswer zone_answer{hs::resume::HelloZone::Owned, std::nullopt, ""};
		hs::resume::HelloCharAnswer char_answer{hs::resume::HelloCase::A1Connected, 311, "test client"};
		int zone_asked = 0, char_asked = 0;

		hs::resume::HelloGate::ZoneFn Zone()
		{
			return [this](uint32, uint16) {
				++zone_asked;
				return zone_answer;
			};
		}
		hs::resume::HelloGate::CharFn Char()
		{
			return [this](const HailstoneResumeToken&) {
				++char_asked;
				return char_answer;
			};
		}
	};

	static hs::resume::HelloDecision Run(
		hs::resume::HelloGate& gate, Host& host, const Bytes& b, uint64 now_ms = kNowMs, uint32 now_s = kNow + 5,
		const hs::resume::HelloLimits& limits = {}, std::optional<hs::resume::KeyRing> ring = Ring(), uint32 ip = kIp
	)
	{
		return gate.Check(
			b.data(), b.size(), ip, now_ms, now_s, ring ? &*ring : nullptr, limits, host.Zone(), host.Char()
		);
	}

	// A resume stream for HelloStreams: hands out the packets the test queues, and records in `events` (shared by
	// every stream of a test, so the order across them shows) each answer it is sent, Close, ReleaseFromUse and its
	// deletion.
	struct Events {
		std::vector<std::string> log;
		std::vector<Bytes>       sent;
	};
	class FakeStream : public EQStreamInterface {
	public:
		FakeStream(Events& events, std::string name) : m_events(events), m_name(std::move(name)) {}
		~FakeStream() override
		{
			for (auto* p : in) {
				delete p;
			}
			m_events.log.push_back(m_name + " delete");
		}
		std::deque<EQApplicationPacket*> in;
		bool                             up = true;

		void Push(EmuOpcode op, const Bytes& b) { in.push_back(new EQApplicationPacket(op, b.data(), b.size())); }

		void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override
		{
			EQApplicationPacket* c = p->Copy();
			FastQueuePacket(&c, ack_req);
		}
		void FastQueuePacket(EQApplicationPacket** p, bool) override
		{
			m_events.log.push_back(m_name + ((*p)->GetOpcode() == OP_HailstoneResume ? " answer" : " other"));
			m_events.sent.emplace_back((*p)->pBuffer, (*p)->pBuffer + (*p)->size);
			delete *p;
			*p = nullptr;
		}
		EQApplicationPacket* PopPacket() override
		{
			if (in.empty()) {
				return nullptr;
			}
			auto* p = in.front();
			in.pop_front();
			return p;
		}
		void Close() override { m_events.log.push_back(m_name + " close"); }
		void ReleaseFromUse() override { m_events.log.push_back(m_name + " release"); }
		void RemoveData() override {}
		std::string GetRemoteAddr() const override { return "127.0.0.1"; }
		uint32 GetRemoteIP() const override { return kIp; }
		uint16 GetRemotePort() const override { return 0x581b; }
		bool CheckState(EQStreamState state) override { return up && state == ESTABLISHED; }
		std::string Describe() const override { return m_name; }
		EQStreamState GetState() override { return up ? ESTABLISHED : CLOSED; }
		void SetOpcodeManager(OpcodeManager**) override {}
		OpcodeManager* GetOpcodeManager() const override { return nullptr; }
		Stats GetStats() const override { return Stats{}; }
		void ResetStats() override {}
		EQStreamManagerInterface* GetManager() const override { return nullptr; }

	private:
		Events&     m_events;
		std::string m_name;
	};

	static bool Same(const std::vector<std::string>& a, const std::vector<std::string>& b) { return a == b; }

	// Each reason of 5.4, the step that gave it, and which callbacks were asked before it.
	void OrderTableTest()
	{
		namespace hr = hs::resume;
		struct Row {
			const char*   name;
			int           setup; // 0 valid, 1 tampered MAC, 2 expired, 3 zone not owned, 4 zone loading, 5 no client
			hr::HelloVerdict verdict;
			uint16        reason;
			uint8         step;
			uint16        retry;
			int           zone_asked, char_asked;
		};
		const Row rows[] = {
			{"valid",        0, hr::HelloVerdict::Ready,   0,                                       8, 0,   1, 1},
			{"tampered",     1, hr::HelloVerdict::Refused, HAILSTONE_RESUME_REFUSED_BAD_TOKEN,      3, 0,   0, 0},
			{"expired",      2, hr::HelloVerdict::Refused, HAILSTONE_RESUME_REFUSED_EXPIRED,        4, 0,   0, 0},
			{"not owner",    3, hr::HelloVerdict::Refused, HAILSTONE_RESUME_REFUSED_NOT_OWNER,      5, 0,   1, 0},
			{"loading",      4, hr::HelloVerdict::Refused, HAILSTONE_RESUME_REFUSED_LOADING,        5, 500, 1, 0},
			{"not here",     5, hr::HelloVerdict::Refused, HAILSTONE_RESUME_REFUSED_NOT_HERE,       6, 0,   1, 1},
		};
		for (const auto& row : rows) {
			hr::HelloGate gate;
			Host          host;
			auto          t = Token(100);
			Bytes         b = Hello(t);
			uint32        now_s = kNow + 5;
			switch (row.setup) {
				case 1: b[40 + 64] ^= 1; break; // a bit of the MAC
				case 2: now_s = kNow + 121; break;
				case 3: host.zone_answer.state = hr::HelloZone::NotOwned; break;
				case 4: host.zone_answer.state = hr::HelloZone::Loading; break;
				case 5: host.char_answer = hr::HelloCharAnswer{}; break;
				default: break;
			}
			const auto d = Run(gate, host, b, kNowMs, now_s);
			TEST_ASSERT_MSG(d.verdict == row.verdict, row.name);
			TEST_ASSERT_MSG(d.reason == row.reason, row.name);
			TEST_ASSERT_MSG(d.step == row.step, row.name);
			TEST_ASSERT_MSG(d.retry_ms == row.retry, row.name);
			TEST_ASSERT_MSG(host.zone_asked == row.zone_asked, row.name);
			TEST_ASSERT_MSG(host.char_asked == row.char_asked, row.name);
			// only a verified token is handed back (step 3 passed)
			TEST_ASSERT_MSG(d.token_verified == (row.setup != 1), row.name);
			if (row.verdict == hr::HelloVerdict::Ready) {
				TEST_ASSERT(d.kase == hr::HelloCase::A1Connected);
				TEST_ASSERT_EQUALS(d.entity_id, 311u);
				TEST_ASSERT_EQUALS(d.floor, 101u);
				TEST_ASSERT_EQUALS(gate.Floor(kChar, now_s), 101u);
			}
			else {
				TEST_ASSERT_MSG(gate.Floor(kChar, now_s) == 0, row.name); // a refusal never raises the floor
			}
		}
	}

	// Step 1: anything but a format 1 hello of exactly 136 bytes is dropped with no answer, before any count.
	void StepOneTest()
	{
		namespace hr = hs::resume;
		hr::HelloGate gate;
		Host          host;
		const Bytes   good = Hello(Token(1));

		Bytes short_one(good.begin(), good.end() - 1);
		auto  d = Run(gate, host, short_one);
		TEST_ASSERT(d.verdict == hr::HelloVerdict::Drop);
		TEST_ASSERT_EQUALS(d.step, 1);
		TEST_ASSERT(hr::EncodeHelloAnswer(d).empty());

		Bytes long_one = good;
		long_one.push_back(0);
		TEST_ASSERT(Run(gate, host, long_one).verdict == hr::HelloVerdict::Drop);

		Bytes magic = good;
		magic[0] ^= 1;
		TEST_ASSERT(Run(gate, host, magic).verdict == hr::HelloVerdict::Drop);

		Bytes format = good;
		format[4] = 2;
		TEST_ASSERT(Run(gate, host, format).verdict == hr::HelloVerdict::Drop);

		Bytes fence = good;
		fence[6] = HAILSTONE_RESUME_REQUEST_FENCE; // a 136-byte fence is no hello
		TEST_ASSERT(Run(gate, host, fence).verdict == hr::HelloVerdict::Drop);

		TEST_ASSERT(Run(gate, host, Bytes{}).verdict == hr::HelloVerdict::Drop);
		TEST_ASSERT(gate.Check(nullptr, 136, kIp, kNowMs, kNow, nullptr, {}, nullptr, nullptr).verdict == hr::HelloVerdict::Drop);
		TEST_ASSERT_EQUALS(host.zone_asked, 0);

		// drops are not counted against the address: a limit of 1 still lets the next real hello through
		hr::HelloLimits l;
		l.per_ip_per_s = 1;
		TEST_ASSERT(Run(gate, host, good, kNowMs, kNow + 5, l).verdict == hr::HelloVerdict::Ready);
	}

	// Step 2: per source address per second, before the MAC (a forged hello past the limit gets 7, not 1); 50 hellos
	// from one address in one second pass with the default 500; the next second starts afresh; another address is not
	// counted with it.
	void FloodGuardTest()
	{
		namespace hr = hs::resume;
		{
			hr::HelloGate gate;
			Host          host;
			host.char_answer.kase = hr::HelloCase::A1Connected;
			for (uint32 i = 0; i < 50; ++i) {
				// 50 players behind one address, each with its own character
				const auto d = Run(gate, host, Hello(Token(1, kNow, 1000 + i)), kNowMs + i);
				TEST_ASSERT(d.verdict == hr::HelloVerdict::Ready);
				TEST_ASSERT_EQUALS(d.ip_count, i + 1);
			}
		}
		hr::HelloGate gate;
		Host          host;
		hr::HelloLimits l;
		l.per_ip_per_s   = 3;
		l.per_char_per_s = 0;
		for (uint32 i = 0; i < 3; ++i) {
			TEST_ASSERT(Run(gate, host, Hello(Token(10 + i)), kNowMs, kNow + 5, l).verdict == hr::HelloVerdict::Ready);
		}
		Bytes forged = Hello(Token(20));
		forged[40 + 70] ^= 1;
		auto d = Run(gate, host, forged, kNowMs + 999, kNow + 5, l);
		TEST_ASSERT(d.verdict == hr::HelloVerdict::Refused);
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_RATE_LIMITED);
		TEST_ASSERT_EQUALS(d.step, 2);
		TEST_ASSERT_EQUALS(d.retry_ms, hr::kHelloRetryIpMs);
		TEST_ASSERT(!d.token_verified);
		// another address in the same second
		TEST_ASSERT(Run(gate, host, Hello(Token(21)), kNowMs + 999, kNow + 5, l, Ring(), kIp + 1).verdict == hr::HelloVerdict::Ready);
		// the next second
		d = Run(gate, host, forged, kNowMs + 1000, kNow + 6, l);
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_BAD_TOKEN);
		TEST_ASSERT_EQUALS(d.step, 3);
	}

	// Step 4: per character after the MAC (retry 500), checked before the expiry; another character is not counted.
	void PerCharacterTest()
	{
		namespace hr = hs::resume;
		hr::HelloGate   gate;
		Host            host;
		hr::HelloLimits l;
		l.per_char_per_s = 2;
		host.zone_answer.state = hr::HelloZone::NotOwned; // so nothing raises a floor
		TEST_ASSERT_EQUALS(Run(gate, host, Hello(Token(1)), kNowMs, kNow + 5, l).reason, HAILSTONE_RESUME_REFUSED_NOT_OWNER);
		TEST_ASSERT_EQUALS(Run(gate, host, Hello(Token(1)), kNowMs, kNow + 5, l).reason, HAILSTONE_RESUME_REFUSED_NOT_OWNER);
		// the third this second, an expired one: the limit answers first
		auto d = Run(gate, host, Hello(Token(1, kNow - 500)), kNowMs + 10, kNow + 5, l);
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_RATE_LIMITED);
		TEST_ASSERT_EQUALS(d.step, 4);
		TEST_ASSERT_EQUALS(d.retry_ms, hr::kHelloRetryCharMs);
		TEST_ASSERT_EQUALS(d.char_count, 3u);
		TEST_ASSERT_EQUALS(host.zone_asked, 2);
		// a forged hello does not count against the character it names
		Bytes forged = Hello(Token(1));
		forged[40 + 64] ^= 1;
		TEST_ASSERT_EQUALS(Run(gate, host, forged, kNowMs + 2000, kNow + 7, l).reason, HAILSTONE_RESUME_REFUSED_BAD_TOKEN);
		TEST_ASSERT_EQUALS(Run(gate, host, Hello(Token(1)), kNowMs + 2000, kNow + 7, l).char_count, 1u);
		// another character
		TEST_ASSERT_EQUALS(
			Run(gate, host, Hello(Token(1, kNow, kChar + 1)), kNowMs + 2000, kNow + 7, l).char_count, 1u
		);
		// the next second: expired now answers 2
		d = Run(gate, host, Hello(Token(1, kNow - 500)), kNowMs + 3000, kNow + 8, l);
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_EXPIRED);
		TEST_ASSERT(d.token_verified);
	}

	// C5-5: a Ready the host could not carry out (a held hello whose placeholder was not built in time) is undone: the
	// floor goes back to what it was before, so the same token's next hello passes again; an undo after a later hello
	// raised the floor leaves it; a first hello's undo forgets the character.
	void UndoTest()
	{
		namespace hr = hs::resume;
		hr::HelloGate gate;
		Host          host;
		host.char_answer = hr::HelloCharAnswer{hr::HelloCase::Placeholder, 311, "test placeholder"};
		auto first = Run(gate, host, Hello(Token(500)));
		TEST_ASSERT(first.verdict == hr::HelloVerdict::Ready);
		TEST_ASSERT_EQUALS(first.floor_before, 0u);
		gate.Undo(first);
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 5), 0u);
		TEST_ASSERT_EQUALS(gate.FloorsKept(), size_t(0));

		auto again = Run(gate, host, Hello(Token(500)), kNowMs + 1500, kNow + 6); // the client's retry: passes
		TEST_ASSERT(again.verdict == hr::HelloVerdict::Ready);
		auto next = Run(gate, host, Hello(Token(501)), kNowMs + 3000, kNow + 7);
		TEST_ASSERT(next.verdict == hr::HelloVerdict::Ready);
		TEST_ASSERT_EQUALS(next.floor_before, 501u);
		gate.Undo(again); // a later hello raised the floor: left as it is
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 7), 502u);
		gate.Undo(next);
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 7), 501u);

		hr::HelloDecision refused = next;
		refused.verdict = hr::HelloVerdict::Refused;
		gate.Undo(refused); // only a Ready is undone
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 7), 501u);
	}

	// Step 7: a replayed token is superseded; a newer one passes and raises the floor; the floor is per character and
	// forgotten once every token below it has expired.
	void GenerationFloorTest()
	{
		namespace hr = hs::resume;
		hr::HelloGate gate;
		Host          host;
		const auto    t = Token(500);
		TEST_ASSERT(Run(gate, host, Hello(t)).verdict == hr::HelloVerdict::Ready);
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 5), 501u);

		auto d = Run(gate, host, Hello(t), kNowMs + 1500, kNow + 6); // the replay
		TEST_ASSERT(d.verdict == hr::HelloVerdict::Refused);
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_SUPERSEDED);
		TEST_ASSERT_EQUALS(d.step, 7);
		TEST_ASSERT_EQUALS(d.retry_ms, 0);
		TEST_ASSERT_EQUALS(d.floor, 501u);
		TEST_ASSERT_EQUALS(Run(gate, host, Hello(Token(499)), kNowMs + 3000, kNow + 7).reason, HAILSTONE_RESUME_REFUSED_SUPERSEDED);
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 7), 501u); // refusals leave it

		TEST_ASSERT(Run(gate, host, Hello(Token(501)), kNowMs + 4000, kNow + 8).verdict == hr::HelloVerdict::Ready);
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 8), 502u);
		// another character has its own floor
		TEST_ASSERT(Run(gate, host, Hello(Token(1, kNow, kChar + 1)), kNowMs + 4000, kNow + 8).verdict == hr::HelloVerdict::Ready);

		// kept at least until the newest token it can refuse has expired (issued kNow, expires kNow + 120)
		TEST_ASSERT_EQUALS(gate.Floor(kChar, kNow + 8 + 120), 502u);
		// forgotten later; pruned when the next hello comes
		const uint32 late = kNow + 8 + 120 + hr::kFloorSlackS + 1;
		TEST_ASSERT_EQUALS(gate.Floor(kChar, late), 0u);
		host.zone_answer.state = hr::HelloZone::NotOwned;
		Run(gate, host, Hello(Token(1, late)), kNowMs + 500000, late);
		TEST_ASSERT_EQUALS(gate.FloorsKept(), 0u);
	}

	// Step 3's keys: the previous key still passes, an unknown key and a missing ring are reason 1.
	void KeysTest()
	{
		namespace hr = hs::resume;
		hr::HelloGate gate;
		Host          host;
		const Bytes   b = Hello(Token(1)); // signed with key 7

		hr::KeyRing rotated;
		rotated.current  = MakeKey(8, 0x11);
		rotated.previous = MakeKey(7, 0x5a);
		TEST_ASSERT(Run(gate, host, b, kNowMs, kNow + 5, {}, rotated).verdict == hr::HelloVerdict::Ready);

		hr::KeyRing other;
		other.current = MakeKey(9, 0x22);
		auto d = Run(gate, host, Hello(Token(2)), kNowMs, kNow + 5, {}, other);
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_BAD_TOKEN);
		TEST_ASSERT(d.token_status == hr::TokenStatus::UnknownKey);

		d = Run(gate, host, Hello(Token(3)), kNowMs, kNow + 5, {}, std::nullopt);
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_BAD_TOKEN);
		TEST_ASSERT_EQUALS(d.step, 3);

		HailstoneResumeToken zero{};
		d = Run(gate, host, Hello(zero));
		TEST_ASSERT_EQUALS(d.reason, HAILSTONE_RESUME_REFUSED_BAD_TOKEN);
		TEST_ASSERT(d.token_status == hr::TokenStatus::BadMagic);
		TEST_ASSERT_EQUALS(host.zone_asked, 1); // only the rotated ring's valid hello reached step 5
	}

	void AnswerEncodingTest()
	{
		namespace hr = hs::resume;
		hr::HelloGate gate;
		Host          host;

		// reason 3 with the owner's endpoint
		host.zone_answer.state = hr::HelloZone::NotOwned;
		host.zone_answer.owner = hr::Target{HAILSTONE_RESUME_ROLE_OWNER, 7025, "10.0.0.5"};
		auto d = Run(gate, host, Hello(Token(1)));
		auto b = hr::EncodeHelloAnswer(d);
		auto r = hr::DecodeRefused(b.data(), b.size());
		TEST_ASSERT(r.has_value());
		TEST_ASSERT_EQUALS(r->fields.reason, HAILSTONE_RESUME_REFUSED_NOT_OWNER);
		TEST_ASSERT_EQUALS(r->fields.has_target, 1);
		TEST_ASSERT(r->target && r->target->host == "10.0.0.5" && r->target->port == 7025);

		// reason 4: retry, no target
		host.zone_answer = hr::HelloZoneAnswer{hr::HelloZone::Loading, std::nullopt, ""};
		d = Run(gate, host, Hello(Token(2)));
		b = hr::EncodeHelloAnswer(d);
		r = hr::DecodeRefused(b.data(), b.size());
		TEST_ASSERT(r && r->fields.reason == HAILSTONE_RESUME_REFUSED_LOADING && r->fields.retry_ms == 500 && !r->target);
		TEST_ASSERT(b.size() <= HAILSTONE_RESUME_REFUSED_MAX);

		// ready, case A1: accepted, same host, the entity id, resync 0
		host.zone_answer = hr::HelloZoneAnswer{hr::HelloZone::Owned, std::nullopt, ""};
		d = Run(gate, host, Hello(Token(3)));
		b = hr::EncodeHelloAnswer(d);
		auto a = hr::DecodeAccepted(b.data(), b.size());
		TEST_ASSERT(a.has_value());
		TEST_ASSERT_EQUALS(a->flags, HAILSTONE_RESUME_ACCEPTED_SAME_HOST);
		TEST_ASSERT_EQUALS(a->player_id, 311u);
		TEST_ASSERT_EQUALS(a->resync_id, 0u);

		// a placeholder is not the same host's stream
		host.char_answer.kase = hr::HelloCase::Placeholder;
		d = Run(gate, host, Hello(Token(4)));
		b = hr::EncodeHelloAnswer(d, 9);
		a = hr::DecodeAccepted(b.data(), b.size());
		TEST_ASSERT(a && a->flags == 0 && a->resync_id == 9);

		// A carried player can lose its id to an NPC generated during load.
		d.failover = d.placed = true;
		d.entity_id = 184;
		b = hr::EncodeHelloAnswer(d, 10);
		a = hr::DecodeAccepted(b.data(), b.size());
		TEST_ASSERT(a && a->player_id == 184 && a->resync_id == 10);
		TEST_ASSERT_EQUALS(a->flags, HAILSTONE_RESUME_ACCEPTED_FAILOVER | HAILSTONE_RESUME_ACCEPTED_PLACED);

		TEST_ASSERT(std::string(hr::ResumeRefusalName(HAILSTONE_RESUME_REFUSED_SUPERSEDED)) == "superseded");
		TEST_ASSERT(std::string(hr::HelloCaseName(hr::HelloCase::A1Connected)) == "A1");
	}

	// 7.1: the resume signature takes a 136-byte OP_HailstoneResumeRequest first packet and not 135; the zone signature
	// does not take a hello, nor the resume signature a zone entry; world's registration (RegisterAllPatches) has no
	// resume signature, a zone's (plus RegisterResumePatches) has exactly one.
	void SignatureTest()
	{
		TEST_ASSERT(IsResumePatch("RoF2_resume"));
		TEST_ASSERT(!IsResumePatch("RoF2_zone"));
		TEST_ASSERT(!IsResumePatch("RoF2_world"));
		TEST_ASSERT(!IsResumePatch("_resum"));
		TEST_ASSERT(!IsResumePatch(""));

		EQStreamIdentifier world;
		RegisterAllPatches(world);
		const auto world_sigs = world.Signatures();
		TEST_ASSERT_MSG(!world_sigs.empty(), "RoF2 registered nothing: are the opcodes (patch_RoF2.conf) readable?");
		for (const auto& s : world_sigs) {
			TEST_ASSERT_MSG(!IsResumePatch(s.first), s.first.c_str());
		}

		EQStreamIdentifier zone;
		RegisterAllPatches(zone);
		RegisterResumePatches(zone);
		std::optional<EQStreamInterface::Signature> resume_sig, zone_sig;
		int resumes = 0;
		for (const auto& s : zone.Signatures()) {
			if (IsResumePatch(s.first)) {
				++resumes;
				resume_sig = s.second;
				TEST_ASSERT(s.first == "RoF2_resume");
			}
			if (s.first == "RoF2_zone") {
				zone_sig = s.second;
			}
		}
		TEST_ASSERT_EQUALS(resumes, 1);
		TEST_ASSERT(resume_sig && zone_sig);
		if (!resume_sig || !zone_sig) {
			return;
		}
		using I = EQStreamInterface;
		TEST_ASSERT_EQUALS(resume_sig->first_eq_opcode, 0x1445); // OP_HailstoneResumeRequest, step5-plan.md 1.2
		TEST_ASSERT_EQUALS(resume_sig->first_length, 136u);
		TEST_ASSERT_EQUALS(resume_sig->ignore_eq_opcode, zone_sig->ignore_eq_opcode); // OP_AckPacket, as the zone's
		TEST_ASSERT(I::MatchFirstPacket(*resume_sig, 0x1445, 136) == I::MatchSuccessful);
		TEST_ASSERT(I::MatchFirstPacket(*resume_sig, 0x1445, 135) == I::MatchFailed);
		TEST_ASSERT(I::MatchFirstPacket(*resume_sig, 0x1445, 137) == I::MatchFailed);
		TEST_ASSERT(I::MatchFirstPacket(*zone_sig, 0x1445, 136) == I::MatchFailed);
		TEST_ASSERT(I::MatchFirstPacket(*resume_sig, zone_sig->first_eq_opcode, zone_sig->first_length) == I::MatchFailed);
		TEST_ASSERT(I::MatchFirstPacket(*zone_sig, zone_sig->first_eq_opcode, zone_sig->first_length) == I::MatchSuccessful);
	}
	// The zone's stream lifecycle (HelloStreams, what HsResumeAcceptor runs in the zone main loop): only resume
	// patches are taken (every other stream stays the caller's, which makes a Client for it); a stream without a
	// hello is closed after kHelloWaitMs; a hello is answered once, then the stream lingers kAnswerLingerMs and is
	// closed after its answer; packets after the answer are not answered; a stream whose far end went is closed at
	// once without an answer; each stream is closed (Close, ReleaseFromUse) and deleted exactly once; the destructor
	// deletes the streams still held without closing them.
	// C5-5: a stream the answer callback took (a hello held for its placeholder) and answered later is handed back with
	// AddAnswered: nothing more is read from it, and it is closed once, after the linger.
	void AnsweredTest()
	{
		namespace hr = hs::resume;
		using L      = std::vector<std::string>;
		Events ev;
		int    asked = 0;
		const auto answer = [&](EQStreamInterface*, const uint8*, size_t, uint64) {
			++asked;
			return false;
		};
		{
			hr::HelloStreams streams;
			auto* held = new FakeStream(ev, "held");
			held->Push(OP_HailstoneResumeRequest, Hello(Token(5))); // (a second hello: not read)
			streams.AddAnswered(held, kNowMs);
			TEST_ASSERT_EQUALS(streams.Held(), 1u);
			streams.Process(kNowMs + hr::HelloStreams::kAnswerLingerMs - 1, answer);
			TEST_ASSERT_EQUALS(asked, 0);
			TEST_ASSERT(ev.log.empty());
			streams.Process(kNowMs + hr::HelloStreams::kAnswerLingerMs, answer);
			TEST_ASSERT_EQUALS(streams.Held(), 0u);
			TEST_ASSERT_EQUALS(asked, 0);
			TEST_ASSERT(Same(ev.log, L{"held close", "held release", "held delete"}));
			streams.AddAnswered(nullptr, kNowMs); // nothing
			TEST_ASSERT_EQUALS(streams.Held(), 0u);
		}
	}

	void StreamsTest()
	{
		namespace hr = hs::resume;
		using L      = std::vector<std::string>;
		Events             ev;
		hr::HelloGate      gate;
		Host               host;
		int                answered = 0;
		hr::HelloDecision  last;
		const auto         ring   = Ring();
		const uint32       now_s  = kNow + 5;
		const auto         answer = [&](EQStreamInterface* s, const uint8* data, size_t size, uint64 now_ms) {
			++answered;
			last = gate.Check(data, size, s->GetRemoteIP(), now_ms, now_s, &ring, {}, host.Zone(), host.Char());
			const auto b = hr::EncodeHelloAnswer(last);
			if (!b.empty()) {
				auto* app = new EQApplicationPacket(OP_HailstoneResume, b.data(), b.size());
				s->FastQueuePacket(&app);
			}
			return false; // answered here; the attach (taken) is below
		};
		const uint64 t0 = kNowMs;

		{
			hr::HelloStreams streams;

			// not a resume patch: left to the caller, untouched
			auto* plain = new FakeStream(ev, "plain");
			TEST_ASSERT(!streams.Route(plain, "RoF2_zone", t0));
			TEST_ASSERT(!streams.Route(plain, "RoF2_world", t0));
			TEST_ASSERT_EQUALS(streams.Held(), 0u);
			TEST_ASSERT(ev.log.empty());
			delete plain;
			ev.log.clear();

			// no hello: held for the wait, then closed once, no answer
			auto* quiet = new FakeStream(ev, "quiet");
			TEST_ASSERT(streams.Route(quiet, "RoF2_resume", t0));
			TEST_ASSERT_EQUALS(streams.Held(), 1u);
			streams.Process(t0, answer);
			streams.Process(t0 + hr::HelloStreams::kHelloWaitMs - 1, answer);
			TEST_ASSERT_EQUALS(streams.Held(), 1u);
			TEST_ASSERT(ev.log.empty());
			streams.Process(t0 + hr::HelloStreams::kHelloWaitMs, answer);
			TEST_ASSERT_EQUALS(streams.Held(), 0u);
			TEST_ASSERT(Same(ev.log, L{"quiet close", "quiet release", "quiet delete"}));
			TEST_ASSERT_EQUALS(answered, 0);
			streams.Process(t0 + 10000, answer); // nothing held: no second close
			TEST_ASSERT_EQUALS(ev.log.size(), 3u);
			ev.log.clear();

			// a hello after another packet: one answer (accepted), the linger, then closed after the answer
			const auto hello = Hello(Token(5));
			auto*      good  = new FakeStream(ev, "good");
			good->Push(OP_ZoneEntry, Bytes(4, 0));
			good->Push(OP_HailstoneResumeRequest, hello);
			TEST_ASSERT(streams.Route(good, "RoF2_resume", t0));
			streams.Process(t0 + 10, answer);
			TEST_ASSERT_EQUALS(answered, 1);
			TEST_ASSERT(last.verdict == hr::HelloVerdict::Ready);
			TEST_ASSERT(Same(ev.log, L{"good answer"}));
			TEST_ASSERT(!ev.sent.empty() && hr::DecodeAccepted(ev.sent.back().data(), ev.sent.back().size()).has_value());
			// a second hello on the same stream is read and dropped, not answered
			good->Push(OP_HailstoneResumeRequest, Hello(Token(9)));
			streams.Process(t0 + 10 + hr::HelloStreams::kAnswerLingerMs - 1, answer);
			TEST_ASSERT_EQUALS(answered, 1);
			TEST_ASSERT(good->in.empty());
			TEST_ASSERT_EQUALS(streams.Held(), 1u);
			TEST_ASSERT(Same(ev.log, L{"good answer"}));
			streams.Process(t0 + 10 + hr::HelloStreams::kAnswerLingerMs, answer);
			TEST_ASSERT_EQUALS(streams.Held(), 0u);
			TEST_ASSERT(Same(ev.log, L{"good answer", "good close", "good release", "good delete"}));
			ev.log.clear();

			// the same hello again on a new stream: refused 6, closed after its answer
			auto* replay = new FakeStream(ev, "replay");
			replay->Push(OP_HailstoneResumeRequest, hello);
			TEST_ASSERT(streams.Route(replay, "RoF2_resume", t0 + 2000));
			streams.Process(t0 + 2000, answer);
			TEST_ASSERT_EQUALS(answered, 2);
			auto r = hr::DecodeRefused(ev.sent.back().data(), ev.sent.back().size());
			TEST_ASSERT(r && r->fields.reason == HAILSTONE_RESUME_REFUSED_SUPERSEDED);
			streams.Process(t0 + 2000 + hr::HelloStreams::kAnswerLingerMs, answer);
			TEST_ASSERT(Same(ev.log, L{"replay answer", "replay close", "replay release", "replay delete"}));
			ev.log.clear();

			// not a hello of ours (step 1): no answer, still closed after the linger
			auto* junk = new FakeStream(ev, "junk");
			junk->Push(OP_HailstoneResumeRequest, Bytes(136, 0));
			TEST_ASSERT(streams.Route(junk, "RoF2_resume", t0 + 3000));
			streams.Process(t0 + 3000, answer);
			TEST_ASSERT_EQUALS(answered, 3);
			TEST_ASSERT(last.verdict == hr::HelloVerdict::Drop);
			TEST_ASSERT(ev.log.empty());
			streams.Process(t0 + 3000 + hr::HelloStreams::kAnswerLingerMs, answer);
			TEST_ASSERT(Same(ev.log, L{"junk close", "junk release", "junk delete"}));
			ev.log.clear();

			// the far end went before its hello was read: closed at once, no answer
			auto* gone = new FakeStream(ev, "gone");
			gone->Push(OP_HailstoneResumeRequest, Hello(Token(20)));
			gone->up = false;
			TEST_ASSERT(streams.Route(gone, "RoF2_resume", t0 + 4000));
			streams.Process(t0 + 4000, answer);
			TEST_ASSERT_EQUALS(answered, 3);
			TEST_ASSERT_EQUALS(streams.Held(), 0u);
			TEST_ASSERT(Same(ev.log, L{"gone close", "gone release", "gone delete"}));
			ev.log.clear();

			// C5-4b: a stream the answer takes (attached to a Client) is let go at once, never closed or deleted here,
			// and what the client sent after its hello stays in it for the Client
			FakeStream* taken = new FakeStream(ev, "taken");
			taken->Push(OP_HailstoneResumeRequest, Hello(Token(21)));
			taken->Push(OP_ClientUpdate, Bytes(4, 7));
			int        take_calls = 0;
			const auto take       = [&](EQStreamInterface*, const uint8*, size_t, uint64) {
				++take_calls;
				return true;
			};
			TEST_ASSERT(streams.Route(taken, "RoF2_resume", t0 + 4500));
			streams.Process(t0 + 4500, take);
			TEST_ASSERT_EQUALS(take_calls, 1);
			TEST_ASSERT_EQUALS(streams.Held(), 0u);
			TEST_ASSERT_EQUALS(streams.Taken(), 1u);
			TEST_ASSERT(ev.log.empty()); // not closed, released or deleted
			TEST_ASSERT_EQUALS(taken->in.size(), 1u); // the packet after the hello is the Client's
			streams.Process(t0 + 4500 + hr::HelloStreams::kAnswerLingerMs, take);
			TEST_ASSERT(ev.log.empty());
			delete taken; // the Client's to delete
			TEST_ASSERT(Same(ev.log, L{"taken delete"}));
			ev.log.clear();

			// held at exit: deleted by the destructor, not closed
			auto* left = new FakeStream(ev, "left");
			TEST_ASSERT(streams.Route(left, "RoF2_resume", t0 + 5000));
			streams.Process(t0 + 5000, answer);
			TEST_ASSERT(ev.log.empty());
		}
		TEST_ASSERT(Same(ev.log, L{"left delete"}));
	}
};
