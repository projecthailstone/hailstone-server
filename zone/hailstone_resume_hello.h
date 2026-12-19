#pragma once

// The resume acceptor (docs/server/client-resume.md 5.4, 7.1 and 7.3; slice C5-4a). The zone registers the
// RoF2_resume signature (RegisterResumePatches) beside the stock ones; a stream it identifies is a resume attempt whose
// first packet is the 136-byte hello. The zone main loop hands each such stream here instead of making a Client, so
// no entity id is handed out and no destructor closes anything of the player's.
//
// The acceptor reads the hello, runs the checks of 5.4 in order (hs::resume::HelloGate, common/hailstone/resume_hello.h)
// and answers:
//   - step 1 failed (not a hello of ours): no answer; the stream is closed;
//   - a refusal: `refused` with its reason (and retry, and the owner's endpoint for reason 3), then closed;
//   - every check passed, case A1 or A2 (same host, slice C5-4b): the stream is attached to the player's Client
//     (Client::AttachResume) and answered with the burst of 7.5: `accepted` with the resync id, the buffer, the
//     resync bracket, a fresh offer. The Client owns the stream from then on. If the case changed since the gate
//     (the client went link dead the stock way in between), `refused` 5 instead;
//   - every check passed, a seamless move's placeholder (case B, C5-5): attached once it is built and the player's
//     input up to its fence has run (zone_move_z::ForHello); until then the hello is held (at most
//     hs::resume::move::kHelloHoldMaxMs), then `refused` 4 (loading, retry) with the floor put back
//     (HelloGate::Undo). The attach is AttachResume's burst with the planned move's resync;
//   - every check passed, any other placeholder (C, C5-6): `accepted` with resync_id 0, nothing attached
//     ("accepted-ready"), and the stream is closed.
// A stream is closed a short while after its answer (kAnswerLingerMs) so the reliable layer can resend the answer,
// or at once when the far end goes. One Info line per hello: "Resume hello from [ip:port] ...".

#include "common/hailstone/resume_hello.h"
#include "common/types.h"

#include <string>
#include <string_view>
#include <vector>

class EQApplicationPacket;
class EQStreamInterface;

class HsResumeAcceptor {
public:
	static constexpr uint64 kHelloWaitMs    = hs::resume::HelloStreams::kHelloWaitMs;
	static constexpr uint64 kAnswerLingerMs = hs::resume::HelloStreams::kAnswerLingerMs;

	HsResumeAcceptor() = default;
	~HsResumeAcceptor(); // held hellos' streams are deleted without closing (as HelloStreams does at exit)
	HsResumeAcceptor(const HsResumeAcceptor&) = delete;
	HsResumeAcceptor& operator=(const HsResumeAcceptor&) = delete;

	// The zone main loop's branch: takes an identified stream whose patch is a resume patch (true), else leaves it to
	// the caller, which makes a Client for it (false). The lifecycle is hs::resume::HelloStreams (unit-tested).
	bool Route(EQStreamInterface* stream, std::string_view patch);
	// Takes a resume stream the zone host's resume endpoint relayed here (H5-5d, zone-hosts.md 4.11: a RelayedStream
	// whose first packet is the hello the endpoint read): handled exactly as one identified on the zone's own port.
	void AddRelayed(EQStreamInterface* stream);
	// Every pass of the zone main loop: reads hellos, answers, closes.
	void Process();

	size_t Held() const { return m_streams.Held(); }
	hs::resume::HelloGate& Gate() { return m_gate; }

	// The checks of 5.4 on one hello from `stream`'s address, with this zone as the host: returns the decision and
	// queues its answer on `stream` (nothing for a drop), or attaches `stream` to the player's Client (A1, A2) and
	// answers with the burst; then TookLast() is true and the stream is the Client's. Logs the Info line.
	hs::resume::HelloDecision Answer(EQStreamInterface* stream, const uint8* data, size_t size, uint64 now_ms);
	bool TookLast() const { return m_last_taken; }

	size_t HelloHolds() const { return m_holds.size(); }

private:
	// C5-5: a hello for a seamless move's placeholder that waits for it (its stream is ours meanwhile)
	struct HelloHold {
		EQStreamInterface*        stream  = nullptr;
		hs::resume::HelloDecision d;
		uint64                    held_ms = 0;
	};
	// Attaches a held (or just read) hello to its placeholder; false when it could not (refused and handed back)
	bool AttachMove(EQStreamInterface* stream, hs::resume::HelloDecision& d, uint64 held_ms, uint64 now_ms);
	// `over`: the placeholder failed for good (refused 5, no retry); else refused 4 (loading), retry 500 ms
	void RefuseHeld(
		EQStreamInterface* stream, hs::resume::HelloDecision& d, const std::string& why, uint64 now_ms, bool over = false
	);
	void ProcessHolds();

	hs::resume::HelloStreams m_streams; // held streams; deleted without closing at exit
	std::vector<HelloHold>   m_holds;
	hs::resume::HelloGate    m_gate;
	bool                     m_last_taken = false; // the last Answer attached its stream
};
