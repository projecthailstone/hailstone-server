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

#include "common/emu_opcodes.h"
#include "common/servertalk.h"
#include "common/types.h"

#include <string>

// Packets with a password, session key, chat key or resume token in them. Packet dumps in the logs leave their contents
// out at every level. Add a packet here when it starts to carry one.
namespace EQ {

inline const std::string kSecretContents = "[contents left out: they hold a password or key]";

inline bool PacketHoldsSecret(EmuOpcode opcode)
{
	switch (opcode) {
		case OP_Login:
		case OP_LoginAccepted:
		case OP_SendLoginInfo:
		case OP_SetChatServer:
		case OP_SetChatServer2:
		case OP_MailLogin:
		case OP_HailstoneResume:
		case OP_HailstoneResumeRequest:
			return true;
		default:
			return false;
	}
}

inline bool ServerPacketHoldsSecret(uint16 opcode)
{
	switch (opcode) {
		case ServerOP_NewLSInfo:
		case ServerOP_LSInfo:
		case ServerOP_LSAccountUpdate:
		case ServerOP_LSClientAuth:
		case ServerOP_LSClientAuthLeg:
		case ServerOP_LSPlayerJoinWorld:
		case ServerOP_LSPlayerLeftWorld:
		case ServerOP_ZoneIncClient:
		case ServerOP_ClientList:
			return true;
		default:
			return false;
	}
}

} // namespace EQ
