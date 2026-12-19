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

// Placeholders and stream swaps (docs/server/zone-state.md 12, client-resume.md 7.3; slice S5-15).

#include "zone/client.h"
#include "zone/hailstone_resume_metrics.h"

#include "common/eqemu_logsys.h"
#include "common/net/buffered_stream.h"
#include "common/rulesys.h"

#ifdef _WINDOWS
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

namespace {

size_t ResumeBufferCapBytes()
{
	const int kb = RuleI(Zone, ResumeBufferKB);
	return kb > 0 ? static_cast<size_t>(kb) * 1024 : 0;
}

void DropStream(EQStreamInterface* s)
{
	if (!s) {
		return;
	}
	s->Close();
	s->ReleaseFromUse();
	delete s;
}

} // namespace

Client* Client::MakePlaceholder(EQ::versions::ClientVersion version, uint32 remote_ip, uint16 remote_port, uint32 wait_ms)
{
	auto buffer = new BufferedStream(ResumeBufferCapBytes(), version, remote_ip, remote_port);
	auto c      = new Client(buffer); // owns the buffer from here, as it owns any eqs
	buffer->OnLoss(HsResumeMetrics::BufferLoss); // C5-8

	c->m_buffered_stream = buffer;
	c->SetClientVersion(version);
	c->client_state = CLIENT_CONNECTED; // a real, connected Client from the load on (client-resume.md 7.3)
	if (wait_ms > 0) {
		c->m_placeholder_wait_timer.Start(wait_ms);
	}
	return c;
}

uint32 Client::PlaceholderWaitMs()
{
	const int s = RuleI(ZoneState, ResumeWaitSeconds);
	return s > 0 ? static_cast<uint32>(s) * 1000 : 0;
}

bool Client::IsPlaceholder() const
{
	return m_buffered_stream && m_buffered_stream->CheckState(ESTABLISHED); // not expired, not closed
}

Client::AttachResult Client::AttachStream(EQStreamInterface* stream, const std::function<void(Client*)>& before_flush)
{
	AttachResult r;
	if (!stream || stream == eqs) {
		return r;
	}
	if (client_state != CLIENT_CONNECTED || (m_buffered_stream && !IsPlaceholder())) {
		// too late: the wait ran out (or the buffer was closed), or the stock lost-link branch already took the player
		// link dead
		LogZoneState(
			"[{}] attach refused: [{}] (client_state [{}])",
			GetCleanName(),
			m_buffered_stream && m_buffered_stream->Expired() ? "the wait ran out"
				: (m_buffered_stream && !IsPlaceholder() ? "its buffer is closed" : "not connected"),
			static_cast<int>(client_state)
		);
		return r;
	}
	r.attached = true;

	EQStreamInterface* old    = eqs;
	BufferedStream*    buffer = m_buffered_stream;

	eqs               = stream;
	m_buffered_stream = nullptr;
	m_placeholder_wait_timer.Disable();
	ip   = eqs->GetRemoteIP();
	port = ntohs(eqs->GetRemotePort());
	// an offered client keeps the short keepalive on whatever stream it is on (C5-3): its client stays armed from the
	// offer it had, even if no fresh offer follows this attach (World:HailstoneResume off, no key)
	if (m_stream_keepalive_ms > 0) {
		eqs->SetKeepaliveDelay(m_stream_keepalive_ms);
	}

	if (before_flush) {
		before_flush(this);
	}

	if (buffer) {
		const auto& n     = buffer->GetCounters();
		r.from_buffer     = true;
		r.overflowed      = buffer->Overflowed();
		r.trimmed         = buffer->Trimmed();
		r.dropped_packets = n.trimmed_packets + n.dropped_packets;
		r.flushed_packets = buffer->Flush(eqs);
		if (r.overflowed) {
			LogZoneState(
				"[{}] attached after its buffer overflowed: [{}] packets lost ([{}] overflows, cap [{}] bytes); full resync",
				GetCleanName(),
				r.dropped_packets,
				n.overflows,
				buffer->CapBytes()
			);
		}
		else {
			LogZoneState(
				"[{}] attached: [{}] buffered packets delivered, [{}] replaceable dropped",
				GetCleanName(),
				r.flushed_packets,
				r.dropped_packets
			);
		}
	}

	DropStream(old); // the old stream (case A1) or the buffer
	return r;
}

EQStreamInterface* Client::HoldOnBuffer(uint32 wait_ms, bool keep_old)
{
	if (m_buffered_stream) {
		return nullptr;
	}

	const auto version = ClientVersion() != EQ::versions::ClientVersion::Unknown
		? ClientVersion()
		: (eqs ? eqs->ClientVersion() : EQ::versions::ClientVersion::RoF2);
	auto buffer = new BufferedStream(
		ResumeBufferCapBytes(),
		version,
		eqs ? eqs->GetRemoteIP() : 0,
		eqs ? eqs->GetRemotePort() : 0
	);
	buffer->SetOwnSpawnId(GetID());
	buffer->OnLoss(HsResumeMetrics::BufferLoss); // C5-8

	EQStreamInterface* old = eqs;
	eqs               = buffer;
	m_buffered_stream = buffer;
	if (wait_ms > 0) {
		m_placeholder_wait_timer.Start(wait_ms);
	}
	if (keep_old) {
		return old; // the caller's now (#resync hold parks it)
	}
	DropStream(old);
	return nullptr;
}

void Client::ProcessPlaceholderWait()
{
	if (!m_buffered_stream || m_buffered_stream->Expired()) {
		return;
	}

	// the entity id is set after the placeholder is built (the loader keeps the old one): own updates are not
	// replaceable
	m_buffered_stream->SetOwnSpawnId(GetID());

	if (m_placeholder_wait_timer.Enabled() && m_placeholder_wait_timer.Check(false)) {
		m_placeholder_wait_timer.Disable();
		LogZoneState(
			"[{}] no client attached within the wait; link dead as today ([{}] buffered packets dropped)",
			GetCleanName(),
			m_buffered_stream->BufferedPackets()
		);
		m_buffered_stream->Expire(); // reports CLOSED: Process's stock lost-link branch runs next
	}
}
