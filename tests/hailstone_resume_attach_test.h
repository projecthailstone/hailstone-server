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

// Same-host attach and the held link death, slice C5-4b (docs/server/client-resume.md 7.3 A1 and A2, 7.4, 7.5): the
// hold's decision in its order (each refusal, and that an earlier one wins), the rest of the resume window from the
// last datagram, the attach plan per case (same host, reason 3, every scope, kind reconnect; nothing for the cases of
// C5-5 and C5-6), the resync id the `accepted` names, `accepted` encoded with it, and the event bus's player.resume.
// The zone side (Client::HoldLinkDeadForResume, AttachResume) is the zone CLI test tests:client-resume-attach.

#include "common/hailstone/resume.h"
#include "common/hailstone/resume_attach.h"
#include "common/hailstone/resume_hello.h"
#include "common/hailstone_resume.h"
#include "zone/event_bus.h"

#include "cppunit/cpptest.h"

#include <string>

class HailstoneResumeAttachTest : public Test::Suite {
	typedef void (HailstoneResumeAttachTest::*TestFunction)(void);

public:
	HailstoneResumeAttachTest()
	{
		TEST_ADD(HailstoneResumeAttachTest::WindowTest);
		TEST_ADD(HailstoneResumeAttachTest::HoldOrderTest);
		TEST_ADD(HailstoneResumeAttachTest::PlanTest);
		TEST_ADD(HailstoneResumeAttachTest::AcceptedTest);
		TEST_ADD(HailstoneResumeAttachTest::EventTest);
	}

private:
	static hs::resume::HoldInputs Holdable()
	{
		hs::resume::HoldInputs in;
		in.rule_on       = true;
		in.has_cap       = true;
		in.offered       = true;
		in.has_session   = true;
		in.connected     = true;
		in.since_recv_ms = 60000; // a stream that went stale (60 s without data)
		in.linkdead_ms   = 90000;
		return in;
	}

	// The hold lasts the rest of Zone:ClientLinkdeadMS from the client's last datagram: 30 s after a stale stream
	// (60 s without data), the whole window for a stream closed at once or when the time is unknown, none once it is
	// over.
	void WindowTest()
	{
		namespace hr = hs::resume;
		TEST_ASSERT_EQUALS(hr::HoldWindowMs(90000, 60000), 30000u);
		TEST_ASSERT_EQUALS(hr::HoldWindowMs(90000, 0), 90000u);
		TEST_ASSERT_EQUALS(hr::HoldWindowMs(90000, -1), 90000u);
		TEST_ASSERT_EQUALS(hr::HoldWindowMs(90000, 90000), 0u);
		TEST_ASSERT_EQUALS(hr::HoldWindowMs(90000, 120000), 0u);
		TEST_ASSERT_EQUALS(hr::HoldWindowMs(0, 10), 0u);

		auto in = Holdable();
		auto d  = hr::DecideHold(in);
		TEST_ASSERT(d.Hold());
		TEST_ASSERT_EQUALS(d.window_ms, 30000u);

		// less than kMinHoldMs left: the window is over, the stock branch
		in.since_recv_ms = 90000 - hr::kMinHoldMs + 1;
		d                = hr::DecideHold(in);
		TEST_ASSERT(!d.Hold());
		TEST_ASSERT(d.refusal == hr::HoldRefusal::WindowOver);
		TEST_ASSERT_EQUALS(d.window_ms, 0u);
		in.since_recv_ms = 90000 - hr::kMinHoldMs;
		d                = hr::DecideHold(in);
		TEST_ASSERT(d.Hold() && d.window_ms == hr::kMinHoldMs);
	}

	// Each refusal, in the order of DecideHold: an earlier one wins over every later one.
	void HoldOrderTest()
	{
		namespace hr = hs::resume;
		using R      = hr::HoldRefusal;
		struct Row {
			R    refusal;
			void (*spoil)(hr::HoldInputs&);
		};
		const Row rows[] = {
			{R::RuleOff, [](hr::HoldInputs& i) { i.rule_on = false; }},
			{R::NoCapability, [](hr::HoldInputs& i) { i.has_cap = false; }},
			{R::NotOffered, [](hr::HoldInputs& i) { i.offered = false; }},
			{R::NoSession, [](hr::HoldInputs& i) { i.has_session = false; }},
			{R::NotConnected, [](hr::HoldInputs& i) { i.connected = false; }},
			{R::AlreadyBuffered, [](hr::HoldInputs& i) { i.buffered = true; }},
			{R::Zoning, [](hr::HoldInputs& i) { i.zoning = true; }},
			{R::LoggingOut, [](hr::HoldInputs& i) { i.logging_out = true; }},
			{R::WindowOver, [](hr::HoldInputs& i) { i.since_recv_ms = 100000; }},
		};
		const size_t n = sizeof(rows) / sizeof(rows[0]);
		for (size_t i = 0; i < n; ++i) {
			// this row's fault alone
			auto in = Holdable();
			rows[i].spoil(in);
			auto d = hr::DecideHold(in);
			TEST_ASSERT_MSG(d.refusal == rows[i].refusal, hr::HoldRefusalName(rows[i].refusal));
			TEST_ASSERT(!d.Hold() && d.window_ms == 0);
			TEST_ASSERT(std::string(hr::HoldRefusalName(d.refusal)) != "held");
			// with every later fault too: this one is still the answer
			for (size_t j = i + 1; j < n; ++j) {
				rows[j].spoil(in);
			}
			d = hr::DecideHold(in);
			TEST_ASSERT_MSG(d.refusal == rows[i].refusal, hr::HoldRefusalName(rows[i].refusal));
		}
		TEST_ASSERT(std::string(hr::HoldRefusalName(R::None)) == "held");
	}

	// A1 and A2 attach (same host, reason 3, every scope, kind reconnect; A2 undoes the hold); a placeholder (B, C), a
	// fresh load (D) and none are not this slice's.
	void PlanTest()
	{
		namespace hr = hs::resume;
		for (auto kase : {hr::HelloCase::A1Connected, hr::HelloCase::A2Held}) {
			for (bool overflowed : {false, true}) {
				const auto p = hr::PlanAttach(kase, overflowed);
				TEST_ASSERT(p.attach);
				TEST_ASSERT_EQUALS(p.from_hold, kase == hr::HelloCase::A2Held);
				TEST_ASSERT_EQUALS(p.accepted_flags, HAILSTONE_RESUME_ACCEPTED_SAME_HOST);
				TEST_ASSERT_EQUALS(p.resync_reason, HAILSTONE_RESYNC_REASON_RECONNECT);
				TEST_ASSERT_EQUALS(p.resync_scope, HAILSTONE_RESYNC_SCOPE_ALL); // inventory, group, tasks, pet too (10.1)
				TEST_ASSERT_EQUALS(p.resume_kind, static_cast<uint8>(hr::ResumeReconnect));
			}
		}
		for (auto kase : {hr::HelloCase::None, hr::HelloCase::Placeholder, hr::HelloCase::FreshLoad}) {
			const auto p = hr::PlanAttach(kase, false);
			TEST_ASSERT(!p.attach);
			TEST_ASSERT_EQUALS(p.resync_scope, 0u);
		}
		TEST_ASSERT(std::string(hr::ResumeKindName(hr::ResumeMove)) == "move");
		TEST_ASSERT(std::string(hr::ResumeKindName(hr::ResumeFailover)) == "failover");
		TEST_ASSERT(std::string(hr::ResumeKindName(hr::ResumeReconnect)) == "reconnect");
		TEST_ASSERT(std::string(hr::ResumeKindName(hr::ResumeFresh)) == "fresh");
		TEST_ASSERT(std::string(hr::ResumeKindName(0)) == "?");
	}

	// The `accepted` sent before the bracket names the id SendResync hands out next (it skips 0), with the same-host
	// flag and the entity id.
	void AcceptedTest()
	{
		namespace hr = hs::resume;
		TEST_ASSERT_EQUALS(hr::NextResyncId(0), 1u);
		TEST_ASSERT_EQUALS(hr::NextResyncId(41), 42u);
		TEST_ASSERT_EQUALS(hr::NextResyncId(0xffffffffu), 1u);

		for (auto kase : {hr::HelloCase::A1Connected, hr::HelloCase::A2Held}) {
			hr::HelloDecision d;
			d.verdict   = hr::HelloVerdict::Ready;
			d.kase      = kase;
			d.entity_id = 1234;
			const auto b = hr::EncodeHelloAnswer(d, hr::NextResyncId(6));
			const auto a = hr::DecodeAccepted(b.data(), b.size());
			TEST_ASSERT(a.has_value());
			if (!a) {
				continue;
			}
			TEST_ASSERT_EQUALS(a->flags, hr::PlanAttach(kase, false).accepted_flags);
			TEST_ASSERT_EQUALS(a->player_id, 1234u);
			TEST_ASSERT_EQUALS(a->resync_id, 7u);
		}
		TEST_ASSERT(std::string(hr::HelloCaseName(hr::HelloCase::A2Held)) == "A2");
	}

	// player.resume is a hook of the player source: named, parsed back, listed, distinct from player.enter_zone and
	// player.connect.
	void EventTest()
	{
		TEST_ASSERT_EQUALS(std::string("player.resume"), hs::EventName(hs::EventSource::Hook, hs::HOOK_PLAYER_RESUME));
		const auto parsed = hs::ParseEventName("player.resume");
		TEST_ASSERT(parsed.has_value());
		if (parsed) {
			TEST_ASSERT(parsed->first == hs::EventSource::Hook);
			TEST_ASSERT_EQUALS(parsed->second, static_cast<int>(hs::HOOK_PLAYER_RESUME));
		}
		const auto enter = hs::ParseEventName("player.enter_zone");
		const auto conn  = hs::ParseEventName("player.connect");
		TEST_ASSERT(enter && enter->second != hs::HOOK_PLAYER_RESUME);
		TEST_ASSERT(conn && conn->second != hs::HOOK_PLAYER_RESUME);
		int seen = 0;
		for (const auto& n : hs::AllEventNames()) {
			seen += n == "player.resume" ? 1 : 0;
		}
		TEST_ASSERT_EQUALS(seen, 1);
	}
};
