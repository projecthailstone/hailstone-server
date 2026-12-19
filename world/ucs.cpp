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
#include "ucs.h"

#include "common/eqemu_logsys.h"
#include "common/event/timer.h"
#include "common/md5.h"
#include "common/misc_functions.h"
#include "common/packet_dump.h"
#include "world/world_config.h"

#include <chrono>

namespace {
uint64_t SteadyMs()
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

UCSConnection::UCSConnection()
{
	connection = 0;
}

void UCSConnection::SetConnection(std::shared_ptr<EQ::Net::ServertalkServerConnection> inStream)
{
	if (inStream && connection && connection->Handle()) {
		LogInfo("Incoming UCS Connection while we were already connected to a UCS");
		connection->Handle()->Disconnect();
	}

	connection = inStream;
	if (connection) {
		connection->OnMessage(
			std::bind(
				&UCSConnection::ProcessPacket,
				this,
				std::placeholders::_1,
				std::placeholders::_2
			)
		);

		// hailstorm (W5-9): what came for UCS while it was away (a zone's held mail after a world handover) goes out
		// first, in order (hs::ucs::UcsLink); main.cpp tells the zones UCS is up only after this returns
		const auto up = link.LinkUp(SteadyMs(), [this](uint16_t opcode, const std::string &data) {
			if (!connection || !connection->Handle()) {
				return;
			}
			EQ::Net::DynamicPacket p;
			if (!data.empty()) {
				p.PutData(0, const_cast<char *>(data.data()), data.size()); // PutData only reads it
			}
			connection->Send(opcode, p);
		});
		if (up.held) {
			LogInfo("UCS link up [{}] ms after the hold opened; sent [{}] message(s) held for it", up.held_ms, up.sent);
		}
		LogDropped();
	}
	else {
		// the link was lost: UCS comes back by itself (hs-node restarts it; its servertalk client retries)
		link.LinkLost(SteadyMs());
	}
}

void UCSConnection::OpenHold()
{
	link.Listening(SteadyMs());
}

void UCSConnection::LogDropped()
{
	const auto n = link.Hold().TakeDropped();
	if (n > 0) {
		LogWarning("Dropped [{}] message(s) for UCS: no UCS link (held at most [{}] ms)", n, hs::ucs::kRelayHoldMs);
	}
}

const std::shared_ptr<EQ::Net::ServertalkServerConnection> &UCSConnection::GetConnection() const
{
	return connection;
}

void UCSConnection::ProcessPacket(uint16 opcode, EQ::Net::Packet &p)
{
	if (!connection)
		return;

	ServerPacket tpack(opcode, p);
	ServerPacket *pack = &tpack;

	switch (opcode)
	{
		case 0:
			break;

		case ServerOP_KeepAlive:
		{
			// ignore this
			break;
		}
		case ServerOP_ZAAuth:
		{
			LogInfo("Got authentication from UCS when they are already authenticated");
			break;
		}
		default:
		{
			LogInfo("Unknown ServerOPcode from UCS {:#04x}, size [{}]", opcode, pack->size);
			DumpPacket(pack->pBuffer, pack->size);
			break;
		}
	}
}

void UCSConnection::SendPacket(ServerPacket* pack)
{
	if (!pack) {
		return;
	}

	// the link and its hold belong to the main thread (servertalk is not thread-safe either). No worker thread sends
	// to UCS today (the Discord log hook is zone-only and skips worker threads); one that did is refused here.
	if (EQEmuLogSys::OnWorkerThread()) {
		LogWarning("Dropped a message for UCS (opcode [{:#06x}]) sent from a worker thread", pack->opcode);
		return;
	}

	switch (link.Offer(SteadyMs(), pack->opcode, pack->pBuffer, pack->size)) {
		case hs::ucs::RelayHold::Route::Send:
		case hs::ucs::RelayHold::Route::Held:
			break;
		case hs::ucs::RelayHold::Route::Dropped: {
			// no UCS and no hold: as before, dropped; one line a minute at most (a server with no UCS at all)
			const auto now = SteadyMs();
			if (last_drop_log_ms == 0 || now - last_drop_log_ms >= 60000) {
				last_drop_log_ms = now;
				LogDropped();
			}
			break;
		}
	}
}

void UCSConnection::SendMessage(const char *From, const char *Message)
{
	auto pack = new ServerPacket(ServerOP_UCSMessage, strlen(From) + strlen(Message) + 2);

	char *Buffer = (char *)pack->pBuffer;

	VARSTRUCT_ENCODE_STRING(Buffer, From);
	VARSTRUCT_ENCODE_STRING(Buffer, Message);

	SendPacket(pack);
	safe_delete(pack);
}
