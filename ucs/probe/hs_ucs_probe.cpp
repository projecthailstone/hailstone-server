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

// hs-ucs-probe (test tool, slice W5-9, docs/server/world-ha.md 10): a headless chat client for the chat check.
// It logs in to UCS as a character, as the game client does after OP_SetChatServer, and then runs the commands it
// reads on stdin, one per line:
//
//   join CHANNEL          ";join CHANNEL"
//   say CHANNEL TEXT      a line to a joined channel ("#CHANNEL TEXT")
//   mail TO SUBJECT|BODY  "mailto" through UCS
//   cmd TEXT              any chat command as the client sends it
//   wait MS               pauses the commands (the link keeps running)
//   quit                  ends; so does the end of stdin, after --linger-ms
//
// It prints one line per event, each with the milliseconds since it started:
//   T+<ms> UP | LOGIN ok | LOGIN refused | SENT <command> | RECV channel=<c> from=<s> text=<t> | DOWN <why>
// and at the end "SUMMARY logins=<n> downs=<n> recv=<n> sent=<n>". It never reconnects: a DOWN while it runs is what
// the check looks for. Exit 0 when it logged in and the link stayed up; 3 when the link went down; 2 on bad usage;
// 4 when no login answer came within --login-timeout-ms.
//
// UCS checks the key against character_data.mailkey (with Chat:EnableMailKeyIPVerification, the address it sees the
// probe at comes first as 8 hex digits: `hs-ucs-probe --db-key IP KEY` prints the value to store).

#include "common/emu_opcodes.h"
#include "common/eq_packet.h"
#include "common/event/event_loop.h"
#include "common/hs_ucs.h"
#include "common/net/dns.h"
#include "common/net/eqstream.h"
#include "common/net/packet.h"
#include "common/net/reliable_stream_connection.h"
#include "common/opcodemgr.h"

#include <uv.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fmt/format.h"

namespace {

using Clock = std::chrono::steady_clock;

const Clock::time_point g_start = Clock::now();

long long SinceStart()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_start).count();
}

void Event(const std::string& text)
{
	std::printf("T+%lld %s\n", SinceStart(), text.c_str());
	std::fflush(stdout);
}

int Usage()
{
	std::fprintf(
		stderr,
		"usage: hs-ucs-probe --short SHORTNAME --char NAME --key KEY8 [--host ADDR] [--port 7778]\n"
		"                    [--linger-ms 3000] [--login-timeout-ms 10000]   (commands on stdin)\n"
		"       hs-ucs-probe --db-key IP KEY8        the mailkey value for Chat:EnableMailKeyIPVerification\n"
		"       hs-ucs-probe --self-test MAIL_OPCODES_CONF   this probe against a chat stream set up as UCS's\n"
	);
	return 2;
}

// --self-test: a chat stream made as ucs/clientlist.cpp makes UCS's (opcode size 1, no encoding, the opcodes of
// mail_opcodes.conf) on a loopback port, reading the login as UCS does and answering it, a join and a channel line;
// this binary runs as the client against it. Checks the framing the live check relies on without a UCS or a database.
int SelfTest(const std::string& conf)
{
	OpcodeManager* opcodes = new RegularOpcodeManager;
	if (!opcodes->LoadOpcodes(conf.c_str())) {
		std::fprintf(stderr, "self-test: cannot load %s\n", conf.c_str());
		return 1;
	}
	const int port = 20000 + static_cast<int>(uv_os_getpid() % 20000);
	EQStreamManagerInterfaceOptions opts(port, false, false);
	opts.opcode_size = 1;
	EQ::Net::EQStreamManager server(opts);

	std::vector<std::string>                   problems;
	std::vector<std::shared_ptr<EQ::Net::EQStream>> streams;
	server.OnNewConnection([&](std::shared_ptr<EQ::Net::EQStream> stream) {
		stream->SetOpcodeManager(&opcodes);
		streams.push_back(stream);
	});
	auto reply = [](EQ::Net::EQStream& s, EmuOpcode op, const std::string& body) {
		EQApplicationPacket out(op, reinterpret_cast<const unsigned char*>(body.data()), body.size());
		s.QueuePacket(&out);
	};

	char self[4096] = {};
	size_t n = sizeof(self);
	if (uv_exepath(self, &n) != 0) return 1;
#ifdef _WIN32
	// cmd.exe has no printf. A child flag supplies the same bounded input directly.
	if (std::strpbrk(self, "%!")) return 1; // cmd expands these even in quoted paths
	const auto cmd = fmt::format(
		R"(""{}" --self-test-input --short selftest --char Probe --key 0A1B2C3D --port {} --linger-ms 500 2>&1")",
		self, port);
	FILE* child = ::_popen(cmd.c_str(), "r");
#else
	const auto cmd = fmt::format(
		"printf 'join hsw59\\nwait 100\\nsay hsw59 hello there\\nwait 300\\n' | '{}' --short selftest --char Probe "
		"--key 0A1B2C3D --port {} --linger-ms 500 2>&1", std::string(self, n), port
	);
	FILE* child = ::popen(cmd.c_str(), "r");
#endif
	if (!child) {
		return 1;
	}
	std::mutex  out_mutex;
	std::string out;
	std::atomic<bool> done{false};
	std::thread reader([&] {
		char buf[512];
		while (std::fgets(buf, sizeof(buf), child)) {
			std::lock_guard lock(out_mutex);
			out += buf;
		}
		done = true;
	});

	auto& loop = EQ::EventLoop::Get();
	const auto until = SinceStart() + 15000;
	while (!done && SinceStart() < until) {
		loop.Process();
		for (auto& s : streams) {
			while (auto* app = s->PopPacket()) {
				const std::string body(reinterpret_cast<const char*>(app->pBuffer), app->size);
				if (app->GetOpcode() == OP_MailLogin) {
					// ucs/clientlist.cpp: pBuffer + 1, the mailbox, then exactly 9 characters: the type and the key
					const char* p = body.c_str() + 1;
					const std::string mailbox = p;
					p += mailbox.size() + 1;
					if (mailbox != "SOE.EQ.selftest.Probe") { problems.push_back("mailbox " + mailbox); }
					if (std::strlen(p) != 9 || p[0] != 'G' || std::string(p + 1) != "0A1B2C3D") {
						problems.push_back("key part [" + std::string(p) + "]");
					}
					std::string ok(1, '\1');
					ok += std::string(8, '\0') + "SOE.EQ.selftest.Probe" + '\0' + '\0';
					reply(*s, OP_MailLogin, ok);
				}
				else if (app->GetOpcode() == OP_Mail) {
					const std::string command = body.c_str() + 1;
					if (command == "join hsw59") {
						reply(*s, OP_ChannelMessage, std::string(2, '\0') + "Channels: 1=hsw59(1)" + '\0');
					}
					else if (command == "#hsw59 hello there") {
						reply(*s, OP_ChannelMessage,
							  std::string("hsw59") + '\0' + "selftest.Probe" + '\0' + "hello there" + '\0' + "SPAM:0:" + '\0');
					}
					else {
						problems.push_back("command [" + command + "]");
					}
				}
				else {
					problems.push_back(fmt::format("opcode {}", static_cast<int>(app->GetOpcode())));
				}
				delete app;
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	reader.join();
#ifdef _WIN32
	const int rc = ::_pclose(child);
#else
	const int rc = ::pclose(child);
#endif

	auto expect = [&](const std::string& line) {
		if (out.find(line) == std::string::npos) {
			problems.push_back("client printed no \"" + line + "\"");
		}
	};
	expect(" UP");
	expect(" LOGIN ok");
	expect(" RECV channel= from= text=Channels: 1=hsw59(1)");
	expect(" RECV channel=hsw59 from=selftest.Probe text=hello there");
	expect("SUMMARY logins=1 downs=0 recv=2 sent=2");
	if (rc != 0) {
		problems.push_back(fmt::format("client exit status {}", rc));
	}
	std::fputs(out.c_str(), stdout);
	for (const auto& p : problems) {
		std::printf("SELFTEST FAIL %s\n", p.c_str());
	}
	std::printf("SELFTEST %s\n", problems.empty() ? "PASS" : "FAIL");
	return problems.empty() ? 0 : 1;
}

struct Lines {
	std::mutex              mutex;
	std::deque<std::string> lines;
	std::atomic<bool>       eof{false};
};

} // namespace

int main(int argc, char** argv)
{
	std::string host = "127.0.0.1", short_name, character, key;
	int         port             = 7778;
	long long   linger_ms        = 3000;
	long long   login_timeout_ms = 10000;
	bool        self_test_input = false;

	for (int i = 1; i < argc; ++i) {
		const std::string a    = argv[i];
		const bool        more = i + 1 < argc;
		if (a == "--self-test-input") {
			self_test_input = true;
			continue;
		}
		if (a == "--self-test" && more) {
			return SelfTest(argv[i + 1]);
		}
		if (a == "--db-key" && i + 2 < argc) {
			const auto prefix = hs::ucs::IpKeyPrefix(argv[i + 1]);
			if (prefix.empty() || !hs::ucs::ValidKey(argv[i + 2])) {
				return Usage();
			}
			std::printf("%s%s\n", prefix.c_str(), argv[i + 2]);
			return 0;
		}
		if (!more) {
			return Usage();
		}
		const std::string v = argv[++i];
		if (a == "--host") { host = v; }
		else if (a == "--port") { port = std::atoi(v.c_str()); }
		else if (a == "--short") { short_name = v; }
		else if (a == "--char") { character = v; }
		else if (a == "--key") { key = v; }
		else if (a == "--linger-ms") { linger_ms = std::atoll(v.c_str()); }
		else if (a == "--login-timeout-ms") { login_timeout_ms = std::atoll(v.c_str()); }
		else { return Usage(); }
	}
	if (short_name.empty() || character.empty() || !hs::ucs::ValidKey(key) || port <= 0 || port > 65535) {
		return Usage();
	}

	auto input = std::make_shared<Lines>();
	std::thread([input, self_test_input] {
		if (self_test_input) {
			std::lock_guard lock(input->mutex);
			input->lines = {"join hsw59", "wait 100", "say hsw59 hello there", "wait 300"};
			input->eof = true;
			return;
		}
		std::string line;
		while (std::getline(std::cin, line)) {
			std::lock_guard lock(input->mutex);
			input->lines.push_back(line);
		}
		input->eof = true;
	}).detach();

	EQ::Net::ReliableStreamConnectionManager           mgr;
	std::shared_ptr<EQ::Net::ReliableStreamConnection> conn;
	bool       up = false, logged_in = false, running = true;
	int        logins = 0, downs = 0, recv = 0, sent = 0, exit_code = 0;
	long long  wait_until = 0, quit_at = -1;

	auto send = [&](uint8_t opcode, const std::string& body) {
		const auto      frame = hs::ucs::Frame(opcode, body);
		EQ::Net::DynamicPacket p;
		p.PutData(0, const_cast<char*>(frame.data()), frame.size());
		conn->QueuePacket(p);
	};

	mgr.OnNewConnection([&](std::shared_ptr<EQ::Net::ReliableStreamConnection> c) { conn = c; });
	mgr.OnConnectionStateChange(
		[&](std::shared_ptr<EQ::Net::ReliableStreamConnection> c, EQ::Net::DbProtocolStatus, EQ::Net::DbProtocolStatus to) {
			if (to == EQ::Net::StatusConnected && !up) {
				up = true;
				Event("UP");
				send(hs::ucs::kOpMailLogin,
					 hs::ucs::LoginBody(hs::ucs::Mailbox(short_name, character), hs::ucs::kConnectionRoF2Combined, key));
			}
			else if (to == EQ::Net::StatusDisconnected) {
				++downs;
				Event(logged_in ? "DOWN the chat link closed" : "DOWN closed before the login was answered");
				exit_code = 3;
				running   = false;
			}
		}
	);
	mgr.OnPacketRecv([&](std::shared_ptr<EQ::Net::ReliableStreamConnection>, const EQ::Net::Packet& p) {
		if (p.Length() < 1) {
			return;
		}
		const auto        opcode = p.GetUInt8(0);
		const std::string body(static_cast<const char*>(p.Data()) + 1, p.Length() - 1);
		if (opcode == hs::ucs::kOpMailLogin) {
			if (hs::ucs::LoginAccepted(body)) {
				++logins;
				logged_in = true;
				Event("LOGIN ok");
			}
			else {
				Event("LOGIN refused");
			}
		}
		else if (opcode == hs::ucs::kOpChannelMessage) {
			if (auto m = hs::ucs::DecodeChannelMessage(body)) {
				++recv;
				Event("RECV channel=" + m->channel + " from=" + m->sender + " text=" + m->text);
			}
		}
	});

	const auto address = EQ::Net::DNSLookupSync(host, port);
	if (address.empty()) {
		std::fprintf(stderr, "cannot resolve %s\n", host.c_str());
		return 2;
	}
	mgr.Connect(address, port);

	auto& loop = EQ::EventLoop::Get();
	while (running) {
		loop.Process();
		const auto now = SinceStart();
		if (!logged_in && now > login_timeout_ms) {
			Event("DOWN no login answer");
			exit_code = 4;
			break;
		}
		if (logged_in && now >= wait_until && quit_at < 0) {
			std::string line;
			bool        have = false;
			{
				std::lock_guard lock(input->mutex);
				if (!input->lines.empty()) {
					line = input->lines.front();
					input->lines.pop_front();
					have = true;
				}
			}
			if (have) {
				const auto sp   = line.find(' ');
				const auto verb = line.substr(0, sp);
				const auto rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
				std::string command;
				if (verb == "join") { command = "join " + rest; }
				else if (verb == "say") { command = "#" + rest; }
				else if (verb == "mail") {
					// UCS's mailto reads `"TO" "SUBJECT" BODY` (ucs/clientlist.cpp ProcessMailTo)
					const auto to_end = rest.find(' ');
					const auto to     = rest.substr(0, to_end);
					const auto sb     = to_end == std::string::npos ? std::string() : rest.substr(to_end + 1);
					const auto bar    = sb.find('|');
					command = "mailto \"" + to + "\" \"" + sb.substr(0, bar) + "\" " +
						(bar == std::string::npos ? std::string() : sb.substr(bar + 1));
				}
				else if (verb == "cmd") { command = rest; }
				else if (verb == "wait") { wait_until = now + std::atoll(rest.c_str()); }
				else if (verb == "quit") { quit_at = now; }
				else if (!line.empty()) { Event("SKIP unknown step: " + line); }
				if (!command.empty()) {
					send(hs::ucs::kOpMail, hs::ucs::CommandBody(command));
					++sent;
					Event("SENT " + command);
				}
			}
			else if (input->eof) {
				quit_at = now + linger_ms;
			}
		}
		if (quit_at >= 0 && now >= quit_at) {
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}

	std::printf("SUMMARY logins=%d downs=%d recv=%d sent=%d\n", logins, downs, recv, sent);
	std::fflush(stdout);
	if (conn && downs == 0) {
		conn->Close();
		for (int i = 0; i < 50; ++i) {
			loop.Process();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	}
	std::_Exit(exit_code); // the stdin reader may still block in getline
}
