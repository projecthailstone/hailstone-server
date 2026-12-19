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

// zone tests:zone-teardown (slice ZX): a static zone that had a player ends cleanly, by the path a SIGTERM takes
// (Shutdown(), then main's teardown, then exit), and leaves no handle open on its event loop for exit to close
// after the loop is gone. Also worth running under ASan (a build with -fsanitize=address).

#include "zone/zone_cli.h"

#include "zone/client.h"
#include "zone/zone.h"
#include "common/eq_stream_ident.h"
#include "common/eqemu_logsys.h"
#include "common/event/event_loop.h"
#include "common/net/eqstream.h"
#include "common/patches/patches.h"
#include "common/timer.h"

#include "uv.h"

#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "zone/zone_globals.h"

void RunTest(const std::string& test_name, const std::string& expected, const std::string& actual);
void RunTest(const std::string& test_name, bool expected, bool actual);
void RunTest(const std::string& test_name, int expected, int actual);
void SetupZone(std::string zone_short_name, uint32 instance_id);

void Shutdown();            // zone/main.cpp: what SIGTERM runs
void ZoneProcessTeardown(const std::function<void()> &close_network); // zone/main.cpp: main's teardown

void ZoneCLI::TestZoneTeardown(int argc, char** argv, argh::parser& cmd, std::string& description)
{
	description = "A zone that had a player shuts down as on SIGTERM and exits cleanly";
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	const std::string zone_name = cmd("--zone").str().empty() ? "qrg" : cmd("--zone").str();
	const bool        player    = !cmd["--no-player"];

	SetupZone(zone_name, 0);
	Timer::SetCurrentTime();

	std::cout << "===========================================\n";
	std::cout << "> Running Zone Teardown Tests (ZX) in " << zone_name << (player ? " with" : " without")
		<< " a player...\n";
	std::cout << "===========================================\n\n";

	if (player) {
		// a client that came and went, as a player who camps out
		auto c = Client::MakePlaceholder(EQ::versions::ClientVersion::RoF2, 0x0100007f, 0x581b, 1);
		entity_list.AddClient(c);
		RunTest("Player > in the entity list", true, entity_list.GetClientByID(c->GetID()) == c);
		const uint16 id = c->GetID();
		c->Disconnect();
		// as EntityList::MobProcess drops a client whose Process() ended
		entity_list.RemoveClient(id);
		entity_list.RemoveMob(id);
		RunTest("Player > gone", true, entity_list.GetClientByID(id) == nullptr);
	}

	// the network as main has it: a stream manager on the zone's port and the stream identifier; a player's
	// connection comes and goes through them (a loopback reliable-stream client stands for the game client)
	const int port = cmd("--port").str().empty() ? 17095 : std::stoi(cmd("--port").str());
	EQStreamIdentifier stream_identifier;
	RegisterAllPatches(stream_identifier);
	auto eqsm = std::make_unique<EQ::Net::EQStreamManager>(EQStreamManagerInterfaceOptions(port, false, false));
	int  streams = 0;
	eqsm->OnNewConnection([&](std::shared_ptr<EQ::Net::EQStream> stream) {
		stream_identifier.AddStream(stream);
		++streams;
	});
	auto run_loop = [&](int ms) {
		const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (std::chrono::steady_clock::now() < end) {
			EQ::EventLoop::Get().Process();
			stream_identifier.Process();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	};
	if (player) {
		auto game = std::make_unique<EQ::Net::ReliableStreamConnectionManager>();
		game->Connect("127.0.0.1", port);
		run_loop(1500);
		RunTest("Network > the player's stream reached the zone", true, streams == 1);
		game.reset(); // the game client goes away without a goodbye
		run_loop(200);
	}
	else {
		run_loop(200);
	}

	// SIGTERM: the zone thread's tick runs Shutdown(), the loop ends, main's teardown (with main's network as the
	// close_network step), then exit
	Shutdown();
	RunTest("Shutdown > zone gone", true, zone == nullptr);
	ZoneProcessTeardown([&] { eqsm.reset(); });

	// Exit destroys this thread's event loop before worldserver and the statics, so the teardown must leave no
	// handle open on it: an open one would be closed later, into the loop (slice ZX)
	std::vector<std::string> open_handles;
	uv_walk(
		EQ::EventLoop::Get().Handle(),
		[](uv_handle_t* h, void* arg) {
			if (!uv_is_closing(h)) {
				static_cast<std::vector<std::string>*>(arg)->push_back(uv_handle_type_name(uv_handle_get_type(h)));
			}
		},
		&open_handles
	);
	for (const auto& name : open_handles) {
		std::cerr << "   open after the teardown: " << name << "\n";
	}
	RunTest("Teardown > no handle left open on the event loop", 0, (int) open_handles.size());

	// the loop runs on in a zone host: every closed handle finishes (the stream manager's are its own allocations
	// now, so finishing them touches no freed memory) and the loop is left empty
	std::vector<std::string> left;
	for (int pass = 0; pass < 50; pass++) {
		EQ::EventLoop::Get().Process();
		left.clear();
		uv_walk(
			EQ::EventLoop::Get().Handle(),
			[](uv_handle_t* h, void* arg) {
				static_cast<std::vector<std::string>*>(arg)->push_back(uv_handle_type_name(uv_handle_get_type(h)));
			},
			&left
		);
		if (left.empty()) {
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	for (const auto& name : left) {
		std::cerr << "   still on the loop: " << name << "\n";
	}
	RunTest("Teardown > the closed handles finish and leave the loop empty", 0, (int) left.size());

	std::cout << "\n===========================================\n";
	std::cout << "Zone teardown done; exiting (the process must exit 0 with no heap error)\n";
	std::cout << "===========================================\n";
	std::exit(0);
}
