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

// A planned move between zone hosts (docs/server/zone-state.md 7, 8.1, 12; slice S5-17; common/hs_zone_move.h,
// common/hs_free_ids.h): the state link's frames, the requests, both sides' state machines with a scripted Io (the
// happy path with its timings, every abort before step 5 and none after it), the references parked by character id,
// the forwarded messages' aim, the recently freed ids and their cooldown (with the ids section's new tag), the
// fidelity report, hs-control's plan from the hosts' list and the target's epoch take (WHERE epoch = E, one try).

#include "common/hs_db_unit.h"
#include "common/hs_free_ids.h"
#include "common/hs_zone_move.h"
#include "common/hs_zone_owner.h"
#include "common/servertalk.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <map>
#include <queue>
#include <string>
#include <vector>

class ZoneMoveTest : public Test::Suite {
public:
	ZoneMoveTest()
	{
		TEST_ADD(ZoneMoveTest::FrameTest);
		TEST_ADD(ZoneMoveTest::RequestJsonTest);
		TEST_ADD(ZoneMoveTest::PrepareJsonTest);
		TEST_ADD(ZoneMoveTest::SourceHappyTest);
		TEST_ADD(ZoneMoveTest::SourceBytesModeTest);
		TEST_ADD(ZoneMoveTest::SourceRefusedTest);
		TEST_ADD(ZoneMoveTest::SourceBudgetTest);
		TEST_ADD(ZoneMoveTest::SourceTargetAbortTest);
		TEST_ADD(ZoneMoveTest::SourceLinkTest);
		TEST_ADD(ZoneMoveTest::SourceQuiesceTest);
		TEST_ADD(ZoneMoveTest::SourceHeldByDeadlineTest);
		TEST_ADD(ZoneMoveTest::SourceHoldWaitsForPlayersTest);
		TEST_ADD(ZoneMoveTest::SourceFencedResumeTest);
		TEST_ADD(ZoneMoveTest::TargetHappyTest);
		TEST_ADD(ZoneMoveTest::TargetFaultsTest);
		TEST_ADD(ZoneMoveTest::TargetBudgetMarginTest);
		TEST_ADD(ZoneMoveTest::TargetCommitFailsTest);
		TEST_ADD(ZoneMoveTest::TargetLinkTest);
		TEST_ADD(ZoneMoveTest::TargetCommittingDecidesTest);
		TEST_ADD(ZoneMoveTest::TargetForwardOrderTest);
		TEST_ADD(ZoneMoveTest::TargetForwardTimeoutTest);
		TEST_ADD(ZoneMoveTest::TargetRetentionTest);
		TEST_ADD(ZoneMoveTest::ParkedRefsTest);
		TEST_ADD(ZoneMoveTest::AimTest);
		TEST_ADD(ZoneMoveTest::CooldownTest);
		TEST_ADD(ZoneMoveTest::PickFreeIdTest);
		TEST_ADD(ZoneMoveTest::FreeIdQueueTest);
		TEST_ADD(ZoneMoveTest::IdsRecentFreedTest);
		TEST_ADD(ZoneMoveTest::FidelityTest);
		TEST_ADD(ZoneMoveTest::PlanFromHostsTest);
		TEST_ADD(ZoneMoveTest::TakeExactTest);
		TEST_ADD(ZoneMoveTest::FenceTest);
	}

private:
	using json = nlohmann::json;

	// --- scripted Io ---

	struct SourceLog : hs::zone_move::SourceIo {
		std::vector<std::string> calls;
		std::vector<json>        sent;
		std::vector<json>        finished;
		uint64_t                 held = 0;
		uint32_t                 budget = 0;
		uint32_t                 quiesce_budget = 0;
		bool                     resume_ok = true; // false: the fenced resume is not handed to the zone thread
		void Connect(const std::string &a, uint16_t p) override { calls.push_back("connect " + a + ":" + std::to_string(p)); }
		void Send(const json &c) override
		{
			sent.push_back(c);
			calls.push_back("send " + c.value("op", std::string()));
		}
		void TakeFirst() override { calls.push_back("first"); }
		void Quiesce(uint32_t b) override
		{
			quiesce_budget = b;
			calls.push_back("quiesce");
		}
		void SendFinal(uint32_t b) override
		{
			budget = b;
			calls.push_back("freeze");
		}
		bool Resume() override
		{
			calls.push_back(resume_ok ? "resume" : "resume refused");
			return resume_ok;
		}
		void Detach() override { calls.push_back("detach"); }
		void Hold(uint64_t e) override
		{
			held = e;
			calls.push_back("hold " + std::to_string(e));
		}
		void ClaimHeld() override { calls.push_back("claim_held"); }
		void Stop() override { calls.push_back("stop"); }
		void Finish(const json &r) override
		{
			finished.push_back(r);
			calls.push_back(std::string("finish ") + (r.value("ok", false) ? "ok" : "fail"));
		}
		bool Has(const std::string &c) const { return std::find(calls.begin(), calls.end(), c) != calls.end(); }
		size_t Count(const std::string &c) const { return std::count(calls.begin(), calls.end(), c); }
	};

	struct TargetLog : hs::zone_move::TargetIo {
		std::vector<std::string>                       calls;
		std::vector<json>                              sent;
		std::vector<json>                              finished;
		std::vector<std::pair<std::string, bool>>      applied; // blob, final
		std::vector<std::pair<uint16_t, std::string>>  forwards;
		uint64_t                                       commit_epoch = 0;
		uint32_t                                       retention_remaining_ms = 0;
		void Send(const json &c) override
		{
			sent.push_back(c);
			calls.push_back("send " + c.value("op", std::string()));
		}
		void StartShadow(const hs::zone_move::Prepare &) override { calls.push_back("shadow"); }
		void Apply(std::string blob, bool f) override
		{
			applied.emplace_back(blob, f);
			calls.push_back(f ? "apply final" : "apply first");
		}
		void Commit(uint64_t e) override
		{
			commit_epoch = e;
			calls.push_back("commit");
		}
		void ApplyRetention(uint32_t ms) override
		{
			retention_remaining_ms = ms;
			calls.push_back("apply_retention " + std::to_string(ms));
		}
		void Run() override { calls.push_back("run"); }
		void Forward(uint16_t op, std::string m) override
		{
			forwards.emplace_back(op, m);
			calls.push_back("forward");
		}
		void EndForward() override { calls.push_back("end_forward"); }
		void StopShadow() override { calls.push_back("stop_shadow"); }
		void Finished(const json &r) override
		{
			finished.push_back(r);
			calls.push_back(std::string("finished ") + (r.value("ok", false) ? "ok" : "fail"));
		}
		bool Has(const std::string &c) const { return std::find(calls.begin(), calls.end(), c) != calls.end(); }
		const json *Last(const std::string &op) const
		{
			for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
				if (it->value("op", std::string()) == op) {
					return &*it;
				}
			}
			return nullptr;
		}
	};

	static hs::zone_move::MoveRequest Req(hs::zone_move::Mode mode = hs::zone_move::Mode::Shadow)
	{
		hs::zone_move::MoveRequest r;
		r.zone       = "qeynos2";
		r.target     = "zonehost-2";
		r.address    = "10.0.0.2";
		r.state_port = 7100;
		r.mode       = mode;
		return r;
	}

	static hs::zone_move::Prepare Prep(hs::zone_move::Mode mode = hs::zone_move::Mode::Shadow)
	{
		hs::zone_move::Prepare p;
		p.zone   = "qeynos2";
		p.zone_id = 2;
		p.epoch  = 41;
		p.source = "zonehost-1";
		p.mode   = mode;
		return p;
	}

	// a source machine driven to "sent" (the final is out, waiting for move.committed)
	static void ToSent(hs::zone_move::SourceMove &m, SourceLog &io, uint64_t &t)
	{
		m.Start(t);
		m.OnLink(true, t += 3);
		m.OnFirst(true, "", 1000, t += 40);
		m.OnMessage("move.prepared", {{"ok", true}}, t += 500);
		m.OnQuiesce(true, false, "", t += 5);
		m.OnFinal(true, "", 4000, 2, t += 12);
		(void) io;
	}

	// --- frames and requests ---

	void FrameTest()
	{
		namespace zm = hs::zone_move;
		zm::Frame f{zm::FrameKind::State, 0xA1B2C3D4u, std::string("HSZS\0\1", 6)};
		const std::string bytes = zm::EncodeFrame(f);
		TEST_ASSERT_EQUALS(bytes.size(), zm::kFrameHeader + 6);
		TEST_ASSERT_EQUALS(static_cast<uint8_t>(bytes[0]), 2);
		TEST_ASSERT_EQUALS(static_cast<uint8_t>(bytes[1]), zm::kFrameFormat);
		TEST_ASSERT_EQUALS(static_cast<uint8_t>(bytes[4]), 0xD4); // the move id little-endian
		zm::Frame back;
		std::string error;
		TEST_ASSERT(zm::DecodeFrame(bytes, back, error));
		TEST_ASSERT(back.kind == zm::FrameKind::State);
		TEST_ASSERT_EQUALS(back.move_id, 0xA1B2C3D4u);
		TEST_ASSERT(back.payload == f.payload);

		TEST_ASSERT(!zm::DecodeFrame(bytes.substr(0, 7), back, error));
		std::string bad = bytes;
		bad[0] = 9;
		TEST_ASSERT(!zm::DecodeFrame(bad, back, error));
		bad = bytes;
		bad[1] = 2;
		TEST_ASSERT(!zm::DecodeFrame(bad, back, error));

		// a control frame carries JSON
		TEST_ASSERT(zm::DecodeFrame(zm::ControlFrame(7, {{"op", "move.abort"}, {"reason", "x"}}), back, error));
		TEST_ASSERT(back.kind == zm::FrameKind::Control);
		TEST_ASSERT_EQUALS(json::parse(back.payload).value("op", std::string()), std::string("move.abort"));

		// a forward: opcode, then the message
		uint16_t    op = 0;
		std::string msg;
		TEST_ASSERT(zm::DecodeForward(zm::EncodeForward(0x4506, std::string("ab\0c", 4)), op, msg, error));
		TEST_ASSERT_EQUALS(op, 0x4506);
		TEST_ASSERT(msg == std::string("ab\0c", 4));
		TEST_ASSERT(!zm::DecodeForward("x", op, msg, error));
		TEST_ASSERT_EQUALS(ServerOP_HsZoneState, 0x47C9);

		// C5-5: kind 6, a seamless player's session chunk (4 and 5 are S5-19's copies); 7 is S5-20's kept full, 8 unknown
		TEST_ASSERT(zm::DecodeFrame(zm::EncodeFrame(zm::Frame{zm::FrameKind::Session, 9, "chunk"}), back, error));
		TEST_ASSERT(back.kind == zm::FrameKind::Session);
		TEST_ASSERT_EQUALS(std::string(zm::FrameKindName(back.kind)), std::string("session"));
		bad    = zm::EncodeFrame(zm::Frame{zm::FrameKind::Session, 9, "chunk"});
		TEST_ASSERT_EQUALS(static_cast<int>(bad[0]), 6);
		bad[0] = 7;
		TEST_ASSERT(zm::DecodeFrame(bad, back, error));
		TEST_ASSERT(back.kind == zm::FrameKind::CopyKept);
		TEST_ASSERT_EQUALS(std::string(zm::FrameKindName(back.kind)), std::string("copy-kept"));
		bad[0] = 8;
		TEST_ASSERT(!zm::DecodeFrame(bad, back, error));
	}

	void RequestJsonTest()
	{
		namespace zm = hs::zone_move;
		zm::MoveRequest r = Req(zm::Mode::Bytes);
		r.instance_id = 5;
		r.budget_ms   = 3000;
		r.fault       = zm::Fault::RefuseFormat;
		r.inject      = true;
		zm::MoveRequest back;
		std::string     error;
		TEST_ASSERT(zm::ParseMoveRequest(zm::MoveRequestJson(r), back, error));
		TEST_ASSERT_EQUALS(back.zone, std::string("qeynos2"));
		TEST_ASSERT_EQUALS(back.instance_id, 5u);
		TEST_ASSERT_EQUALS(back.state_port, 7100);
		TEST_ASSERT(back.mode == zm::Mode::Bytes);
		TEST_ASSERT(back.fault == zm::Fault::RefuseFormat);
		TEST_ASSERT(back.inject);
		TEST_ASSERT_EQUALS(back.budget_ms, 3000u);
		TEST_ASSERT(back.client_address.empty()); // C5-5: optional (an older hs-control sends none)
		r.client_address       = "1.2.3.5";
		r.client_local_address = "10.0.0.2";
		TEST_ASSERT(zm::ParseMoveRequest(zm::MoveRequestJson(r), back, error));
		TEST_ASSERT_EQUALS(back.client_address, std::string("1.2.3.5"));
		TEST_ASSERT_EQUALS(back.client_local_address, std::string("10.0.0.2"));

		json j = zm::MoveRequestJson(r);
		j["budget_ms"] = 999999;
		TEST_ASSERT(zm::ParseMoveRequest(j, back, error));
		TEST_ASSERT_EQUALS(back.budget_ms, zm::kMaxFreezeBudgetMs);
		for (const char *k : {"zone", "target", "address", "state_port"}) {
			json missing = zm::MoveRequestJson(r);
			missing.erase(k);
			TEST_ASSERT_MSG(!zm::ParseMoveRequest(missing, back, error), k);
		}
		j = zm::MoveRequestJson(r);
		j["mode"] = "teleport";
		TEST_ASSERT(!zm::ParseMoveRequest(j, back, error));
		j = zm::MoveRequestJson(r);
		j["fault"] = "explode";
		TEST_ASSERT(!zm::ParseMoveRequest(j, back, error));
		j = zm::MoveRequestJson(r);
		j["state_port"] = 70000;
		TEST_ASSERT(!zm::ParseMoveRequest(j, back, error));
		TEST_ASSERT(!zm::ParseMoveRequest(json::array(), back, error));
	}

	void PrepareJsonTest()
	{
		namespace zm = hs::zone_move;
		zm::Prepare p = Prep(zm::Mode::Bytes);
		p.instance_id = 3;
		p.is_static   = false;
		p.fault       = zm::Fault::DigestMismatch;
		zm::Prepare back;
		std::string error;
		const json  j = zm::PrepareJson(p);
		TEST_ASSERT_EQUALS(j.value("op", std::string()), std::string("move.prepare"));
		TEST_ASSERT(zm::ParsePrepare(j, back, error));
		TEST_ASSERT_EQUALS(back.epoch, 41u);
		TEST_ASSERT_EQUALS(back.instance_id, 3u);
		TEST_ASSERT(!back.is_static);
		TEST_ASSERT(back.mode == zm::Mode::Bytes);
		TEST_ASSERT(back.fault == zm::Fault::DigestMismatch);
		TEST_ASSERT_EQUALS(back.source, std::string("zonehost-1"));
		json no_epoch = j;
		no_epoch["epoch"] = 0;
		TEST_ASSERT(!zm::ParsePrepare(no_epoch, back, error));
		json no_zone = j;
		no_zone.erase("zone");
		TEST_ASSERT(!zm::ParsePrepare(no_zone, back, error));
	}

	// --- the source ---

	void SourceHappyTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		uint64_t t = 1000;
		m.Start(t);
		TEST_ASSERT(io.Has("connect 10.0.0.2:7100"));
		TEST_ASSERT(m.Stage() == zm::SourceStage::Connecting);
		m.OnLink(true, t += 3);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Preparing);
		TEST_ASSERT(io.Has("send move.prepare"));
		TEST_ASSERT(io.Has("first")); // shadow mode: the first full goes before the freeze
		TEST_ASSERT_EQUALS(io.sent[0].value("epoch", uint64_t{0}), 41u);
		m.OnFirst(true, "", 120000, t += 40);
		m.OnMessage("move.prepared", {{"ok", true}}, t += 800);
		TEST_ASSERT(io.Has("quiesce"));
		TEST_ASSERT_EQUALS(io.quiesce_budget, 750u); // step 0 and the pause at one boundary
		TEST_ASSERT(m.Stage() == zm::SourceStage::Quiescing);
		TEST_ASSERT(!m.Frozen());
		m.OnQuiesce(true, false, "", t += 6);
		TEST_ASSERT(io.Has("freeze"));
		TEST_ASSERT_EQUALS(io.budget, 750u);
		TEST_ASSERT(m.Frozen());
		m.OnFinal(true, "", 130000, 2, t += 15);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Sent);
		m.OnMessage("move.ready", {{"op", "move.ready"}, {"digest", 77}, {"apply_ms", 30}}, t += 35);
		m.OnMessage("move.committed", {{"epoch", 42}}, t += 4);
		TEST_ASSERT(m.Committed());
		TEST_ASSERT(io.Has("hold 42"));
		TEST_ASSERT(m.Stage() == zm::SourceStage::Committed);
		// after step 5 nothing goes back: an abort or a resume report is ignored
		m.OnMessage("move.abort", {{"reason", "late"}}, t);
		m.OnResumedByDeadline(t);
		TEST_ASSERT(!io.Has("resume"));
		TEST_ASSERT(m.Stage() == zm::SourceStage::Committed);
		m.OnMessage("move.owner_ack", {{"accepted", true}}, t += 2);
		TEST_ASSERT(io.Has("claim_held"));
		TEST_ASSERT(m.Stage() == zm::SourceStage::Forwarding);
		m.OnMessage("move.running", json::object(), t += 1);
		m.OnForwardDone(2, t += 3);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Holding);
		TEST_ASSERT_EQUALS(io.finished.size(), 1u);
		const json &r = io.finished[0];
		TEST_ASSERT(r.value("ok", false));
		TEST_ASSERT_EQUALS(r.value("on", std::string()), std::string("target"));
		TEST_ASSERT_EQUALS(r.value("epoch", uint64_t{0}), 42u);
		TEST_ASSERT_EQUALS(r.value("forwarded", uint64_t{0}), 2u);
		TEST_ASSERT_EQUALS(r.value("freeze_ms", uint64_t{0}), 15u + 35u + 4u);
		TEST_ASSERT_EQUALS(r["target_ready"].value("digest", 0), 77);
		TEST_ASSERT(!r["target_ready"].contains("op"));
		// every step's time
		for (const char *step : {"connect", "first_take", "prepare", "quiesce", "take_final", "freeze_to_commit",
			"owner_ack", "target_running", "forward", "total"}) {
			TEST_ASSERT_MSG(m.Times().Has(step), step);
		}
		TEST_ASSERT_EQUALS(m.Times().Get("prepare"), 840u);
		TEST_ASSERT(m.Times().Line().find("freeze_to_commit=54ms") != std::string::npos);
		// the hold: SourceHoldSeconds, and the players
		m.OnPlayersGone(t += 500);
		m.Tick(t += 5000);
		TEST_ASSERT(!io.Has("stop"));
		m.Tick(t += 5000);
		TEST_ASSERT(io.Has("stop"));
		TEST_ASSERT(m.Stage() == zm::SourceStage::Done);
		TEST_ASSERT(m.Times().Has("hold"));
		TEST_ASSERT_EQUALS(io.finished.size(), 1u); // answered once
	}

	void SourceBytesModeTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(zm::Mode::Bytes), Prep(zm::Mode::Bytes), 3000, 10, io);
		m.Start(0);
		m.OnLink(true, 1);
		TEST_ASSERT(!io.Has("first")); // the whole state goes in the freeze
		TEST_ASSERT_EQUALS(io.sent[0].value("mode", std::string()), std::string("bytes"));
	}

	void SourceRefusedTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		m.Start(0);
		m.OnLink(true, 1);
		m.OnMessage("move.prepared", {{"ok", false}, {"reason", "this host keeps 2 shadow zone(s) already"}}, 5);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted);
		TEST_ASSERT(!io.Has("resume")); // never frozen
		TEST_ASSERT(!io.Has("send move.abort")); // the target said no itself
		TEST_ASSERT_EQUALS(io.finished.size(), 1u);
		TEST_ASSERT_EQUALS(io.finished[0].value("on", std::string()), std::string("source"));
		TEST_ASSERT(io.finished[0].value("reason", std::string()).find("shadow") != std::string::npos);

		// the first full failing aborts and tells the target
		SourceLog     io2;
		zm::SourceMove m2(10, Req(), Prep(), 750, 10, io2);
		m2.Start(0);
		m2.OnLink(true, 1);
		m2.OnFirst(false, "out of memory", 0, 2);
		TEST_ASSERT(m2.Stage() == zm::SourceStage::Aborted);
		TEST_ASSERT(io2.Has("send move.abort"));

		// no link at all
		SourceLog     io3;
		zm::SourceMove m3(11, Req(), Prep(), 750, 10, io3);
		m3.Start(0);
		m3.Tick(9999);
		TEST_ASSERT(m3.Stage() == zm::SourceStage::Connecting);
		m3.Tick(10000);
		TEST_ASSERT(m3.Stage() == zm::SourceStage::Aborted);
	}

	void SourceBudgetTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		uint64_t t = 0;
		ToSent(m, io, t);
		TEST_ASSERT(m.Frozen());
		// the zone's own pause deadline passed with its own epoch: it resumed by itself
		m.OnResumedByDeadline(t += 750);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted);
		TEST_ASSERT(!io.Has("resume"));
		TEST_ASSERT(io.Has("send move.abort"));
		TEST_ASSERT(io.finished[0].value("reason", std::string()).find("budget") != std::string::npos);
		// a commit that comes later changes nothing here
		m.OnMessage("move.committed", {{"epoch", 42}}, t += 10);
		TEST_ASSERT(!m.Committed());

		// no report at all: the machine's own net, budget + 5 s
		SourceLog     io2;
		zm::SourceMove m2(10, Req(), Prep(), 750, 10, io2);
		t = 0;
		ToSent(m2, io2, t);
		const uint64_t frozen_at = t - 12;
		m2.Tick(frozen_at + 750 + 4999);
		TEST_ASSERT(m2.Stage() == zm::SourceStage::Sent);
		m2.Tick(frozen_at + 750 + 5000);
		TEST_ASSERT(m2.Stage() == zm::SourceStage::Resuming); // the fence decides
		TEST_ASSERT(io2.Has("resume"));
		TEST_ASSERT(io2.finished.empty());
		m2.OnResumedByDeadline(frozen_at + 750 + 5010);
		TEST_ASSERT(m2.Stage() == zm::SourceStage::Aborted);
		TEST_ASSERT(io2.Has("detach"));
		TEST_ASSERT_EQUALS(io2.finished.size(), 1u);
		TEST_ASSERT(io2.finished[0].value("reason", std::string()).find("no answer") != std::string::npos);
	}

	void SourceTargetAbortTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		uint64_t t = 0;
		ToSent(m, io, t);
		m.OnMessage("move.abort", {{"reason", "the final state's format is unknown here (fault refuse_format)"}}, t += 20);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Resuming);
		TEST_ASSERT_EQUALS(io.Count("resume"), 1u); // the source runs on where it was, past its fence
		m.OnResumedByDeadline(t += 3);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted);
		TEST_ASSERT(!io.Has("send move.abort"));
		TEST_ASSERT(!io.Has("stop"));
		TEST_ASSERT(io.finished[0].value("reason", std::string()).find("refuse_format") != std::string::npos);
	}

	void SourceLinkTest()
	{
		namespace zm = hs::zone_move;
		// lost before step 5: abort, the zone resumes
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		uint64_t t = 0;
		ToSent(m, io, t);
		m.OnLink(false, t += 1);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Resuming);
		TEST_ASSERT(io.Has("resume"));
		TEST_ASSERT(!io.Has("send move.abort"));
		m.OnResumedByDeadline(t += 2);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted);

		// lost after step 5: no abort; the held claim goes anyway
		SourceLog     io2;
		zm::SourceMove m2(10, Req(), Prep(), 750, 10, io2);
		t = 0;
		ToSent(m2, io2, t);
		m2.OnMessage("move.committed", {{"epoch", 42}}, t += 5);
		m2.OnLink(false, t += 1);
		TEST_ASSERT(m2.Stage() == zm::SourceStage::Forwarding);
		TEST_ASSERT(io2.Has("claim_held"));
		TEST_ASSERT(!io2.Has("resume"));
		m2.OnForwardDone(0, t += 3);
		TEST_ASSERT(io2.finished[0].value("ok", false));

		// no owner_ack within 5 s: the held claim anyway
		SourceLog     io3;
		zm::SourceMove m3(11, Req(), Prep(), 750, 10, io3);
		t = 0;
		ToSent(m3, io3, t);
		m3.OnMessage("move.committed", {{"epoch", 42}}, t += 5);
		m3.Tick(t + 4999);
		TEST_ASSERT(!io3.Has("claim_held"));
		m3.Tick(t + 5000);
		TEST_ASSERT(io3.Has("claim_held"));
		// and no end_forward within 10 s: on to the hold
		m3.Tick(t + 15000);
		TEST_ASSERT(m3.Stage() == zm::SourceStage::Holding);
	}

	void SourceQuiesceTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		m.Start(0);
		m.OnLink(true, 0);
		m.OnMessage("move.prepared", {{"ok", true}}, 1000);
		TEST_ASSERT_EQUALS(io.Count("quiesce"), 1u);
		m.OnQuiesce(false, true, "Anna is zoning in", 1001);
		m.Tick(1050);
		TEST_ASSERT_EQUALS(io.Count("quiesce"), 1u);
		m.Tick(1101);
		TEST_ASSERT_EQUALS(io.Count("quiesce"), 2u); // retried after 100 ms
		m.OnQuiesce(false, true, "Anna is zoning in", 10999);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Quiescing);
		m.OnQuiesce(false, true, "Anna is zoning in", 11000);
		TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted); // 10 s busy
		TEST_ASSERT(!io.Has("freeze"));
		TEST_ASSERT(io.finished[0].value("reason", std::string()).find("Anna") != std::string::npos);
	}

	void SourceHeldByDeadlineTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		uint64_t t = 0;
		ToSent(m, io, t);
		// the target took epoch 42 but its move.committed was lost: the pause's deadline read the owner and held
		m.OnHeldByDeadline(42, t += 740);
		TEST_ASSERT(m.Committed());
		TEST_ASSERT(io.Has("hold 42")); // the move-out still runs
		TEST_ASSERT(!io.Has("resume"));
	}

	void SourceHoldWaitsForPlayersTest()
	{
		namespace zm = hs::zone_move;
		SourceLog     io;
		zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
		uint64_t t = 0;
		ToSent(m, io, t);
		m.OnMessage("move.committed", {{"epoch", 42}}, t += 5);
		m.OnMessage("move.owner_ack", json::object(), t += 1);
		m.OnForwardDone(0, t += 1);
		const uint64_t hold_from = t;
		m.Tick(hold_from + 10000);
		TEST_ASSERT(!io.Has("stop")); // a player has not taken the zone change yet
		m.Tick(hold_from + 59999);
		TEST_ASSERT(!io.Has("stop"));
		m.Tick(hold_from + 60000);
		TEST_ASSERT(io.Has("stop")); // at most 60 s
	}

	// The commit point is the owner row: an abort after the pause resumes only through the fence, and a fence that
	// loses to the target's take turns the abort into the move's commit.
	void SourceFencedResumeTest()
	{
		namespace zm = hs::zone_move;
		// the link drops after the final went; the target had taken the zone: the fence fails, the source holds
		{
			SourceLog     io;
			zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
			uint64_t t = 0;
			ToSent(m, io, t);
			m.OnLink(false, t += 1);
			TEST_ASSERT(m.Stage() == zm::SourceStage::Resuming);
			TEST_ASSERT(io.finished.empty()); // not answered: nobody knows yet who owns the zone
			m.Tick(t += 60000);
			TEST_ASSERT(m.Stage() == zm::SourceStage::Resuming); // no time limit: the zone stays frozen
			m.OnHeldByDeadline(42, t += 1);
			TEST_ASSERT(m.Committed());
			TEST_ASSERT(io.Has("hold 42"));
			TEST_ASSERT(io.Has("claim_held")); // the link is down: the held claim at once
			TEST_ASSERT(!io.Has("detach"));
			m.OnForwardDone(0, t += 2);
			TEST_ASSERT(m.Stage() == zm::SourceStage::Holding);
			TEST_ASSERT_EQUALS(io.finished.size(), 1u);
			TEST_ASSERT(io.finished[0].value("ok", false));
		}
		// the deadline's own fence won: the target's take fails later; the abort is answered once
		{
			SourceLog     io;
			zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
			uint64_t t = 0;
			ToSent(m, io, t);
			m.OnResumedByDeadline(t += 740);
			TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted);
			TEST_ASSERT(io.Has("detach"));
			m.OnHeldByDeadline(42, t += 5);
			TEST_ASSERT(!m.Committed());
			TEST_ASSERT_EQUALS(io.finished.size(), 1u);
		}
		// Resuming, then the target's move.committed: the target took the zone (the fence fails against it)
		{
			SourceLog     io;
			zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
			uint64_t t = 0;
			ToSent(m, io, t);
			m.Tick(t + 750 + 5000);
			TEST_ASSERT(m.Stage() == zm::SourceStage::Resuming);
			m.OnMessage("move.committed", {{"epoch", 42}}, t + 750 + 5001);
			TEST_ASSERT(m.Committed());
			TEST_ASSERT(io.Has("hold 42"));
			m.OnResumedByDeadline(t + 750 + 5002); // (cannot happen past a lost fence; ignored)
			TEST_ASSERT(m.Committed());
		}
		// a fenced resume that cannot be handed over is tried again; further aborts change nothing
		{
			SourceLog     io;
			io.resume_ok = false;
			zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
			uint64_t t = 0;
			ToSent(m, io, t);
			m.OnMessage("move.abort", {{"reason", "x"}}, t += 1);
			TEST_ASSERT_EQUALS(io.Count("resume refused"), 1u);
			m.OnLink(false, t += 1);
			TEST_ASSERT_EQUALS(io.Count("resume refused"), 1u);
			io.resume_ok = true;
			m.Tick(t += 100);
			TEST_ASSERT_EQUALS(io.Count("resume"), 1u);
			m.Tick(t += 1000);
			TEST_ASSERT_EQUALS(io.Count("resume"), 1u);
			m.OnZoneGone("exit code 1", t += 1);
			TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted);
			TEST_ASSERT_EQUALS(io.finished.size(), 1u);
		}
		// an abort before the pause (step 0 in flight) ends at once: no final went, no fence to wait for
		{
			SourceLog     io;
			zm::SourceMove m(9, Req(), Prep(), 750, 10, io);
			m.Start(0);
			m.OnLink(true, 1);
			m.OnMessage("move.prepared", {{"ok", true}}, 2);
			m.OnLink(false, 3);
			TEST_ASSERT(m.Stage() == zm::SourceStage::Aborted);
			TEST_ASSERT(io.Has("resume")); // a pause step 0 may make ends at once
			TEST_ASSERT(io.Has("detach"));
		}
	}

	// --- the target ---

	void TargetHappyTest()
	{
		namespace zm = hs::zone_move;
		TargetLog     io;
		zm::TargetMove m(9, Prep(), io);
		uint64_t t = 100;
		m.Start(t);
		TEST_ASSERT(io.Has("shadow"));
		// the first full may come before the shadow has booted: kept
		m.OnMessage("move.state", {{"phase", "first"}}, t += 1);
		m.OnState("FIRST", t += 1);
		TEST_ASSERT(io.applied.empty());
		m.OnShadowStarted(true, "", t += 900);
		TEST_ASSERT_EQUALS(io.applied.size(), 1u);
		TEST_ASSERT(io.applied[0].first == "FIRST" && !io.applied[0].second);
		TEST_ASSERT(m.Stage() == zm::TargetStage::Loading);
		m.OnApplied(true, "", 5, true, "", 40, t += 40);
		TEST_ASSERT(m.Stage() == zm::TargetStage::Prepared);
		TEST_ASSERT(io.Last("move.prepared") && io.Last("move.prepared")->value("ok", false));
		// the final, with 700 ms of the budget left
		m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 2000);
		m.OnState("FINAL", t += 2);
		TEST_ASSERT(io.Has("apply final"));
		TEST_ASSERT(m.Stage() == zm::TargetStage::Applying);
		m.OnApplied(true, "", 0xABCDEF, true, "", 25, t += 25);
		TEST_ASSERT(io.Last("move.ready"));
		TEST_ASSERT_EQUALS(io.Last("move.ready")->value("digest", uint64_t{0}), 0xABCDEFu);
		TEST_ASSERT(io.Has("commit"));
		TEST_ASSERT_EQUALS(io.commit_epoch, 41u); // E: WHERE epoch = E
		m.OnCommitted(true, "", 42, t += 8);
		TEST_ASSERT(m.Committed());
		TEST_ASSERT_EQUALS(io.Last("move.committed")->value("epoch", uint64_t{0}), 42u);
		TEST_ASSERT(io.Has("run"));
		TEST_ASSERT(io.Has("send move.running"));
		m.OnForward(0x0002, "tell", t += 3);
		m.OnForward(0x4506, "signal", t += 1);
		TEST_ASSERT_EQUALS(io.forwards.size(), 2u);
		m.OnOwnerAccepted(t += 2);
		TEST_ASSERT(io.Has("send move.owner_ack"));
		// a source abort after the commit means nothing
		m.OnMessage("move.abort", {{"reason", "late"}}, t);
		TEST_ASSERT(!io.Has("stop_shadow"));
		m.OnMessage("move.end_forward", {{"forwarded", 2}}, t += 4);
		TEST_ASSERT(io.Has("end_forward"));
		TEST_ASSERT(m.Stage() == zm::TargetStage::Done);
		TEST_ASSERT(io.finished.back().value("ok", false));
		TEST_ASSERT_EQUALS(io.finished.back().value("forwards", uint64_t{0}), 2u);
		for (const char *step : {"shadow_boot", "first_apply", "apply_final", "commit", "owner_ack", "forward", "total"}) {
			TEST_ASSERT_MSG(m.Times().Has(step), step);
		}
		TEST_ASSERT_EQUALS(m.Times().Get("apply_final"), 25u);
	}

	// drives a target to "prepared" (bytes mode: no first full)
	static void ToPrepared(hs::zone_move::TargetMove &m, uint64_t &t)
	{
		m.Start(t);
		m.OnShadowStarted(true, "", t += 500);
	}

	void TargetFaultsTest()
	{
		namespace zm = hs::zone_move;
		{
			auto p  = Prep(zm::Mode::Bytes);
			p.fault = zm::Fault::RefuseFormat;
			TargetLog     io;
			zm::TargetMove m(9, p, io);
			uint64_t t = 0;
			ToPrepared(m, t);
			TEST_ASSERT(io.Last("move.prepared"));
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
			m.OnState("FINAL", t += 1);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT(!io.Has("apply final"));
			TEST_ASSERT(io.Has("send move.abort"));
			TEST_ASSERT(io.Has("stop_shadow"));
			TEST_ASSERT(!io.Has("commit"));
		}
		{
			auto p  = Prep(zm::Mode::Bytes);
			p.fault = zm::Fault::DigestMismatch;
			TargetLog     io;
			zm::TargetMove m(9, p, io);
			uint64_t t = 0;
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
			m.OnState("FINAL", t += 1);
			m.OnApplied(true, "", 1, true, "", 10, t += 10);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT(io.Last("move.abort")->value("reason", std::string()).find("digest") != std::string::npos);
		}
		{
			// a blob refused by the zone (format, sections, digest 5.3)
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
			m.OnState("FINAL", t += 1);
			m.OnApplied(false, "the digest does not match its header", 0, true, "", 10, t += 10);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT(io.Has("stop_shadow"));
		}
		{
			// fidelity: reported by default, an abort when strict
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
			m.OnState("FINAL", t += 1);
			m.OnApplied(true, "", 1, false, "10", 10, t += 10);
			TEST_ASSERT(io.Has("commit"));
			TEST_ASSERT_EQUALS(io.Last("move.ready")->value("fidelity", std::string()), std::string("10"));
			auto p = Prep(zm::Mode::Bytes);
			p.fidelity_strict = true;
			TargetLog     io2;
			zm::TargetMove m2(9, p, io2);
			t = 0;
			ToPrepared(m2, t);
			m2.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
			m2.OnState("FINAL", t += 1);
			m2.OnApplied(true, "", 1, false, "10", 10, t += 10);
			TEST_ASSERT(m2.Stage() == zm::TargetStage::Aborted);
		}
		{
			// the shadow did not boot
			TargetLog     io;
			zm::TargetMove m(9, Prep(), io);
			m.Start(0);
			m.OnShadowStarted(false, "full: the host runs 20 zones", 5);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT(io.Has("send move.abort"));
		}
	}

	void TargetBudgetMarginTest()
	{
		namespace zm = hs::zone_move;
		TargetLog     io;
		zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
		uint64_t t = 0;
		ToPrepared(m, t);
		m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 300}}, t += 1);
		m.OnState("FINAL", t);
		// 210 ms spent applying: 300 - 210 < 100 ms margin
		m.OnApplied(true, "", 1, true, "", 210, t += 210);
		TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
		TEST_ASSERT(!io.Has("commit"));
		TEST_ASSERT(io.Has("stop_shadow"));

		TargetLog     io2;
		zm::TargetMove m2(9, Prep(zm::Mode::Bytes), io2);
		t = 0;
		ToPrepared(m2, t);
		m2.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 300}}, t += 1);
		m2.OnState("FINAL", t);
		m2.OnApplied(true, "", 1, true, "", 200, t += 200);
		TEST_ASSERT(io2.Has("commit")); // exactly the margin left
	}

	void TargetCommitFailsTest()
	{
		namespace zm = hs::zone_move;
		TargetLog     io;
		zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
		uint64_t t = 0;
		ToPrepared(m, t);
		m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
		m.OnState("FINAL", t);
		m.OnApplied(true, "", 1, true, "", 10, t += 10);
		m.OnCommitted(false, "the epoch moved: [43] where the move expected [41]", 0, t += 5);
		TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
		TEST_ASSERT(!m.Committed());
		TEST_ASSERT(!io.Has("run"));
		TEST_ASSERT(io.Has("stop_shadow"));
		TEST_ASSERT(io.Last("move.abort"));
	}

	void TargetLinkTest()
	{
		namespace zm = hs::zone_move;
		TargetLog     io;
		zm::TargetMove m(9, Prep(), io);
		m.Start(0);
		m.OnShadowStarted(true, "", 10);
		m.OnLink(false, 20);
		TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
		TEST_ASSERT(io.Has("stop_shadow"));
		TEST_ASSERT(!io.Has("send move.abort"));

		// after the commit the zone stays: the gate opens
		TargetLog     io2;
		zm::TargetMove m2(9, Prep(zm::Mode::Bytes), io2);
		uint64_t t = 0;
		ToPrepared(m2, t);
		m2.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
		m2.OnState("FINAL", t);
		m2.OnApplied(true, "", 1, true, "", 10, t += 10);
		m2.OnCommitted(true, "", 42, t += 5);
		m2.OnLink(false, t += 1);
		TEST_ASSERT(m2.Stage() == zm::TargetStage::Done);
		TEST_ASSERT(io2.Has("end_forward"));
		TEST_ASSERT(!io2.Has("stop_shadow"));

		// no final in time
		TargetLog     io3;
		zm::TargetMove m3(9, Prep(), io3);
		m3.Start(0);
		m3.OnShadowStarted(true, "", 10);
		m3.Tick(zm::kPrepareLimitMs - 1);
		TEST_ASSERT(!m3.Ended());
		m3.Tick(zm::kPrepareLimitMs);
		TEST_ASSERT(m3.Stage() == zm::TargetStage::Aborted);
	}

	// Once the take is asked for, only its result decides: move.abort and the link's loss are ignored
	void TargetCommittingDecidesTest()
	{
		namespace zm = hs::zone_move;
		const auto to_committing = [](zm::TargetMove &m, uint64_t &t) {
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
			m.OnState("FINAL", t);
			m.OnApplied(true, "", 1, true, "", 10, t += 10);
		};
		// abort while committing, the take succeeded: the zone is this host's
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			to_committing(m, t);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Committing);
			m.OnMessage("move.abort", {{"reason", "the freeze budget ran out"}}, t += 1);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Committing);
			TEST_ASSERT(!io.Has("stop_shadow"));
			m.OnCommitted(true, "", 42, t += 3);
			TEST_ASSERT(m.Committed());
			TEST_ASSERT(io.Has("run"));
			TEST_ASSERT(!io.Has("stop_shadow"));
		}
		// abort while committing, the take failed (the source's fence won): the shadow ends
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			to_committing(m, t);
			m.OnMessage("move.abort", {{"reason", "the freeze budget ran out"}}, t += 1);
			m.OnCommitted(false, "the epoch moved: [42] where the move expected [41]", 0, t += 3);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT(io.Has("stop_shadow"));
			TEST_ASSERT(!io.Has("run"));
		}
		// the link lost while committing, the take succeeded: running, the gate opens at once
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			to_committing(m, t);
			m.OnLink(false, t += 1);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Committing);
			TEST_ASSERT(!io.Has("stop_shadow"));
			m.OnCommitted(true, "", 42, t += 3);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Done);
			TEST_ASSERT(io.Has("run"));
			TEST_ASSERT(io.Has("end_forward"));
			TEST_ASSERT(!io.Has("stop_shadow"));
		}
		// the link lost while committing, the take failed: aborted, nothing sent on the dead link
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			to_committing(m, t);
			m.OnLink(false, t += 1);
			m.OnCommitted(false, "the epoch moved", 0, t += 3);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT(io.Has("stop_shadow"));
			TEST_ASSERT(!io.Has("send move.abort"));
		}
	}

	void TargetForwardOrderTest()
	{
		namespace zm = hs::zone_move;
		TargetLog     io;
		zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
		uint64_t t = 0;
		ToPrepared(m, t);
		m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
		m.OnState("FINAL", t);
		m.OnApplied(true, "", 1, true, "", 10, t += 10);
		// forwards that come before the commit's answer is handled are kept in order
		m.OnForward(1, "a", t);
		m.OnForward(2, "b", t);
		TEST_ASSERT(io.forwards.empty());
		m.OnCommitted(true, "", 42, t += 5);
		m.OnForward(3, "c", t);
		TEST_ASSERT_EQUALS(io.forwards.size(), 3u);
		TEST_ASSERT(io.forwards[0].second == "a" && io.forwards[1].second == "b" && io.forwards[2].second == "c");
		// run comes before the forwards are handed on
		const auto run = std::find(io.calls.begin(), io.calls.end(), "run");
		const auto fwd = std::find(io.calls.begin(), io.calls.end(), "forward");
		TEST_ASSERT(run < fwd);
	}

	void TargetForwardTimeoutTest()
	{
		namespace zm = hs::zone_move;
		TargetLog     io;
		zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
		uint64_t t = 0;
		ToPrepared(m, t);
		m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
		m.OnState("FINAL", t);
		m.OnApplied(true, "", 1, true, "", 10, t += 10);
		m.OnCommitted(true, "", 42, t += 5);
		const uint64_t run = t;
		m.Tick(run + 2999);
		TEST_ASSERT(!io.Has("send move.owner_ack"));
		m.Tick(run + 3000);
		TEST_ASSERT(io.Has("send move.owner_ack")); // world did not answer: the source is told anyway
		TEST_ASSERT(!io.Last("move.owner_ack")->value("accepted", true));
		m.Tick(run + zm::kForwardWaitMs - 1);
		TEST_ASSERT(!io.Has("end_forward"));
		m.Tick(run + zm::kForwardWaitMs);
		TEST_ASSERT(io.Has("end_forward"));
		TEST_ASSERT(m.Stage() == zm::TargetStage::Done);
	}

	void TargetRetentionTest()
	{
		namespace zm = hs::zone_move;
		// carried retention is applied on the target after commit succeeds and before the zone resumes
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}, {"retention_remaining_ms", 14500}},
			            t += 1);
			m.OnState("FINAL", t);
			m.OnApplied(true, "", 1, true, "", 10, t += 10);
			TEST_ASSERT_EQUALS(io.retention_remaining_ms, 0u); // not before commit
			m.OnCommitted(true, "", 42, t += 5);
			TEST_ASSERT_EQUALS(io.retention_remaining_ms, 14500u);
			const auto ret = std::find(io.calls.begin(), io.calls.end(), "apply_retention 14500");
			const auto run = std::find(io.calls.begin(), io.calls.end(), "run");
			TEST_ASSERT(ret != io.calls.end() && run != io.calls.end() && ret < run);
		}
		// mixed versions: a peer that omits retention_remaining_ms behaves as today
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}}, t += 1);
			m.OnState("FINAL", t);
			m.OnApplied(true, "", 1, true, "", 10, t += 10);
			m.OnCommitted(true, "", 42, t += 5);
			TEST_ASSERT_EQUALS(io.retention_remaining_ms, 0u);
			TEST_ASSERT(!io.Has("apply_retention 0"));
		}
		// rollback at commit: retention is not applied on the target
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}, {"retention_remaining_ms", 18000}},
			            t += 1);
			m.OnState("FINAL", t);
			m.OnApplied(true, "", 1, true, "", 10, t += 10);
			m.OnCommitted(false, "the epoch moved", 0, t += 5);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT_EQUALS(io.retention_remaining_ms, 0u);
		}
		// abort before commit: retention is not applied on the target
		{
			TargetLog     io;
			zm::TargetMove m(9, Prep(zm::Mode::Bytes), io);
			uint64_t t = 0;
			ToPrepared(m, t);
			m.OnMessage("move.state", {{"phase", "final"}, {"deadline_left_ms", 700}, {"retention_remaining_ms", 18000}},
			            t += 1);
			m.OnState("FINAL", t);
			m.OnApplied(false, "refused", 0, true, "", 10, t += 10);
			TEST_ASSERT(m.Stage() == zm::TargetStage::Aborted);
			TEST_ASSERT_EQUALS(io.retention_remaining_ms, 0u);
		}
	}

	// --- parked references and forwarded messages ---

	void ParkedRefsTest()
	{
		namespace zm = hs::zone_move;
		zm::ParkedRefs p;
		zm::Parked     h;
		h.kind    = zm::ParkKind::Hate;
		h.npc_uid = 1000;
		h.who     = zm::ParkedRef{5, 77, 12}; // the player
		h.hate    = 900;
		p.Park(h, 30000);
		zm::Parked pet = h;
		pet.who  = zm::ParkedRef{0, 99, 13}; // its pet, by uid
		pet.hate = 300;
		p.Park(pet, 30000);
		zm::Parked tgt;
		tgt.kind    = zm::ParkKind::Target;
		tgt.npc_uid = 1000;
		tgt.who     = zm::ParkedRef{5, 77, 12};
		p.Park(tgt, 30000);
		zm::Parked nobody;
		p.Park(nobody, 30000); // names nobody: not kept
		TEST_ASSERT_EQUALS(p.Size(), 3u);
		TEST_ASSERT(p.HoldsNpc(1000));
		TEST_ASSERT(!p.HoldsNpc(1001));
		TEST_ASSERT(p.Characters() == std::set<uint32_t>{5});
		auto mine = p.TakeCharacter(5);
		TEST_ASSERT_EQUALS(mine.size(), 2u);
		TEST_ASSERT_EQUALS(mine[0].hate, 900);
		TEST_ASSERT(mine[1].kind == zm::ParkKind::Target);
		TEST_ASSERT(p.HoldsNpc(1000)); // the pet's entry still holds it
		TEST_ASSERT(p.TakeCharacter(5).empty());
		TEST_ASSERT(p.TakeUid(77).empty()); // a player's uid is taken by its character id
		auto pets = p.TakeUid(99);
		TEST_ASSERT_EQUALS(pets.size(), 1u);
		TEST_ASSERT(!p.HoldsNpc(1000));
		TEST_ASSERT(p.Empty());

		p.Park(h, 100);
		p.Park(pet, 200);
		TEST_ASSERT(p.Expire(99).empty());
		TEST_ASSERT_EQUALS(p.Expire(100).size(), 1u);
		TEST_ASSERT(p.HoldsNpc(1000));
		TEST_ASSERT_EQUALS(p.Expire(500).size(), 1u);
		TEST_ASSERT(!p.HoldsNpc(1000));
	}

	void AimTest()
	{
		namespace zm = hs::zone_move;
		// a tell
		std::string tell(sizeof(ServerChannelMessage_Struct) + 6, '\0');
		auto *scm = reinterpret_cast<ServerChannelMessage_Struct *>(tell.data());
		std::strcpy(scm->deliverto, "Anna");
		std::strcpy(scm->to, "Anna");
		std::strcpy(scm->from, "Bob");
		scm->chan_num = 7;
		auto aim = zm::AimOf(ServerOP_ChannelMessage, tell);
		TEST_ASSERT_EQUALS(aim.name, std::string("Anna"));
		TEST_ASSERT_EQUALS(aim.character_id, 0u);
		// a cross-zone signal by character id, and by name
		std::string sig(sizeof(CZSignal_Struct), '\0');
		auto *s = reinterpret_cast<CZSignal_Struct *>(sig.data());
		s->update_type       = CZUpdateType_Character;
		s->update_identifier = 4242;
		s->signal_id         = 5170;
		aim = zm::AimOf(ServerOP_CZSignal, sig);
		TEST_ASSERT_EQUALS(aim.character_id, 4242u);
		s->update_type       = CZUpdateType_ClientName;
		s->update_identifier = 0;
		std::strcpy(s->client_name, "Anna");
		aim = zm::AimOf(ServerOP_CZSignal, sig);
		TEST_ASSERT_EQUALS(aim.name, std::string("Anna"));
		// a group signal and other messages name no character
		s->update_type = 1;
		TEST_ASSERT(zm::AimOf(ServerOP_CZSignal, sig).empty());
		TEST_ASSERT(zm::AimOf(ServerOP_KeepAlive, sig).empty());
		TEST_ASSERT(zm::AimOf(ServerOP_ChannelMessage, "short").empty());
	}

	// --- ids ---

	void CooldownTest()
	{
		namespace zm = hs::zone_move;
		const auto c = zm::CooldownAfterLoad({{10, 0}, {11, 4000}, {12, 10000}, {13, 12000}, {0, 1}, {11, 2000}}, 10000);
		TEST_ASSERT_EQUALS(c.size(), 2u);
		TEST_ASSERT_EQUALS(c.at(10), 10000u);
		TEST_ASSERT_EQUALS(c.at(11), 8000u); // the latest free of an id counts
		TEST_ASSERT(zm::CooldownAfterLoad({{10, 0}}, 0).empty()); // the rule at 0: off
	}

	void PickFreeIdTest()
	{
		namespace zm = hs::zone_move;
		std::queue<uint16_t>         q;
		std::map<uint16_t, uint64_t> until{{1, 500}, {2, 100}};
		for (uint16_t id : {1, 2, 3}) {
			q.push(id);
		}
		TEST_ASSERT_EQUALS(zm::PickFreeId(q, until, 50), 3);  // 1 and 2 cool: behind
		TEST_ASSERT_EQUALS(q.size(), 2u);
		TEST_ASSERT_EQUALS(q.front(), 1);
		TEST_ASSERT_EQUALS(zm::PickFreeId(q, until, 100), 2); // 2's time came
		TEST_ASSERT(!until.count(2));
		TEST_ASSERT_EQUALS(zm::PickFreeId(q, until, 200), 1); // only 1 left, still cooling: handed out anyway
		TEST_ASSERT(q.empty());
		TEST_ASSERT_EQUALS(zm::PickFreeId(q, until, 200), 0);
	}

	static inline uint64_t s_now = 0;
	static uint64_t FakeNow() { return s_now; }

	void FreeIdQueueTest()
	{
		namespace zm = hs::zone_move;
		s_now = 1000;
		zm::FreeIdQueue f;
		f.SetClock(&FakeNow);
		for (uint16_t i = 1; i <= 5; ++i) {
			f.PushFresh(i);
		}
		TEST_ASSERT(f.Recent(10000).empty()); // the first fill is no freed id
		TEST_ASSERT_EQUALS(f.Take(), 1);
		TEST_ASSERT_EQUALS(f.Take(), 2);
		s_now = 2000;
		f.push(2);
		s_now = 5000;
		f.push(1);
		s_now = 6000;
		const auto r = f.Recent(10000);
		TEST_ASSERT_EQUALS(r.size(), 2u);
		TEST_ASSERT_EQUALS(r[0].first, 2);
		TEST_ASSERT_EQUALS(r[0].second, 4000u);
		TEST_ASSERT_EQUALS(r[1].second, 1000u);
		TEST_ASSERT_EQUALS(f.Recent(2000).size(), 1u);
		TEST_ASSERT((f.Ids() == std::vector<uint16_t>{3, 4, 5, 2, 1}));
		// a load: 3 and 4 cool for 1 s
		f.Replace({3, 4, 5, 2, 1});
		TEST_ASSERT_EQUALS(f.Recent(10000).size(), 2u); // the remembered frees stay
		f.Cool({{3, 1000}, {4, 1000}});
		TEST_ASSERT_EQUALS(f.Cooling(), 2u);
		TEST_ASSERT_EQUALS(f.Take(), 5);
		TEST_ASSERT_EQUALS(f.Take(), 2);
		s_now = 7000;
		TEST_ASSERT_EQUALS(f.Cooling(), 0u);
		TEST_ASSERT_EQUALS(f.Take(), 1);
		TEST_ASSERT_EQUALS(f.Take(), 3);
		// the remembered list keeps the last minute only
		s_now = 70000;
		f.push(9);
		TEST_ASSERT_EQUALS(f.Recent(100000).size(), 1u);
		// a load's own frees (from its start on) are forgotten; earlier ones stay, and the queue keeps them all
		s_now = 71000;
		f.push(10);
		f.push(11);
		f.ForgetSince(71000);
		const auto kept = f.Recent(100000);
		TEST_ASSERT_EQUALS(kept.size(), 1u);
		TEST_ASSERT_EQUALS(kept[0].first, 9);
		const auto ids = f.Ids();
		TEST_ASSERT(std::find(ids.begin(), ids.end(), 11) != ids.end());
	}

	void IdsRecentFreedTest()
	{
		namespace zs = hs::zone_state;
		bool found = false;
		for (const auto &t : zs::kTags) {
			if (t.section == zs::kSectionIds && t.tag == zs::kTagIdsRecentFreed) {
				found = std::string(t.name) == "ids.recent_freed" && t.wire == zs::kWireBytes;
			}
		}
		TEST_ASSERT(found);
		for (const auto &s : zs::kSections) {
			if (s.id == zs::kSectionIds) {
				TEST_ASSERT_EQUALS(s.minor, 1); // 1.1: S5-17
			}
		}
		zs::IdsRecord r;
		r.free_ids     = {7, 8};
		r.recent_freed = {{300, 0}, {301, 9500}};
		zs::ZoneLevelState s;
		s.ids = r;
		zs::StateBuilder b;
		zs::AddZoneLevel(b, s);
		zs::Header h;
		h.zone_id = 2;
		std::string error;
		const std::string blob = b.Finish(h, error, false);
		TEST_ASSERT_MSG(!blob.empty(), error.c_str());
		zs::Blob parsed;
		std::vector<std::string> dropped, skipped;
		zs::ZoneLevelState back;
		TEST_ASSERT(zs::ParseBlob(blob, parsed, error) && zs::CheckSections(parsed, dropped, error) &&
			zs::ReadZoneLevel(parsed, back, skipped, error));
		TEST_ASSERT((back.ids.recent_freed == std::vector<std::pair<uint16, uint32>>{{300, 0}, {301, 9500}}));
		TEST_ASSERT(back.ids == r);
		// an empty list writes nothing (rule 4)
		TEST_ASSERT(zs::EncodeIds(zs::IdsRecord{}).empty());
	}

	// --- the digest check's fidelity report ---

	void FidelityTest()
	{
		namespace zm = hs::zone_move;
		TEST_ASSERT(zm::PlayerFreeSection(10));
		TEST_ASSERT(!zm::PlayerFreeSection(13));
		TEST_ASSERT(!zm::PlayerFreeSection(7));
		const std::map<uint16_t, uint64_t> sent{{4, 1}, {7, 2}, {10, 3}, {13, 4}};
		std::map<uint16_t, uint64_t>       now{{4, 1}, {7, 9}, {10, 3}};
		TEST_ASSERT_EQUALS(zm::FidelityDiff(sent, now), std::string()); // players and hate differ by design
		now[10] = 8;
		now[11] = 5;
		TEST_ASSERT_EQUALS(zm::FidelityDiff(sent, now), std::string("10,11"));
	}

	// --- hs-control's plan ---

	void PlanFromHostsTest()
	{
		namespace zm = hs::zone_move;
		json hosts = json::array({
			{{"host", "zonehost-1"}, {"connected", true}, {"address", "1.2.3.4"}, {"local_address", "10.0.0.1"},
			 {"resume_port", 7000}, {"accepting", true},
			 {"zones", json::array({{{"zone", "qeynos2"}, {"instance_id", 0}, {"state", "running"}}})}},
			{{"host", "zonehost-2"}, {"connected", true}, {"address", "1.2.3.5"}, {"local_address", "10.0.0.2"},
			 {"resume_port", 7100}, {"accepting", true}, {"zones", json::array()}},
		});
		zm::MovePlan plan;
		int          status = 0;
		std::string  error;
		TEST_ASSERT_MSG(zm::PlanFromHosts(hosts, "qeynos2", 0, "zonehost-2", plan, status, error), error.c_str());
		TEST_ASSERT_EQUALS(plan.source, std::string("zonehost-1"));
		TEST_ASSERT_EQUALS(plan.address, std::string("10.0.0.2")); // the local address first
		TEST_ASSERT_EQUALS(plan.state_port, 7100);
		// C5-5: the target's addresses for its clients' hellos, whatever the state link uses
		TEST_ASSERT_EQUALS(plan.client_address, std::string("1.2.3.5"));
		TEST_ASSERT_EQUALS(plan.client_local_address, std::string("10.0.0.2"));
		{
			// two hosts of one hs-node (one network namespace): loopback; of two nodes: the local address
			json same = hosts;
			same[0]["node"] = "hst";
			same[1]["node"] = "hst";
			TEST_ASSERT(zm::PlanFromHosts(same, "qeynos2", 0, "zonehost-2", plan, status, error));
			TEST_ASSERT_EQUALS(plan.address, std::string("127.0.0.1"));
			TEST_ASSERT_EQUALS(plan.client_address, std::string("1.2.3.5")); // never loopback for clients
			same[1]["node"] = "other";
			TEST_ASSERT(zm::PlanFromHosts(same, "qeynos2", 0, "zonehost-2", plan, status, error));
			TEST_ASSERT_EQUALS(plan.address, std::string("10.0.0.2"));
		}

		TEST_ASSERT(!zm::PlanFromHosts(hosts, "qeynos2", 3, "zonehost-2", plan, status, error));
		TEST_ASSERT_EQUALS(status, 404);
		TEST_ASSERT(!zm::PlanFromHosts(hosts, "qeynos2", 0, "zonehost-9", plan, status, error));
		TEST_ASSERT_EQUALS(status, 404);
		TEST_ASSERT(!zm::PlanFromHosts(hosts, "qeynos2", 0, "zonehost-1", plan, status, error)); // already there
		json h2 = hosts;
		h2[1]["connected"] = false;
		TEST_ASSERT(!zm::PlanFromHosts(h2, "qeynos2", 0, "zonehost-2", plan, status, error));
		TEST_ASSERT_EQUALS(status, 409);
		h2 = hosts;
		h2[1]["accepting"] = false;
		TEST_ASSERT(!zm::PlanFromHosts(h2, "qeynos2", 0, "zonehost-2", plan, status, error));
		h2 = hosts;
		h2[1]["local_address"] = "";
		TEST_ASSERT(zm::PlanFromHosts(h2, "qeynos2", 0, "zonehost-2", plan, status, error));
		TEST_ASSERT_EQUALS(plan.address, std::string("1.2.3.5"));
		h2[1]["resume_port"] = 0;
		TEST_ASSERT(!zm::PlanFromHosts(h2, "qeynos2", 0, "zonehost-2", plan, status, error));
		// a zone on two hosts (a move under way) is refused
		h2 = hosts;
		h2.push_back({{"host", "zonehost-3"}, {"connected", true}, {"resume_port", 7200}, {"address", "x"},
			{"zones", json::array({{{"zone", "qeynos2"}, {"instance_id", 0}}})}});
		TEST_ASSERT(!zm::PlanFromHosts(h2, "qeynos2", 0, "zonehost-2", plan, status, error));
	}

	// --- step 5's take ---

	struct ScriptedConn : hs::db::FenceConnection {
		uint64_t                 epoch = 41;
		std::string              host  = "zonehost-1-77";
		bool                     race  = false; // another take between the read and the update
		std::vector<std::string> sql;
		uint32 Exec(std::string_view s, uint64 &affected) override
		{
			sql.emplace_back(s);
			affected = 0;
			const std::string want = "AND `epoch` = " + std::to_string(epoch);
			if (s.find("SET `epoch` = `epoch` + 1") != std::string_view::npos) {
				if (race) {
					++epoch;
				}
				if (s.find(want) != std::string_view::npos) {
					++epoch;
					host     = "zonehost-2-88";
					affected = 1;
				}
			}
			return 0;
		}
		uint32 Select(std::string_view s, std::vector<hs::db::FenceRow> &rows) override
		{
			sql.emplace_back(s);
			rows.clear();
			rows.push_back({std::to_string(epoch), host, std::string("1765584"), std::string("1")});
			return 0;
		}
		std::string Escape(std::string_view s) override { return std::string(s); }
	};

	void TakeExactTest()
	{
		namespace zo = hs::zone_owner;
		ScriptedConn c;
		auto t = zo::TakeExact(c, 2, 0, 41, "zonehost-2-88", 3000);
		TEST_ASSERT_MSG(t.ok, t.error.c_str());
		TEST_ASSERT_EQUALS(t.epoch, 42u);
		TEST_ASSERT_EQUALS(t.before.host, std::string("zonehost-1-77"));
		bool conditional = false;
		for (const auto &s : c.sql) {
			conditional = conditional || s.find("WHERE `zone_id` = 2 AND `instance_id` = 0 AND `epoch` = 41") != std::string::npos;
		}
		TEST_ASSERT(conditional);

		// the row is at another epoch: no take
		ScriptedConn moved;
		moved.epoch = 43;
		t = zo::TakeExact(moved, 2, 0, 41, "zonehost-2-88", 3000);
		TEST_ASSERT(!t.ok);
		TEST_ASSERT(t.error.find("moved") != std::string::npos);
		TEST_ASSERT_EQUALS(moved.epoch, 43u); // nothing written
		// a take races in between the read and the update: one try, no retry
		ScriptedConn raced;
		raced.race = true;
		t = zo::TakeExact(raced, 2, 0, 41, "zonehost-2-88", 3000);
		TEST_ASSERT(!t.ok);
	}

	// One owner row, as the DB would keep it: the conditional updates of the take and the fence, and the read
	struct RowConn : hs::db::FenceConnection {
		uint64_t epoch = 41;
		std::string host = "zonehost-1-77";
		bool fail = false;
		uint32 Exec(std::string_view s, uint64 &affected) override
		{
			affected = 0;
			if (fail) {
				return 2013;
			}
			if (s.find("SET `epoch` = `epoch` + 1") == std::string_view::npos ||
				s.find("AND `epoch` = " + std::to_string(epoch)) == std::string_view::npos) {
				return 0;
			}
			const auto hp = s.find("AND `host` = '");
			if (hp != std::string_view::npos) { // the fence: also WHERE host
				const auto from = hp + 14;
				if (s.substr(from, s.find('\'', from) - from) != host) {
					return 0;
				}
			}
			else { // the take sets the host
				const auto sp = s.find("`host` = '") + 10;
				host = std::string(s.substr(sp, s.find('\'', sp) - sp));
			}
			++epoch;
			affected = 1;
			return 0;
		}
		uint32 Select(std::string_view, std::vector<hs::db::FenceRow> &rows) override
		{
			rows.clear();
			if (fail) {
				return 2013;
			}
			rows.push_back({std::to_string(epoch), host, std::string("1765584"), std::string("1")});
			return 0;
		}
		std::string Escape(std::string_view s) override { return std::string(s); }
	};

	void FenceTest()
	{
		namespace zo = hs::zone_owner;
		// the source fences first: E -> E+1 on its own host; the target's take at E then fails
		{
			RowConn row;
			const auto f = zo::Fence(row, 2, 0, 41, "zonehost-1-77", 3000);
			TEST_ASSERT_MSG(f.ok, f.why.c_str());
			TEST_ASSERT_EQUALS(f.epoch, 42u);
			TEST_ASSERT_EQUALS(row.host, std::string("zonehost-1-77"));
			const auto t = zo::TakeExact(row, 2, 0, 41, "zonehost-2-88", 3000);
			TEST_ASSERT(!t.ok);
			TEST_ASSERT_EQUALS(row.epoch, 42u);
			TEST_ASSERT_EQUALS(row.host, std::string("zonehost-1-77"));
		}
		// the target takes first: the source's fence fails and names the new owner (the source holds)
		{
			RowConn row;
			const auto t = zo::TakeExact(row, 2, 0, 41, "zonehost-2-88", 3000);
			TEST_ASSERT_MSG(t.ok, t.error.c_str());
			const auto f = zo::Fence(row, 2, 0, 41, "zonehost-1-77", 3000);
			TEST_ASSERT(!f.ok);
			TEST_ASSERT(!f.error);
			TEST_ASSERT(f.row.found);
			TEST_ASSERT_EQUALS(f.row.epoch, 42u);
			TEST_ASSERT_EQUALS(f.row.host, std::string("zonehost-2-88"));
		}
		// the fence is conditional on the host too, and keeps it
		TEST_ASSERT(zo::FenceSql(2, 0, 41, "h", 3000).find("AND `epoch` = 41 AND `host` = 'h'") != std::string::npos);
		TEST_ASSERT(zo::FenceSql(2, 0, 41, "h", 3000).find("SET `host`") == std::string::npos);
		// no DB: nothing known
		{
			RowConn row;
			row.fail = true;
			const auto f = zo::Fence(row, 2, 0, 41, "zonehost-1-77", 3000);
			TEST_ASSERT(!f.ok);
			TEST_ASSERT(f.error);
		}
	}
};

