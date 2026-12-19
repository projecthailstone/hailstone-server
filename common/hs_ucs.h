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

// Chat (UCS) across a world handover (docs/server/world-ha.md 10, slice W5-9).
//
// RelayHold: world's hold of UCS-bound messages while it has no UCS link. After a handover (or any world start) the
// zones reconnect and send what they held for the old world (hs_cluster.h HandoverHold); a quest's mail or a
// relayed chat line that reaches the new world before UCS has reconnected was dropped (UCSConnection::SendPacket
// with no connection). World now opens this hold when it starts listening and when its UCS link is lost, and sends
// what it held, in order, when UCS connects; nothing is held past kRelayHoldMs or kRelayHoldMaxBytes.
//
// The chat codec: the client side of the UCS chat stream (opcode size 1, no encoding), for hs-ucs-probe, the live
// check's headless chat client (ucs/probe). Opcodes are utils/patches/mail_opcodes.conf's.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace hs::ucs {

// --- world: the relay hold ---

constexpr uint64_t kRelayHoldMs       = 10000;           // the longest world holds UCS-bound messages after it opens
constexpr size_t   kRelayHoldMaxBytes = 1024 * 1024;     // and the most it keeps; a message past this is dropped

class RelayHold {
public:
	struct Held {
		uint16_t    opcode = 0;
		std::string data;
	};
	enum class Route {
		Send,    // the link is up: send it now
		Held,    // kept until the link comes up
		Dropped, // no link and no open hold (or the hold is full): dropped, counted
	};

	// World started listening, or its UCS link was lost: hold from now for kRelayHoldMs. Opening while open keeps
	// what is held and moves the deadline (a hold already past its deadline is dropped first).
	void Open(uint64_t now_ms);
	bool Holding() const { return m_open; }

	// A UCS-bound message. linked: world has a UCS link now. A hold past its deadline is dropped first.
	Route Offer(uint64_t now_ms, bool linked, uint16_t opcode, const void* data, size_t size);

	// The UCS link is up: what is held, in the order it came, and the hold closes. A hold past its deadline gives
	// nothing (its messages are counted as dropped).
	std::vector<Held> Release(uint64_t now_ms);

	// Past the deadline: drops what is held and closes. Returns how many were dropped.
	size_t Expire(uint64_t now_ms);

	size_t Count() const { return m_held.size(); }
	size_t Bytes() const { return m_bytes; }
	// Dropped since the last call (expired, full, or no hold open), for one log line; resets the count.
	size_t TakeDropped();
	// When the current hold opened (0 when none is open).
	uint64_t OpenedAt() const { return m_open ? m_opened : 0; }

private:
	bool              m_open     = false;
	uint64_t          m_opened   = 0;
	uint64_t          m_deadline = 0;
	size_t            m_bytes    = 0;
	size_t            m_dropped  = 0;
	std::vector<Held> m_held;
};

// World's UCS link as UCSConnection drives it (world/ucs.cpp, world/main.cpp), kept here so its wiring is unit-tested:
//   Listening()  world/main.cpp right after the servertalk listener starts: hold until UCS connects;
//   LinkUp()     SetConnection(conn), before ZSList::UpdateUCSServerAvailable: the held messages go out first, in
//                order, then every later message is sent at once;
//   LinkLost()   SetConnection(nullptr): no sender, the hold opens again (UCS comes back by itself);
//   Offer()      SendPacket: sent when linked, else held or dropped.
// Main thread only (world/ucs.cpp drops what a worker thread offers).
class UcsLink {
public:
	using Sender = std::function<void(uint16_t opcode, const std::string& data)>;
	struct Up {
		size_t   sent    = 0;     // held messages sent on link up
		bool     held    = false; // a hold was open when the link came up
		uint64_t held_ms = 0;     // how long it had been open
	};

	void Listening(uint64_t now_ms) { m_hold.Open(now_ms); }
	Up   LinkUp(uint64_t now_ms, Sender send);
	void LinkLost(uint64_t now_ms);
	RelayHold::Route Offer(uint64_t now_ms, uint16_t opcode, const void* data, size_t size);

	bool       Linked() const { return static_cast<bool>(m_send); }
	RelayHold& Hold() { return m_hold; }

private:
	RelayHold m_hold;
	Sender    m_send;
};

// --- the chat stream's client side (hs-ucs-probe) ---

// utils/patches/mail_opcodes.conf (the RoF2 chat stream; the same for every client UCS serves combined)
constexpr uint8_t kOpMailLogin      = 0x01;
constexpr uint8_t kOpMail           = 0x02;
constexpr uint8_t kOpChannelMessage = 0x03;

constexpr char kConnectionRoF2Combined = 'G'; // EQ::versions::ucsRoF2Combined

// "SOE.EQ.<short name>.<character>", what UCS strips to the character (ucs/clientlist.cpp OP_MailLogin)
std::string Mailbox(const std::string& short_name, const std::string& character);

// The 8 hex digits world stores before the key when Chat:EnableMailKeyIPVerification is on
// (SharedDatabase::SetMailKey's "{:08X}" of the address as UCS reads it: in network order). Empty on a bad address.
std::string IpKeyPrefix(const std::string& ipv4);

// A key the probe can log in with: 8 upper-case hex digits (UCS refuses any other length). False for anything else.
bool ValidKey(const std::string& key8);

// OP_MailLogin's body (after the opcode byte): one byte UCS skips, the mailbox, then the connection type and the key.
std::string LoginBody(const std::string& mailbox, char connection_type, const std::string& key8);
// OP_Mail's body: one byte UCS skips, then the command ("join <channel>", "#<channel> <text>", "mailto ...").
std::string CommandBody(const std::string& command);

// One application packet on the chat stream: opcode byte, then the body.
std::string Frame(uint8_t opcode, const std::string& body);

struct ChannelMessage {
	std::string channel; // empty: a line from UCS itself (GeneralChannelMessage)
	std::string sender;  // "<short name>.<character>"; empty for UCS's own lines
	std::string text;
};

// The login answer (OP_MailLogin from UCS): true when its first byte is 1 (SendMailBoxes).
bool LoginAccepted(const std::string& body);
// OP_ChannelMessage from UCS: channel, sender, text (the "SPAM:0:" tail ignored). nullopt when malformed.
std::optional<ChannelMessage> DecodeChannelMessage(const std::string& body);

} // namespace hs::ucs
