#pragma once

// The servertalk hello (docs/server/hot-patch-ops.md 4.2, slice D5-2a, common/hs_peer_hello.h): the window check
// (in range, out of range both ways, the negotiated version), the hello's encoding, HS_SERVERTALK_WINDOW, the gate
// (no message handled before the hello, a release without one refused, a stock peer on an Optional link, the
// timeout), and the same over real loopback connections: a ServertalkClient and a ServertalkServer of this build link
// up and exchange messages, and a raw peer that skips the hello or sends an out-of-range one is refused and closed
// with none of its messages handled and the connection never handed to the program. The Optional policy end to end
// (a stock peer served without a hello on either side, an out-of-range hello still refused), a peer that hangs up
// while the server waits for its hello, and a refused client's back-off. The hello's frozen wire form. The connection
// lifetimes TSan caught (D5-2aF): connections and clients destroyed while libuv still holds callbacks for them.

#include "common/event/event_loop.h"
#include "common/hs_control_protocol.h"
#include "common/hs_peer_hello.h"
#include "common/net/servertalk_client_connection.h"
#include "common/net/servertalk_server.h"
#include "common/net/tcp_connection.h"
#include "common/net/tcp_server.h"
#include "common/servertalk.h"
#include "cppunit/cpptest.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

class ServertalkHelloTest : public Test::Suite {
public:
	ServertalkHelloTest()
	{
		TEST_ADD(ServertalkHelloTest::WindowTest);
		TEST_ADD(ServertalkHelloTest::ParseWindowTest);
		TEST_ADD(ServertalkHelloTest::EnvWindowTest);
		TEST_ADD(ServertalkHelloTest::EncodeDecodeTest);
		TEST_ADD(ServertalkHelloTest::GateInRangeTest);
		TEST_ADD(ServertalkHelloTest::GateOutOfRangeTest);
		TEST_ADD(ServertalkHelloTest::GateNoHelloTest);
		TEST_ADD(ServertalkHelloTest::GateOptionalTest);
		TEST_ADD(ServertalkHelloTest::GateTimeoutTest);
#ifndef _WIN32
		TEST_ADD(ServertalkHelloTest::LoopbackLinkTest);
		TEST_ADD(ServertalkHelloTest::LoopbackOldPeerTest);
		TEST_ADD(ServertalkHelloTest::LoopbackOutOfRangeTest);
		TEST_ADD(ServertalkHelloTest::LoopbackRawHelloTest);
		TEST_ADD(ServertalkHelloTest::LoopbackOptionalStockPeerTest);
		TEST_ADD(ServertalkHelloTest::LoopbackOptionalOutOfRangeTest);
		TEST_ADD(ServertalkHelloTest::LoopbackOptionalClientTest);
		TEST_ADD(ServertalkHelloTest::LoopbackWaitingDisconnectTest);
		TEST_ADD(ServertalkHelloTest::LoopbackClientRefusedBackoffTest);
		TEST_ADD(ServertalkHelloTest::ConnectionLifetimeTest);
#endif
	}

private:
	using W    = hs::peer::Window;
	using Gate = hs::peer::HelloGate;
	using A    = hs::peer::HelloGate::Action;

	static std::string HelloBytes(int servertalk, int min_peer)
	{
		hs::peer::Hello h;
		h.servertalk = servertalk;
		h.min_peer   = min_peer;
		h.build      = "0123456789ab";
		h.role       = "Zone";
		h.identity   = "Zone";
		return hs::peer::EncodeHello(h);
	}

	void WindowTest()
	{
		// the same window
		auto c = hs::peer::CheckWindow(W{1, 1}, W{1, 1});
		TEST_ASSERT(c.ok);
		TEST_ASSERT_EQUALS(c.negotiated, 1);
		// release N (2, min 1) beside N-1 (1, min 1): both ends agree, and speak 1
		c = hs::peer::CheckWindow(W{2, 1}, W{1, 1});
		TEST_ASSERT(c.ok);
		TEST_ASSERT_EQUALS(c.negotiated, 1);
		c = hs::peer::CheckWindow(W{1, 1}, W{2, 1});
		TEST_ASSERT(c.ok);
		TEST_ASSERT_EQUALS(c.negotiated, 1);
		// the peer is too old for us
		c = hs::peer::CheckWindow(W{3, 2}, W{1, 1});
		TEST_ASSERT(!c.ok);
		TEST_ASSERT(c.reason.find("need at least 2") != std::string::npos);
		// we are too old for the peer: the other direction, same answer from both ends
		c = hs::peer::CheckWindow(W{1, 1}, W{3, 2});
		TEST_ASSERT(!c.ok);
		TEST_ASSERT(c.reason.find("needs servertalk 2 or newer") != std::string::npos);
		// overlap on one version only
		c = hs::peer::CheckWindow(W{5, 3}, W{3, 1});
		TEST_ASSERT(c.ok);
		TEST_ASSERT_EQUALS(c.negotiated, 3);
		// a release before D5-2a counts as servertalk 0: never in any window
		c = hs::peer::CheckWindow(hs::peer::BuiltWindow(), W{0, 0});
		TEST_ASSERT(!c.ok);
		TEST_ASSERT_EQUALS(hs::peer::BuiltWindow().servertalk, SERVERTALK_VERSION);
		TEST_ASSERT_EQUALS(hs::peer::BuiltWindow().min_peer, SERVERTALK_MIN_PEER);
		TEST_ASSERT_EQUALS(ServerOP_HsPeerHello, 0x47B4);
	}

	void ParseWindowTest()
	{
		W w;
		TEST_ASSERT(hs::peer::ParseWindow("3:2", w));
		TEST_ASSERT_EQUALS(w.servertalk, 3);
		TEST_ASSERT_EQUALS(w.min_peer, 2);
		TEST_ASSERT(hs::peer::ParseWindow("1:1", w));
		TEST_ASSERT(!hs::peer::ParseWindow("2:3", w)); // min above version
		TEST_ASSERT(!hs::peer::ParseWindow("1:0", w)); // min 0 would admit releases without the hello
		TEST_ASSERT(!hs::peer::ParseWindow("1", w));
		TEST_ASSERT(!hs::peer::ParseWindow("a:1", w));
		TEST_ASSERT(!hs::peer::ParseWindow("2:1x", w));
		TEST_ASSERT(!hs::peer::ParseWindow("70000:1", w));
		TEST_ASSERT(!hs::peer::ParseWindow("", w));
	}

	void EnvWindowTest()
	{
		std::string note;
		auto set_window = [](const char* value) {
#ifdef _WIN32
			_putenv_s(hs::peer::kWindowEnv, value);
#else
			if (*value) setenv(hs::peer::kWindowEnv, value, 1);
			else unsetenv(hs::peer::kWindowEnv);
#endif
		};
		set_window("");
		auto w = hs::peer::LocalWindow(&note);
		TEST_ASSERT(note.empty());
		TEST_ASSERT_EQUALS(w.servertalk, SERVERTALK_VERSION);

		set_window("4:3");
		w = hs::peer::LocalWindow(&note);
		TEST_ASSERT_EQUALS(w.servertalk, 4);
		TEST_ASSERT_EQUALS(w.min_peer, 3);
		TEST_ASSERT(note.find("[3,4]") != std::string::npos);
		auto h = hs::peer::LocalHello("UCS");
		TEST_ASSERT_EQUALS(h.servertalk, 4);
		TEST_ASSERT_EQUALS(h.identity, std::string("UCS"));

		note.clear();
		set_window("nonsense");
		w = hs::peer::LocalWindow(&note);
		TEST_ASSERT_EQUALS(w.servertalk, SERVERTALK_VERSION);
		TEST_ASSERT(note.find("not <servertalk>:<min_peer>") != std::string::npos);
		set_window("");
	}

	void EncodeDecodeTest()
	{
		const auto bytes = HelloBytes(3, 2);
		// a THSC envelope (the magic management.md's link uses)
		TEST_ASSERT(bytes.size() > hs::control::protocol::kHeaderSize);
		TEST_ASSERT_EQUALS(bytes.substr(0, 4), std::string("THSC")); // 0x43534854 little-endian
		hs::peer::Hello h;
		std::string     error;
		TEST_ASSERT(hs::peer::DecodeHello(bytes.data(), bytes.size(), h, error));
		TEST_ASSERT_EQUALS(h.servertalk, 3);
		TEST_ASSERT_EQUALS(h.min_peer, 2);
		TEST_ASSERT_EQUALS(h.build, std::string("0123456789ab"));
		TEST_ASSERT_EQUALS(h.role, std::string("Zone"));

		// not a hello: another op, a missing number, an invalid window, garbage
		hs::control::protocol::Envelope e;
		std::string                     out;
		e.json = R"({"op":"hello","servertalk":1,"min_peer":1})";
		hs::control::protocol::Encode(e, out);
		TEST_ASSERT(!hs::peer::DecodeHello(out.data(), out.size(), h, error));
		e.json = R"({"op":"peer.hello","servertalk":1})";
		hs::control::protocol::Encode(e, out);
		TEST_ASSERT(!hs::peer::DecodeHello(out.data(), out.size(), h, error));
		TEST_ASSERT(error.find("min_peer") != std::string::npos);
		e.json = R"({"op":"peer.hello","servertalk":1,"min_peer":2})";
		hs::control::protocol::Encode(e, out);
		TEST_ASSERT(!hs::peer::DecodeHello(out.data(), out.size(), h, error));
		e.json = R"({"op":"peer.hello","servertalk":"1","min_peer":1})";
		hs::control::protocol::Encode(e, out);
		TEST_ASSERT(!hs::peer::DecodeHello(out.data(), out.size(), h, error));
		TEST_ASSERT(!hs::peer::DecodeHello("abc", 3, h, error));

		// the wire form is frozen at THSC format 1 (hs_peer_hello.h kHelloFormat), and a hello whose header says a
		// later format still reads: a THSC format bump for hs-control must not break the version window
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(bytes[4])), 1);
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(bytes[5])), 0);
		auto later = bytes;
		later[4]   = 7;
		TEST_ASSERT(hs::peer::DecodeHello(later.data(), later.size(), h, error));
		TEST_ASSERT_EQUALS(h.servertalk, 3);
		later[4] = 0; // format 0 never existed
		TEST_ASSERT(!hs::peer::DecodeHello(later.data(), later.size(), h, error));
		auto bad_magic = bytes;
		bad_magic[0]   = 'X';
		TEST_ASSERT(!hs::peer::DecodeHello(bad_magic.data(), bad_magic.size(), h, error));
		TEST_ASSERT(error.find("magic") != std::string::npos);
		TEST_ASSERT(!hs::peer::DecodeHello(bytes.data(), bytes.size() - 1, h, error)); // the length disagrees
		// extra fields from a later release are ignored
		e.json = R"({"op":"peer.hello","servertalk":2,"min_peer":1,"build":"x","later":true})";
		hs::control::protocol::Encode(e, out);
		TEST_ASSERT(hs::peer::DecodeHello(out.data(), out.size(), h, error));
		TEST_ASSERT_EQUALS(h.servertalk, 2);
	}

	void GateInRangeTest()
	{
		Gate g(hs::peer::Policy::Required, W{2, 1});
		TEST_ASSERT(g.Waiting());
		auto hello = HelloBytes(1, 1);
		TEST_ASSERT(g.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Accepted);
		TEST_ASSERT(g.GetState() == Gate::State::Accepted);
		TEST_ASSERT_EQUALS(g.Negotiated(), 1);
		TEST_ASSERT_EQUALS(g.Peer().build, std::string("0123456789ab"));
		// then every message goes through
		TEST_ASSERT(g.OnMessage(ServerOP_KeepAlive, "x", 1) == A::Deliver);
		TEST_ASSERT(g.OnMessage(ServerOP_ZoneShutdown, "x", 1) == A::Deliver);
		// a second hello changes nothing, even an out-of-range one
		auto bad = HelloBytes(9, 9);
		TEST_ASSERT(g.OnMessage(ServerOP_HsPeerHello, bad.data(), bad.size()) == A::Drop);
		TEST_ASSERT(g.GetState() == Gate::State::Accepted);
		// the timeout after the hello does nothing
		TEST_ASSERT(g.OnTimeout() == A::Drop);
		TEST_ASSERT(g.GetState() == Gate::State::Accepted);
	}

	void GateOutOfRangeTest()
	{
		// the peer is too new for us
		Gate g(hs::peer::Policy::Required, W{1, 1});
		auto hello = HelloBytes(3, 2);
		TEST_ASSERT(g.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Refuse);
		TEST_ASSERT(g.Refused());
		TEST_ASSERT(g.Reason().find("needs servertalk 2 or newer") != std::string::npos);
		TEST_ASSERT_EQUALS(g.Peer().build, std::string("0123456789ab")); // logged with the refusal
		// nothing after a refusal is handled
		TEST_ASSERT(g.OnMessage(ServerOP_KeepAlive, "x", 1) == A::Drop);
		TEST_ASSERT(g.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Drop);

		// the peer is too old for us: the other direction
		Gate g2(hs::peer::Policy::Required, W{3, 2});
		hello = HelloBytes(1, 1);
		TEST_ASSERT(g2.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Refuse);
		TEST_ASSERT(g2.Reason().find("need at least 2") != std::string::npos);

		// an unreadable hello is refused too, even on an Optional link
		Gate g3(hs::peer::Policy::Optional, W{1, 1});
		TEST_ASSERT(g3.OnMessage(ServerOP_HsPeerHello, "junk", 4) == A::Refuse);
		TEST_ASSERT(g3.Reason().find("does not read") != std::string::npos);
		// and an out-of-range one on an Optional link
		Gate g4(hs::peer::Policy::Optional, W{1, 1});
		hello = HelloBytes(3, 2);
		TEST_ASSERT(g4.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Refuse);
	}

	void GateNoHelloTest()
	{
		// a release before D5-2a: its first message is not a hello
		Gate g(hs::peer::Policy::Required, W{1, 1});
		TEST_ASSERT(g.OnMessage(ServerOP_KeepAlive, "x", 1) == A::Refuse);
		TEST_ASSERT(g.Reason().find("before its hello") != std::string::npos);
		TEST_ASSERT(g.Reason().find("servertalk 0") != std::string::npos);
		TEST_ASSERT(g.Reason().find("0x0001") != std::string::npos); // the opcode it sent
		// its hello, should one follow, is not looked at
		auto hello = HelloBytes(1, 1);
		TEST_ASSERT(g.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Drop);
		TEST_ASSERT(g.Refused());
	}

	void GateOptionalTest()
	{
		// a stock EQEmu peer on an Optional link: no hello, no version, messages go through
		Gate g(hs::peer::Policy::Optional, W{1, 1});
		TEST_ASSERT(g.OnMessage(ServerOP_LSInfo, "x", 1) == A::Deliver);
		TEST_ASSERT(g.GetState() == Gate::State::StockPeer);
		TEST_ASSERT_EQUALS(g.Negotiated(), 0);
		TEST_ASSERT(g.OnMessage(ServerOP_LSStatus, "x", 1) == A::Deliver);
		// a late hello is not looked at
		auto hello = HelloBytes(9, 9);
		TEST_ASSERT(g.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Drop);
		TEST_ASSERT(g.GetState() == Gate::State::StockPeer);
		TEST_ASSERT(g.OnTimeout() == A::Drop);

		// a Hailstorm peer on an Optional link: checked like any other
		Gate g2(hs::peer::Policy::Optional, W{1, 1});
		hello = HelloBytes(1, 1);
		TEST_ASSERT(g2.OnMessage(ServerOP_HsPeerHello, hello.data(), hello.size()) == A::Accepted);
		TEST_ASSERT_EQUALS(g2.Negotiated(), 1);
	}

	void GateTimeoutTest()
	{
		Gate g(hs::peer::Policy::Required, W{1, 1});
		TEST_ASSERT(g.OnTimeout() == A::Refuse);
		TEST_ASSERT(g.Reason().find("no hello within") != std::string::npos);
		Gate g2(hs::peer::Policy::Optional, W{1, 1});
		TEST_ASSERT(g2.OnTimeout() == A::Drop);
		TEST_ASSERT(g2.Waiting());
		// Reset starts over
		g.Reset(hs::peer::Policy::Required, W{1, 1});
		TEST_ASSERT(g.Waiting());
		TEST_ASSERT(g.Reason().empty());
	}

#ifndef _WIN32
	static constexpr const char* kKey = "servertalk-hello-test-key";

	// a free TCP port for the loopback tests (ServertalkServer::Listen does not report a failed bind)
	static int FreePort()
	{
		std::mt19937 rng{std::random_device{}()};
		for (int i = 0; i < 50; ++i) {
			const int port = 42000 + static_cast<int>(rng() % 2000);
			int       fd   = socket(AF_INET, SOCK_STREAM, 0);
			if (fd < 0) {
				return 0;
			}
			sockaddr_in a{};
			a.sin_family      = AF_INET;
			a.sin_port        = htons(static_cast<uint16_t>(port));
			a.sin_addr.s_addr = htonl(INADDR_ANY);
			const bool ok     = bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
			close(fd);
			if (ok) {
				return port;
			}
		}
		return 0;
	}

	// runs the event loop until `done` or `ms` pass; returns done()
	static bool Pump(const std::function<bool()>& done, int ms)
	{
		const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (std::chrono::steady_clock::now() < until) {
			EQ::EventLoop::Get().Process();
			if (done && done()) {
				return true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		return done ? done() : false;
	}

	struct Server {
		std::unique_ptr<EQ::Net::ServertalkServer>                     server;
		std::vector<std::shared_ptr<EQ::Net::ServertalkServerConnection>> identified;
		std::vector<uint16_t>                                          handled;
		int                                                            removed = 0;

		explicit Server(int port, hs::peer::Policy policy = hs::peer::Policy::Required)
		{
			server = std::make_unique<EQ::Net::ServertalkServer>();
			EQ::Net::ServertalkServerOptions o;
			o.port         = port;
			o.credentials  = kKey;
			o.hello_policy = policy;
			server->Listen(o);
			server->OnConnectionIdentified("Zone", [this](std::shared_ptr<EQ::Net::ServertalkServerConnection> c) {
				identified.push_back(c);
				c->OnMessage([this](uint16_t op, EQ::Net::Packet&) { handled.push_back(op); });
			});
			server->OnConnectionRemoved("Zone", [this](std::shared_ptr<EQ::Net::ServertalkServerConnection>) {
				removed++;
			});
		}
	};

	// a peer that writes servertalk frames by hand, like a release that has no hello
	struct RawPeer {
		std::shared_ptr<EQ::Net::TCPConnection> conn;
		std::string                             received;
		bool                                    connected = false;
		bool                                    closed    = false;

		void Connect(int port)
		{
			EQ::Net::TCPConnection::Connect("127.0.0.1", port, false, [this](std::shared_ptr<EQ::Net::TCPConnection> c) {
				if (!c) {
					closed = true;
					return;
				}
				Attach(c);
			});
		}

		// the accepting end of a raw server (a stock EQEmu program, or a release without the hello)
		void Attach(std::shared_ptr<EQ::Net::TCPConnection> c)
		{
			conn = c;
			conn->OnRead([this](EQ::Net::TCPConnection*, const unsigned char* d, size_t n) {
				received.append(reinterpret_cast<const char*>(d), n);
			});
			conn->OnDisconnect([this](EQ::Net::TCPConnection*) { closed = true; });
			conn->Start();
			connected = true;
		}

		// the opcodes of the servertalk messages received so far (other frames, such as a handshake, skipped)
		std::vector<uint16_t> Opcodes() const
		{
			std::vector<uint16_t> out;
			size_t                at = 0;
			while (received.size() >= at + 5) {
				uint32_t len = 0;
				memcpy(&len, &received[at], 4);
				if (received.size() < at + 5 + len) {
					break;
				}
				if (received[at + 4] == EQ::Net::ServertalkMessage && len >= 6) {
					uint16_t op = 0;
					memcpy(&op, &received[at + 5 + 4], 2);
					out.push_back(op);
				}
				at += 5 + len;
			}
			return out;
		}

		void Frame(uint8_t type, const std::string& payload)
		{
			std::string f(5, '\0');
			const auto  len = static_cast<uint32_t>(payload.size());
			memcpy(&f[0], &len, 4);
			f[4] = static_cast<char>(type);
			f += payload;
			conn->Write(f.data(), f.size());
		}

		void Handshake() { Frame(EQ::Net::ServertalkClientDowngradeSecurityHandshake, std::string("Zone") + '\0' + kKey + '\0'); }

		void Message(uint16_t opcode, const std::string& body)
		{
			std::string m(6, '\0');
			const auto  len = static_cast<uint32_t>(body.size());
			memcpy(&m[0], &len, 4);
			memcpy(&m[4], &opcode, 2);
			Frame(EQ::Net::ServertalkMessage, m + body);
		}

		// the first servertalk message the server sent us: its opcode, or 0
		uint16_t FirstOpcode() const
		{
			if (received.size() < 5 + 6) {
				return 0;
			}
			uint16_t op = 0;
			memcpy(&op, &received[5 + 4], 2);
			return received[4] == EQ::Net::ServertalkMessage ? op : 0;
		}
	};

	void LoopbackLinkTest()
	{
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		Server srv(port);

		auto client    = std::make_unique<EQ::Net::ServertalkClient>("127.0.0.1", port, false, "Zone", kKey);
		int  connected = 0;
		std::vector<uint16_t> client_handled;
		client->OnConnect([&](EQ::Net::ServertalkClient* c) {
			if (c) {
				connected++;
			}
		});
		client->OnMessage([&](uint16_t op, EQ::Net::Packet&) { client_handled.push_back(op); });

		TEST_ASSERT(Pump([&] { return connected == 1 && srv.identified.size() == 1; }, 3000));
		TEST_ASSERT(client->PeerHello().GetState() == Gate::State::Accepted);
		TEST_ASSERT_EQUALS(client->PeerHello().Negotiated(), SERVERTALK_VERSION);
		TEST_ASSERT(srv.identified[0]->PeerHello().GetState() == Gate::State::Accepted);
		TEST_ASSERT_EQUALS(srv.identified[0]->PeerHello().Peer().identity, std::string("Zone"));

		// messages both ways; the hellos themselves never reach the program
		EQ::Net::DynamicPacket p;
		p.PutUInt32(0, 7);
		client->Send(ServerOP_ZoneShutdown, p);
		EQ::Net::DynamicPacket q;
		q.PutUInt32(0, 8);
		srv.identified[0]->Send(ServerOP_ZoneBootup, q);
		TEST_ASSERT(Pump([&] { return srv.handled.size() == 1 && client_handled.size() == 1; }, 3000));
		TEST_ASSERT_EQUALS(srv.handled[0], ServerOP_ZoneShutdown);
		TEST_ASSERT_EQUALS(client_handled[0], ServerOP_ZoneBootup);

		// close cleanly: the client's link first, then the objects
		client->Handle()->Disconnect();
		Pump([&] { return srv.removed == 1 && !client->Handle(); }, 3000);
		client.reset();
		Pump(nullptr, 20);
	}

	void LoopbackOldPeerTest()
	{
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		Server  srv(port);
		RawPeer old;
		old.Connect(port);
		TEST_ASSERT(Pump([&] { return old.connected; }, 3000));
		old.Handshake();
		old.Message(ServerOP_ZoneShutdown, "abcd"); // what a release before D5-2a sends first
		old.Message(ServerOP_ZoneBootup, "efgh");

		TEST_ASSERT(Pump([&] { return old.closed; }, 3000)); // refused and closed
		TEST_ASSERT(srv.identified.empty());                 // never handed to the program
		TEST_ASSERT(srv.handled.empty());
		TEST_ASSERT_EQUALS(old.FirstOpcode(), ServerOP_HsPeerHello); // the server's hello came first
		Pump(nullptr, 20);
	}

	void LoopbackOutOfRangeTest()
	{
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		Server  srv(port);
		RawPeer peer;
		peer.Connect(port);
		TEST_ASSERT(Pump([&] { return peer.connected; }, 3000));
		peer.Handshake();
		peer.Message(ServerOP_HsPeerHello, HelloBytes(SERVERTALK_VERSION + 2, SERVERTALK_VERSION + 1)); // too new
		peer.Message(ServerOP_ZoneShutdown, "abcd");

		TEST_ASSERT(Pump([&] { return peer.closed; }, 3000));
		TEST_ASSERT(srv.identified.empty());
		TEST_ASSERT(srv.handled.empty());
		Pump(nullptr, 20);
	}

	void LoopbackRawHelloTest()
	{
		// a peer of another release whose window overlaps ours: accepted, its messages handled
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		Server  srv(port);
		RawPeer peer;
		peer.Connect(port);
		TEST_ASSERT(Pump([&] { return peer.connected; }, 3000));
		peer.Handshake();
		peer.Message(ServerOP_HsPeerHello, HelloBytes(SERVERTALK_VERSION + 1, SERVERTALK_MIN_PEER));
		peer.Message(ServerOP_ZoneShutdown, "abcd");

		TEST_ASSERT(Pump([&] { return srv.handled.size() == 1; }, 3000));
		TEST_ASSERT_EQUALS(srv.identified.size(), (size_t) 1);
		TEST_ASSERT_EQUALS(srv.identified[0]->PeerHello().Negotiated(), SERVERTALK_VERSION);
		TEST_ASSERT(!peer.closed);
		peer.conn->Disconnect();
		Pump([&] { return srv.removed == 1; }, 3000);
		TEST_ASSERT_EQUALS(srv.removed, 1);
	}

	// a raw TCP listener: every accepted connection becomes a RawPeer
	struct RawServer {
		EQ::Net::TCPServer                    tcp;
		std::vector<std::unique_ptr<RawPeer>> peers;

		explicit RawServer(int port)
		{
			tcp.Listen("127.0.0.1", port, false, [this](std::shared_ptr<EQ::Net::TCPConnection> c) {
				peers.push_back(std::make_unique<RawPeer>());
				peers.back()->Attach(c);
			});
		}
	};

	void LoopbackOptionalStockPeerTest()
	{
		// an Optional listener (the loginserver's): a stock EQEmu world sends no hello and is served as today
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		Server  srv(port, hs::peer::Policy::Optional);
		RawPeer stock;
		stock.Connect(port);
		TEST_ASSERT(Pump([&] { return stock.connected; }, 3000));
		stock.Handshake();
		TEST_ASSERT(Pump([&] { return srv.identified.size() == 1; }, 3000)); // handed over at the handshake
		stock.Message(ServerOP_ZoneShutdown, "abcd");
		stock.Message(ServerOP_ZoneBootup, "efgh");

		TEST_ASSERT(Pump([&] { return srv.handled.size() == 2; }, 3000));
		TEST_ASSERT_EQUALS(srv.handled[0], ServerOP_ZoneShutdown);
		TEST_ASSERT(srv.identified[0]->PeerHello().GetState() == Gate::State::StockPeer);
		TEST_ASSERT_EQUALS(srv.identified[0]->PeerHello().Negotiated(), 0);
		TEST_ASSERT(!stock.closed);
		TEST_ASSERT_EQUALS(stock.FirstOpcode(), ServerOP_HsPeerHello); // ours went out; a stock world ignores it
		stock.conn->Disconnect();
		TEST_ASSERT(Pump([&] { return srv.removed == 1; }, 3000));
	}

	void LoopbackOptionalOutOfRangeTest()
	{
		// on an Optional listener a hello, when sent, is still checked: an out-of-range one is refused and closed
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		Server  srv(port, hs::peer::Policy::Optional);
		RawPeer peer;
		peer.Connect(port);
		TEST_ASSERT(Pump([&] { return peer.connected; }, 3000));
		peer.Handshake();
		peer.Message(ServerOP_HsPeerHello, HelloBytes(SERVERTALK_VERSION + 2, SERVERTALK_VERSION + 1));
		peer.Message(ServerOP_ZoneShutdown, "abcd");

		TEST_ASSERT(Pump([&] { return peer.closed; }, 3000));
		TEST_ASSERT(srv.handled.empty());
		TEST_ASSERT(Pump([&] { return srv.removed == 1; }, 3000)); // it was handed over at the handshake
		TEST_ASSERT(srv.identified[0]->PeerHello().Refused());
	}

	void LoopbackOptionalClientTest()
	{
		// world's link to a stock loginserver: an Optional client connects at once, and the server's messages are
		// handled though it never sends a hello
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		RawServer stock(port);

		auto client    = std::make_unique<EQ::Net::ServertalkClient>("127.0.0.1", port, false, "World", "");
		int  connected = 0;
		std::vector<uint16_t> client_handled;
		client->SetPeerHelloPolicy(hs::peer::Policy::Optional);
		client->OnConnect([&](EQ::Net::ServertalkClient* c) {
			if (c) {
				connected++;
			}
		});
		client->OnMessage([&](uint16_t op, EQ::Net::Packet&) { client_handled.push_back(op); });

		TEST_ASSERT(Pump([&] { return connected == 1 && stock.peers.size() == 1; }, 3000));
		TEST_ASSERT(client->PeerHello().Waiting());
		// the client's hello reached the server (a stock one ignores an unknown opcode)
		TEST_ASSERT(Pump([&] { return !stock.peers[0]->Opcodes().empty(); }, 3000));
		TEST_ASSERT_EQUALS(stock.peers[0]->Opcodes()[0], ServerOP_HsPeerHello);

		stock.peers[0]->Message(ServerOP_LSRemoteAddr, "1.2.3.4");
		stock.peers[0]->Message(ServerOP_LSAccountUpdate, "xyz");
		TEST_ASSERT(Pump([&] { return client_handled.size() == 2; }, 3000));
		TEST_ASSERT_EQUALS(client_handled[0], ServerOP_LSRemoteAddr);
		TEST_ASSERT(client->PeerHello().GetState() == Gate::State::StockPeer);
		TEST_ASSERT_EQUALS(connected, 1);
		TEST_ASSERT(!stock.peers[0]->closed);

		stock.peers[0]->conn->Disconnect();
		Pump([&] { return !client->Handle(); }, 3000);
		client.reset();
		Pump(nullptr, 20);
	}

	void LoopbackWaitingDisconnectTest()
	{
		// a peer that hangs up while the server waits for its hello: it has an identifier but was never identified,
		// and the server must forget it (ServertalkServer::ConnectionDisconnected)
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		Server  srv(port);
		RawPeer peer;
		peer.Connect(port);
		TEST_ASSERT(Pump([&] { return peer.connected; }, 3000));
		peer.Handshake();
		TEST_ASSERT(Pump([&] { return peer.FirstOpcode() == ServerOP_HsPeerHello; }, 3000)); // the handshake is in
		TEST_ASSERT_EQUALS(srv.server->PendingConnectionCount(), (size_t) 1);

		peer.conn->Disconnect();
		TEST_ASSERT(Pump([&] { return srv.server->PendingConnectionCount() == 0; }, 3000));
		TEST_ASSERT(srv.identified.empty());
		TEST_ASSERT_EQUALS(srv.removed, 0);
	}

	void LoopbackClientRefusedBackoffTest()
	{
		// a client refused by the server's hello closes the link, says nothing to its program, and waits
		// kRefusedRetryMs before it connects again (not every 100 ms)
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		RawServer newer(port);

		auto client    = std::make_unique<EQ::Net::ServertalkClient>("127.0.0.1", port, false, "Zone", kKey);
		int  connected = 0;
		client->OnConnect([&](EQ::Net::ServertalkClient* c) {
			if (c) {
				connected++;
			}
		});

		TEST_ASSERT(Pump([&] { return newer.peers.size() == 1; }, 3000));
		newer.peers[0]->Message(ServerOP_HsPeerHello, HelloBytes(SERVERTALK_VERSION + 2, SERVERTALK_VERSION + 1));
		TEST_ASSERT(Pump([&] { return newer.peers[0]->closed; }, 3000)); // closed by the client
		TEST_ASSERT(client->PeerHello().Refused());
		TEST_ASSERT(client->PeerHello().Reason().find("needs servertalk") != std::string::npos);

		// no new connection for a while
		Pump(nullptr, 1500);
		TEST_ASSERT_EQUALS(newer.peers.size(), (size_t) 1);
		// then it tries again
		TEST_ASSERT(Pump([&] { return newer.peers.size() == 2; }, static_cast<int>(hs::peer::kRefusedRetryMs) + 2000));
		TEST_ASSERT_EQUALS(connected, 0);

		newer.peers[1]->conn->Disconnect();
		Pump([&] { return !client->Handle(); }, 3000);
		client.reset();
		Pump(nullptr, 20);
	}

	void ConnectionLifetimeTest()
	{
		// D5-2aF: libuv runs a close callback on a later loop turn. A TCPConnection destroyed with its socket open, or
		// while Disconnect()'s close is pending, must close silently (it used to run its disconnect callback on the
		// freed object); a ServertalkClient destroyed while it connects must not be called back; and a client whose
		// own disconnect handler drops the last reference to the connection must survive it.
		const int port = FreePort();
		TEST_ASSERT(port != 0);
		RawServer listener(port);

		int fired = 0;
		std::shared_ptr<EQ::Net::TCPConnection> a, b;
		EQ::Net::TCPConnection::Connect("127.0.0.1", port, false, [&](std::shared_ptr<EQ::Net::TCPConnection> c) { a = c; });
		EQ::Net::TCPConnection::Connect("127.0.0.1", port, false, [&](std::shared_ptr<EQ::Net::TCPConnection> c) { b = c; });
		TEST_ASSERT(Pump([&] { return a && b && listener.peers.size() == 2; }, 3000));
		a->OnDisconnect([&](EQ::Net::TCPConnection*) { fired++; });
		b->OnDisconnect([&](EQ::Net::TCPConnection*) { fired++; });
		a->Start();
		b->Start();
		a->Write("x", 1); // a write in flight, cancelled by the close
		a.reset();        // destroyed with the socket open
		b->Disconnect();
		b.reset();        // destroyed while its close is pending
		TEST_ASSERT(Pump([&] { return listener.peers[0]->closed && listener.peers[1]->closed; }, 3000));
		Pump(nullptr, 20);
		TEST_ASSERT_EQUALS(fired, 0);

		// a client destroyed while its connect is in flight (its timer starts one every 100 ms)
		for (int i = 0; i < 5; ++i) {
			auto c = std::make_unique<EQ::Net::ServertalkClient>("127.0.0.1", port, false, "Zone", kKey);
			TEST_ASSERT(Pump([&] { return !c->Connected(); }, 3000)); // Connected() is false while connecting
			c.reset();
		}
		Pump(nullptr, 50);

		// the peer hangs up a linked client: its handler resets m_connection, the last reference, and goes on
		auto client = std::make_unique<EQ::Net::ServertalkClient>("127.0.0.1", port, false, "Zone", kKey);
		const size_t before = listener.peers.size();
		TEST_ASSERT(Pump([&] { return listener.peers.size() == before + 1 && client->Handle(); }, 3000));
		listener.peers.back()->conn->Disconnect();
		TEST_ASSERT(Pump([&] { return !client->Handle(); }, 3000));
		client.reset();
		Pump(nullptr, 20);
	}
#endif
};
