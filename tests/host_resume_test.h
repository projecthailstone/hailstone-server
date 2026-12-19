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

// The host resume endpoint's routing, slice H5-5d (docs/server/zone-hosts.md 4.11, client-resume.md 5.4 and 7.2):
// a hello for a zone the host runs becomes a relay whose zone side is handed to that zone (the hello first, then what
// the client sent after it; the zone's answer goes back out); a hello for a zone being built is answered "loading"
// and closed after the linger, never handed over later (the client has left that attempt); a hello for a zone the host
// does not run is answered "not owner"; a bad token is refused before the zone is looked at (5.4's order), a stranger
// dropped without an answer; a hand-over the zone thread refuses is answered 4, one to a zone that went 3, and the
// client's stream closed after the linger;
// the registry prefers the running entry of a restarted zone; Shutdown closes everything; TakeApart keeps an
// EQStreamProxy's inner stream and its struct strategy.

#include "common/eq_packet.h"
#include "common/eq_stream_intf.h"
#include "common/eq_stream_proxy.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_hello.h"
#include "common/hailstone/resume_host.h"
#include "common/hailstone_resume.h"
#include "common/net/relayed_stream.h"
#include "tests/relayed_stream_test.h"

#include "cppunit/cpptest.h"

#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

class HostResumeTest : public Test::Suite {
public:
	HostResumeTest()
	{
		TEST_ADD(HostResumeTest::RoutedTest);
		TEST_ADD(HostResumeTest::LoadingRefusedTest);
		TEST_ADD(HostResumeTest::NotOwnerTest);
		TEST_ADD(HostResumeTest::OrderTest);
		TEST_ADD(HostResumeTest::AttachRefusedTest);
		TEST_ADD(HostResumeTest::AttachZoneGoneTest);
		TEST_ADD(HostResumeTest::RegistryTest);
		TEST_ADD(HostResumeTest::ShutdownTest);
		TEST_ADD(HostResumeTest::TakeApartTest);
	}

private:
	using Bytes  = std::vector<uint8>;
	using Socket = RelayedStreamTest::FakeSocket;

	static constexpr uint32 kZone = 2;
	static constexpr uint16 kInst = 0;

	static hs::resume::KeyRing Ring()
	{
		hs::resume::KeyRing r;
		hs::resume::Key     k;
		k.id      = 9;
		k.created = Now() - 10;
		k.bytes.fill(0x3c);
		r.current = k;
		return r;
	}
	static uint32 Now() { return static_cast<uint32>(std::time(nullptr)); }

	static Bytes Hello(uint32 zone_id = kZone, uint16 instance_id = kInst, bool tamper = false, uint32 character = 4242)
	{
		HailstoneResumeToken t{};
		t.session      = 0x1122334455667788ULL;
		t.character_id = character;
		t.zone_id      = zone_id;
		t.instance_id  = instance_id;
		t.entity_id    = 311;
		t.generation   = 3;
		const auto ring = Ring();
		hs::resume::IssueToken(t, ring, Now(), 120);
		if (tamper) {
			t.mac[0] ^= 1;
		}
		HailstoneResumeHello h{};
		h.attempt = 1;
		std::memcpy(h.token, &t, sizeof(t));
		return hs::resume::EncodeHello(h);
	}

	static Socket* Stream(const Bytes& hello)
	{
		auto* s = new Socket();
		s->in.push_back(new EQApplicationPacket(OP_HailstoneResumeRequest, hello.data(), static_cast<uint32>(hello.size())));
		return s;
	}

	// what the zone thread got: the relayed streams handed to it
	struct Zone {
		std::vector<std::unique_ptr<EQStreamInterface>> streams;
		bool                                            refuse = false;
		hs::resume::ZoneRegistry::AttachFn Attach()
		{
			return [this](std::unique_ptr<EQStreamInterface> s) {
				if (refuse) {
					return false;
				}
				streams.push_back(std::move(s));
				return true;
			};
		}
	};

	// The relays' socket streams stay the test's (the core would delete them when a relay ends): the test reads them after
	using Kept = std::vector<std::unique_ptr<EQStreamInterface>>;
	static void KeepSockets(hs::resume::HostResumeCore& core, Kept& kept)
	{
		core.SetTakeApart([&kept](EQStreamInterface* s) {
			hs::resume::HostResumeCore::Parts p;
			kept.emplace_back(s);
			p.stream = std::shared_ptr<EQStreamInterface>(s, [](EQStreamInterface*) {});
			return p;
		});
	}

	static hs::resume::HostResumeCore::Options Options()
	{
		return hs::resume::HostResumeCore::Options{};
	}

	static bool IsRefused(const Socket& s, uint16 reason, uint16 retry_ms = 0xffff)
	{
		for (const auto& sent : s.sent) {
			if (sent.op != OP_HailstoneResume) {
				continue;
			}
			auto r = hs::resume::DecodeRefused(sent.data.data(), sent.data.size());
			if (r && r->fields.reason == reason && (retry_ms == 0xffff || r->fields.retry_ms == retry_ms)) {
				return true;
			}
		}
		return false;
	}

	// running here: the zone side gets the hello first, then what followed it; the zone's answer reaches the client
	void RoutedTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry   reg;
		Zone               z;
		const uint64       id = reg.AddLoading(kZone, kInst, "qeynos2");
		reg.SetRunning(id, z.Attach());
		Kept               kept;
		hr::HostResumeCore core(reg, Options());
		KeepSockets(core, kept);
		int                wakes = 0;
		core.SetWake([&wakes] { ++wakes; });
		const auto ring = Ring();

		const auto hello  = Hello();
		auto*      socket = Stream(hello);
		socket->Push(OP_ClientUpdate, 0x77); // the client's next packet, after the hello
		core.Add(socket, 1000);
		core.Process(1000, Now(), &ring);

		TEST_ASSERT_EQUALS(z.streams.size(), 1u);
		TEST_ASSERT_EQUALS(core.Relays(), 1u);
		TEST_ASSERT_EQUALS(core.Pending(), 0u);
		TEST_ASSERT_EQUALS(core.GetCounters().routed, 1u);
		TEST_ASSERT(socket->sent.empty()); // the endpoint answered nothing: the zone answers
		if (z.streams.empty()) {
			return;
		}
		auto& relayed = *z.streams[0];
		TEST_ASSERT_EQUALS(relayed.GetRemoteIP(), socket->GetRemoteIP());
		auto* first = relayed.PopPacket();
		TEST_ASSERT(first != nullptr);
		if (first) {
			TEST_ASSERT(first->GetOpcode() == OP_HailstoneResumeRequest);
			TEST_ASSERT_EQUALS(first->size, 136u);
			TEST_ASSERT(Bytes(first->pBuffer, first->pBuffer + first->size) == hello);
			delete first;
		}
		auto* second = relayed.PopPacket();
		TEST_ASSERT(second != nullptr && second->GetOpcode() == OP_ClientUpdate);
		delete second;

		// the zone answers (accepted, say): it goes out on the client's stream at the next pass
		HailstoneResumeAccepted a{};
		a.player_id = 311;
		const auto bytes = hr::EncodeAccepted(a);
		auto*      app   = new EQApplicationPacket(OP_HailstoneResume, bytes.data(), static_cast<uint32>(bytes.size()));
		relayed.FastQueuePacket(&app);
		TEST_ASSERT_EQUALS(wakes, 1);
		core.Process(1010, Now(), &ring);
		TEST_ASSERT_EQUALS(socket->sent.size(), 1u);
		TEST_ASSERT(!socket->sent.empty() && hr::DecodeAccepted(socket->sent[0].data.data(), socket->sent[0].data.size()));

		// the zone lets the player go: the relay ends and the client's stream is closed
		z.streams.clear();
		core.Process(1020, Now(), &ring);
		TEST_ASSERT_EQUALS(core.Relays(), 0u);
		TEST_ASSERT_EQUALS(socket->closes, 1);
	}

	// being built here: refused 4 (retry 500) and closed after the linger like any refusal. It is never handed over,
	// not even when the zone runs within the linger: the client ended that attempt on the refusal and retries on a new
	// session, so attaching the old one would raise the token's generation and get the real retry refused 6
	void LoadingRefusedTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry   reg;
		Zone               z;
		const uint64       id = reg.AddLoading(kZone, kInst, "qeynos2");
		hr::HostResumeCore core(reg, Options());
		const auto         ring = Ring();

		auto* socket = Stream(Hello());
		core.Add(socket, 1000);
		core.Process(1000, Now(), &ring);
		TEST_ASSERT(IsRefused(*socket, HAILSTONE_RESUME_REFUSED_LOADING, hr::kHelloRetryLoadingMs));
		TEST_ASSERT_EQUALS(core.GetCounters().loading, 1u);
		TEST_ASSERT_EQUALS(core.GetCounters().refused, 0u);
		TEST_ASSERT_EQUALS(core.Pending(), 1u); // the linger, so the answer can be resent

		reg.SetRunning(id, z.Attach()); // the zone runs while the refused stream still lingers
		core.Process(1500, Now(), &ring);
		TEST_ASSERT(z.streams.empty());
		TEST_ASSERT_EQUALS(core.Relays(), 0u);
		TEST_ASSERT_EQUALS(core.GetCounters().routed, 0u);
		TEST_ASSERT_EQUALS(core.Pending(), 1u);
		core.Process(1000 + hr::HelloStreams::kAnswerLingerMs, Now(), &ring);
		TEST_ASSERT_EQUALS(core.Pending(), 0u); // closed and deleted
		TEST_ASSERT(z.streams.empty());

		// the client's retry, on a new session, now reaches the running zone
		auto* retry = Stream(Hello());
		core.Add(retry, 2600);
		core.Process(2600, Now(), &ring);
		TEST_ASSERT_EQUALS(z.streams.size(), 1u);
		TEST_ASSERT_EQUALS(core.Relays(), 1u);
		z.streams.clear();
		core.Process(2610, Now(), &ring);
		TEST_ASSERT_EQUALS(core.Relays(), 0u);
	}

	// not here and not being built: refused 3 without a target (placement, H5-7, knows the owner later), closed after
	// the linger
	void NotOwnerTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry   reg;
		Zone               z;
		reg.SetRunning(reg.AddLoading(99, 0, "other"), z.Attach());
		hr::HostResumeCore core(reg, Options());
		const auto         ring = Ring();
		auto*              socket = Stream(Hello());
		core.Add(socket, 1000);
		core.Process(1000, Now(), &ring);
		TEST_ASSERT(IsRefused(*socket, HAILSTONE_RESUME_REFUSED_NOT_OWNER, 0));
		if (!socket->sent.empty()) {
			auto r = hr::DecodeRefused(socket->sent[0].data.data(), socket->sent[0].data.size());
			TEST_ASSERT(r && !r->target.has_value());
		}
		TEST_ASSERT(z.streams.empty());
		TEST_ASSERT_EQUALS(core.Pending(), 1u); // the linger, so the answer can be resent
		core.Process(1000 + hr::HelloStreams::kAnswerLingerMs, Now(), &ring);
		TEST_ASSERT_EQUALS(core.Pending(), 0u);
		TEST_ASSERT_EQUALS(core.GetCounters().refused, 1u);
	}

	// 5.4's order: a bad MAC is refused 1 even for a zone the host does not run; a stranger gets no answer; no key
	// refuses everything with 1
	void OrderTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry   reg;
		Zone               z;
		reg.SetRunning(reg.AddLoading(kZone, kInst, "qeynos2"), z.Attach());
		hr::HostResumeCore core(reg, Options());
		const auto         ring = Ring();

		auto* tampered = Stream(Hello(77, 0, true));
		core.Add(tampered, 1000);
		core.Process(1000, Now(), &ring);
		TEST_ASSERT(IsRefused(*tampered, HAILSTONE_RESUME_REFUSED_BAD_TOKEN));
		TEST_ASSERT(!IsRefused(*tampered, HAILSTONE_RESUME_REFUSED_NOT_OWNER));

		auto* stranger = Stream(Bytes(136, 0));
		core.Add(stranger, 1000);
		core.Process(1001, Now(), &ring);
		TEST_ASSERT(stranger->sent.empty());
		TEST_ASSERT_EQUALS(core.GetCounters().dropped, 1u);

		auto* no_key = Stream(Hello());
		core.Add(no_key, 1002);
		core.Process(1002, Now(), nullptr);
		TEST_ASSERT(IsRefused(*no_key, HAILSTONE_RESUME_REFUSED_BAD_TOKEN));
		TEST_ASSERT(z.streams.empty());

		// per address, as the zone counts: limit 2 a second
		auto o                 = Options();
		o.limits.per_ip_per_s  = 2;
		hr::HostResumeCore limited(reg, o);
		Socket*            s[3];
		for (int i = 0; i < 3; ++i) {
			s[i] = Stream(Hello(kZone, kInst, false, 5000 + i));
			limited.Add(s[i], 9000);
		}
		limited.Process(9000, Now(), &ring);
		TEST_ASSERT(IsRefused(*s[2], HAILSTONE_RESUME_REFUSED_RATE_LIMITED, hr::kHelloRetryIpMs));
		TEST_ASSERT_EQUALS(z.streams.size(), 2u);
	}

	// a zone thread whose inbox refuses the relay: the client is answered 4 (retry 500 ms) at once, so it retries rather
	// than waiting out its answer wait; the stream lingers for the answer's resends, then is closed
	void AttachRefusedTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry   reg;
		Zone               z;
		z.refuse = true;
		reg.SetRunning(reg.AddLoading(kZone, kInst, "qeynos2"), z.Attach());
		Kept               kept;
		hr::HostResumeCore core(reg, Options());
		KeepSockets(core, kept);
		const auto         ring   = Ring();
		auto*              socket = Stream(Hello());
		core.Add(socket, 1000);
		core.Process(1000, Now(), &ring);
		TEST_ASSERT_EQUALS(core.GetCounters().attach_refused, 1u);
		TEST_ASSERT_EQUALS(core.Relays(), 0u);
		TEST_ASSERT(IsRefused(*socket, HAILSTONE_RESUME_REFUSED_LOADING, hr::kHelloRetryLoadingMs));
		TEST_ASSERT_EQUALS(socket->sent.size(), 1u);
		TEST_ASSERT_EQUALS(core.Lingering(), 1u);
		TEST_ASSERT_EQUALS(socket->closes, 0);
		TEST_ASSERT(core.Busy());
		core.Process(1500, Now(), &ring);
		TEST_ASSERT_EQUALS(socket->closes, 0);
		core.Process(1000 + hr::HelloStreams::kAnswerLingerMs, Now(), &ring);
		TEST_ASSERT_EQUALS(core.Lingering(), 0u);
		TEST_ASSERT_EQUALS(socket->closes, 1);
		TEST_ASSERT(!core.Busy());
	}

	// the zone ends between the routing's look-up and the hand-over: answered 3 (not owner, no retry on this host) and
	// closed after the linger; the far end going first ends the linger without a close
	void AttachZoneGoneTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry   reg;
		Zone               z;
		const uint64       id = reg.AddLoading(kZone, kInst, "qeynos2");
		reg.SetRunning(id, z.Attach());
		Kept               kept;
		hr::HostResumeCore core(reg, Options());
		// the stream is taken apart between Route's look-up and Attach: the zone thread ends right there
		core.SetTakeApart([&kept, &reg, id](EQStreamInterface* s) {
			reg.Remove(id);
			hr::HostResumeCore::Parts p;
			kept.emplace_back(s);
			p.stream = std::shared_ptr<EQStreamInterface>(s, [](EQStreamInterface*) {});
			return p;
		});
		const auto ring   = Ring();
		auto*      socket = Stream(Hello());
		core.Add(socket, 1000);
		core.Process(1000, Now(), &ring);
		TEST_ASSERT(z.streams.empty());
		TEST_ASSERT_EQUALS(core.GetCounters().attach_refused, 1u);
		TEST_ASSERT(IsRefused(*socket, HAILSTONE_RESUME_REFUSED_NOT_OWNER, 0));
		TEST_ASSERT_EQUALS(core.Lingering(), 1u);
		socket->state = DISCONNECTING; // the client left after the answer
		core.Process(1100, Now(), &ring);
		TEST_ASSERT_EQUALS(core.Lingering(), 0u);
		TEST_ASSERT_EQUALS(socket->closes, 0);
	}

	// a restarted zone: the old thread's entry (loading) and the new one's (running) at once: running wins; removing
	// one leaves the other
	void RegistryTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry reg;
		reg.BackupBeat(kZone, kInst, {HAILSTONE_RESUME_ROLE_OWNER, 7000, "primary"}, 500, 1000);
		auto a = reg.Lookup(kZone, kInst, 1499);
		TEST_ASSERT(a.state == hr::HelloZone::NotOwned && a.owner && a.owner->host == "primary");
		a = reg.Lookup(kZone, kInst, 1500);
		TEST_ASSERT(a.state == hr::HelloZone::Loading && !a.owner);
		TEST_ASSERT(reg.Lookup(kZone, kInst + 1, 1500).state == hr::HelloZone::NotOwned);
		TEST_ASSERT(reg.Lookup(kZone, kInst, 91500).state == hr::HelloZone::NotOwned);
		reg.ForgetBackup(kZone, kInst);
		Zone             z;
		TEST_ASSERT(reg.Lookup(kZone, kInst).state == hr::HelloZone::NotOwned);
		const uint64 old_id = reg.AddLoading(kZone, kInst, "qeynos2");
		TEST_ASSERT(reg.Lookup(kZone, kInst).state == hr::HelloZone::Loading);
		TEST_ASSERT(reg.Lookup(kZone, 1).state == hr::HelloZone::NotOwned); // another instance
		const uint64 new_id = reg.AddLoading(kZone, kInst, "qeynos2");
		TEST_ASSERT(old_id != new_id);
		TEST_ASSERT(reg.SetRunning(new_id, z.Attach()));
		TEST_ASSERT(reg.Lookup(kZone, kInst).state == hr::HelloZone::Owned);
		TEST_ASSERT(reg.Running(kZone, kInst));
		TEST_ASSERT(reg.Attach(kZone, kInst, std::make_unique<Socket>()) == hr::ZoneRegistry::AttachResult::Taken);
		TEST_ASSERT_EQUALS(z.streams.size(), 1u);
		z.refuse = true;
		TEST_ASSERT(reg.Attach(kZone, kInst, std::make_unique<Socket>()) == hr::ZoneRegistry::AttachResult::Refused);
		reg.Remove(new_id);
		TEST_ASSERT(reg.Lookup(kZone, kInst).state == hr::HelloZone::Loading);
		TEST_ASSERT(!reg.Running(kZone, kInst));
		TEST_ASSERT(reg.Attach(kZone, kInst, std::make_unique<Socket>()) == hr::ZoneRegistry::AttachResult::NotRunning);
		reg.Remove(old_id);
		TEST_ASSERT_EQUALS(reg.Size(), 0u);
		TEST_ASSERT(!reg.SetRunning(old_id, z.Attach()));
	}

	// the endpoint stopping: a stream waiting for its hello, a refused one in its linger, one lingering after a failed
	// hand-over and a relay are all closed
	void ShutdownTest()
	{
		namespace hr = hs::resume;
		hr::ZoneRegistry reg;
		Zone             z;
		Zone             full;
		full.refuse = true;
		reg.SetRunning(reg.AddLoading(kZone, kInst, "qeynos2"), z.Attach());
		reg.AddLoading(kZone, 5, "qeynos2");
		reg.SetRunning(reg.AddLoading(kZone, 6, "qeynos2"), full.Attach());
		const auto ring             = Ring();
		Socket*    relayed_socket   = Stream(Hello());
		Socket*    loading_socket   = Stream(Hello(kZone, 5));
		Socket*    lingering_socket = Stream(Hello(kZone, 6, false, 4244));
		Kept       kept;
		{
			hr::HostResumeCore core(reg, Options());
			KeepSockets(core, kept);
			core.Add(relayed_socket, 1000);
			core.Add(loading_socket, 1000);
			core.Add(lingering_socket, 1000);
			core.Process(1000, Now(), &ring);
			TEST_ASSERT_EQUALS(core.Relays(), 1u);
			TEST_ASSERT_EQUALS(core.Lingering(), 1u);
			TEST_ASSERT(IsRefused(*loading_socket, HAILSTONE_RESUME_REFUSED_LOADING));
			TEST_ASSERT(IsRefused(*lingering_socket, HAILSTONE_RESUME_REFUSED_LOADING));
			TEST_ASSERT_EQUALS(core.Pending(), 1u); // the loading one, in its linger
			auto* waiting = new Socket();
			core.Add(waiting, 1000);
			TEST_ASSERT_EQUALS(core.Pending(), 2u);
			core.Shutdown(); // the lingering and the waiting streams are closed (and those HelloStreams owns deleted)
			TEST_ASSERT_EQUALS(core.Relays(), 0u);
			TEST_ASSERT_EQUALS(core.Lingering(), 0u);
			TEST_ASSERT_EQUALS(core.Pending(), 0u);
			TEST_ASSERT_EQUALS(relayed_socket->closes, 1);
			TEST_ASSERT_EQUALS(lingering_socket->closes, 1);
		}
		z.streams.clear();
	}

	// an EQStreamProxy is taken apart: its inner stream (the socket) and its struct strategy are kept, the proxy deleted
	void TakeApartTest()
	{
		static const RelayedStreamTest::SplitStrategy strategy;
		OpcodeManager*                                 opcodes = nullptr;
		auto                                           socket  = std::make_shared<Socket>();
		std::shared_ptr<EQStreamInterface>             inner   = socket;
		auto*                                          proxy   = new EQStreamProxy(inner, &strategy, &opcodes);
		TEST_ASSERT(inner == nullptr); // the proxy took it
		auto parts = hs::resume::HostResumeCore::TakeApart(proxy);
		TEST_ASSERT(parts.stream.get() == socket.get());
		TEST_ASSERT(parts.structs == &strategy);
		TEST_ASSERT(parts.opcodes == &opcodes);
		TEST_ASSERT(parts.version == EQ::versions::ClientVersion::RoF2);

		auto* plain  = new Socket();
		auto  parts2 = hs::resume::HostResumeCore::TakeApart(plain);
		TEST_ASSERT(parts2.stream.get() == plain);
		TEST_ASSERT(parts2.structs == nullptr);
	}
};
