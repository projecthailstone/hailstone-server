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

// Seamless planned moves, slice C5-5 (docs/server/client-resume.md 8, 8.2, 7.3 case B): the session blob (format 1
// as S5-16 wrote it, format 2 with the move slot), which way a player leaves and why, `move` with its token, the
// player's queued input (positions left out, the oldest chat first over the budget, nothing else dropped), session
// chunks, the fence on the source, the arrival gate and the hello hold on the target, the attach plan of case B and
// the free-id claim the placeholder's old id uses. The hello gate's undo and the answered hand-back are in
// tests/hailstone_resume_hello_test.h (UndoTest, AnsweredTest).

#include "common/emu_opcodes.h"
#include "common/hailstone/resume.h"
#include "common/hailstone/resume_hello.h"
#include "common/hailstone/resume_move.h"
#include "common/hailstone/resync.h"
#include "common/hailstone_resume.h"
#include "common/hs_free_ids.h"

#include "cppunit/cpptest.h"

#include <cstring>
#include <string>
#include <vector>

class HailstoneResumeMoveTest : public Test::Suite {
	typedef void (HailstoneResumeMoveTest::*TestFunction)(void);

public:
	HailstoneResumeMoveTest()
	{
		TEST_ADD(HailstoneResumeMoveTest::BlobTest);
		TEST_ADD(HailstoneResumeMoveTest::BlobMalformedTest);
		TEST_ADD(HailstoneResumeMoveTest::ChooseTest);
		TEST_ADD(HailstoneResumeMoveTest::BuildMoveTest);
		TEST_ADD(HailstoneResumeMoveTest::QueuedInputTest);
		TEST_ADD(HailstoneResumeMoveTest::ChunkTest);
		TEST_ADD(HailstoneResumeMoveTest::ChunkOpcodeNameTest);
		TEST_ADD(HailstoneResumeMoveTest::FenceTest);
		TEST_ADD(HailstoneResumeMoveTest::ArrivalTest);
		TEST_ADD(HailstoneResumeMoveTest::PlanTest);
		TEST_ADD(HailstoneResumeMoveTest::ClaimIdTest);
		TEST_ADD(HailstoneResumeMoveTest::RefusalTest);
		TEST_ADD(HailstoneResumeMoveTest::SpawnPeerTest);
	}

private:
	static constexpr uint32 kNow = 1800000000;

	static hs::resume::move::MoveSlot Slot()
	{
		hs::resume::move::MoveSlot s;
		s.seamless       = true;
		s.move_id        = 0x00120001;
		s.account_id     = 77;
		s.lsaccount_id   = 1077;
		s.admin          = -2;
		s.tellsoff       = true;
		s.protocol       = 9;
		s.caps           = 0xf;
		s.content        = 31;
		s.zoning         = false;
		s.local          = true;
		s.entity_id      = 311;
		s.wid            = 5;
		s.lease_token    = 0xfeedfacecafebeefULL;
		s.generation     = 12;
		s.client_version = 7;
		s.ip             = 0x0100007f;
		s.port           = 51234;
		s.name           = "Movetester";
		s.lskey          = "abcdefghijklmnopqrstuvwxyz012";
		return s;
	}

	// Format 1 is S5-16's blob byte for byte (17 bytes); format 2 adds the slot; format 1 reads in a format 2 build
	// (states written before C5-5) and every field of the slot comes back.
	void BlobTest()
	{
		namespace rm = hs::resume::move;
		rm::SessionBlob b;
		b.session    = 0x0123456789abcdefULL;
		b.resync_seq = 41;
		b.attaches   = 2;
		const std::string v1 = rm::EncodeSessionBlob(b);
		TEST_ASSERT_EQUALS(v1.size(), size_t(17));
		TEST_ASSERT_EQUALS(static_cast<uint8>(v1[0]), uint8(1));
		TEST_ASSERT_EQUALS(static_cast<uint8>(v1[1]), uint8(0xef)); // little-endian, as S5-16 wrote it

		rm::SessionBlob back;
		std::string     error;
		TEST_ASSERT(rm::DecodeSessionBlob(v1, back, error));
		TEST_ASSERT_EQUALS(back.session, b.session);
		TEST_ASSERT_EQUALS(back.resync_seq, 41u);
		TEST_ASSERT_EQUALS(back.attaches, 2u);
		TEST_ASSERT(!back.slot);

		b.slot = Slot();
		const std::string v2 = rm::EncodeSessionBlob(b);
		TEST_ASSERT_EQUALS(static_cast<uint8>(v2[0]), rm::kSessionBlobFormat);
		TEST_ASSERT(v2.compare(1, 16, v1, 1, 16) == 0); // the first 17 bytes are format 1's (but the format byte)
		TEST_ASSERT(v2.size() < rm::kSessionBlobMax);
		TEST_ASSERT(rm::DecodeSessionBlob(v2, back, error));
		TEST_ASSERT(back.slot.has_value());
		const auto &s = *back.slot;
		const auto  w = Slot();
		TEST_ASSERT(s.seamless);
		TEST_ASSERT_EQUALS(s.move_id, w.move_id);
		TEST_ASSERT_EQUALS(s.account_id, w.account_id);
		TEST_ASSERT_EQUALS(s.lsaccount_id, w.lsaccount_id);
		TEST_ASSERT_EQUALS(s.admin, w.admin);
		TEST_ASSERT(s.tellsoff);
		TEST_ASSERT_EQUALS(s.protocol, w.protocol);
		TEST_ASSERT_EQUALS(s.caps, w.caps);
		TEST_ASSERT_EQUALS(s.content, w.content);
		TEST_ASSERT(!s.zoning);
		TEST_ASSERT(s.local);
		TEST_ASSERT_EQUALS(s.entity_id, w.entity_id);
		TEST_ASSERT_EQUALS(s.wid, w.wid);
		TEST_ASSERT_EQUALS(s.lease_token, w.lease_token);
		TEST_ASSERT_EQUALS(s.generation, w.generation);
		TEST_ASSERT_EQUALS(s.client_version, w.client_version);
		TEST_ASSERT_EQUALS(s.ip, w.ip);
		TEST_ASSERT_EQUALS(s.port, w.port);
		TEST_ASSERT_EQUALS(s.name, w.name);
		TEST_ASSERT_EQUALS(s.lskey, w.lskey);

		// a name and key past their limits are cut (63, 29), not refused
		b.slot->name  = std::string(80, 'n');
		b.slot->lskey = std::string(40, 'k');
		TEST_ASSERT(rm::DecodeSessionBlob(rm::EncodeSessionBlob(b), back, error));
		TEST_ASSERT_EQUALS(back.slot->name.size(), size_t(63));
		TEST_ASSERT_EQUALS(back.slot->lskey.size(), size_t(29));
	}

	// Short and unknown blobs are refused with a reason; bytes past the format are ignored.
	void BlobMalformedTest()
	{
		namespace rm = hs::resume::move;
		rm::SessionBlob back;
		std::string     error;
		TEST_ASSERT(!rm::DecodeSessionBlob("", back, error));
		TEST_ASSERT_EQUALS(error, std::string("empty"));
		TEST_ASSERT(!rm::DecodeSessionBlob(std::string(17, '\x03'), back, error));
		TEST_ASSERT_EQUALS(error, std::string("format 3"));
		TEST_ASSERT(!rm::DecodeSessionBlob(std::string("\x01\x02\x03", 3), back, error));

		rm::SessionBlob b;
		b.session = 9;
		b.slot    = Slot();
		std::string v2 = rm::EncodeSessionBlob(b);
		TEST_ASSERT(!rm::DecodeSessionBlob(v2.substr(0, v2.size() - 3), back, error)); // the slot cut short
		TEST_ASSERT(error.find("move slot") != std::string::npos);
		TEST_ASSERT(rm::DecodeSessionBlob(v2 + "later", back, error));
		TEST_ASSERT_EQUALS(back.session, uint64(9));
	}

	// Seamless only with every input; the first missing one is the reason, in the order of 8.3.
	void ChooseTest()
	{
		namespace rm = hs::resume::move;
		rm::MoveOutInputs in;
		in.has_cap = in.rule_on = in.offered = in.session = in.connected = in.key = in.target = true;
		auto c = rm::ChooseMoveOut(in);
		TEST_ASSERT(c.way == rm::MoveOutWay::Seamless);
		TEST_ASSERT_EQUALS(std::string(c.why), std::string(""));
		TEST_ASSERT_EQUALS(std::string(rm::MoveOutWayName(c.way)), std::string("seamless"));

		const struct {
			bool rm::MoveOutInputs::*field;
			const char *why;
		} order[] = {
			{&rm::MoveOutInputs::has_cap, "no resume capability (bit 3)"},
			{&rm::MoveOutInputs::rule_on, "World:HailstoneResume is off"},
			{&rm::MoveOutInputs::offered, "no offer went out to it (its client is not armed)"},
			{&rm::MoveOutInputs::session, "no play session"},
			{&rm::MoveOutInputs::connected, "not in the zone on a live stream"},
			{&rm::MoveOutInputs::key, "no resume key"},
			{&rm::MoveOutInputs::target, "the target gave no endpoint for its clients"},
		};
		for (const auto &o : order) {
			auto one = in;
			one.*(o.field) = false;
			c = rm::ChooseMoveOut(one);
			TEST_ASSERT(c.way == rm::MoveOutWay::LoadingScreen);
			TEST_ASSERT_EQUALS(std::string(c.why), std::string(o.why));
		}
		// a stock client: no cap wins over everything else missing
		c = rm::ChooseMoveOut(rm::MoveOutInputs{});
		TEST_ASSERT_EQUALS(std::string(c.why), std::string("no resume capability (bit 3)"));
		TEST_ASSERT_EQUALS(std::string(rm::MoveOutWayName(c.way)), std::string("loading screen"));
	}

	// `move` decodes with its fields and targets; its token verifies, is flagged for a move and names the player.
	void BuildMoveTest()
	{
		namespace hr = hs::resume;
		namespace rm = hs::resume::move;
		hr::KeyRing ring;
		hr::Key     k;
		k.id      = 3;
		k.created = kNow - 10;
		k.bytes.fill(0x5a);
		ring.current = k;

		hr::OfferIdentity who;
		who.session      = 0x0123456789abcdefULL;
		who.character_id = 4242;
		who.account_id   = 77;
		who.zone_id      = 2;
		who.instance_id  = 0;
		who.entity_id    = 311;
		who.caps         = 0xf;
		who.protocol     = 9;
		who.issuer       = 7031;
		hr::Target t;
		t.role = HAILSTONE_RESUME_ROLE_OWNER;
		t.host = "192.0.2.10";
		t.port = 7100;

		std::vector<uint8>   out;
		HailstoneResumeToken token{};
		TEST_ASSERT(rm::BuildMove(who, 0x00120001, HAILSTONE_RESUME_MOVE_REBALANCE, 30, 12, 120, ring, kNow, {t}, out,
			&token) == hr::OfferBuild::Ok);
		TEST_ASSERT(out.size() <= HAILSTONE_RESUME_MOVE_MAX);
		const auto m = hr::DecodeMove(out.data(), out.size());
		TEST_ASSERT(m.has_value());
		TEST_ASSERT_EQUALS(m->fields.move_id, 0x00120001u);
		TEST_ASSERT_EQUALS(m->fields.flags, HAILSTONE_RESUME_MOVE_REBALANCE);
		TEST_ASSERT_EQUALS(m->fields.deadline_s, uint16(30));
		TEST_ASSERT_EQUALS(m->targets.size(), size_t(1));
		TEST_ASSERT_EQUALS(m->targets[0].host, std::string("192.0.2.10"));
		TEST_ASSERT_EQUALS(m->targets[0].port, uint16(7100));

		HailstoneResumeToken v{};
		TEST_ASSERT(hr::VerifyToken(m->fields.token, 96, ring, kNow + 1, &v) == hr::TokenStatus::Ok);
		TEST_ASSERT((v.flags & HAILSTONE_RESUME_TOKEN_FOR_MOVE) != 0);
		TEST_ASSERT_EQUALS(v.character_id, 4242u);
		TEST_ASSERT_EQUALS(v.session, who.session);
		TEST_ASSERT_EQUALS(v.entity_id, uint16(311));
		TEST_ASSERT_EQUALS(v.generation, 12u);
		TEST_ASSERT_EQUALS(token.generation, 12u);
		TEST_ASSERT(hr::VerifyToken(m->fields.token, 96, ring, kNow + 121) == hr::TokenStatus::Expired);

		// no key, no session, no target
		TEST_ASSERT(rm::BuildMove(who, 1, 0, 30, 1, 120, hr::KeyRing{}, kNow, {t}, out) == hr::OfferBuild::NoKey);
		auto none = who;
		none.session = 0;
		TEST_ASSERT(rm::BuildMove(none, 1, 0, 30, 1, 120, ring, kNow, {t}, out) == hr::OfferBuild::NoSession);
		TEST_ASSERT(rm::BuildMove(who, 1, 0, 30, 1, 120, ring, kNow, {}, out) == hr::OfferBuild::BadTarget);
		TEST_ASSERT(out.empty());
	}

	static hs::resume::move::InputPacket Packet(uint16 op, size_t n, char fill = 'x')
	{
		hs::resume::move::InputPacket p;
		p.opcode = op;
		p.bytes.assign(n, fill);
		return p;
	}

	// Positions are never queued; past the budget the oldest chat goes first; other input is kept even over it.
	void QueuedInputTest()
	{
		namespace rm = hs::resume::move;
		rm::QueuedInput q(100);
		q.Add(Packet(1, 30), rm::InputKind::Position);
		TEST_ASSERT(q.Empty());
		TEST_ASSERT_EQUALS(q.DroppedPositions(), size_t(1));

		q.Add(Packet(2, 30, 'a'), rm::InputKind::Chat);  // 36
		q.Add(Packet(3, 30, 'b'), rm::InputKind::Other); // 72
		q.Add(Packet(2, 30, 'c'), rm::InputKind::Chat);  // 108: the first chat goes
		TEST_ASSERT_EQUALS(q.DroppedChat(), size_t(1));
		TEST_ASSERT_EQUALS(q.Bytes(), size_t(72));
		q.Add(Packet(4, 200), rm::InputKind::Other);     // over by itself: chat 'c' goes, the item stays
		TEST_ASSERT_EQUALS(q.DroppedChat(), size_t(2));
		TEST_ASSERT_EQUALS(q.Bytes(), size_t(36 + 206));

		const auto out = q.Take();
		TEST_ASSERT_EQUALS(out.size(), size_t(2));
		TEST_ASSERT_EQUALS(out[0].opcode, uint16(3));
		TEST_ASSERT_EQUALS(out[1].opcode, uint16(4));
		TEST_ASSERT(q.Empty());
		TEST_ASSERT_EQUALS(q.Bytes(), size_t(0));
		TEST_ASSERT_EQUALS(q.DroppedChat(), size_t(2)); // the counters stay
		TEST_ASSERT_EQUALS(rm::QueuedInput::CostOf(Packet(1, 10)), size_t(16));
	}

	// A chunk comes back whole and in order; short, cut or character-0 chunks are refused.
	void ChunkTest()
	{
		namespace rm = hs::resume::move;
		rm::SessionChunk c;
		c.character_id = 4242;
		c.seq          = 3;
		c.flags        = rm::kChunkLast | rm::kChunkFence;
		c.dropped_chat = 2;
		c.input.push_back(Packet(OP_MoveItem, 5, 'a'));
		c.input.push_back(Packet(OP_ChannelMessage, 0));
		c.input.push_back(Packet(OP_CastSpell, 300, 'z'));
		const std::string bytes = rm::EncodeSessionChunk(c);

		rm::SessionChunk back;
		std::string      error;
		TEST_ASSERT(rm::DecodeSessionChunk(bytes, back, error));
		TEST_ASSERT_EQUALS(back.character_id, 4242u);
		TEST_ASSERT_EQUALS(back.seq, 3u);
		TEST_ASSERT_EQUALS(back.flags, uint8(rm::kChunkLast | rm::kChunkFence));
		TEST_ASSERT_EQUALS(back.dropped_chat, 2u);
		TEST_ASSERT_EQUALS(back.input.size(), size_t(3));
		TEST_ASSERT_EQUALS(back.input[0].opcode, uint16(OP_MoveItem));
		TEST_ASSERT_EQUALS(back.input[1].opcode, uint16(OP_ChannelMessage));
		TEST_ASSERT_EQUALS(back.input[2].opcode, uint16(OP_CastSpell));
		TEST_ASSERT_EQUALS(back.unknown_opcodes, 0u);
		TEST_ASSERT_EQUALS(back.input[0].bytes, std::string("aaaaa"));
		TEST_ASSERT(back.input[1].bytes.empty());
		TEST_ASSERT_EQUALS(back.input[2].bytes.size(), size_t(300));

		TEST_ASSERT(!rm::DecodeSessionChunk(bytes.substr(0, 10), back, error));
		TEST_ASSERT(!rm::DecodeSessionChunk(bytes.substr(0, bytes.size() - 1), back, error));
		TEST_ASSERT(error.find("packet 2") != std::string::npos);
		auto zero = c;
		zero.character_id = 0;
		TEST_ASSERT(!rm::DecodeSessionChunk(rm::EncodeSessionChunk(zero), back, error));

		// the cancel flag (`move` failed: the loading screen after all) is its own bit
		TEST_ASSERT((rm::kChunkCancel & (rm::kChunkLast | rm::kChunkFence | rm::kChunkTimedOut | rm::kChunkGone)) == 0);
	}

	// A chunk carries opcodes by name, not by this build's emu number (numbers shift when a release inserts an opcode):
	// the name round-trips, the number is nowhere in the bytes, and a name this build does not know decodes to 0 and is
	// counted, with the packets around it intact.
	void ChunkOpcodeNameTest()
	{
		namespace rm = hs::resume::move;
		TEST_ASSERT_EQUALS(std::string(rm::OpcodeNameOf(OP_MoveItem)), std::string("OP_MoveItem"));
		TEST_ASSERT_EQUALS(rm::OpcodeByName("OP_MoveItem"), uint16(OP_MoveItem));
		TEST_ASSERT_EQUALS(rm::OpcodeByName("OP_NotAnOpcodeAnywhere"), uint16(0));
		TEST_ASSERT_EQUALS(rm::OpcodeByName(""), uint16(0));
		TEST_ASSERT(rm::OpcodeNameOf(0).empty());
		TEST_ASSERT(rm::OpcodeNameOf(_maxEmuOpcode).empty());

		rm::SessionChunk c;
		c.character_id = 7;
		c.input.push_back(Packet(OP_ChannelMessage, 3, 'a'));
		c.input.push_back(Packet(OP_MoveItem, 4, 'b'));
		c.input.push_back(Packet(OP_CastSpell, 2, 'c'));
		std::string bytes = rm::EncodeSessionChunk(c);
		TEST_ASSERT(bytes.find("OP_MoveItem") != std::string::npos);

		// another build's opcode: same length so the chunk stays well formed
		const auto at = bytes.find("OP_MoveItem");
		bytes.replace(at, 11, "OP_NewThing");
		rm::SessionChunk back;
		std::string      error;
		TEST_ASSERT(rm::DecodeSessionChunk(bytes, back, error));
		TEST_ASSERT_EQUALS(back.input.size(), size_t(3));
		TEST_ASSERT_EQUALS(back.unknown_opcodes, 1u);
		TEST_ASSERT_EQUALS(back.input[0].opcode, uint16(OP_ChannelMessage));
		TEST_ASSERT_EQUALS(back.input[1].opcode, uint16(0));
		TEST_ASSERT_EQUALS(back.input[1].bytes, std::string("bbbb"));
		TEST_ASSERT_EQUALS(back.input[2].opcode, uint16(OP_CastSpell));
		TEST_ASSERT_EQUALS(back.input[2].bytes, std::string("cc"));
	}

	// The fence of this move ends the wait; another move's does not; without one it is over after kFenceWaitMs.
	void FenceTest()
	{
		namespace rm = hs::resume::move;
		rm::FenceWait f;
		TEST_ASSERT(!f.OnFence(7, 100)); // not started
		TEST_ASSERT(!f.TimedOut(1000000));
		f.Start(7, 1000);
		TEST_ASSERT(!f.Over(1000));
		TEST_ASSERT(!f.OnFence(8, 1200)); // another move's fence
		TEST_ASSERT(!f.Fenced());
		TEST_ASSERT(f.OnFence(7, 1350));
		TEST_ASSERT(f.Fenced());
		TEST_ASSERT(f.Over(1351));
		TEST_ASSERT_EQUALS(f.FenceMs(), uint64(350));
		TEST_ASSERT(!f.OnFence(7, 1400)); // once

		rm::FenceWait g;
		g.Start(9, 5000);
		TEST_ASSERT(!g.TimedOut(5000 + rm::kFenceWaitMs - 1));
		TEST_ASSERT(g.TimedOut(5000 + rm::kFenceWaitMs));
		TEST_ASSERT(g.Over(5000 + rm::kFenceWaitMs));
		TEST_ASSERT_EQUALS(g.FenceMs(), uint64(0));
		TEST_ASSERT_EQUALS(g.MoveId(), 9u);
	}

	// Chunks in order only; a hello attaches once the placeholder is built and the fence (or the wait's end) is
	// done; a hello held kHelloHoldMaxMs attaches a built placeholder anyway, and gives up on one not built.
	void ArrivalTest()
	{
		namespace rm = hs::resume::move;
		using Step = rm::ArrivalGate::HelloStep;
		rm::ArrivalGate a;
		const uint64 commit = 10000;
		a.Commit(commit);

		rm::SessionChunk c;
		c.character_id = 1;
		c.seq          = 1;
		TEST_ASSERT(!a.OnChunk(c)); // a gap
		c.seq = 0;
		TEST_ASSERT(a.OnChunk(c));
		TEST_ASSERT(!a.OnChunk(c)); // a repeat
		TEST_ASSERT_EQUALS(a.Chunks(), 1u);
		TEST_ASSERT(!a.FenceDone(commit + 100));

		// not built: wait, then give up
		TEST_ASSERT(a.ForHello(commit + 50, commit + 60) == Step::Wait);
		TEST_ASSERT(a.ForHello(commit + 50, commit + 50 + rm::kHelloHoldMaxMs) == Step::GiveUp);

		// built, fence not done: wait; a held hello past the hold attaches anyway
		a.Built();
		TEST_ASSERT(a.IsBuilt());
		TEST_ASSERT(a.ForHello(commit + 50, commit + 60) == Step::Wait);
		TEST_ASSERT(a.ForHello(commit + 50, commit + 50 + rm::kHelloHoldMaxMs) == Step::Attach);

		// the last chunk: the fence is done, attach at once
		c.seq   = 1;
		c.flags = rm::kChunkLast | rm::kChunkFence;
		TEST_ASSERT(a.OnChunk(c));
		TEST_ASSERT(a.LastSeen());
		TEST_ASSERT_EQUALS(a.LastFlags(), uint8(rm::kChunkLast | rm::kChunkFence));
		TEST_ASSERT(a.FenceDone(commit + 100));
		TEST_ASSERT(a.ForHello(commit + 100, commit + 100) == Step::Attach);
		c.seq   = 2;
		c.flags = 0;
		TEST_ASSERT(!a.OnChunk(c)); // after the last
		a.Attached();
		TEST_ASSERT(a.IsAttached());

		// no chunk at all: the fence counts as done after the wait and its slack from the commit
		rm::ArrivalGate b;
		b.Commit(commit);
		b.Built();
		TEST_ASSERT(!b.FenceDone(commit + rm::kFenceWaitMs + rm::kFenceSlackMs - 1));
		TEST_ASSERT(b.FenceDone(commit + rm::kFenceWaitMs + rm::kFenceSlackMs));
		TEST_ASSERT(b.ForHello(commit + rm::kFenceWaitMs, commit + rm::kFenceWaitMs + rm::kFenceSlackMs) ==
			Step::Attach);
		TEST_ASSERT_EQUALS(std::string(rm::HelloStepName(Step::GiveUp)), std::string("give up"));
	}

	// Case B: the planned move's resync (reason 1, its own scope; every scope after an overflow), not the same host,
	// player.resume {move}.
	void PlanTest()
	{
		namespace hr = hs::resume;
		const auto p = hr::move::PlanMoveAttach(false);
		TEST_ASSERT(p.attach);
		TEST_ASSERT(!p.from_hold);
		TEST_ASSERT_EQUALS(p.accepted_flags, 0u);
		TEST_ASSERT_EQUALS(p.resync_reason, HAILSTONE_RESYNC_REASON_MOVE);
		TEST_ASSERT_EQUALS(p.resync_scope, hr::ResyncScopeFor(HAILSTONE_RESYNC_REASON_MOVE, false));
		TEST_ASSERT_EQUALS(p.resume_kind, uint8(hr::ResumeMove));
		TEST_ASSERT_EQUALS(hr::move::PlanMoveAttach(true).resync_scope, HAILSTONE_RESYNC_SCOPE_ALL);
		// the same-host plan still refuses a placeholder (C5-4b's rule): case B goes through PlanMoveAttach
		TEST_ASSERT(!hr::PlanAttach(hr::HelloCase::Placeholder, false).attach);
	}

	// The placeholder keeps the player's old id: Claim takes it out of the free queue and off the cooling list; an
	// id not in the queue (held) or 0 cannot be claimed; the other ids keep their order.
	void ClaimIdTest()
	{
		hs::zone_move::FreeIdQueue q;
		for (uint16_t id = 1; id <= 5; ++id) {
			q.PushFresh(id);
		}
		q.Cool({{3, 60000}});
		TEST_ASSERT_EQUALS(q.Cooling(), size_t(1));
		TEST_ASSERT(q.Claim(3));
		TEST_ASSERT_EQUALS(q.Cooling(), size_t(0));
		TEST_ASSERT_EQUALS(q.size(), size_t(4));
		TEST_ASSERT(!q.Claim(3));
		TEST_ASSERT(!q.Claim(0));
		TEST_ASSERT(!q.Claim(9));
		const auto ids = q.Ids();
		TEST_ASSERT_EQUALS(ids.size(), size_t(4));
		TEST_ASSERT_EQUALS(ids[0], uint16_t(1));
		TEST_ASSERT_EQUALS(ids[1], uint16_t(2));
		TEST_ASSERT_EQUALS(ids[2], uint16_t(4));
		TEST_ASSERT_EQUALS(ids[3], uint16_t(5));
	}
	// A placeholder still coming is "loading, retry"; one that failed for good or was cancelled is "not here", no
	// retry, so the client falls back at once.
	void RefusalTest()
	{
		namespace rm = hs::resume::move;
		using Step = rm::ArrivalGate::HelloStep;
		const auto loading = rm::RefusalFor(Step::GiveUp);
		TEST_ASSERT_EQUALS(loading.reason, HAILSTONE_RESUME_REFUSED_LOADING);
		TEST_ASSERT_EQUALS(loading.retry_ms, uint16(500));
		const auto over = rm::RefusalFor(Step::Over);
		TEST_ASSERT_EQUALS(over.reason, HAILSTONE_RESUME_REFUSED_NOT_HERE);
		TEST_ASSERT_EQUALS(over.retry_ms, uint16(0));
		TEST_ASSERT_EQUALS(std::string(rm::HelloStepName(Step::Over)), std::string("over"));
	}

	// A built placeholder's spawn goes to clients that zoned in while it loaded; not to itself, not to a placeholder
	// whose attach resyncs, not to a co-mover that still has it from the source (unless the id changed).
	void SpawnPeerTest()
	{
		namespace rm = hs::resume::move;
		rm::SpawnPeer zoned_in;
		TEST_ASSERT(rm::SpawnGoesTo(zoned_in, true));
		TEST_ASSERT(rm::SpawnGoesTo(zoned_in, false));
		rm::SpawnPeer self;
		self.self = true;
		TEST_ASSERT(!rm::SpawnGoesTo(self, true));
		rm::SpawnPeer waiting;
		waiting.unattached_placeholder = true;
		waiting.same_move_seamless     = true;
		TEST_ASSERT(!rm::SpawnGoesTo(waiting, true));
		TEST_ASSERT(!rm::SpawnGoesTo(waiting, false));
		rm::SpawnPeer co_mover;
		co_mover.same_move_seamless = true;
		TEST_ASSERT(!rm::SpawnGoesTo(co_mover, true));
		TEST_ASSERT(rm::SpawnGoesTo(co_mover, false)); // its client knows the source's id, not this one
	}
};
