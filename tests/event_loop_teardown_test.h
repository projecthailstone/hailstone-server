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

// Slice ZX: the event loop's teardown order. A zone that had a player printed "corrupted double-linked list" after
// "Proper zone shutdown complete": exit destroyed the thread's event loop (a thread_local) before worldserver, whose
// destructor then closed its timer into the freed loop. Each case runs on a thread of its own, so it has its own
// loop.

#pragma once

#include "tests/cppunit/cpptest.h"

#include "common/event/event_loop.h"
#include "common/event/timer.h"
#include "common/net/reliable_stream_connection.h"
#include "common/net/reliable_retry.h"
#include "common/net/servertalk_client_connection.h"
#include "common/net/tcp_connection.h"
#include "common/net/tcp_server.h"

#include "uv.h"

#include <chrono>
#ifdef __linux__
#include <dirent.h>
#endif
#include <functional>
#include <memory>
#include <thread>
#include <vector>

class EventLoopTeardownTest : public Test::Suite {
	typedef void (EventLoopTeardownTest::*TestFunction)(void);
public:
	EventLoopTeardownTest()
	{
		TEST_ADD(EventLoopTeardownTest::CombinedPacketTest);
		TEST_ADD(EventLoopTeardownTest::PacketSerializationTest);
		TEST_ADD(EventLoopTeardownTest::ReliableRetryWindowTest);
		TEST_ADD(EventLoopTeardownTest::ReliableSendWindowTest);
		TEST_ADD(EventLoopTeardownTest::StreamManagerClosesItsHandlesTest);
		TEST_ADD(EventLoopTeardownTest::LoopKeptForALaterCloseTest);
		TEST_ADD(EventLoopTeardownTest::EmptyLoopIsClosedTest);
#ifdef __linux__
		TEST_ADD(EventLoopTeardownTest::KeptLoopsGiveBackTheirFdsTest);
#endif
		TEST_ADD(EventLoopTeardownTest::TCPConnectionDestroyedWhileLoopRunsTest);
		TEST_ADD(EventLoopTeardownTest::ServertalkClientDestroyedWhileLoopRunsTest);
	}

private:
	void PacketSerializationTest()
	{
		EQ::Net::DynamicPacket packet;
		packet.PutSerialize(0, EQ::Net::ReliableStreamHeader{0, 3});
		packet.PutSerialize(2, EQ::Net::ReliableStreamHeader{0, 5});
		TEST_ASSERT(packet.Length() == 4);
		TEST_ASSERT(packet.GetUInt8(1) == 3 && packet.GetUInt8(3) == 5);
		packet.PutSerialize(0, EQ::Net::ReliableStreamHeader{0, 7});
		TEST_ASSERT(packet.Length() == 4);
		TEST_ASSERT(packet.GetUInt8(1) == 7 && packet.GetUInt8(3) == 5);
	}

	void CombinedPacketTest()
	{
		EQ::Net::CombinedPacket batch(EQ::Net::OP_Combined);
		std::vector<std::vector<uint8_t>> sent;
		auto send = [&](uint8_t *p, size_t n) { sent.emplace_back(p, p + n); };
		batch.Flush(send);
		TEST_ASSERT(sent.empty());
		uint8_t first[] = {7, 8};
		TEST_ASSERT(batch.TryAppend(first, 2, 512, 2));
		first[0] = 9; // the sender can immediately reuse its buffer
		TEST_ASSERT(!batch.OverLimit(3));
		TEST_ASSERT(batch.OverLimit(2));
		batch.Flush(send);
		TEST_ASSERT(sent.size() == 1 && sent[0] == std::vector<uint8_t>({7, 8}));
		TEST_ASSERT(batch.TryAppend(first, 2, 10, 2));
		TEST_ASSERT(batch.TryAppend(first, 2, 10, 2));
		TEST_ASSERT(!batch.TryAppend(first, 1, 10, 2));
		batch.Flush(send);
		const std::vector<uint8_t> combined{0, EQ::Net::OP_Combined, 2, 9, 8, 2, 9, 8};
		TEST_ASSERT(sent.size() == 2 && sent[1] == combined);
		std::vector<uint8_t> large(256, 42);
		TEST_ASSERT(!batch.TryAppend(large.data(), 256, 512, 0));
		TEST_ASSERT(batch.TryAppend(large.data(), 255, 512, 0));
		TEST_ASSERT(!batch.TryAppend(large.data(), 254, 1024, 0));
		TEST_ASSERT(batch.TryAppend(large.data(), 253, 512, 0));
		batch.Flush(send);
		TEST_ASSERT(sent.size() == 3 && sent.back().size() == 512);
		TEST_ASSERT(sent.back()[2] == 255 && sent.back()[258] == 253);
		batch.Flush(send);
		TEST_ASSERT(sent.size() == 3);
	}

	void ReliableSendWindowTest()
	{
		using namespace std::chrono_literals;
		using Time = std::chrono::steady_clock::time_point;
		struct Packet {
			int packet;
			size_t times_resent = EQ::Net::kUnsent;
			Time first_sent{}, last_sent{};
		};
		std::map<uint16_t, Packet> pending{{65534, {1}}, {65535, {2}}, {0, {3}}, {1, {4}}};
		std::vector<int> sent;
		auto send = [&](int packet) { sent.push_back(packet); };
		EQ::Net::FillWindow(pending, 2, 2, Time{}, send);
		EQ::Net::FillWindow(pending, 2, 2, Time{} + 1ms, send);
		TEST_ASSERT(sent == (std::vector<int>{1, 2}));
		auto sample = [](const auto &) {};
		TEST_ASSERT(EQ::Net::CanEnqueue(pending, 9997));
		TEST_ASSERT(!EQ::Net::CanEnqueue(pending, 9998));
		EQ::Net::AcknowledgeThrough(pending, 2, 0, sample); // queued
		EQ::Net::AcknowledgeThrough(pending, 2, 65533, sample); // stale
		EQ::Net::AcknowledgeThrough(pending, 2, 20000, sample); // outside the window
		TEST_ASSERT(pending.size() == 4);
		pending.erase(65535);
		EQ::Net::FillWindow(pending, 2, 2, Time{} + 2ms, send);
		TEST_ASSERT(sent == (std::vector<int>{1, 2, 3}));
		TEST_ASSERT(pending.at(0).last_sent == Time{} + 2ms);
		TEST_ASSERT(pending.at(0).first_sent == Time{} + 2ms);
		EQ::Net::AcknowledgeThrough(pending, 2, 65535, sample);
		TEST_ASSERT(pending.size() == 2 && pending.count(0));
		EQ::Net::FillWindow(pending, 2, 2, Time{} + 3ms, send);
		TEST_ASSERT(sent == (std::vector<int>{1, 2, 3, 4}));
		EQ::Net::AcknowledgeThrough(pending, 2, 1, sample);
		TEST_ASSERT(pending.empty());
	}

	void ReliableRetryWindowTest()
	{
		using namespace std::chrono_literals;
		using Time = std::chrono::steady_clock::time_point;
		struct Packet {
			Time first_sent, last_sent;
			int resend_delay;
			size_t times_resent = 0;
		};
		Time start{};
		std::map<uint16_t, Packet> pending{{65535, {start, start, 150}}, {0, {start + 1ms, start + 1ms, 150}}};
		int sent = 0;
		auto tick = [&](Time now) {
			int budget = 1;
			return EQ::Net::RetryWindow(pending, pending.count(1) ? 2 : 1, now, 30s, [&](Packet &p) {
				if (!budget--) {
					return false;
				}
				p.last_sent = now;
				p.resend_delay *= 2;
				++sent;
				return true;
			});
		};
		TEST_ASSERT(tick(start + 149ms) == pending.end());
		TEST_ASSERT_EQUALS(sent, 0);
		TEST_ASSERT(tick(start + 151ms) == pending.end());
		TEST_ASSERT_EQUALS(sent, 1);
		TEST_ASSERT(tick(start + 152ms) == pending.end());
		TEST_ASSERT_EQUALS(sent, 2);
		pending.erase(65535);
		TEST_ASSERT(tick(start + 451ms) == pending.end());
		TEST_ASSERT_EQUALS(sent, 2);
		TEST_ASSERT(tick(start + 452ms) == pending.end());
		TEST_ASSERT_EQUALS(sent, 3);
		pending[1] = {start + 29s, start + 29s, 150};
		TEST_ASSERT(tick(start + 30s + 1ms) == pending.find(0));
		TEST_ASSERT_EQUALS(sent, 3);
	}

	static int CountHandles(uv_loop_t* loop, bool open_only)
	{
		struct Arg { bool open_only; int n; } arg{open_only, 0};
		uv_walk(
			loop,
			[](uv_handle_t* h, void* p) {
				auto a = static_cast<Arg*>(p);
				if (!a->open_only || !uv_is_closing(h)) {
					++a->n;
				}
			},
			&arg
		);
		return arg.n;
	}

	// A free loopback TCP port (bound to port 0, read back, released)
	static int FreeTcpPort()
	{
		auto     loop = EQ::EventLoop::Get().Handle();
		uv_tcp_t probe;
		uv_tcp_init(loop, &probe);
		sockaddr_in addr;
		uv_ip4_addr("127.0.0.1", 0, &addr);
		uv_tcp_bind(&probe, reinterpret_cast<const sockaddr*>(&addr), 0);
		sockaddr_storage bound{};
		int              len = sizeof(bound);
		uv_tcp_getsockname(&probe, reinterpret_cast<sockaddr*>(&bound), &len);
		const int port = ntohs(reinterpret_cast<sockaddr_in*>(&bound)->sin_port);
		uv_close(reinterpret_cast<uv_handle_t*>(&probe), nullptr);
		uv_run(loop, UV_RUN_NOWAIT); // the probe leaves the loop before it goes out of scope
		return port;
	}

	// Runs this thread's loop until done() or ms pass; true if done() came
	static bool RunUntil(const std::function<bool()>& done, int ms)
	{
		const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (std::chrono::steady_clock::now() < end) {
			EQ::EventLoop::Get().Process();
			if (done()) {
				return true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		return done();
	}

	// A live TCP connection destroyed while its loop runs on (the world link of a zone stopping in a zone host):
	// the close callback came later and read the destroyed connection's disconnect callback, then called it. Also a
	// connection that Disconnect()ed and was destroyed before its close callback. Neither callback may run, and
	// every handle leaves the loop.
	void TCPConnectionDestroyedWhileLoopRunsTest()
	{
		bool connected = false, accepted = false, gone = false;
		int  baseline = -1, after = -1;
		int  late_disconnect_calls = 0, late_read_calls = 0;
		std::thread t([&] {
			auto loop = EQ::EventLoop::Get().Handle();
			const int port = FreeTcpPort();
			baseline = CountHandles(loop, false);
			std::vector<std::shared_ptr<EQ::Net::TCPConnection>> server_side;
			auto server = std::make_unique<EQ::Net::TCPServer>();
			server->Listen("127.0.0.1", port, false, [&](std::shared_ptr<EQ::Net::TCPConnection> c) {
				c->Start();
				server_side.push_back(c);
			});
			for (int round = 0; round < 2; round++) { // 0: destroyed while open; 1: Disconnect()ed, then destroyed
				std::shared_ptr<EQ::Net::TCPConnection> client;
				EQ::Net::TCPConnection::Connect("127.0.0.1", port, false, [&](std::shared_ptr<EQ::Net::TCPConnection> c) {
					client = c;
				});
				const size_t want = server_side.size() + 1;
				const bool ok = RunUntil([&] { return client != nullptr && server_side.size() == want; }, 3000);
				connected = (round == 0) ? ok : (connected && ok);
				if (!client) {
					return;
				}
				client->OnDisconnect([&](EQ::Net::TCPConnection*) { ++late_disconnect_calls; });
				client->OnRead([&](EQ::Net::TCPConnection*, const unsigned char*, size_t) { ++late_read_calls; });
				client->Start();
				client->Write("hello", 5); // a write possibly still queued at the close: cancelled, not crashed
				if (round == 1) {
					client->Disconnect();
				}
				client.reset();
				RunUntil([] { return false; }, 50);
			}
			accepted = server_side.size() == 2;
			server_side.clear();
			server.reset();
			gone = RunUntil([&] { return CountHandles(loop, false) == baseline; }, 2000);
			after = CountHandles(loop, false);
		});
		t.join();
		TEST_ASSERT(connected);
		TEST_ASSERT(accepted);
		TEST_ASSERT_EQUALS(0, late_disconnect_calls);
		TEST_ASSERT_EQUALS(0, late_read_calls);
		TEST_ASSERT(gone);
		TEST_ASSERT_EQUALS(baseline, after);
	}

	// A ServertalkClient (zone's world link) destroyed while its loop runs on: once with its DNS lookup still
	// pending, once connected to a server. Its pending callbacks and its connection's close must not reach the
	// destroyed client, and every handle leaves the loop.
	void ServertalkClientDestroyedWhileLoopRunsTest()
	{
		bool linked = false, gone = false;
		int  baseline = -1, after = -1;
		std::thread t([&] {
			auto loop = EQ::EventLoop::Get().Handle();
			const int port = FreeTcpPort();
			baseline = CountHandles(loop, false);
			std::vector<std::shared_ptr<EQ::Net::TCPConnection>> server_side;
			auto server = std::make_unique<EQ::Net::TCPServer>();
			server->Listen("127.0.0.1", port, false, [&](std::shared_ptr<EQ::Net::TCPConnection> c) {
				c->Start();
				server_side.push_back(c);
			});

			// destroyed at once: the lookup (and its callback capturing the client) is still pending
			{
				EQ::Net::ServertalkClient early("127.0.0.1", port, false, "Zone", "");
			}
			RunUntil([] { return false; }, 300);

			// connected, then destroyed (as WorldServer::Disconnect does)
			auto client = std::make_unique<EQ::Net::ServertalkClient>("127.0.0.1", port, false, "Zone", "");
			linked = RunUntil([&] { return client->Handle() != nullptr && !server_side.empty(); }, 3000);
			client.reset();
			RunUntil([] { return false; }, 100);

			server_side.clear();
			server.reset();
			gone = RunUntil([&] { return CountHandles(loop, false) == baseline; }, 2000);
			after = CountHandles(loop, false);
		});
		t.join();
		TEST_ASSERT(linked);
		TEST_ASSERT(gone);
		TEST_ASSERT_EQUALS(baseline, after);
	}

	// A stream manager (a zone's network) destroyed while its loop runs on, as in a zone host: its socket and timer
	// are closed, not only stopped, and leave the loop after one pass. They were members of the manager, so they
	// stayed linked into the loop's handle queue as freed memory.
	void StreamManagerClosesItsHandlesTest()
	{
		int  baseline = -1, with = -1, open_after = -1, after_pass = -1;
		std::thread t([&] {
			auto loop = EQ::EventLoop::Get().Handle();
			baseline = CountHandles(loop, false);
			{
				EQ::Net::ReliableStreamConnectionManager manager; // port 0: any free one
				with = CountHandles(loop, false);
			}
			open_after = CountHandles(loop, true);
			EQ::EventLoop::Get().Process();
			after_pass = CountHandles(loop, false);
		});
		t.join();
		TEST_ASSERT_EQUALS(baseline + 2, with);
		TEST_ASSERT_EQUALS(baseline, open_after);
		TEST_ASSERT_EQUALS(baseline, after_pass);
	}

	// An object built before the thread's loop and owning a timer on it (zone's worldserver: built first, it makes
	// the loop when it connects) is destroyed after the loop at thread exit. The loop is then kept, not freed, so
	// that late close writes into live memory.
	struct EarlyOwner {
		std::unique_ptr<EQ::Timer> timer;
	};

	static EarlyOwner& Owner()
	{
		thread_local EarlyOwner owner; // built at the first call, before the loop
		return owner;
	}

	void LoopKeptForALaterCloseTest()
	{
		const int before = EQ::EventLoop::KeptLoops();
		const int closed = EQ::EventLoop::LateClosedLoops();
		std::thread t([] {
			auto& owner = Owner();
			owner.timer = std::make_unique<EQ::Timer>(60000, true, [](EQ::Timer*) {}); // makes the loop
		});
		t.join();
		TEST_ASSERT_EQUALS(before + 1, EQ::EventLoop::KeptLoops());
#ifdef __linux__
		// the kept loop gave back its fds at the thread's very end (wave 9)
		TEST_ASSERT_EQUALS(closed + 1, EQ::EventLoop::LateClosedLoops());
#else
		TEST_ASSERT_EQUALS(closed, EQ::EventLoop::LateClosedLoops());
#endif
	}

#ifdef __linux__
	static int OpenFds()
	{
		int n = 0;
		if (DIR* d = opendir("/proc/self/fd")) {
			while (readdir(d)) {
				++n;
			}
			closedir(d);
		}
		return n;
	}

	// Wave 9 live: a zone host whose zone threads each kept their loop (an early owner's handle) lost the loop's fds
	// (epoll, eventfd, pipes) at every zone stop and aborted after a few hundred starts. A kept loop's fds are now closed
	// at the thread's end, so threads that end with a kept loop leave the process's fd count where it was.
	void KeptLoopsGiveBackTheirFdsTest()
	{
		const int fds = OpenFds();
		for (int i = 0; i < 40; ++i) {
			std::thread t([] {
				auto& owner = Owner();
				owner.timer = std::make_unique<EQ::Timer>(60000, true, [](EQ::Timer*) {});
			});
			t.join();
		}
		TEST_ASSERT(OpenFds() <= fds + 2);
	}

#endif

	// A loop with nothing left on it at thread exit is closed and freed as before.
	void EmptyLoopIsClosedTest()
	{
		const int before = EQ::EventLoop::KeptLoops();
		std::thread t([] {
			{
				EQ::Timer timer(60000, true, [](EQ::Timer*) {});
			}
			EQ::EventLoop::Get().Process(); // the closed timer leaves the loop
		});
		t.join();
		TEST_ASSERT_EQUALS(before, EQ::EventLoop::KeptLoops());
	}
};
