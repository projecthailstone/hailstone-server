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

#include "common/hs_peer_hello.h"
#include "common/net/servertalk_server_connection.h"
#include "common/net/tcp_server.h"

#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace EQ
{
	namespace Net
	{
		struct ServertalkServerOptions
		{
			int port;
			bool ipv6;
			std::string credentials;
			// The servertalk hello (common/hs_peer_hello.h, D5-2a): Required for every identity but these, which may be
			// stock EQEmu programs that send no hello (Optional)
			hs::peer::Policy      hello_policy = hs::peer::Policy::Required;
			std::set<std::string> hello_optional;
			std::string address; // hailstorm (D5-4a): one address to listen on; empty: every address

			ServertalkServerOptions() {
				ipv6 = false;
			}
		};

		class ServertalkServer
		{
		public:
			ServertalkServer();
			~ServertalkServer();

			void Listen(const ServertalkServerOptions& opts);
			void OnConnectionIdentified(const std::string &type, std::function<void(std::shared_ptr<ServertalkServerConnection>)> cb);
			void OnConnectionRemoved(const std::string &type, std::function<void(std::shared_ptr<ServertalkServerConnection>)> cb);
			void RemoveConnectionHandlers(const std::string& type);
			// connections not handed to the program yet: before their handshake, or waiting for the peer's hello (D5-2a)
			size_t PendingConnectionCount() const { return m_unident_connections.size(); }

		private:
			void ConnectionDisconnected(ServertalkServerConnection *conn);
			void ConnectionIdentified(ServertalkServerConnection *conn);
			bool CheckCredentials(const std::string &credentials);
			hs::peer::Policy HelloPolicyFor(const std::string &identity) const;
			// at most one log line per key every 30 s; `suppressed` gets the refusals not logged since the last one
			bool ShouldLogRefusal(const std::string &key, uint32_t &suppressed);

			std::unique_ptr<EQ::Net::TCPServer> m_server;
			std::vector<std::shared_ptr<ServertalkServerConnection>> m_unident_connections;
			std::map<std::string, std::vector<std::shared_ptr<ServertalkServerConnection>>> m_ident_connections;

			std::map<std::string, std::function<void(std::shared_ptr<ServertalkServerConnection>)>> m_on_ident;
			std::map<std::string, std::function<void(std::shared_ptr<ServertalkServerConnection>)>> m_on_disc;
			bool m_encrypted;
			bool m_allow_downgrade;
			std::string m_credentials;
			hs::peer::Policy m_hello_policy = hs::peer::Policy::Required;
			std::set<std::string> m_hello_optional;
			struct RefusalLog { uint64_t last_ms = 0; uint32_t suppressed = 0; };
			std::map<std::string, RefusalLog> m_refusal_logs;

			friend class ServertalkServerConnection;
		};
	}
}
