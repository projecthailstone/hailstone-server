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
#include "common/hailstone/resume_host.h"

#include "common/emu_opcodes.h"
#include "common/eq_packet.h"
#include "common/eq_stream_proxy.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/resume.h"
#include "common/net/relayed_stream.h"
#include "common/struct_strategy.h"
#include "fmt/format.h"

#include <algorithm>
#include <cstring>

// The host resume endpoint's routing (docs/server/zone-hosts.md 4.11; slice H5-5d). See resume_host.h.

namespace hs::resume {

// --- ZoneRegistry ---

ZoneRegistry& ZoneRegistry::Host()
{
	static ZoneRegistry registry; // process-wide (class H): written by the zone threads under its lock
	return registry;
}

uint64 ZoneRegistry::AddLoading(uint32 zone_id, uint16 instance_id, std::string name)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	Entry e;
	e.id          = m_next_id++;
	e.zone_id     = zone_id;
	e.instance_id = instance_id;
	e.name        = std::move(name);
	m_entries.push_back(std::move(e));
	return m_entries.back().id;
}

bool ZoneRegistry::SetRunning(uint64 id, AttachFn attach)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	for (auto& e : m_entries) {
		if (e.id == id) {
			e.running = true;
			e.attach  = std::move(attach);
			return true;
		}
	}
	return false;
}

void ZoneRegistry::Remove(uint64 id)
{
	AttachFn gone; // destroyed outside the lock
	std::lock_guard<std::mutex> lock(m_mutex);
	for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
		if (it->id == id) {
			gone = std::move(it->attach);
			m_entries.erase(it);
			return;
		}
	}
}

void ZoneRegistry::BackupBeat(uint32 zone_id, uint16 instance_id, Target owner, uint64 now_ms, uint64 timeout_ms)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_backups[{zone_id, instance_id}] = {std::move(owner), now_ms + timeout_ms};
}

void ZoneRegistry::ForgetBackup(uint32 zone_id, uint16 instance_id)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_backups.erase({zone_id, instance_id});
}

HelloZoneAnswer ZoneRegistry::Lookup(uint32 zone_id, uint16 instance_id, uint64 now_ms) const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	HelloZoneAnswer a;
	const Entry*    loading = nullptr;
	for (const auto& e : m_entries) {
		if (e.zone_id != zone_id || e.instance_id != instance_id) {
			continue;
		}
		if (e.running) {
			a.state  = HelloZone::Owned;
			a.detail = fmt::format("zone [{}] ({}/{}) runs on this host", e.name, zone_id, instance_id);
			return a;
		}
		loading = &e;
	}
	if (loading) {
		a.state  = HelloZone::Loading;
		a.detail = fmt::format("zone [{}] ({}/{}) is being built on this host", loading->name, zone_id, instance_id);
		return a;
	}
	auto it = m_backups.find({zone_id, instance_id});
	if (it != m_backups.end() && now_ms < it->second.until + 90000) {
		if (now_ms >= it->second.until) {
			a.state = HelloZone::Loading;
			a.detail = "backup awaiting promotion";
		} else if (ValidTarget(it->second.owner)) {
			a.owner = it->second.owner;
			a.detail = "primary heartbeats current";
		}
		return a;
	}
	a.detail = fmt::format("zone {}/{} does not run on this host", zone_id, instance_id);
	return a;
}

ZoneRegistry::AttachResult ZoneRegistry::Attach(
	uint32 zone_id, uint16 instance_id, std::unique_ptr<EQStreamInterface> stream
) const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	for (const auto& e : m_entries) {
		if (e.zone_id == zone_id && e.instance_id == instance_id && e.running && e.attach) {
			return e.attach(std::move(stream)) ? AttachResult::Taken : AttachResult::Refused;
		}
	}
	return AttachResult::NotRunning;
}

bool ZoneRegistry::Running(uint32 zone_id, uint16 instance_id) const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	for (const auto& e : m_entries) {
		if (e.zone_id == zone_id && e.instance_id == instance_id && e.running) {
			return true;
		}
	}
	return false;
}

std::vector<ZoneRegistry::Entry> ZoneRegistry::Entries() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_entries;
}

size_t ZoneRegistry::Size() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_entries.size();
}

void ZoneRegistry::Clear()
{
	std::vector<Entry> gone;
	std::lock_guard<std::mutex> lock(m_mutex);
	gone.swap(m_entries);
	m_backups.clear();
}

// --- HostResumeCore ---

HostResumeCore::Parts HostResumeCore::TakeApart(EQStreamInterface* identified)
{
	Parts parts;
	if (auto* proxy = dynamic_cast<EQStreamProxy*>(identified)) {
		parts.stream  = proxy->Inner();
		parts.structs = proxy->Structs();
		parts.opcodes = proxy->Opcodes();
		parts.version = proxy->ClientVersion();
		delete proxy; // its inner stream lives on in parts.stream
		return parts;
	}
	parts.stream.reset(identified);
	parts.opcodes = nullptr;
	parts.version = identified->ClientVersion();
	return parts;
}

HostResumeCore::HostResumeCore(ZoneRegistry& registry, Options options)
	: m_registry(registry), m_options(options), m_take_apart(&HostResumeCore::TakeApart)
{
}

HostResumeCore::~HostResumeCore()
{
	Shutdown();
}

void HostResumeCore::Add(EQStreamInterface* identified, uint64 now_ms)
{
	m_hellos.Add(identified, now_ms);
}

namespace {

void QueueAnswer(EQStreamInterface* stream, const std::vector<uint8>& bytes)
{
	if (bytes.empty()) {
		return;
	}
	auto* app = new EQApplicationPacket(OP_HailstoneResume, bytes.data(), static_cast<uint32>(bytes.size()));
	stream->FastQueuePacket(&app);
}

} // namespace

bool HostResumeCore::Answer(
	EQStreamInterface* stream, const uint8* data, size_t size, uint64 now_ms, uint32 now_s, const KeyRing* ring
)
{
	++m_counters.hellos;
	const auto d = m_gate.Route(
		data, size, stream->GetRemoteIP(), now_ms, now_s, ring, m_options.limits,
		[this, now_ms](uint32 zone_id, uint16 instance_id) { return m_registry.Lookup(zone_id, instance_id, now_ms); }
	);
	const auto& t     = d.token;
	const auto  where = HelloStreams::Where(stream);

	switch (d.verdict) {
		case HelloVerdict::Drop:
			++m_counters.dropped;
			LogInfo("Resume endpoint: hello from [{}] dropped at step 1, no answer: {}", where, d.detail);
			return false; // HelloStreams closes it after the linger

		case HelloVerdict::Routed:
			++m_counters.routed;
			LogInfo(
				"Resume endpoint: hello from [{}] attempt [{}] flags [{:#x}] for character [{}] zone [{}/{}]: routed, {}",
				where, d.hello.attempt, d.hello.flags, t.character_id, t.zone_id, t.instance_id, d.detail
			);
			Forward(stream, data, size, t.zone_id, t.instance_id, now_ms);
			return true; // taken apart: a relay, or answered and lingering

		case HelloVerdict::Refused:
		case HelloVerdict::Ready: // Route never gives it
			break;
	}

	QueueAnswer(stream, EncodeHelloAnswer(d));
	if (d.reason == HAILSTONE_RESUME_REFUSED_LOADING && d.step == 5) {
		// the zone is being built here: answered "loading" and closed after the linger like any refusal. Not held: the
		// client has ended this attempt and retries on a new session after retry_ms (client-resume.md 6.1), so a held
		// stream attached later would be a dead one that raised the token's generation (zone-hosts.md H5-5d)
		++m_counters.loading;
		LogInfo(
			"Resume endpoint: hello from [{}] attempt [{}] for character [{}] zone [{}/{}]: refused [4] (loading), retry "
			"[{}] ms: {}", where, d.hello.attempt, t.character_id, t.zone_id, t.instance_id, d.retry_ms, d.detail
		);
		return false; // closed after the linger
	}
	++m_counters.refused;
	LogInfo(
		"Resume endpoint: hello from [{}] attempt [{}] flags [{:#x}]: refused [{}] ({}) at step [{}] retry [{}]{}: {}{}",
		where, d.hello.attempt, d.hello.flags, d.reason, ResumeRefusalName(d.reason), d.step, d.retry_ms,
		d.target ? fmt::format(" owner [{}:{}]", d.target->host, d.target->port) : std::string(), d.detail,
		d.token_verified ? fmt::format(
			"; character [{}] zone [{}/{}] generation [{}] ip count [{}]", t.character_id, t.zone_id, t.instance_id,
			t.generation, d.ip_count
		) : fmt::format("; ip count [{}]", d.ip_count)
	);
	return false; // closed after the linger
}

void HostResumeCore::Forward(
	EQStreamInterface* identified, const uint8* hello, size_t size, uint32 zone_id, uint16 instance_id, uint64 now_ms
)
{
	const uint32      ip    = identified->GetRemoteIP();
	const uint16      port  = identified->GetRemotePort();
	const std::string addr  = identified->GetRemoteAddr();
	const std::string where = HelloStreams::Where(identified);
	Parts             parts = m_take_apart(identified); // `identified` may be gone now

	auto channel = std::make_shared<EQ::Net::RelayChannel>(
		ip, port, addr, m_options.in_capacity ? m_options.in_capacity : EQ::Net::RelayChannel::kDefaultInCapacity,
		m_options.out_capacity ? m_options.out_capacity : EQ::Net::RelayChannel::kDefaultOutCapacity
	);
	// the hello first: the zone's acceptor reads it as the stream's first request (already decoded here)
	channel->PushIn(std::make_unique<EQApplicationPacket>(OP_HailstoneResumeRequest, hello, static_cast<uint32>(size)), true);

	auto relayed = std::make_unique<EQ::Net::RelayedStream>(channel, parts.structs, parts.opcodes, parts.version);

	const auto result = m_registry.Attach(zone_id, instance_id, std::move(relayed));
	if (result != ZoneRegistry::AttachResult::Taken) {
		// the relayed stream is gone with the call (its channel too). The client gets the answer the zone would have
		// given: its inbox full is a zone that cannot take it yet (4, retry 500 ms), a zone gone is not owned (3), so it
		// retries at once rather than waiting out its 2 s answer wait and backing off
		++m_counters.attach_refused;
		const bool        full = result == ZoneRegistry::AttachResult::Refused;
		HailstoneResumeRefused r{};
		r.reason   = full ? HAILSTONE_RESUME_REFUSED_LOADING : HAILSTONE_RESUME_REFUSED_NOT_OWNER;
		r.retry_ms = full ? kHelloRetryLoadingMs : 0;
		const auto bytes = EncodeRefused(r, std::nullopt);
		if (parts.stream && parts.stream->CheckState(ESTABLISHED)) {
			auto* app = new EQApplicationPacket(OP_HailstoneResume, bytes.data(), static_cast<uint32>(bytes.size()));
			if (parts.structs) {
				parts.structs->Encode(&app, parts.stream, true); // as the proxy would have
			}
			else {
				parts.stream->FastQueuePacket(&app);
			}
			delete app; // a stream or encoder that did not take it
		}
		if (parts.stream) {
			m_lingering.push_back(Lingering_{parts.stream, now_ms + HelloStreams::kAnswerLingerMs});
		}
		LogWarning(
			"Resume endpoint: the stream from [{}] for zone [{}/{}] was not taken by the zone thread ({}): refused [{}] "
			"({}), closed after the linger", where, zone_id, instance_id,
			full ? "its inbox refused it" : "the zone went", r.reason, ResumeRefusalName(r.reason)
		);
		return;
	}
	auto end = std::make_unique<EQ::Net::RelayEnd>(channel, parts.stream);
	if (m_wake) {
		end->SetWake(m_wake); // zone packets queued before this are pumped at the end of this pass
	}
	m_relays.push_back(std::move(end));
	LogInfo("Resume endpoint: the stream from [{}] relayed to zone [{}/{}] ([{}] relays)", where, zone_id, instance_id, m_relays.size());
}

void HostResumeCore::Process(uint64 now_ms, uint32 now_s, const KeyRing* ring)
{
	m_hellos.Process(now_ms, [&](EQStreamInterface* stream, const uint8* data, size_t size, uint64 at_ms) {
		return Answer(stream, data, size, at_ms, now_s, ring);
	});

	for (auto it = m_lingering.begin(); it != m_lingering.end();) {
		const bool up = it->stream->CheckState(ESTABLISHED);
		if (up && now_ms < it->close_at) {
			++it;
			continue;
		}
		if (up) {
			it->stream->Close();
		}
		it = m_lingering.erase(it);
	}

	const int64 steady = EQ::Net::RelaySteadyMs();
	for (auto it = m_relays.begin(); it != m_relays.end();) {
		(*it)->Pump(steady);
		if ((*it)->Done()) {
			const auto& c = (*it)->Channel();
			const auto  n = c->GetCounters();
			LogInfo(
				"Resume endpoint: relay for [{}] ended ({}): [{}] packets in, [{}] out, [{}] refused{}",
				c->RemoteAddr(), c->ZoneGone() ? "the zone let it go" : c->ZoneClosed() ? "the zone closed it" :
				c->Overflowed() ? "overflowed" : "the client's stream ended", n.in, n.out, n.refused,
				c->Overflowed() ? " (overflow)" : ""
			);
			it = m_relays.erase(it);
			continue;
		}
		++it;
	}
}

void HostResumeCore::Shutdown()
{
	for (auto& l : m_lingering) {
		if (l.stream->CheckState(ESTABLISHED)) {
			l.stream->Close();
		}
	}
	m_lingering.clear();
	m_relays.clear(); // each RelayEnd closes its stream and clears its wake
	// streams still waiting for a hello: HelloStreams deletes them unclosed at its destruction; close them here
	m_hellos.Process(UINT64_MAX, {});
}

} // namespace hs::resume
