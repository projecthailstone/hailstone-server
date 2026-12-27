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

#include "common/eq_packet.h"
#include "common/secret_packets.h"
#include "cppunit/cpptest.h"

#include <cstring>

class SecretPacketsTest : public Test::Suite {
	typedef void(SecretPacketsTest::*TestFunction)(void);

public:
	SecretPacketsTest()
	{
		TEST_ADD(SecretPacketsTest::DumpLeavesSecretsOut);
		TEST_ADD(SecretPacketsTest::DumpShowsOtherPackets);
		TEST_ADD(SecretPacketsTest::ServerPackets);
	}

private:
	static std::string Dump(EmuOpcode opcode)
	{
		EQApplicationPacket app(opcode, 16);
		memcpy(app.pBuffer, "KEYKEYKEYKEYKEY", 16);
		return DumpPacketToString(&app);
	}

	void DumpLeavesSecretsOut()
	{
		for (auto opcode: {OP_Login, OP_LoginAccepted, OP_SendLoginInfo, OP_SetChatServer, OP_SetChatServer2,
			OP_MailLogin, OP_HailstoneResume, OP_HailstoneResumeRequest}) {
			TEST_ASSERT(Dump(opcode) == EQ::kSecretContents);
		}
	}

	void DumpShowsOtherPackets()
	{
		TEST_ASSERT(Dump(OP_ChatMessage).find("KEYKEY") != std::string::npos);
	}

	void ServerPackets()
	{
		TEST_ASSERT(EQ::ServerPacketHoldsSecret(ServerOP_NewLSInfo));
		TEST_ASSERT(EQ::ServerPacketHoldsSecret(ServerOP_LSAccountUpdate));
		TEST_ASSERT(EQ::ServerPacketHoldsSecret(ServerOP_LSClientAuth));
		TEST_ASSERT(EQ::ServerPacketHoldsSecret(ServerOP_ClientList));
		TEST_ASSERT(!EQ::ServerPacketHoldsSecret(ServerOP_KeepAlive));
	}
};
