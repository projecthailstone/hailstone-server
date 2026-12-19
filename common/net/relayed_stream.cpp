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
#include "common/net/relayed_stream.h"
#include "common/net/eqstream.h"

#include "common/eq_packet.h"
#include "common/struct_strategy.h"

#include <chrono>
#include <utility>

// RelayedStream and its channel (docs/server/zone-hosts.md 4.11, slice H5-5d). See relayed_stream.h.

namespace EQ::Net {

int64 RelaySteadyMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

// --- RelayChannel ---

RelayChannel::RelayChannel(
	uint32 remote_ip, uint16 remote_port, std::string remote_addr, size_t in_capacity, size_t out_capacity
)
	: m_remote_ip(remote_ip), m_remote_port(remote_port), m_remote_addr(std::move(remote_addr)),
	  m_in_capacity(in_capacity ? in_capacity : 1), m_out_capacity(out_capacity ? out_capacity : 1)
{
}

void RelayChannel::OverflowLocked()
{
	m_overflowed.store(true, std::memory_order_release);
	m_in.clear();
	m_out.clear();
}

bool RelayChannel::PushOut(std::unique_ptr<EQApplicationPacket> p, bool ack_req)
{
	if (!p) {
		return false;
	}
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_overflowed.load(std::memory_order_acquire) || m_endpoint_gone.load(std::memory_order_acquire) ||
		m_zone_closed.load(std::memory_order_acquire)) {
		++m_counters.refused;
		return false;
	}
	if (m_out.size() >= m_out_capacity) {
		++m_counters.refused;
		OverflowLocked();
		if (m_wake) {
			m_wake(); // the endpoint closes the socket stream at once
		}
		return false;
	}
	m_out.push_back(Item{std::move(p), ack_req});
	++m_counters.out;
	if (m_wake) {
		m_wake();
	}
	return true;
}

bool RelayChannel::PopIn(Item& out)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_in.empty()) {
		return false;
	}
	out = std::move(m_in.front());
	m_in.pop_front();
	return true;
}

size_t RelayChannel::InCount() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_in.size();
}

void RelayChannel::ClearIn()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_in.clear();
}

void RelayChannel::CloseFromZone()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_zone_closed.exchange(true, std::memory_order_acq_rel)) {
		return;
	}
	if (m_wake) {
		m_wake();
	}
}

void RelayChannel::ZoneReleased()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_zone_closed.store(true, std::memory_order_release);
	m_zone_gone.store(true, std::memory_order_release);
	m_in.clear();
	if (m_wake) {
		m_wake();
	}
}

bool RelayChannel::PushIn(std::unique_ptr<EQApplicationPacket> p, bool decoded)
{
	if (!p) {
		return false;
	}
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_overflowed.load(std::memory_order_acquire) || m_zone_gone.load(std::memory_order_acquire)) {
		++m_counters.refused;
		return false;
	}
	if (m_in.size() >= m_in_capacity) {
		++m_counters.refused;
		OverflowLocked();
		return false;
	}
	m_in.push_back(Item{std::move(p), decoded});
	++m_counters.in;
	return true;
}

size_t RelayChannel::DrainOut(const std::function<void(Item&)>& fn)
{
	std::deque<Item> taken;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		taken.swap(m_out);
	}
	for (auto& item : taken) {
		if (fn) {
			fn(item);
		}
	}
	return taken.size();
}

size_t RelayChannel::OutCount() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_out.size();
}

void RelayChannel::SetEndpointState(EQStreamState state, int64 last_recv_ms)
{
	m_state.store(static_cast<uint8>(state), std::memory_order_release);
	if (last_recv_ms >= 0) {
		m_last_recv_ms.store(last_recv_ms, std::memory_order_release);
	}
}

void RelayChannel::EndpointGone()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_endpoint_gone.store(true, std::memory_order_release);
	m_out.clear();
}

void RelayChannel::SetWake(std::function<void()> wake)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_wake = std::move(wake);
}

EQStreamState RelayChannel::State() const
{
	if (m_overflowed.load(std::memory_order_acquire)) {
		return CLOSED;
	}
	const auto s = static_cast<EQStreamState>(m_state.load(std::memory_order_acquire));
	if (m_endpoint_gone.load(std::memory_order_acquire)) {
		return s == ESTABLISHED ? CLOSED : s;
	}
	if (m_zone_closed.load(std::memory_order_acquire) && s == ESTABLISHED) {
		return CLOSING;
	}
	return s;
}

void RelayChannel::SetKeepaliveDelay(uint32 ms)
{
	if (m_keepalive_ms.exchange(ms, std::memory_order_acq_rel) != ms) {
		m_keepalive_changed.store(true, std::memory_order_release);
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_wake) {
			m_wake();
		}
	}
}

RelayChannel::Counters RelayChannel::GetCounters() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_counters;
}

// --- RelayedStream ---

namespace {

// What the encoders queue to: the channel's out direction. An encoder may queue several packets per packet it is given.
class RelaySink : public EQStreamInterface {
public:
	explicit RelaySink(std::shared_ptr<RelayChannel> channel) : m_channel(std::move(channel)) {}

	void QueuePacket(const EQApplicationPacket* p, bool ack_req = true) override
	{
		if (p) {
			m_channel->PushOut(std::unique_ptr<EQApplicationPacket>(p->Copy()), ack_req);
		}
	}
	void FastQueuePacket(EQApplicationPacket** p, bool ack_req = true) override
	{
		if (p && *p) {
			m_channel->PushOut(std::unique_ptr<EQApplicationPacket>(*p), ack_req);
			*p = nullptr;
		}
	}
	EQApplicationPacket* PopPacket() override { return nullptr; }
	void Close() override {}
	void ReleaseFromUse() override {}
	void RemoveData() override {}
	std::string GetRemoteAddr() const override { return m_channel->RemoteAddr(); }
	uint32 GetRemoteIP() const override { return m_channel->RemoteIP(); }
	uint16 GetRemotePort() const override { return m_channel->RemotePort(); }
	bool CheckState(EQStreamState state) override { return m_channel->State() == state; }
	std::string Describe() const override { return "RelaySink"; }
	EQStreamState GetState() override { return m_channel->State(); }
	void SetOpcodeManager(OpcodeManager**) override {}
	OpcodeManager* GetOpcodeManager() const override { return nullptr; }
	Stats GetStats() const override { return Stats{}; }
	void ResetStats() override {}
	EQStreamManagerInterface* GetManager() const override { return nullptr; }

private:
	std::shared_ptr<RelayChannel> m_channel;
};

class RelayManager : public EQStreamManagerInterface {
public:
	RelayManager() : EQStreamManagerInterface(EQStreamManagerInterfaceOptions()) {}
	void SetOptions(const EQStreamManagerInterfaceOptions& options) override { m_options = options; }
};

} // namespace

RelayedStream::RelayedStream(
	std::shared_ptr<RelayChannel> channel, const StructStrategy* structs, OpcodeManager** opcodes,
	EQ::versions::ClientVersion version
)
	: m_channel(std::move(channel)), m_structs(structs), m_opcodes(opcodes), m_version(version),
	  m_sink(std::make_shared<RelaySink>(m_channel)), m_manager(std::make_unique<RelayManager>())
{
}

RelayedStream::~RelayedStream()
{
	m_channel->ZoneReleased();
}

void RelayedStream::QueuePacket(const EQApplicationPacket* p, bool ack_req)
{
	if (!p) {
		return;
	}
	EQApplicationPacket* c = p->Copy();
	FastQueuePacket(&c, ack_req);
}

void RelayedStream::FastQueuePacket(EQApplicationPacket** p, bool ack_req)
{
	if (!p || !*p) {
		return;
	}
	if (m_structs) {
		m_structs->Encode(p, m_sink, ack_req); // takes the packet (as EQStreamProxy's); queues what it makes to the sink
		return;
	}
	m_sink->FastQueuePacket(p, ack_req);
}

EQApplicationPacket* RelayedStream::PopPacket()
{
	RelayChannel::Item item;
	if (!m_channel->PopIn(item)) {
		return nullptr;
	}
	EQApplicationPacket* p = item.packet.release();
	if (m_structs && !item.flag) {
		m_structs->Decode(p);
	}
	return p;
}

void RelayedStream::Close()
{
	m_channel->CloseFromZone();
}

std::string RelayedStream::Describe() const
{
	return std::string("Relayed ") + (m_structs ? m_structs->Describe() : std::string("stream"));
}

const EQ::versions::ClientVersion RelayedStream::ClientVersion() const
{
	return m_structs ? m_structs->ClientVersion() : m_version;
}

EQStreamInterface::Stats RelayedStream::GetStats() const
{
	Stats s{};
	return s;
}

int64 RelayedStream::MsSinceLastRecv() const
{
	const int64 last = m_channel->LastRecvMs();
	if (last < 0) {
		return -1;
	}
	const int64 since = RelaySteadyMs() - last;
	return since < 0 ? 0 : since;
}

// --- RelayEnd ---

RelayEnd::RelayEnd(std::shared_ptr<RelayChannel> channel, std::shared_ptr<EQStreamInterface> stream)
	: m_channel(std::move(channel)), m_stream(std::move(stream))
{
}

RelayEnd::~RelayEnd()
{
	m_channel->SetWake({});
	if (!m_done) {
		Finish(true);
	}
}

void RelayEnd::Finish(bool close_stream)
{
	if (m_done) {
		return;
	}
	m_done = true;
	if (m_channel->Abandoned()) {
		if (auto* stream = dynamic_cast<EQStream*>(m_stream.get())) {
			stream->Abandon();
		}
		close_stream = false;
	}
	if (close_stream && m_stream && m_stream->CheckState(ESTABLISHED)) {
		m_stream->Close();
	}
	if (m_stream) {
		m_channel->SetEndpointState(m_stream->GetState(), -1);
	}
	m_channel->EndpointGone();
	m_stream.reset();
}

void RelayEnd::Pump(int64 now_ms)
{
	if (m_done || !m_stream) {
		return;
	}
	if (m_channel->TakeKeepaliveChange()) {
		m_stream->SetKeepaliveDelay(m_channel->KeepaliveDelay());
	}

	// the zone's packets, before any close it asked for after them. The close is read BEFORE the drain: the zone thread
	// pushes while this runs, so a close read after the drain may follow packets the drain did not see (a camp's
	// OP_LogoutReply then the close); such a close is acted on at the next pass, after one more drain (its CloseFromZone
	// wakes the endpoint).
	const bool zone_closed = m_channel->ZoneClosed();
	const bool up          = m_stream->CheckState(ESTABLISHED);
	m_channel->DrainOut([this, up](RelayChannel::Item& item) {
		if (up) {
			EQApplicationPacket* p = item.packet.release();
			m_stream->FastQueuePacket(&p, item.flag);
			delete p; // a stream that did not take it
		}
	});

	// the client's packets
	while (EQApplicationPacket* p = m_stream->PopPacket()) {
		if (!m_channel->PushIn(std::unique_ptr<EQApplicationPacket>(p), false)) {
			break; // overflowed (or the zone side is gone): handled below
		}
	}

	const EQStreamState state = m_stream->GetState();
	const int64         since = m_stream->MsSinceLastRecv();
	m_channel->SetEndpointState(state, since >= 0 ? now_ms - since : -1);

	if (m_channel->Overflowed() || zone_closed) { // an overflow has emptied both queues: nothing is owed after it
		Finish(true);
		return;
	}
	if (state != ESTABLISHED && state != UNESTABLISHED) {
		Finish(false); // the far end went, or the stream is closing: the zone sees it in the state
	}
}

} // namespace EQ::Net
