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
#include "common/hailstone/resume_attach.h"

#include "common/hailstone/resync.h"
#include "common/hailstone_resume.h"

namespace hs::resume {

const char* HoldRefusalName(HoldRefusal r)
{
	switch (r) {
		case HoldRefusal::None:            return "held";
		case HoldRefusal::RuleOff:         return "Zone:ResumeHoldLinkDead is off";
		case HoldRefusal::NoCapability:    return "no resume (bit 3)";
		case HoldRefusal::NotOffered:      return "no offer sent yet";
		case HoldRefusal::NoSession:       return "no play session";
		case HoldRefusal::NotConnected:    return "not connected";
		case HoldRefusal::AlreadyBuffered: return "already on a buffer";
		case HoldRefusal::Zoning:          return "zoning";
		case HoldRefusal::LoggingOut:      return "logging out";
		case HoldRefusal::WindowOver:      return "the resume window is over";
	}
	return "?";
}

uint32 HoldWindowMs(uint32 linkdead_ms, int64 since_recv_ms)
{
	if (since_recv_ms < 0) {
		return linkdead_ms;
	}
	if (since_recv_ms >= static_cast<int64>(linkdead_ms)) {
		return 0;
	}
	return linkdead_ms - static_cast<uint32>(since_recv_ms);
}

HoldDecision DecideHold(const HoldInputs& in)
{
	HoldDecision d;
	if (!in.rule_on) {
		d.refusal = HoldRefusal::RuleOff;
	}
	else if (!in.has_cap) {
		d.refusal = HoldRefusal::NoCapability;
	}
	else if (!in.offered) {
		d.refusal = HoldRefusal::NotOffered;
	}
	else if (!in.has_session) {
		d.refusal = HoldRefusal::NoSession;
	}
	else if (!in.connected) {
		d.refusal = HoldRefusal::NotConnected;
	}
	else if (in.buffered) {
		d.refusal = HoldRefusal::AlreadyBuffered;
	}
	else if (in.zoning) {
		d.refusal = HoldRefusal::Zoning;
	}
	else if (in.logging_out) {
		d.refusal = HoldRefusal::LoggingOut;
	}
	else {
		d.window_ms = HoldWindowMs(in.linkdead_ms, in.since_recv_ms);
		if (d.window_ms < kMinHoldMs) {
			d.refusal   = HoldRefusal::WindowOver;
			d.window_ms = 0;
		}
	}
	return d;
}

AttachPlan PlanAttach(HelloCase kase, bool buffer_overflowed)
{
	AttachPlan p;
	if (kase != HelloCase::A1Connected && kase != HelloCase::A2Held) {
		return p;
	}
	p.attach         = true;
	p.from_hold      = kase == HelloCase::A2Held;
	p.accepted_flags = HAILSTONE_RESUME_ACCEPTED_SAME_HOST;
	p.resync_reason  = HAILSTONE_RESYNC_REASON_RECONNECT;
	p.resync_scope   = ResyncScopeFor(p.resync_reason, buffer_overflowed);
	p.resume_kind    = ResumeReconnect;
	return p;
}

const char* ResumeKindName(uint8 kind)
{
	switch (kind) {
		case ResumeMove:      return "move";
		case ResumeFailover:  return "failover";
		case ResumeReconnect: return "reconnect";
		case ResumeFresh:     return "fresh";
	}
	return "?";
}

uint32 NextResyncId(uint32 last)
{
	const uint32 next = last + 1;
	return next == 0 ? 1 : next;
}

} // namespace hs::resume
