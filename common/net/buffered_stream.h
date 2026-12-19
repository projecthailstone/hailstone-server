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

// BufferedStream (docs/server/client-resume.md 7.3, zone-state.md 12, slice S5-15): the stream of a player whose
// client is not attached yet. A placeholder Client (built when a zone loads from a move or a takeover) and a held
// link-dead Client (client-resume.md case A2) have one as their `eqs`. It reports ESTABLISHED, never yields input, and
// keeps a copy of every packet queued to it, in order, so game code that sends to the player (a group update, a buff
// fade, a tell) is safe and the player gets those packets when its client attaches (Client::AttachStream).
//
// The overflow rule. The buffer holds at most `cap_bytes` (Zone:ResumeBufferKB * 1024); each packet counts its
// payload, its opcode and kPacketOverhead. A packet that would take it over the cap:
//   1. first drops every buffered packet the resync replaces anyway (IsReplaceable: other mobs' position and HP
//      updates, spawns and despawns) and the new packet too if it is one of those: the buffer is "trimmed";
//   2. if it still does not fit, drops everything buffered and the new packet: the buffer is "overflowed". The attach
//      then uses the full resync scope (client-resume.md 10.1) and logs the loss.
// Packets queued after an overflow are buffered again under the same rule: they are newer than what was lost, and the
// resync that follows them corrects any state they carry.
//
// The packets are kept as the game made them (emu opcodes, not encoded): Flush hands them to the real stream, which
// encodes them for its client version.

#include "common/eq_stream_intf.h"
#include "common/types.h"

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <string>

class BufferedStream : public EQStreamInterface {
public:
	static constexpr size_t kPacketOverhead = 16; // bytes each buffered packet counts beyond its payload and opcode

	// `remote_ip` and `remote_port` are the player's last known address (network order, as EQStream gives them), so
	// code that logs or checks the client's address keeps working; `version` is the client version the packets are
	// made for.
	BufferedStream(
		size_t cap_bytes,
		EQ::versions::ClientVersion version = EQ::versions::ClientVersion::RoF2,
		uint32 remote_ip = 0,
		uint16 remote_port = 0
	);
	~BufferedStream() override;

	BufferedStream(const BufferedStream&)            = delete;
	BufferedStream& operator=(const BufferedStream&) = delete;

	// --- EQStreamInterface ---
	void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override; // keeps a copy
	void FastQueuePacket(EQApplicationPacket** p, bool ack_req = true) override;  // takes it; *p becomes nullptr
	EQApplicationPacket* PopPacket() override { return nullptr; }                  // a placeholder has no input
	void Close() override;                                                         // drops the buffer; state CLOSED
	void ReleaseFromUse() override {}
	void RemoveData() override { Clear(); }
	std::string GetRemoteAddr() const override;
	uint32 GetRemoteIP() const override { return m_remote_ip; }
	uint16 GetRemotePort() const override { return m_remote_port; }
	bool CheckState(EQStreamState state) override { return m_state == state; }
	std::string Describe() const override { return "BufferedStream"; }
	EQStreamState GetState() override { return m_state; }
	void SetOpcodeManager(OpcodeManager** opm) override { m_opcodes = opm; }
	OpcodeManager* GetOpcodeManager() const override { return m_opcodes ? *m_opcodes : nullptr; }
	const EQ::versions::ClientVersion ClientVersion() const override { return m_version; }
	Stats GetStats() const override;
	void ResetStats() override {}
	EQStreamManagerInterface* GetManager() const override { return m_manager.get(); } // a stand-in, never nullptr

	// --- the buffer ---
	// Hands every buffered packet to `to`, in order (FastQueuePacket, keeping each packet's ack flag), and empties the
	// buffer. The trimmed and overflowed flags and the counters stay until Close or Reset. Returns the packets handed.
	size_t Flush(EQStreamInterface* to);
	void Clear(); // drops what is buffered (the flags and counters stay)
	// Drops what is buffered and forgets the flags and counters: a placeholder built through the zone-in (C5-5) starts
	// its buffer here, after the zone-in's own packets, which the resync replaces
	void Reset();

	// The client's wait ran out (zone-state.md 12, ZoneState:ResumeWaitSeconds): the stream reports CLOSED from now
	// on, so the zone's stock lost-link branch (client_process.cpp) takes the player link dead as today.
	void Expire();
	bool Expired() const { return m_expired; }

	// The player's own spawn id: its own position and HP updates are not replaceable (the resync does not move the own
	// spawn unless it places it). 0 (the default) means unknown: then no position or HP update counts as the own.
	// A new id judges the buffered packets again (once per change; the zone sets it each tick).
	void SetOwnSpawnId(uint16 id);
	uint16 OwnSpawnId() const { return m_own_spawn_id; }

	size_t CapBytes() const { return m_cap; }
	size_t BufferedPackets() const { return m_packets.size(); }
	size_t BufferedBytes() const { return m_bytes; }
	size_t ReplaceablePackets() const { return m_replaceable_packets; } // buffered packets step 1 would drop
	bool Trimmed() const { return m_trimmed; }       // the overflow rule dropped replaceable packets at least once
	bool Overflowed() const { return m_overflowed; } // the overflow rule dropped everything at least once

	struct Counters {
		size_t packets_in      = 0; // queued to this stream
		size_t bytes_in        = 0; // counted as above
		size_t trimmed_packets = 0; // dropped as replaceable (step 1)
		size_t dropped_packets = 0; // dropped by an overflow (step 2), the new packet included
		size_t overflows       = 0; // times step 2 ran
		size_t flushed_packets = 0; // handed to a real stream
	};
	const Counters& GetCounters() const { return m_counters; }
	// Called each time the overflow rule loses packets: step 1 when it dropped something (`overflow` false), step 2
	// (`overflow` true). The zone counts them for its resume metrics (client-resume.md C5-8).
	using LossFn = std::function<void(bool overflow)>;
	void OnLoss(LossFn fn) { m_on_loss = std::move(fn); }

	// What a packet counts against the cap.
	static size_t CostOf(const EQApplicationPacket& p);

	// Whether the resync replaces this packet anyway (the overflow rule's step 1): position updates (OP_ClientUpdate,
	// OP_NPCMoveUpdate, OP_MobUpdate) and HP updates (OP_MobHealth) of other spawns than `own_spawn_id`, and spawns and
	// despawns (OP_NewSpawn, OP_ZoneSpawns, OP_DeleteSpawn). OP_HPUpdate, the player's own HP, is kept.
	static bool IsReplaceable(const EQApplicationPacket& p, uint16 own_spawn_id);

private:
	struct Entry {
		std::unique_ptr<EQApplicationPacket> packet;
		bool                                 ack_req     = true;
		size_t                               cost        = 0;
		bool                                 replaceable = false; // IsReplaceable against m_own_spawn_id
	};

	void Add(std::unique_ptr<EQApplicationPacket> p, bool ack_req);

	size_t                      m_cap;
	EQ::versions::ClientVersion m_version;
	uint32                      m_remote_ip;
	uint16                      m_remote_port;
	OpcodeManager**             m_opcodes      = nullptr;
	LossFn                      m_on_loss;
	EQStreamState               m_state        = ESTABLISHED;
	bool                        m_expired      = false;
	bool                        m_trimmed      = false;
	bool                        m_overflowed   = false;
	uint16                      m_own_spawn_id = 0;
	std::deque<Entry>           m_packets;
	size_t                      m_bytes = 0;
	// the replaceable entries, kept as packets come and go so a full buffer with nothing to trim costs O(1) per
	// packet (no scan of the deque)
	size_t                      m_replaceable_packets = 0;
	size_t                      m_replaceable_bytes   = 0;
	Counters                    m_counters;
	// what GetManager reports: callers that read a stream's manager options (zone/api_service.cpp) get the defaults
	std::unique_ptr<EQStreamManagerInterface> m_manager;
};
