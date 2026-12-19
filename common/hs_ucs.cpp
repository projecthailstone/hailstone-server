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
#include "common/hs_ucs.h"

#include "fmt/format.h"

#include <cctype>

namespace hs::ucs {

void RelayHold::Open(uint64_t now_ms)
{
	Expire(now_ms); // a hold already past its deadline is not stretched over its stale messages
	if (!m_open) {
		m_held.clear();
		m_bytes  = 0;
		m_opened = now_ms;
	}
	m_open     = true;
	m_deadline = now_ms + kRelayHoldMs;
}

size_t RelayHold::Expire(uint64_t now_ms)
{
	if (!m_open || now_ms < m_deadline) {
		return 0;
	}
	const auto n = m_held.size();
	m_dropped += n;
	m_held.clear();
	m_bytes = 0;
	m_open  = false;
	return n;
}

RelayHold::Route RelayHold::Offer(uint64_t now_ms, bool linked, uint16_t opcode, const void* data, size_t size)
{
	if (linked) {
		return Route::Send;
	}
	Expire(now_ms);
	if (!m_open || m_bytes + size > kRelayHoldMaxBytes) {
		++m_dropped;
		return Route::Dropped;
	}
	Held h;
	h.opcode = opcode;
	if (data && size) {
		h.data.assign(static_cast<const char*>(data), size);
	}
	m_bytes += size;
	m_held.push_back(std::move(h));
	return Route::Held;
}

std::vector<RelayHold::Held> RelayHold::Release(uint64_t now_ms)
{
	Expire(now_ms);
	std::vector<Held> out;
	out.swap(m_held);
	m_bytes = 0;
	m_open  = false;
	return out;
}

size_t RelayHold::TakeDropped()
{
	const auto n = m_dropped;
	m_dropped = 0;
	return n;
}

UcsLink::Up UcsLink::LinkUp(uint64_t now_ms, Sender send)
{
	Up up;
	up.held    = m_hold.Holding() && m_hold.OpenedAt() != 0;
	up.held_ms = up.held ? now_ms - m_hold.OpenedAt() : 0;
	auto held  = m_hold.Release(now_ms);
	// the held ones first, in order; only then is the link marked up for new messages
	if (send) {
		for (auto& h : held) {
			send(h.opcode, h.data);
		}
		up.sent = held.size();
	}
	m_send = std::move(send);
	return up;
}

void UcsLink::LinkLost(uint64_t now_ms)
{
	m_send = nullptr;
	m_hold.Open(now_ms);
}

RelayHold::Route UcsLink::Offer(uint64_t now_ms, uint16_t opcode, const void* data, size_t size)
{
	const auto route = m_hold.Offer(now_ms, Linked(), opcode, data, size);
	if (route == RelayHold::Route::Send) {
		m_send(opcode, (data && size) ? std::string(static_cast<const char*>(data), size) : std::string());
	}
	return route;
}

std::string Mailbox(const std::string& short_name, const std::string& character)
{
	return "SOE.EQ." + short_name + "." + character;
}

std::string IpKeyPrefix(const std::string& ipv4)
{
	uint32_t parts[4] = {};
	size_t   at       = 0;
	for (int i = 0; i < 4; ++i) {
		if (at >= ipv4.size() || !std::isdigit(static_cast<unsigned char>(ipv4[at]))) {
			return {};
		}
		uint32_t v      = 0;
		size_t   digits = 0;
		while (at < ipv4.size() && std::isdigit(static_cast<unsigned char>(ipv4[at]))) {
			v = v * 10 + static_cast<uint32_t>(ipv4[at] - '0');
			if (++digits > 3 || v > 255) {
				return {};
			}
			++at;
		}
		parts[i] = v;
		if (i < 3) {
			if (at >= ipv4.size() || ipv4[at] != '.') {
				return {};
			}
			++at;
		}
	}
	if (at != ipv4.size()) {
		return {};
	}
	// inet_addr's value (network order) read as a host integer on a little-endian machine, as UCS and world print it
	const uint32_t v = parts[0] | (parts[1] << 8) | (parts[2] << 16) | (parts[3] << 24);
	return fmt::format("{:08X}", v);
}

bool ValidKey(const std::string& key8)
{
	if (key8.size() != 8) {
		return false;
	}
	for (char c : key8) {
		if (!std::isdigit(static_cast<unsigned char>(c)) && !(c >= 'A' && c <= 'F')) {
			return false;
		}
	}
	return true;
}

std::string LoginBody(const std::string& mailbox, char connection_type, const std::string& key8)
{
	std::string out(1, '\0');
	out += mailbox;
	out += '\0';
	out += connection_type;
	out += key8;
	out += '\0';
	return out;
}

std::string CommandBody(const std::string& command)
{
	std::string out(1, '\0');
	out += command;
	out += '\0';
	return out;
}

std::string Frame(uint8_t opcode, const std::string& body)
{
	std::string out(1, static_cast<char>(opcode));
	out += body;
	return out;
}

bool LoginAccepted(const std::string& body)
{
	return !body.empty() && static_cast<uint8_t>(body[0]) == 1;
}

std::optional<ChannelMessage> DecodeChannelMessage(const std::string& body)
{
	size_t at   = 0;
	auto   next = [&](std::string& out) {
		const auto end = body.find('\0', at);
		if (end == std::string::npos) {
			return false;
		}
		out = body.substr(at, end - at);
		at  = end + 1;
		return true;
	};
	ChannelMessage m;
	if (!next(m.channel) || !next(m.sender)) {
		return std::nullopt;
	}
	if (!next(m.text)) {
		// GeneralChannelMessage ends with the text's NUL; a body cut short has no text
		return std::nullopt;
	}
	return m;
}

} // namespace hs::ucs
