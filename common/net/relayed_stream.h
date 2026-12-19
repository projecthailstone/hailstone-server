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

// RelayedStream (docs/server/zone-hosts.md 4.11, slice H5-5d): a client stream whose socket lives on another
// thread's event loop. A UDP socket belongs to the libuv loop that opened it, and a reliable stream lives on that
// loop, so the zone host's resume endpoint (its network thread) keeps a resumed client's stream for the stream's life
// and relays application packets to the zone thread that owns the player:
//
//   zone thread                         RelayChannel                        resume endpoint thread
//   RelayedStream (the Client's eqs) -- out: encoded packets, bounded --> RelayEnd -> the EQ stream (socket)
//                                    <-- in: client packets, bounded ----
//
// Acks, resends and compression stay on the endpoint thread (the EQ stream's reliable layer). The struct strategy (the
// client version's encoders and decoders) runs on the zone thread: an encoder reads the zone's own objects (an item
// packet carries an ItemInstance pointer), so it must run where they live. What crosses the channel is what an
// EQStreamProxy hands its inner stream: encoded packets with emu opcodes going out, packets not yet decoded coming in
// (the opcode table maps emu to wire opcodes on the endpoint thread, read-only there).
//
// Bounds: each direction holds at most its capacity of packets. A push to a full direction overflows the relay: both
// ends then see the stream CLOSED, the endpoint closes the socket stream, and the zone takes its stock lost-link path
// (or holds the link death for a resume, C5-4b). Nothing is dropped silently from an open relay.
//
// Wakes: the zone side wakes the endpoint after each push (its uv_async_t), so packets go out at once. The endpoint
// does not wake the zone: the zone reads its clients' packets each tick (32 ms), as it does for a socket stream.
//
// Ends: RelayedStream::Close asks the endpoint to close the socket stream (after the packets queued before it); a
// RelayedStream destroyed without Close does the same (the zone let the player go). The far end going is seen through
// the state the endpoint copies from the socket stream each pass. Either end may go first; the channel is shared.

#include "common/eq_stream_intf.h"
#include "common/types.h"

#include <atomic>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

class StructStrategy;

namespace EQ::Net {

class RelayChannel {
public:
	static constexpr size_t kDefaultInCapacity  = 1024;  // client -> zone: a client sends little between two ticks
	static constexpr size_t kDefaultOutCapacity = 16384; // zone -> client: a resync burst (spawns, inventory) is large

	struct Item {
		std::unique_ptr<EQApplicationPacket> packet;
		bool                                 flag = true; // out: ack_req; in: already decoded (the hello the host read)
	};

	RelayChannel(
		uint32 remote_ip, uint16 remote_port, std::string remote_addr, size_t in_capacity = kDefaultInCapacity,
		size_t out_capacity = kDefaultOutCapacity
	);
	RelayChannel(const RelayChannel&)            = delete;
	RelayChannel& operator=(const RelayChannel&) = delete;

	uint32             RemoteIP() const { return m_remote_ip; }
	uint16             RemotePort() const { return m_remote_port; }
	const std::string& RemoteAddr() const { return m_remote_addr; }

	// --- zone side ---
	// Queues an encoded packet for the client. False (and the packet dropped) when the relay is closed, or full: then
	// the relay overflows (closed both ways).
	bool PushOut(std::unique_ptr<EQApplicationPacket> p, bool ack_req);
	// The oldest client packet, false when none.
	bool PopIn(Item& out);
	size_t InCount() const;
	void   ClearIn();
	// The zone closes the stream (Close): the endpoint closes the socket stream after the packets queued before.
	void CloseFromZone();
	// The zone side is gone (its RelayedStream destroyed): as CloseFromZone when it was not closed.
	void ZoneReleased();
	void Abandon() { m_abandoned.store(true, std::memory_order_release); }
	bool Abandoned() const { return m_abandoned.load(std::memory_order_acquire); }

	// --- endpoint side ---
	// Queues a client packet for the zone; `decoded` for one the endpoint already ran through the decoder (the hello).
	// False when the relay is closed, or full: then it overflows.
	bool PushIn(std::unique_ptr<EQApplicationPacket> p, bool decoded);
	// Hands every queued outgoing packet to fn, oldest first, outside the lock. The number handed.
	size_t DrainOut(const std::function<void(Item&)>& fn);
	size_t OutCount() const;
	// The socket stream's state and when it last heard the client (steady clock ms; -1 unknown), each endpoint pass.
	void SetEndpointState(EQStreamState state, int64 last_recv_ms);
	// The endpoint closed or lost the socket stream: the zone sees CLOSED from now on, and queued output is dropped.
	void EndpointGone();
	// Called after each accepted PushOut, under the lock (keep it short: uv_async_send). Cleared (empty) before what it
	// touches goes away; never called after SetWake({}) returns.
	void SetWake(std::function<void()> wake);

	// --- both ---
	// The state the zone sees: the socket stream's as last copied, CLOSING once the zone closed while it was still up,
	// CLOSED after an overflow or once the endpoint let it go.
	EQStreamState State() const;
	bool          ZoneClosed() const { return m_zone_closed.load(std::memory_order_acquire); }
	bool          ZoneGone() const { return m_zone_gone.load(std::memory_order_acquire); }
	bool          Overflowed() const { return m_overflowed.load(std::memory_order_acquire); }
	bool          EndpointClosed() const { return m_endpoint_gone.load(std::memory_order_acquire); }
	int64         LastRecvMs() const { return m_last_recv_ms.load(std::memory_order_acquire); }

	// the keepalive the zone asked for (Client::SetStreamKeepalive, C5-3); the endpoint applies it to the socket stream
	void   SetKeepaliveDelay(uint32 ms);
	uint32 KeepaliveDelay() const { return m_keepalive_ms.load(std::memory_order_acquire); }
	// true once per change (the endpoint's pass takes it)
	bool   TakeKeepaliveChange() { return m_keepalive_changed.exchange(false, std::memory_order_acq_rel); }

	struct Counters {
		uint64 in       = 0; // client packets relayed to the zone
		uint64 out      = 0; // packets relayed to the client
		uint64 refused  = 0; // pushes refused (closed or full)
	};
	Counters GetCounters() const;

private:
	void OverflowLocked();

	const uint32      m_remote_ip;
	const uint16      m_remote_port;
	const std::string m_remote_addr;
	const size_t      m_in_capacity;
	const size_t      m_out_capacity;

	mutable std::mutex    m_mutex; // the two queues, the wake and the counters
	std::deque<Item>      m_in;
	std::deque<Item>      m_out;
	std::function<void()> m_wake;
	Counters              m_counters;

	std::atomic<uint8>  m_state{static_cast<uint8>(ESTABLISHED)};
	std::atomic<int64>  m_last_recv_ms{-1};
	std::atomic<bool>   m_zone_closed{false};
	std::atomic<bool>   m_abandoned{false};
	std::atomic<bool>   m_zone_gone{false};
	std::atomic<bool>   m_overflowed{false};
	std::atomic<bool>   m_endpoint_gone{false};
	std::atomic<uint32> m_keepalive_ms{0};
	std::atomic<bool>   m_keepalive_changed{false};
};

// The zone's end: the Client's eqs. Every call is the zone thread's.
class RelayedStream : public EQStreamInterface {
public:
	// `structs` the client version's struct strategy (null: packets pass unchanged, as in the unit tests), `opcodes` its
	// opcode table (as the proxy had it).
	RelayedStream(
		std::shared_ptr<RelayChannel> channel, const StructStrategy* structs, OpcodeManager** opcodes,
		EQ::versions::ClientVersion version = EQ::versions::ClientVersion::RoF2
	);
	~RelayedStream() override; // the zone side is gone: the endpoint closes the socket stream

	RelayedStream(const RelayedStream&)            = delete;
	RelayedStream& operator=(const RelayedStream&) = delete;

	void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override; // a copy, encoded
	void FastQueuePacket(EQApplicationPacket** p, bool ack_req = true) override;  // encoded; *p becomes nullptr
	EQApplicationPacket* PopPacket() override;                                     // decoded
	void Abandon() { m_channel->Abandon(); }
	void Close() override;
	void ReleaseFromUse() override {}
	void RemoveData() override { m_channel->ClearIn(); }
	std::string GetRemoteAddr() const override { return m_channel->RemoteAddr(); }
	uint32 GetRemoteIP() const override { return m_channel->RemoteIP(); }
	uint16 GetRemotePort() const override { return m_channel->RemotePort(); }
	bool CheckState(EQStreamState state) override { return GetState() == state; }
	std::string Describe() const override;
	EQStreamState GetState() override { return m_channel->State(); }
	void SetOpcodeManager(OpcodeManager** opm) override { m_opcodes = opm; }
	OpcodeManager* GetOpcodeManager() const override { return m_opcodes ? *m_opcodes : nullptr; }
	const EQ::versions::ClientVersion ClientVersion() const override;
	Stats GetStats() const override;
	void ResetStats() override {}
	EQStreamManagerInterface* GetManager() const override { return m_manager.get(); } // a stand-in, never nullptr
	void SetKeepaliveDelay(uint32 ms) override { m_channel->SetKeepaliveDelay(ms); }
	uint32 GetKeepaliveDelay() const override { return m_channel->KeepaliveDelay(); }
	int64 MsSinceLastRecv() const override;

	const std::shared_ptr<RelayChannel>& Channel() const { return m_channel; }

private:
	std::shared_ptr<RelayChannel>             m_channel;
	const StructStrategy*                     m_structs;
	OpcodeManager**                           m_opcodes;
	EQ::versions::ClientVersion               m_version;
	std::shared_ptr<EQStreamInterface>        m_sink; // what the encoders queue to: the channel's out direction
	std::unique_ptr<EQStreamManagerInterface> m_manager;
};

// The endpoint's end: the socket stream (the EQ stream under the proxy the identifier made), on the endpoint thread.
class RelayEnd {
public:
	RelayEnd(std::shared_ptr<RelayChannel> channel, std::shared_ptr<EQStreamInterface> stream);
	~RelayEnd(); // clears the channel's wake; closes the socket stream when it is still open
	RelayEnd(const RelayEnd&)            = delete;
	RelayEnd& operator=(const RelayEnd&) = delete;

	// Sets the wake the zone side calls after each push (the endpoint's uv_async_t).
	void SetWake(std::function<void()> wake) { m_channel->SetWake(std::move(wake)); }

	// One pass: the keepalive the zone asked for, the zone's packets out (before any close it asked for), the client's
	// packets in, the state copied for the zone; then the close the zone asked for (or its side going), or an
	// overflow's. `now_ms` the steady clock.
	void Pump(int64 now_ms);
	// The relay has ended here: the socket stream is closed or lost. The endpoint drops it; the zone keeps the channel.
	bool Done() const { return m_done; }

	const std::shared_ptr<RelayChannel>&      Channel() const { return m_channel; }
	const std::shared_ptr<EQStreamInterface>& Stream() const { return m_stream; }

private:
	void Finish(bool close_stream);

	std::shared_ptr<RelayChannel>      m_channel;
	std::shared_ptr<EQStreamInterface> m_stream;
	bool                               m_done = false;
};

// The steady clock in milliseconds (the channel's last-heard times).
int64 RelaySteadyMs();

} // namespace EQ::Net
