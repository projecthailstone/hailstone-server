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

// The host resume endpoint, the part without sockets (docs/server/zone-hosts.md 4.11, client-resume.md 7.2; slice
// H5-5d). A zone host has one UDP endpoint, the first port of its block, that takes a resume hello for any zone the
// host runs or is building: a backup host has no port of the zone open before it takes the zone over, and a client
// resuming after a move or a takeover knows only the host. The endpoint's thread (zone/host_resume_endpoint.h) owns
// the socket; this is what it runs on each stream the identifier matched to RoF2_resume:
//
//   1. HelloStreams: the stream's first OP_HailstoneResumeRequest within 2 s (else closed, no answer).
//   2. HelloGate::Route: client-resume.md 5.4 steps 1-5 in order (drop a stranger; per address; the token's MAC;
//      per character and expiry; the zone), so a refusal here is the one the zone would give.
//   3. By the token's zone and instance, from the ZoneRegistry the host's zone threads keep:
//      - running here: the stream becomes a relay (common/net/relayed_stream.h): the socket stream stays here, the
//        zone thread gets a RelayedStream with the hello as its first packet, posted to its inbox (Attach). The zone's
//        own acceptor then runs all seven checks and attaches it to the player's Client, or refuses it, as it does
//        for a hello on its own port;
//      - being built here (a zone thread started, its zone not up yet): answered `refused` 4 (loading, retry 500 ms)
//        and closed after the answer's linger, as every refusal. It is NOT held for the zone: the Hailstone client
//        ends an attempt on any refusal and retries reason 4 on a new session after retry_ms (client-resume.md 6.1),
//        so a held stream would be one the client has left; attaching it (should the client's disconnect be lost)
//        would raise the token's generation and get the client's real retry refused 6, ending the resume;
//      - neither: answered `refused` 3 (not owner), with the owner's endpoint once placement knows it (H5-7).
//
// Everything here runs on the endpoint thread except the ZoneRegistry, which the zone threads write.

#include "common/eq_stream_intf.h"
#include "common/hailstone/resume_hello.h"
#include "common/types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <string>
#include <vector>

class OpcodeManager;
class StructStrategy;

namespace EQ::Net {
class RelayChannel;
class RelayEnd;
}

namespace hs::resume {

// The zones of this host, as the resume endpoint routes to them. Process-wide (Host()); a zone thread adds its zone as
// "loading" when it knows the zone's id, makes it "running" once it can take streams, and removes it before it ends.
class ZoneRegistry {
public:
	// Hands a relayed stream to the zone thread (Attach: posted to its inbox, run at its tick boundary). False when the
	// zone thread refused it (its inbox full or closed): the stream is destroyed with the call, so the endpoint closes
	// the client's stream.
	using AttachFn = std::function<bool(std::unique_ptr<EQStreamInterface> stream)>;

	struct Entry {
		uint64      id          = 0;
		uint32      zone_id     = 0;
		uint16      instance_id = 0;
		std::string name;
		bool        running = false;
		AttachFn    attach;
	};

	static ZoneRegistry& Host();

	// A zone thread's zone: being built. Its id (for Running and Remove).
	uint64 AddLoading(uint32 zone_id, uint16 instance_id, std::string name);
	// The zone is up and its thread takes streams through attach.
	bool   SetRunning(uint64 id, AttachFn attach);
	void   Remove(uint64 id);

	// 5.4 step 5 as this host answers it. With two entries for one zone (a restart: the old thread not gone yet) the
	// running one wins.
	void BackupBeat(uint32 zone_id, uint16 instance_id, Target owner, uint64 now_ms, uint64 timeout_ms);
	void ForgetBackup(uint32 zone_id, uint16 instance_id);
	HelloZoneAnswer Lookup(uint32 zone_id, uint16 instance_id, uint64 now_ms = 0) const;
	// Hands `stream` to the running zone's thread, under the registry's lock: a zone thread removes its entry (under the
	// same lock) before it ends, so the attach never reaches a zone thread that is gone. False: the zone does not run
	// here, or its thread refused it (the stream is destroyed either way).
	enum class AttachResult : uint8 { Taken, Refused, NotRunning };
	AttachResult    Attach(uint32 zone_id, uint16 instance_id, std::unique_ptr<EQStreamInterface> stream) const;
	bool            Running(uint32 zone_id, uint16 instance_id) const;
	std::vector<Entry> Entries() const;
	size_t             Size() const;
	void               Clear(); // tests

private:
	struct Backup { Target owner; uint64 until; };
	std::map<std::pair<uint32, uint16>, Backup> m_backups;
	mutable std::mutex m_mutex;
	std::vector<Entry> m_entries;
	uint64             m_next_id = 1;
};

class HostResumeCore {
public:
	struct Options {
		HelloLimits limits;
		size_t      in_capacity  = 0; // RelayChannel's (0: its defaults)
		size_t      out_capacity = 0;
	};

	// The identified stream's parts: the socket stream the relay keeps here, and the struct strategy and opcode table
	// the zone side runs. The default takes an EQStreamProxy apart (the proxy is deleted, its inner stream kept); any
	// other stream (the unit tests') is kept whole with no struct strategy.
	struct Parts {
		std::shared_ptr<EQStreamInterface> stream;
		const StructStrategy*              structs = nullptr;
		OpcodeManager**                    opcodes = nullptr;
		EQ::versions::ClientVersion        version = EQ::versions::ClientVersion::RoF2;
	};
	static Parts TakeApart(EQStreamInterface* identified);

	struct Counters {
		uint64 hellos    = 0; // hellos read (step 1 passed or not)
		uint64 dropped   = 0; // step 1: no answer
		uint64 refused   = 0; // answered refused here (loading counted in loading, a failed hand-over in attach_refused)
		uint64 loading   = 0; // answered loading (reason 4) for a zone being built here
		uint64 routed    = 0; // relays handed to a zone thread
		uint64 attach_refused = 0; // the hand-over failed (inbox full: answered 4; the zone went: answered 3)
	};

	HostResumeCore(ZoneRegistry& registry, Options options);
	~HostResumeCore(); // Shutdown
	HostResumeCore(const HostResumeCore&)            = delete;
	HostResumeCore& operator=(const HostResumeCore&) = delete;

	// Takes a stream the identifier matched to a resume patch.
	void Add(EQStreamInterface* identified, uint64 now_ms);
	// One pass: hellos read and routed, held hellos attached or closed, every relay pumped. `ring` the host's resume keys
	// (null: every token refused, reason 1); `now_ms` a steady clock, `now_s` unix seconds.
	void Process(uint64 now_ms, uint32 now_s, const KeyRing* ring);
	// Closes every stream and relay (the endpoint is stopping; the zone threads have ended)
	void Shutdown();

	// The wake each relay's zone side calls after a push (the endpoint's uv_async_t); set before the first Add.
	void SetWake(std::function<void()> wake) { m_wake = std::move(wake); }
	// Tests: how a stream is taken apart (default TakeApart)
	void SetTakeApart(std::function<Parts(EQStreamInterface*)> fn) { m_take_apart = std::move(fn); }

	size_t Pending() const { return m_hellos.Held(); } // streams waiting for (or lingering after) their hello
	size_t Lingering() const { return m_lingering.size(); } // answered after a failed hand-over, closed after the linger
	size_t Relays() const { return m_relays.size(); }
	bool   Busy() const { return Pending() + Lingering() + Relays() > 0; }
	const Counters& GetCounters() const { return m_counters; }
	HelloGate&      Gate() { return m_gate; }

private:
	struct Lingering_ {
		std::shared_ptr<EQStreamInterface> stream; // the socket stream, taken apart from its proxy
		uint64                             close_at = 0;
	};

	bool Answer(EQStreamInterface* stream, const uint8* data, size_t size, uint64 now_ms, uint32 now_s, const KeyRing* ring);
	// Makes the relay and hands its zone side to the zone thread; takes `identified` either way. A hand-over that fails
	// is answered here (4 when the zone's inbox is full, 3 when the zone went) and the stream lingers, then is closed.
	void Forward(
		EQStreamInterface* identified, const uint8* hello, size_t size, uint32 zone_id, uint16 instance_id, uint64 now_ms
	);

	ZoneRegistry&                                 m_registry;
	Options                                       m_options;
	HelloGate                                     m_gate;
	HelloStreams                                  m_hellos;
	std::vector<Lingering_>                       m_lingering;
	std::vector<std::unique_ptr<EQ::Net::RelayEnd>> m_relays;
	std::function<void()>                         m_wake;
	std::function<Parts(EQStreamInterface*)>      m_take_apart;
	Counters                                      m_counters;
};

} // namespace hs::resume
