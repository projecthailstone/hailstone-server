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

// Same-host attach and the held link death, the pure part (docs/server/client-resume.md 7.3 cases A1 and A2, 7.4,
// 7.5; slice C5-4b). The zone side is zone/hailstone_resume_attach.cpp (Client::HoldLinkDeadForResume,
// Client::ProcessResumeHold, Client::AttachResume).
//
// The held lost-link branch (A2). When a client's stream stops being ESTABLISHED, the stock branch
// (client_process.cpp) runs OnDisconnect(true) at once: the player leaves its group, the merc is depopped, quests see
// EVENT_DISCONNECT, and a resume can no longer put it back. For a client that may still resume the zone holds that
// branch instead (DecideHold): it shows only what other players see of a link death (the Linkdead appearance, the LD
// AI, the link-dead timer) and keeps what the zone sends the player in a BufferedStream (S5-15). The hold lasts the
// rest of the resume window: Zone:ClientLinkdeadMS counted from the last datagram the client sent (HoldWindowMs). A
// hello in that time attaches (case A2); when it runs out the held parts run in the stock order (the group's "has gone
// linkdead", OnDisconnect(true)) and the stock link-dead logout follows.
//
// The answer (7.5). An attach of case A1 (the old stream still up) or A2 (held) is answered in one burst: `accepted`
// (same host, the player's entity id, the resync id that follows), what the buffer kept (A2), the resync bracket with
// reason 3 (same-host reconnect, every scope: what went to the dead stream was lost), and a fresh offer. Nothing of the
// zone-in runs (7.4, the A column): no database work, no EVENT_ENTER_ZONE or EVENT_CONNECT; the event bus gets
// `player.resume` {kind reconnect} once.

#include "common/hailstone/resume_hello.h"
#include "common/types.h"

#include <cstdint>

namespace hs::resume {

// A hold shorter than this is not worth it: the window is over, take the stock branch.
constexpr uint32 kMinHoldMs = 1000;

// What the zone knows of a client whose stream just stopped being ESTABLISHED (or that a GM holds, `#resync hold`).
struct HoldInputs {
	bool  rule_on        = false; // Zone:ResumeHoldLinkDead
	bool  has_cap        = false; // capability bit 3 granted at the world login
	bool  offered        = false; // at least one resume offer went out to it (C5-3): its client is armed
	bool  has_session    = false; // a play session (the token's `session`), non-zero
	bool  connected      = false; // CLIENT_CONNECTED (not connecting, kicked, link dead or disconnected)
	bool  buffered       = false; // already on a BufferedStream (held, or a placeholder: its wait governs)
	bool  zoning         = false; // it is leaving for another zone (bZoning)
	bool  logging_out    = false; // a finished camp or an instant logout (instalog): the player meant to go
	int64 since_recv_ms  = -1;    // since the client last sent anything; -1 unknown (then the whole window)
	uint32 linkdead_ms   = 0;     // Zone:ClientLinkdeadMS: the resume window
};

enum class HoldRefusal : uint8 {
	None,
	RuleOff,
	NoCapability,
	NotOffered,
	NoSession,
	NotConnected,
	AlreadyBuffered,
	Zoning,
	LoggingOut,
	WindowOver,
};
const char* HoldRefusalName(HoldRefusal r);

struct HoldDecision {
	HoldRefusal refusal   = HoldRefusal::None;
	uint32      window_ms = 0; // the hold's length (the link-dead timer), when held
	bool Hold() const { return refusal == HoldRefusal::None; }
};

// The rest of the resume window: Zone:ClientLinkdeadMS from the client's last datagram (the whole window when that
// is unknown), never negative.
uint32 HoldWindowMs(uint32 linkdead_ms, int64 since_recv_ms);

// Whether to hold, in this order: the rule, the capability, an offer, a session, the client's state (connected, not
// buffered, not zoning, not logging out), then a window of at least kMinHoldMs left.
HoldDecision DecideHold(const HoldInputs& in);

// What an attach of a same-host case does (7.3, 7.5, 10.1).
struct AttachPlan {
	bool   attach        = false; // A1 or A2; every other case is not this slice's (C5-5, C5-6)
	bool   from_hold     = false; // A2: undo the hold (LD AI stopped, Linkdead appearance 0, timer cancelled)
	uint32 accepted_flags = 0;    // HAILSTONE_RESUME_ACCEPTED_*: same host
	uint32 resync_reason = 0;     // HAILSTONE_RESYNC_REASON_RECONNECT
	uint32 resync_scope  = 0;     // every scope (ResyncScopeFor)
	uint8  resume_kind   = 0;     // the player.resume event's kind (ResumeKind)
};
AttachPlan PlanAttach(HelloCase kase, bool buffer_overflowed);

// player.resume's kind (client-resume.md 7.4): the event bus's extra_data, and its name its data.
enum ResumeKind : uint8 { ResumeMove = 1, ResumeFailover = 2, ResumeReconnect = 3, ResumeFresh = 4 };
const char* ResumeKindName(uint8 kind);

// The resync id SendResync hands out next after `last` (it counts up and skips 0): the `accepted` sent before the
// bracket names it.
uint32 NextResyncId(uint32 last);

} // namespace hs::resume
