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
#include "servertalk_server.h"

#include <chrono>

EQ::Net::ServertalkServer::ServertalkServer()
{
}

EQ::Net::ServertalkServer::~ServertalkServer()
{
}

void EQ::Net::ServertalkServer::Listen(const ServertalkServerOptions& opts)
{
	m_credentials = opts.credentials;
	m_hello_policy = opts.hello_policy;
	m_hello_optional = opts.hello_optional;
	m_server = std::make_unique<EQ::Net::TCPServer>();
	auto on_connection = [this](std::shared_ptr<EQ::Net::TCPConnection> connection) {
		m_unident_connections.push_back(std::make_shared<ServertalkServerConnection>(connection, this));
	};
	if (opts.address.empty()) {
		m_server->Listen(opts.port, opts.ipv6, on_connection);
	}
	else {
		m_server->Listen(opts.address, opts.port, opts.ipv6, on_connection);
	}
}

void EQ::Net::ServertalkServer::OnConnectionIdentified(const std::string &type, std::function<void(std::shared_ptr<ServertalkServerConnection>)> cb)
{
	m_on_ident.emplace(std::make_pair(type, cb));
}

void EQ::Net::ServertalkServer::OnConnectionRemoved(const std::string &type, std::function<void(std::shared_ptr<ServertalkServerConnection>)> cb)
{
	m_on_disc.emplace(std::make_pair(type, cb));
}

void EQ::Net::ServertalkServer::RemoveConnectionHandlers(const std::string& type)
{
	m_on_ident.erase(type);
	m_on_disc.erase(type);
}

void EQ::Net::ServertalkServer::ConnectionDisconnected(ServertalkServerConnection *conn)
{
	// a connection waiting for its peer's hello has an identifier but is not identified yet (D5-2a)
	for (auto iter = m_unident_connections.begin(); iter != m_unident_connections.end(); ++iter) {
		if (conn == iter->get()) {
			m_unident_connections.erase(iter);
			return;
		}
	}

	if (!conn->GetIdentifier().empty()) {
		auto type = m_ident_connections.find(conn->GetIdentifier());
		if (type != m_ident_connections.end()) {
			auto iter = type->second.begin();
			while (iter != type->second.end()) {
				if (conn == iter->get()) {
					auto on_disc = m_on_disc.find(conn->GetIdentifier());
					if (on_disc != m_on_disc.end()) {
						on_disc->second(*iter);
					}
					type->second.erase(iter);
					return;
				}
				++iter;
			}
		}
	}
}

void EQ::Net::ServertalkServer::ConnectionIdentified(ServertalkServerConnection *conn)
{
	auto iter = m_unident_connections.begin();
	while (iter != m_unident_connections.end()) {
		if (conn == iter->get()) {
			auto on_ident = m_on_ident.find(conn->GetIdentifier());
			if (on_ident != m_on_ident.end()) {
				on_ident->second(*iter);
			}

			if (m_ident_connections.count(conn->GetIdentifier()) > 0) {
				auto &vec = m_ident_connections[conn->GetIdentifier()];
				vec.push_back(*iter);
			}
			else {
				std::vector<std::shared_ptr<EQ::Net::ServertalkServerConnection>> vec;
				vec.push_back(*iter);
				m_ident_connections.emplace(std::make_pair(conn->GetIdentifier(), vec));
			}

			m_unident_connections.erase(iter);
			return;
		}
		++iter;
	}
}

bool EQ::Net::ServertalkServer::CheckCredentials(const std::string &credentials)
{
	if (credentials.compare(m_credentials) == 0) {
		return true;
	}

	return false;
}

hs::peer::Policy EQ::Net::ServertalkServer::HelloPolicyFor(const std::string &identity) const
{
	return m_hello_optional.count(identity) ? hs::peer::Policy::Optional : m_hello_policy;
}

bool EQ::Net::ServertalkServer::ShouldLogRefusal(const std::string &key, uint32_t &suppressed)
{
	const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
	if (m_refusal_logs.size() > 1024) {
		m_refusal_logs.clear(); // a bound, not a cache: at worst a few lines more
	}
	auto &e = m_refusal_logs[key];
	if (e.last_ms != 0 && now - e.last_ms < 30000) {
		e.suppressed++;
		return false;
	}
	suppressed = e.suppressed;
	e.suppressed = 0;
	e.last_ms = now;
	return true;
}
