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

#include "common/event/timer.h"
#include "common/hs_peer_hello.h"
#include "common/net/packet.h"
#include "common/net/servertalk_common.h"
#include "common/net/tcp_connection.h"

namespace EQ
{
	namespace Net
	{
		class ServertalkClient
		{
		public:
			ServertalkClient(const std::string &addr, int port, bool ipv6, const std::string &identifier, const std::string &credentials);
			~ServertalkClient();

			void Send(uint16_t opcode, EQ::Net::Packet &p);
			void SendPacket(ServerPacket *p);
			void OnConnect(std::function<void(ServertalkClient*)> cb) { m_on_connect_cb = cb; }
			void OnMessage(uint16_t opcode, std::function<void(uint16_t, EQ::Net::Packet&)> cb);
			void OnMessage(std::function<void(uint16_t, EQ::Net::Packet&)> cb);
			bool Connected() const { return m_connecting != true; }
			// The servertalk hello (D5-2a). Required (the default): OnConnect's callback runs once the server's hello is
			// in range, and a server without one (a release before D5-2a) is refused. Optional: for a server that may be
			// a stock EQEmu program (world's login links); OnConnect runs at once and a hello, if sent, is checked.
			void SetPeerHelloPolicy(hs::peer::Policy policy) { m_hello_policy = policy; }
			const hs::peer::HelloGate &PeerHello() const { return m_hello; }
			// The program refuses this server (W5-3: a world.hello with a lower world epoch): the connection closes at the
			// next event-loop pass, and no new one is made for retry_ms.
			void Close(uint64_t retry_ms);

			std::shared_ptr<EQ::Net::TCPConnection> Handle() { return m_connection; }

			const std::unique_ptr<EQ::Timer> &GetTimer() const { return m_timer; }

		private:
			void Connect();
			void ProcessData(EQ::Net::TCPConnection *c, const unsigned char *data, size_t length);
			void SendHello();
			void InternalSend(ServertalkPacketType type, EQ::Net::Packet &p);
			void ProcessReadBuffer();
			void ProcessHello(EQ::Net::Packet &p);
			void ProcessMessage(EQ::Net::Packet &p);
			void SendHandshake();
			void SendPeerHello();
			void RefusePeer();

			std::unique_ptr<EQ::Timer> m_timer;

			std::string m_addr;
			std::string m_identifier;
			std::string m_credentials;
			bool m_connecting;
			int m_port;
			bool m_ipv6;
			std::shared_ptr<EQ::Net::TCPConnection> m_connection;
			std::vector<char> m_buffer;
			std::unordered_map<uint16_t, std::function<void(uint16_t, EQ::Net::Packet&)>> m_message_callbacks;
			std::function<void(uint16_t, EQ::Net::Packet&)> m_message_callback;
			std::function<void(ServertalkClient*)> m_on_connect_cb;
			hs::peer::Policy m_hello_policy = hs::peer::Policy::Required;
			hs::peer::HelloGate m_hello;
			std::unique_ptr<EQ::Timer> m_hello_timer; // the deadline for the server's hello
			std::unique_ptr<EQ::Timer> m_close_timer; // the close after a refusal
			uint64_t m_retry_after_ms = 0;            // after a refusal, no new connection before this (steady clock)
			// D5-2aF: the DNS and connect callbacks run on a later loop turn and may outlive this client; they hold a
			// weak reference to this token and do nothing once it is gone
			std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
		};
	}
}
