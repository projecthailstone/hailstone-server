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
#include "common/net/buffered_stream.h"

#include "common/emu_opcodes.h"
#include "common/eq_packet.h"

#include <algorithm>
#include <cstring>

#ifdef _WINDOWS
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

namespace {

class BufferedStreamManager : public EQStreamManagerInterface {
public:
	BufferedStreamManager() : EQStreamManagerInterface(EQStreamManagerInterfaceOptions()) {}
	void SetOptions(const EQStreamManagerInterfaceOptions& options) override { m_options = options; }
};

} // namespace

BufferedStream::BufferedStream(size_t cap_bytes, EQ::versions::ClientVersion version, uint32 remote_ip, uint16 remote_port)
	: m_cap(cap_bytes), m_version(version), m_remote_ip(remote_ip), m_remote_port(remote_port),
	  m_manager(std::make_unique<BufferedStreamManager>())
{
}

BufferedStream::~BufferedStream() = default;

size_t BufferedStream::CostOf(const EQApplicationPacket& p)
{
	return static_cast<size_t>(p.size) + 2 + kPacketOverhead;
}

bool BufferedStream::IsReplaceable(const EQApplicationPacket& p, uint16 own_spawn_id)
{
	switch (p.GetOpcode()) {
		case OP_NewSpawn:
		case OP_ZoneSpawns:
		case OP_DeleteSpawn:
			return true;
		case OP_ClientUpdate:
		case OP_NPCMoveUpdate:
		case OP_MobUpdate:
		case OP_MobHealth: {
			// each of these starts with the spawn id (PlayerPositionUpdateServer_Struct, SpawnHPUpdate_Struct2)
			if (own_spawn_id == 0 || p.size < 2 || !p.pBuffer) {
				return true;
			}
			uint16 spawn_id = 0;
			std::memcpy(&spawn_id, p.pBuffer, sizeof(spawn_id));
			return spawn_id != own_spawn_id;
		}
		default:
			return false;
	}
}

void BufferedStream::QueuePacket(const EQApplicationPacket* p, bool ack_req)
{
	if (!p) {
		return;
	}
	Add(std::unique_ptr<EQApplicationPacket>(p->Copy()), ack_req);
}

void BufferedStream::FastQueuePacket(EQApplicationPacket** p, bool ack_req)
{
	if (!p || !*p) {
		return;
	}
	std::unique_ptr<EQApplicationPacket> owned(*p);
	*p = nullptr;
	Add(std::move(owned), ack_req);
}

void BufferedStream::Add(std::unique_ptr<EQApplicationPacket> p, bool ack_req)
{
	if (m_state != ESTABLISHED) {
		return; // closed or expired: nothing will ever read it
	}

	const size_t cost        = CostOf(*p);
	const bool   replaceable = IsReplaceable(*p, m_own_spawn_id);
	m_counters.packets_in++;
	m_counters.bytes_in += cost;

	if (m_bytes + cost > m_cap) {
		// step 1: drop what the resync replaces anyway, the new packet included. The deque is scanned only when it
		// holds something replaceable.
		size_t trimmed = 0;
		if (m_replaceable_packets > 0) {
			const size_t before = m_packets.size();
			m_packets.erase(
				std::remove_if(m_packets.begin(), m_packets.end(), [](const Entry& e) { return e.replaceable; }),
				m_packets.end()
			);
			trimmed = before - m_packets.size();
			m_bytes -= m_replaceable_bytes;
			m_replaceable_packets = 0;
			m_replaceable_bytes   = 0;
		}
		if (replaceable) {
			trimmed++;
		}
		if (trimmed > 0) {
			m_counters.trimmed_packets += trimmed;
			m_trimmed = true;
		}
		if (trimmed > 0 && m_on_loss) {
			m_on_loss(false);
		}
		if (replaceable) {
			return;
		}

		// step 2: still too big, drop everything
		if (m_bytes + cost > m_cap) {
			m_counters.dropped_packets += m_packets.size() + 1;
			m_counters.overflows++;
			m_overflowed = true;
			Clear();
			if (m_on_loss) {
				m_on_loss(true);
			}
			return;
		}
	}

	m_packets.push_back(Entry{std::move(p), ack_req, cost, replaceable});
	m_bytes += cost;
	if (replaceable) {
		m_replaceable_packets++;
		m_replaceable_bytes += cost;
	}
}

void BufferedStream::SetOwnSpawnId(uint16 id)
{
	if (id == m_own_spawn_id) {
		return;
	}
	m_own_spawn_id        = id;
	m_replaceable_packets = 0;
	m_replaceable_bytes   = 0;
	for (auto& e : m_packets) {
		e.replaceable = IsReplaceable(*e.packet, m_own_spawn_id);
		if (e.replaceable) {
			m_replaceable_packets++;
			m_replaceable_bytes += e.cost;
		}
	}
}

size_t BufferedStream::Flush(EQStreamInterface* to)
{
	size_t handed = 0;
	while (!m_packets.empty()) {
		Entry e = std::move(m_packets.front());
		m_packets.pop_front();
		m_bytes -= e.cost;
		if (to) {
			EQApplicationPacket* raw = e.packet.release();
			to->FastQueuePacket(&raw, e.ack_req);
			delete raw; // a stream that took it set raw to nullptr
			handed++;
		}
	}
	m_bytes               = 0;
	m_replaceable_packets = 0;
	m_replaceable_bytes   = 0;
	m_counters.flushed_packets += handed;
	return handed;
}

void BufferedStream::Clear()
{
	m_packets.clear();
	m_bytes               = 0;
	m_replaceable_packets = 0;
	m_replaceable_bytes   = 0;
}

void BufferedStream::Reset()
{
	Clear();
	m_trimmed    = false;
	m_overflowed = false;
	m_counters   = Counters{};
}

void BufferedStream::Close()
{
	Clear();
	m_state = CLOSED;
}

void BufferedStream::Expire()
{
	m_expired = true;
	Close();
}

std::string BufferedStream::GetRemoteAddr() const
{
	char           buf[INET_ADDRSTRLEN] = {0};
	struct in_addr in {};
	in.s_addr = m_remote_ip;
	if (!inet_ntop(AF_INET, &in, buf, sizeof(buf))) {
		return "0.0.0.0";
	}
	return buf;
}

EQStreamInterface::Stats BufferedStream::GetStats() const
{
	Stats s{};
	return s;
}
