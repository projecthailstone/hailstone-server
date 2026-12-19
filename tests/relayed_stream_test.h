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

// RelayedStream, slice H5-5d (docs/server/zone-hosts.md 4.11): packet order both ways (with each packet's ack flag),
// the struct strategy run on the zone side (an encoder that makes two packets, a decoder skipped for the hello the
// endpoint already decoded), a full queue in either direction (the relay closes both ways, nothing dropped silently
// from an open relay), a close from the zone (after the packets queued before it), from the far end, and the zone
// side going without a close; the keepalive and the last-heard time crossing over; and two threads pushing at once
// (order and counts kept; the TSan gate runs this too).

#include "common/eq_packet.h"
#include "common/eq_stream_intf.h"
#include "common/eq_stream_proxy.h"
#include "common/net/relayed_stream.h"
#include "common/struct_strategy.h"

#include "cppunit/cpptest.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

class RelayedStreamTest : public Test::Suite {
public:
	RelayedStreamTest()
	{
		TEST_ADD(RelayedStreamTest::OrderBothWaysTest);
		TEST_ADD(RelayedStreamTest::StructStrategyTest);
		TEST_ADD(RelayedStreamTest::BroadcastTest);
		TEST_ADD(RelayedStreamTest::OutFullTest);
		TEST_ADD(RelayedStreamTest::InFullTest);
		TEST_ADD(RelayedStreamTest::ZoneCloseTest);
		TEST_ADD(RelayedStreamTest::ZoneCloseDuringDrainTest);
		TEST_ADD(RelayedStreamTest::FarEndCloseTest);
		TEST_ADD(RelayedStreamTest::ZoneGoneTest);
		TEST_ADD(RelayedStreamTest::AbandonTest);
		TEST_ADD(RelayedStreamTest::KeepaliveAndLastHeardTest);
		TEST_ADD(RelayedStreamTest::TwoThreadsTest);
	}

	// The socket stream the endpoint keeps: what the zone sends lands in `sent` (with its ack flag), what the test
	// queues in `in` is what the client sent.
	class FakeSocket : public EQStreamInterface {
	public:
		struct Sent {
			EmuOpcode         op;
			std::vector<uint8> data;
			bool              ack;
		};
		~FakeSocket() override
		{
			for (auto* p : in) {
				delete p;
			}
		}
		std::deque<EQApplicationPacket*> in;
		std::vector<Sent>                sent;
		EQStreamState                    state     = ESTABLISHED;
		int                              closes    = 0;
		uint32                           keepalive = 0;
		int64                            since_recv = -1;
		std::function<void()>            on_send; // run after each packet the endpoint hands it (once: cleared first)

		void Push(EmuOpcode op, uint8 tag) { in.push_back(new EQApplicationPacket(op, &tag, 1)); }

		void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override
		{
			EQApplicationPacket* c = p->Copy();
			FastQueuePacket(&c, ack_req);
		}
		void FastQueuePacket(EQApplicationPacket** p, bool ack_req = true) override
		{
			sent.push_back(Sent{(*p)->GetOpcode(), std::vector<uint8>((*p)->pBuffer, (*p)->pBuffer + (*p)->size), ack_req});
			delete *p;
			*p = nullptr;
			if (on_send) {
				auto fn = std::move(on_send);
				on_send = nullptr;
				fn();
			}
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
		void Close() override
		{
			++closes;
			state = DISCONNECTING;
		}
		void ReleaseFromUse() override {}
		void RemoveData() override {}
		std::string GetRemoteAddr() const override { return "10.0.0.9"; }
		uint32 GetRemoteIP() const override { return 0x0900000a; }
		uint16 GetRemotePort() const override { return 0x3412; }
		bool CheckState(EQStreamState s) override { return state == s; }
		std::string Describe() const override { return "FakeSocket"; }
		EQStreamState GetState() override { return state; }
		void SetOpcodeManager(OpcodeManager**) override {}
		OpcodeManager* GetOpcodeManager() const override { return nullptr; }
		Stats GetStats() const override { return Stats{}; }
		void ResetStats() override {}
		EQStreamManagerInterface* GetManager() const override { return nullptr; }
		void SetKeepaliveDelay(uint32 ms) override { keepalive = ms; }
		uint32 GetKeepaliveDelay() const override { return keepalive; }
		int64 MsSinceLastRecv() const override { return since_recv; }
	};

	// A struct strategy of the test's own: OP_ZoneEntry goes out as two packets (as some real encoders do), and coming
	// in its payload's first byte is set to 0xdd (so a decode shows).
	class SplitStrategy : public StructStrategy {
	public:
		SplitStrategy()
		{
			encoders[OP_ZoneEntry] = &Split;
			decoders[OP_ZoneEntry] = &Mark;
		}
		std::string Describe() const override { return "Split"; }
		const EQ::versions::ClientVersion ClientVersion() const override { return EQ::versions::ClientVersion::RoF2; }

	private:
		static void Split(EQApplicationPacket** p, std::shared_ptr<EQStreamInterface> dest, bool ack_req)
		{
			EQApplicationPacket* in = *p;
			*p                      = nullptr;
			const uint8 a = 0xa1, b = 0xb2;
			const EQApplicationPacket first(OP_ZoneEntry, &a, 1);
			dest->QueuePacket(&first, ack_req); // a copy goes
			auto* second = new EQApplicationPacket(OP_ZoneEntry, &b, 1);
			dest->FastQueuePacket(&second, ack_req);
			delete in;
		}
		static void Mark(EQApplicationPacket* p)
		{
			if (p->size > 0) {
				p->pBuffer[0] = 0xdd;
			}
		}
	};

private:
	using Channel = EQ::Net::RelayChannel;

	static std::shared_ptr<Channel> MakeChannel(size_t in_cap = Channel::kDefaultInCapacity, size_t out_cap = Channel::kDefaultOutCapacity)
	{
		return std::make_shared<Channel>(0x0900000a, 0x3412, "10.0.0.9", in_cap, out_cap);
	}

	static EQApplicationPacket* Packet(EmuOpcode op, uint8 tag) { return new EQApplicationPacket(op, &tag, 1); }
	static void Send(EQStreamInterface& s, EmuOpcode op, uint8 tag)
	{
		auto* p = Packet(op, tag);
		s.FastQueuePacket(&p);
	}

	// zone -> client in order with each packet's ack flag; client -> zone in order; the remote address reads through
	void OrderBothWaysTest()
	{
		auto  ch     = MakeChannel();
		auto  socket = std::make_shared<FakeSocket>();
		int   wakes  = 0;
		EQ::Net::RelayEnd      end(ch, socket);
		end.SetWake([&wakes] { ++wakes; });
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);

		TEST_ASSERT_EQUALS(zone.GetRemoteIP(), 0x0900000au);
		TEST_ASSERT_EQUALS(zone.GetRemotePort(), (uint16) 0x3412);
		TEST_ASSERT(zone.GetRemoteAddr() == "10.0.0.9");
		TEST_ASSERT(zone.CheckState(ESTABLISHED));
		TEST_ASSERT(zone.GetManager() != nullptr);

		for (int i = 0; i < 50; ++i) {
			auto* p = Packet(OP_ClientUpdate, static_cast<uint8>(i));
			zone.FastQueuePacket(&p, i % 3 != 0);
			TEST_ASSERT(p == nullptr);
		}
		const EQApplicationPacket kept(OP_HPUpdate, nullptr, 0);
		zone.QueuePacket(&kept); // a copy goes; the caller keeps its own
		TEST_ASSERT_EQUALS(wakes, 51);
		TEST_ASSERT(socket->sent.empty()); // nothing crosses before the endpoint's pass

		for (int i = 0; i < 20; ++i) {
			socket->Push(OP_ClientUpdate, static_cast<uint8>(100 + i));
		}
		end.Pump(1000);
		TEST_ASSERT_EQUALS(socket->sent.size(), 51u);
		for (int i = 0; i < 50; ++i) {
			TEST_ASSERT(socket->sent[i].op == OP_ClientUpdate);
			TEST_ASSERT_EQUALS(socket->sent[i].data[0], static_cast<uint8>(i));
			TEST_ASSERT_EQUALS(socket->sent[i].ack, i % 3 != 0);
		}
		TEST_ASSERT(socket->sent[50].op == OP_HPUpdate);
		for (int i = 0; i < 20; ++i) {
			auto* p = zone.PopPacket();
			TEST_ASSERT(p != nullptr);
			if (p) {
				TEST_ASSERT_EQUALS(p->pBuffer[0], static_cast<uint8>(100 + i));
				delete p;
			}
		}
		TEST_ASSERT(zone.PopPacket() == nullptr);
		TEST_ASSERT(!end.Done());
		const auto n = ch->GetCounters();
		TEST_ASSERT_EQUALS(n.out, 51u);
		TEST_ASSERT_EQUALS(n.in, 20u);
		TEST_ASSERT_EQUALS(n.refused, 0u);
	}

	// the zone side runs the encoders (one packet in, two out) and the decoders (but not on a packet the endpoint
	// already decoded: the hello)
	void BroadcastTest()
	{
		struct CountingPacket : EQApplicationPacket {
			mutable int copies = 0;
			explicit CountingPacket(EmuOpcode op) : EQApplicationPacket(op, 1) { pBuffer[0] = 37; }
			EQApplicationPacket *Copy() const override
			{
				++copies;
				return EQApplicationPacket::Copy();
			}
		};
		struct Sink : FakeSocket {
			void QueuePacket(const EQApplicationPacket *p, bool ack) override
			{
				sent.push_back(Sent{p->GetOpcode(), {p->pBuffer[0]}, ack});
			}
		};
		auto socket = std::make_shared<Sink>();
		std::shared_ptr<EQStreamInterface> inner = socket;
		SplitStrategy strategy;
		OpcodeManager *opcodes = nullptr;
		EQStreamProxy proxy(inner, &strategy, &opcodes);
		CountingPacket packet(OP_ClientUpdate);
		proxy.QueuePacket(&packet, false);
		TEST_ASSERT(packet.copies == 0);
		TEST_ASSERT(socket->sent.size() == 1 && !socket->sent[0].ack && socket->sent[0].data[0] == 37);
		packet.SetOpcode(OP_ZoneEntry);
		proxy.QueuePacket(&packet, true);
		TEST_ASSERT(packet.copies == 1 && packet.pBuffer[0] == 37);
		TEST_ASSERT(socket->sent.size() == 3 && socket->sent[1].data[0] == 0xa1 && socket->sent[2].data[0] == 0xb2);
		packet.SetOpcodeBypass(42);
		proxy.QueuePacket(&packet, true);
		TEST_ASSERT(packet.copies == 1);
		TEST_ASSERT(socket->sent.size() == 4 && socket->sent[3].ack && socket->sent[3].data[0] == 37);
	}

	void StructStrategyTest()
	{
		static const SplitStrategy strategy;
		auto                       ch     = MakeChannel();
		auto                       socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd          end(ch, socket);
		EQ::Net::RelayedStream     zone(ch, &strategy, nullptr);
		TEST_ASSERT(zone.Describe() == "Relayed Split");
		TEST_ASSERT(zone.ClientVersion() == EQ::versions::ClientVersion::RoF2);

		auto* p = Packet(OP_ZoneEntry, 0x11);
		zone.FastQueuePacket(&p);
		TEST_ASSERT(p == nullptr);
		end.Pump(1);
		TEST_ASSERT_EQUALS(socket->sent.size(), 2u);
		TEST_ASSERT_EQUALS(socket->sent[0].data[0], (uint8) 0xa1);
		TEST_ASSERT_EQUALS(socket->sent[1].data[0], (uint8) 0xb2);

		const uint8 hello_byte = 0x42;
		ch->PushIn(std::make_unique<EQApplicationPacket>(OP_ZoneEntry, &hello_byte, 1), true); // decoded already
		socket->Push(OP_ZoneEntry, 0x43);
		end.Pump(2);
		auto* first = zone.PopPacket();
		auto* second = zone.PopPacket();
		TEST_ASSERT(first && second);
		if (first && second) {
			TEST_ASSERT_EQUALS(first->pBuffer[0], (uint8) 0x42);  // not decoded twice
			TEST_ASSERT_EQUALS(second->pBuffer[0], (uint8) 0xdd); // decoded on the zone side
		}
		delete first;
		delete second;
	}

	// zone -> client past its capacity: the relay overflows; the zone sees CLOSED at once, the endpoint's next pass
	// closes the socket stream; later pushes are refused
	void OutFullTest()
	{
		auto ch     = MakeChannel(8, 4);
		auto socket = std::make_shared<FakeSocket>();
		int  wakes  = 0;
		EQ::Net::RelayEnd      end(ch, socket);
		end.SetWake([&wakes] { ++wakes; });
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
		for (int i = 0; i < 4; ++i) {
			Send(zone, OP_ClientUpdate, static_cast<uint8>(i));
		}
		TEST_ASSERT(zone.CheckState(ESTABLISHED));
		TEST_ASSERT(!ch->Overflowed());
		auto* fifth = Packet(OP_ClientUpdate, 4);
		zone.FastQueuePacket(&fifth);
		TEST_ASSERT(ch->Overflowed());
		TEST_ASSERT(zone.GetState() == CLOSED);
		TEST_ASSERT_EQUALS(wakes, 5); // the overflow wakes the endpoint too
		end.Pump(1);
		TEST_ASSERT(end.Done());
		TEST_ASSERT_EQUALS(socket->closes, 1);
		TEST_ASSERT(socket->sent.empty()); // an overflowed relay sends nothing more
		auto* late = Packet(OP_ClientUpdate, 9);
		zone.FastQueuePacket(&late);
		TEST_ASSERT(late == nullptr);
		TEST_ASSERT(ch->GetCounters().refused >= 2u);
	}

	// client -> zone past its capacity (a zone thread that stopped reading): the relay overflows and closes
	void InFullTest()
	{
		auto ch     = MakeChannel(3, 16);
		auto socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd      end(ch, socket);
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
		for (int i = 0; i < 3; ++i) {
			socket->Push(OP_ClientUpdate, i);
		}
		end.Pump(1);
		TEST_ASSERT(!end.Done());
		TEST_ASSERT_EQUALS(ch->InCount(), 3u);
		socket->Push(OP_ClientUpdate, 3);
		end.Pump(2);
		TEST_ASSERT(ch->Overflowed());
		TEST_ASSERT(end.Done());
		TEST_ASSERT_EQUALS(socket->closes, 1);
		TEST_ASSERT(zone.GetState() == CLOSED);
		TEST_ASSERT(zone.PopPacket() == nullptr); // an overflow drops what was queued: the session is over
	}

	// the zone closes: the packets it queued before go out first, then the socket stream is closed; the zone sees
	// CLOSING, then the socket's own state
	void ZoneCloseTest()
	{
		auto ch     = MakeChannel();
		auto socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd      end(ch, socket);
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
		Send(zone, OP_ClientUpdate, 1);
		Send(zone, OP_ClientUpdate, 2);
		zone.Close();
		TEST_ASSERT(zone.GetState() == CLOSING);
		Send(zone, OP_ClientUpdate, 3); // after the close: refused
		end.Pump(1);
		TEST_ASSERT_EQUALS(socket->sent.size(), 2u);
		TEST_ASSERT_EQUALS(socket->closes, 1);
		TEST_ASSERT(end.Done());
		TEST_ASSERT(zone.GetState() == DISCONNECTING);
		end.Pump(2); // done: nothing more
		TEST_ASSERT_EQUALS(socket->closes, 1);
	}

	// the zone thread pushes a last packet and closes while the endpoint drains (a camp: OP_LogoutReply, then the close):
	// the close the pass did not see before its drain waits for the next pass, so the last packet still goes out first
	void ZoneCloseDuringDrainTest()
	{
		auto ch     = MakeChannel();
		auto socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd      end(ch, socket);
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
		Send(zone, OP_ClientUpdate, 1);
		socket->on_send = [&zone] {
			// what the zone thread does between this pass's drain and its close check
			Send(zone, OP_LogoutReply, 2);
			zone.Close();
		};
		end.Pump(1);
		TEST_ASSERT_EQUALS(socket->sent.size(), 1u);
		TEST_ASSERT_EQUALS(socket->closes, 0);
		TEST_ASSERT(!end.Done());
		end.Pump(2); // the close's wake: the last packet, then the close
		TEST_ASSERT_EQUALS(socket->sent.size(), 2u);
		TEST_ASSERT(socket->sent[1].op == OP_LogoutReply);
		TEST_ASSERT_EQUALS(socket->sent[1].data[0], 2);
		TEST_ASSERT_EQUALS(socket->closes, 1);
		TEST_ASSERT(end.Done());
	}

	// the far end goes: the endpoint lets the stream go without closing it again; the zone sees it closed and its
	// later packets are refused
	void FarEndCloseTest()
	{
		auto ch     = MakeChannel();
		auto socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd      end(ch, socket);
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
		socket->Push(OP_ClientUpdate, 7); // its last packet still reaches the zone
		socket->state = CLOSED;
		end.Pump(1);
		TEST_ASSERT(end.Done());
		TEST_ASSERT_EQUALS(socket->closes, 0);
		TEST_ASSERT(!zone.CheckState(ESTABLISHED));
		TEST_ASSERT(zone.GetState() == CLOSED);
		auto* last = zone.PopPacket();
		TEST_ASSERT(last != nullptr);
		delete last;
		auto* p = Packet(OP_ClientUpdate, 1);
		zone.FastQueuePacket(&p);
		TEST_ASSERT_EQUALS(ch->OutCount(), 0u);
		TEST_ASSERT(ch->EndpointClosed());
	}

	// the zone side destroyed without a close (a zone thread that ended, a refused attach): the socket stream closes
	void AbandonTest()
	{
		auto ch = MakeChannel();
		auto socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd end(ch, socket);
		{
			EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
			zone.Abandon();
		}
		end.Pump(1);
		TEST_ASSERT(end.Done());
		TEST_ASSERT_EQUALS(socket->closes, 0);
	}

	void ZoneGoneTest()
	{
		auto ch     = MakeChannel();
		auto socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd end(ch, socket);
		{
			EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
			Send(zone, OP_ClientUpdate, 1);
		}
		TEST_ASSERT(ch->ZoneGone());
		socket->Push(OP_ClientUpdate, 2);
		end.Pump(1);
		TEST_ASSERT_EQUALS(socket->sent.size(), 1u); // what it queued before it went still goes
		TEST_ASSERT_EQUALS(socket->closes, 1);
		TEST_ASSERT(end.Done());

		// and a RelayEnd destroyed with its socket open closes it too (the endpoint stopping)
		auto ch2     = MakeChannel();
		auto socket2 = std::make_shared<FakeSocket>();
		{
			EQ::Net::RelayEnd end2(ch2, socket2);
		}
		TEST_ASSERT_EQUALS(socket2->closes, 1);
		TEST_ASSERT(ch2->EndpointClosed());
	}

	// the keepalive the zone sets reaches the socket stream at the next pass (once per change), and the zone reads how
	// long ago the client was last heard
	void KeepaliveAndLastHeardTest()
	{
		auto ch     = MakeChannel();
		auto socket = std::make_shared<FakeSocket>();
		EQ::Net::RelayEnd      end(ch, socket);
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
		TEST_ASSERT_EQUALS(zone.MsSinceLastRecv(), (int64) -1);
		zone.SetKeepaliveDelay(500);
		TEST_ASSERT_EQUALS(zone.GetKeepaliveDelay(), 500u);
		socket->since_recv = 1500;
		end.Pump(EQ::Net::RelaySteadyMs());
		TEST_ASSERT_EQUALS(socket->keepalive, 500u);
		const int64 since = zone.MsSinceLastRecv();
		TEST_ASSERT(since >= 1500 && since < 1500 + 2000);
		socket->keepalive = 0;
		end.Pump(EQ::Net::RelaySteadyMs());
		TEST_ASSERT_EQUALS(socket->keepalive, 0u); // no change, nothing applied again
	}

	// a zone thread pushing out and reading in while the endpoint thread pumps: every packet once, in order
	void TwoThreadsTest()
	{
		constexpr int kOut = 20000;
		constexpr int kIn  = 5000;
		auto          ch     = MakeChannel(kIn + 1, kOut + 1);
		auto          socket = std::make_shared<FakeSocket>();
		for (int i = 0; i < kIn; ++i) {
			uint16 v = static_cast<uint16>(i);
			socket->in.push_back(new EQApplicationPacket(OP_ClientUpdate, reinterpret_cast<uint8*>(&v), 2));
		}
		EQ::Net::RelayEnd      end(ch, socket);
		EQ::Net::RelayedStream zone(ch, nullptr, nullptr);
		std::atomic<bool>      zone_done{false};
		std::vector<uint16>    got;

		std::thread zone_thread([&] {
			for (int i = 0; i < kOut; ++i) {
				uint16 v = static_cast<uint16>(i);
				auto*  p = new EQApplicationPacket(OP_ClientUpdate, reinterpret_cast<uint8*>(&v), 2);
				zone.FastQueuePacket(&p);
				while (EQApplicationPacket* in = zone.PopPacket()) {
					uint16 w = 0;
					std::memcpy(&w, in->pBuffer, 2);
					got.push_back(w);
					delete in;
				}
			}
			while (got.size() < static_cast<size_t>(kIn)) {
				if (EQApplicationPacket* in = zone.PopPacket()) {
					uint16 w = 0;
					std::memcpy(&w, in->pBuffer, 2);
					got.push_back(w);
					delete in;
				}
				else {
					std::this_thread::yield();
				}
			}
			zone_done = true;
		});
		while (!zone_done.load() || ch->OutCount() > 0) {
			end.Pump(EQ::Net::RelaySteadyMs());
			std::this_thread::yield();
		}
		zone_thread.join();
		end.Pump(EQ::Net::RelaySteadyMs());

		TEST_ASSERT_EQUALS(socket->sent.size(), static_cast<size_t>(kOut));
		bool out_in_order = true;
		for (int i = 0; i < kOut && i < static_cast<int>(socket->sent.size()); ++i) {
			uint16 w = 0;
			std::memcpy(&w, socket->sent[i].data.data(), 2);
			out_in_order = out_in_order && w == static_cast<uint16>(i);
		}
		TEST_ASSERT(out_in_order);
		TEST_ASSERT_EQUALS(got.size(), static_cast<size_t>(kIn));
		bool in_in_order = true;
		for (size_t i = 0; i < got.size(); ++i) {
			in_in_order = in_in_order && got[i] == static_cast<uint16>(i);
		}
		TEST_ASSERT(in_in_order);
		TEST_ASSERT(!ch->Overflowed());
	}
};
