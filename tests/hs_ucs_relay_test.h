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

// common/hs_ucs (docs/server/world-ha.md 10; slice W5-9): world's hold of UCS-bound messages while it has no UCS
// link (opened at listen and at a lost link; released in order when UCS connects; the 10 s deadline and the size cap;
// nothing held with no hold open), and hs-ucs-probe's chat codec checked against what UCS reads.

#include "common/hs_ucs.h"
#include "common/servertalk.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <string>
#include <utility>
#include <vector>

class HsUcsRelayTest : public Test::Suite {
public:
	HsUcsRelayTest()
	{
		TEST_ADD(HsUcsRelayTest::LinkedSendsTest);
		TEST_ADD(HsUcsRelayTest::NoHoldDropsTest);
		TEST_ADD(HsUcsRelayTest::HandoverOrderTest);
		TEST_ADD(HsUcsRelayTest::DeadlineTest);
		TEST_ADD(HsUcsRelayTest::ReopenTest);
		TEST_ADD(HsUcsRelayTest::FullTest);
		TEST_ADD(HsUcsRelayTest::LinkListenUpOrderTest);
		TEST_ADD(HsUcsRelayTest::LinkLostReopensTest);
		TEST_ADD(HsUcsRelayTest::LinkNoListenTest);
		TEST_ADD(HsUcsRelayTest::LinkLateUpTest);
		TEST_ADD(HsUcsRelayTest::LoginBodyTest);
		TEST_ADD(HsUcsRelayTest::KeyTest);
		TEST_ADD(HsUcsRelayTest::ChannelMessageTest);
	}

private:
	using Hold  = hs::ucs::RelayHold;
	using Route = hs::ucs::RelayHold::Route;

	static Route Offer(Hold& h, uint64_t now, bool linked, uint16_t op, const std::string& data)
	{
		return h.Offer(now, linked, op, data.data(), data.size());
	}

	void LinkedSendsTest()
	{
		Hold h;
		TEST_ASSERT(Offer(h, 0, true, ServerOP_UCSMailMessage, "a") == Route::Send);
		h.Open(100);
		// a link up while a hold is open: the caller released first, so a linked offer always sends
		TEST_ASSERT(Offer(h, 200, true, ServerOP_UCSMailMessage, "b") == Route::Send);
		TEST_ASSERT_EQUALS(h.Count(), 0u);
		TEST_ASSERT_EQUALS(h.TakeDropped(), 0u);
	}

	void NoHoldDropsTest()
	{
		// a world that never opened a hold (or whose hold ran out) drops as before, and counts it
		Hold h;
		TEST_ASSERT(Offer(h, 0, false, ServerOP_UCSMailMessage, "a") == Route::Dropped);
		TEST_ASSERT(Offer(h, 1, false, ServerOP_UCSMessage, "b") == Route::Dropped);
		TEST_ASSERT_EQUALS(h.TakeDropped(), 2u);
		TEST_ASSERT_EQUALS(h.TakeDropped(), 0u);
		TEST_ASSERT(h.Release(2).empty());
	}

	void HandoverOrderTest()
	{
		// the new leader opens at listen; a zone's held mail and a relayed line arrive before UCS; UCS connects
		Hold h;
		h.Open(1000);
		TEST_ASSERT(h.Holding());
		TEST_ASSERT_EQUALS(h.OpenedAt(), 1000u);
		TEST_ASSERT(Offer(h, 1100, false, ServerOP_UCSMailMessage, "mail-1") == Route::Held);
		TEST_ASSERT(Offer(h, 1200, false, ServerOP_UCSMessage, "line-2") == Route::Held);
		TEST_ASSERT(Offer(h, 1300, false, ServerOP_UCSMailMessage, std::string("m\0x3", 4)) == Route::Held);
		TEST_ASSERT_EQUALS(h.Count(), 3u);
		TEST_ASSERT_EQUALS(h.Bytes(), 16u);

		auto out = h.Release(1500);
		TEST_ASSERT_EQUALS(out.size(), 3u);
		TEST_ASSERT_EQUALS(out[0].opcode, ServerOP_UCSMailMessage);
		TEST_ASSERT_EQUALS(out[0].data, std::string("mail-1"));
		TEST_ASSERT_EQUALS(out[1].opcode, ServerOP_UCSMessage);
		TEST_ASSERT_EQUALS(out[1].data, std::string("line-2"));
		TEST_ASSERT_EQUALS(out[2].data, std::string("m\0x3", 4)); // binary bodies kept whole
		TEST_ASSERT(!h.Holding());
		TEST_ASSERT_EQUALS(h.Count(), 0u);
		TEST_ASSERT_EQUALS(h.Bytes(), 0u);
		TEST_ASSERT_EQUALS(h.OpenedAt(), 0u);
		TEST_ASSERT_EQUALS(h.TakeDropped(), 0u);

		// after the release nothing more is held: the link is up, or it is lost again and the hold reopens
		TEST_ASSERT(Offer(h, 1600, false, ServerOP_UCSMailMessage, "late") == Route::Dropped);
		h.Open(2000); // UCSConnection::SetConnection(nullptr)
		TEST_ASSERT(Offer(h, 2100, false, ServerOP_UCSMailMessage, "again") == Route::Held);
		TEST_ASSERT_EQUALS(h.Release(2200).size(), 1u);
	}

	void DeadlineTest()
	{
		Hold h;
		h.Open(0);
		TEST_ASSERT(Offer(h, hs::ucs::kRelayHoldMs - 1, false, ServerOP_UCSMailMessage, "in time") == Route::Held);
		// the deadline passes before UCS comes: what was held goes, and so does what comes after
		TEST_ASSERT(Offer(h, hs::ucs::kRelayHoldMs, false, ServerOP_UCSMailMessage, "late") == Route::Dropped);
		TEST_ASSERT(!h.Holding());
		TEST_ASSERT_EQUALS(h.TakeDropped(), 2u);
		TEST_ASSERT(h.Release(hs::ucs::kRelayHoldMs + 5).empty());

		// a hold never offered to again is expired at the release: stale messages are never sent late
		Hold g;
		g.Open(0);
		TEST_ASSERT(Offer(g, 10, false, ServerOP_UCSMailMessage, "old") == Route::Held);
		TEST_ASSERT(g.Release(hs::ucs::kRelayHoldMs + 1).empty());
		TEST_ASSERT_EQUALS(g.TakeDropped(), 1u);

		// Expire before the deadline does nothing
		Hold e;
		e.Open(0);
		Offer(e, 1, false, ServerOP_UCSMailMessage, "x");
		TEST_ASSERT_EQUALS(e.Expire(hs::ucs::kRelayHoldMs - 1), 0u);
		TEST_ASSERT_EQUALS(e.Expire(hs::ucs::kRelayHoldMs), 1u);
		TEST_ASSERT_EQUALS(e.Expire(hs::ucs::kRelayHoldMs * 2), 0u);
	}

	void ReopenTest()
	{
		// the link is lost during the boot hold: what is held stays, the deadline moves, the start does not
		Hold h;
		h.Open(50);
		Offer(h, 100, false, ServerOP_UCSMailMessage, "first");
		h.Open(9000);
		TEST_ASSERT_EQUALS(h.OpenedAt(), 50u);
		TEST_ASSERT(Offer(h, 15000, false, ServerOP_UCSMailMessage, "second") == Route::Held);
		auto out = h.Release(15500);
		TEST_ASSERT_EQUALS(out.size(), 2u);
		TEST_ASSERT_EQUALS(out[0].data, std::string("first"));

		// reopened after its deadline passed unnoticed (no offer since): the stale message is dropped, not kept
		Hold g;
		g.Open(50);
		Offer(g, 100, false, ServerOP_UCSMailMessage, "stale");
		g.Open(50 + hs::ucs::kRelayHoldMs + 1);
		TEST_ASSERT_EQUALS(g.Count(), 0u);
		TEST_ASSERT(g.Holding());
		TEST_ASSERT_EQUALS(g.TakeDropped(), 1u);
	}

	void FullTest()
	{
		Hold h;
		h.Open(0);
		const std::string half(hs::ucs::kRelayHoldMaxBytes / 2, 'x');
		TEST_ASSERT(Offer(h, 1, false, ServerOP_UCSMailMessage, half) == Route::Held);
		TEST_ASSERT(Offer(h, 2, false, ServerOP_UCSMailMessage, half) == Route::Held);
		TEST_ASSERT_EQUALS(h.Bytes(), hs::ucs::kRelayHoldMaxBytes);
		TEST_ASSERT(Offer(h, 3, false, ServerOP_UCSMailMessage, "y") == Route::Dropped);
		TEST_ASSERT(h.Holding()); // full drops the message, not the hold
		TEST_ASSERT_EQUALS(h.TakeDropped(), 1u);
		TEST_ASSERT_EQUALS(h.Release(4).size(), 2u);
	}

	void LoginBodyTest()
	{
		using namespace hs::ucs;
		const auto mailbox = Mailbox("hailstorm", "Wloadaa");
		TEST_ASSERT_EQUALS(mailbox, std::string("SOE.EQ.hailstorm.Wloadaa"));
		const auto body = LoginBody(mailbox, kConnectionRoF2Combined, "0A1B2C3D");

		// read it as ucs/clientlist.cpp's OP_MailLogin does
		const char* p = body.c_str() + 1;
		TEST_ASSERT_EQUALS(std::string(p), mailbox);
		p += std::strlen(p) + 1;
		TEST_ASSERT_EQUALS(std::strlen(p), 9u); // "Mail key is the wrong size" otherwise
		TEST_ASSERT_EQUALS(p[0], 'G');
		TEST_ASSERT_EQUALS(std::string(p + 1), std::string("0A1B2C3D"));
		TEST_ASSERT_EQUALS(body.size(), 1 + mailbox.size() + 1 + 9 + 1);

		const auto cmd = CommandBody("join hsw59");
		TEST_ASSERT_EQUALS(std::string(cmd.c_str() + 1), std::string("join hsw59")); // OP_Mail: pBuffer + 1
		const auto frame = Frame(kOpMail, cmd);
		TEST_ASSERT_EQUALS(static_cast<uint8_t>(frame[0]), kOpMail);
		TEST_ASSERT_EQUALS(frame.substr(1), cmd);
	}

	void KeyTest()
	{
		using namespace hs::ucs;
		// "{:08X}" of inet_addr's value, as SharedDatabase::SetMailKey writes and UCSDatabase::VerifyMailKey builds
		TEST_ASSERT_EQUALS(IpKeyPrefix("127.0.0.1"), std::string("0100007F"));
		TEST_ASSERT_EQUALS(IpKeyPrefix("192.0.2.10"), std::string("0A0200C0"));
		TEST_ASSERT_EQUALS(IpKeyPrefix("0.0.0.0"), std::string("00000000"));
		TEST_ASSERT_EQUALS(IpKeyPrefix("255.255.255.255"), std::string("FFFFFFFF"));
		TEST_ASSERT(IpKeyPrefix("256.0.0.1").empty());
		TEST_ASSERT(IpKeyPrefix("1.2.3").empty());
		TEST_ASSERT(IpKeyPrefix("1.2.3.4.5").empty());
		TEST_ASSERT(IpKeyPrefix("1.2.3.x").empty());
		TEST_ASSERT(IpKeyPrefix("0001.2.3.4").empty());
		TEST_ASSERT(IpKeyPrefix("").empty());

		TEST_ASSERT(ValidKey("0A1B2C3D"));
		TEST_ASSERT(!ValidKey("0a1b2c3d")); // world writes upper case; UCS compares exactly
		TEST_ASSERT(!ValidKey("0A1B2C3"));
		TEST_ASSERT(!ValidKey("0A1B2C3D4"));
		TEST_ASSERT(!ValidKey("0A1B2C3G"));
	}

	void ChannelMessageTest()
	{
		using namespace hs::ucs;
		// Client::SendChannelMessage: channel, "<short>.<sender>", text, then "SPAM:0:" for RoF2
		std::string body = std::string("hsw59") + '\0' + "hailstorm.Wloadaa" + '\0' + "w59 3 during" + '\0' + "SPAM:0:" + '\0';
		auto m = DecodeChannelMessage(body);
		TEST_ASSERT(m.has_value());
		TEST_ASSERT_EQUALS(m->channel, std::string("hsw59"));
		TEST_ASSERT_EQUALS(m->sender, std::string("hailstorm.Wloadaa"));
		TEST_ASSERT_EQUALS(m->text, std::string("w59 3 during"));

		// Client::GeneralChannelMessage: two empty strings, then the text
		std::string general = std::string(1, '\0') + '\0' + "Channels: 1=hsw59(2)" + '\0';
		m = DecodeChannelMessage(general);
		TEST_ASSERT(m.has_value());
		TEST_ASSERT(m->channel.empty());
		TEST_ASSERT(m->sender.empty());
		TEST_ASSERT_EQUALS(m->text, std::string("Channels: 1=hsw59(2)"));

		TEST_ASSERT(!DecodeChannelMessage(std::string("hsw59")).has_value());
		TEST_ASSERT(!DecodeChannelMessage(std::string("hsw59") + '\0' + "x").has_value());
		TEST_ASSERT(!DecodeChannelMessage(std::string()).has_value());

		TEST_ASSERT(LoginAccepted(std::string(1, '\1') + std::string(8, '\0')));
		TEST_ASSERT(!LoginAccepted(std::string(1, '\0')));
		TEST_ASSERT(!LoginAccepted(std::string()));
	}
	// --- UcsLink: world's wiring (world/main.cpp Listening; UCSConnection::SetConnection LinkUp/LinkLost; SendPacket Offer)

	using Sent = std::vector<std::pair<uint16_t, std::string>>;
	static hs::ucs::UcsLink::Sender Into(Sent& out)
	{
		return [&out](uint16_t op, const std::string& data) { out.emplace_back(op, data); };
	}
	static Route Offer(hs::ucs::UcsLink& l, uint64_t now, uint16_t op, const std::string& data)
	{
		return l.Offer(now, op, data.data(), data.size());
	}

	// a handover: the new world listens, the zones' held mail arrives before UCS, UCS connects
	void LinkListenUpOrderTest()
	{
		hs::ucs::UcsLink l;
		Sent             sent;
		l.Listening(1000);
		TEST_ASSERT(!l.Linked());
		TEST_ASSERT(Offer(l, 1100, ServerOP_UCSMailMessage, "m1") == Route::Held);
		TEST_ASSERT(Offer(l, 1200, ServerOP_UCSMessage, "r2") == Route::Held);
		TEST_ASSERT(Offer(l, 1300, ServerOP_UCSMailMessage, "") == Route::Held);
		TEST_ASSERT(sent.empty());

		const auto up = l.LinkUp(3500, Into(sent));
		TEST_ASSERT(up.held);
		TEST_ASSERT_EQUALS(up.held_ms, 2500u);
		TEST_ASSERT_EQUALS(up.sent, 3u);
		TEST_ASSERT(l.Linked());
		TEST_ASSERT(!l.Hold().Holding());
		// the held ones went out during LinkUp, in order, before anything sent after it
		TEST_ASSERT(Offer(l, 3600, ServerOP_UCSMailMessage, "m4") == Route::Send);
		TEST_ASSERT_EQUALS(sent.size(), 4u);
		TEST_ASSERT_EQUALS(sent[0].first, ServerOP_UCSMailMessage);
		TEST_ASSERT_EQUALS(sent[0].second, std::string("m1"));
		TEST_ASSERT_EQUALS(sent[1].first, ServerOP_UCSMessage);
		TEST_ASSERT_EQUALS(sent[1].second, std::string("r2"));
		TEST_ASSERT(sent[2].second.empty());
		TEST_ASSERT_EQUALS(sent[3].second, std::string("m4"));
		TEST_ASSERT_EQUALS(l.Hold().TakeDropped(), 0u);
	}

	// UCS restarts while world runs: the hold opens again on the lost link, nothing goes to the dead sender
	void LinkLostReopensTest()
	{
		hs::ucs::UcsLink l;
		Sent             first, second;
		l.LinkUp(0, Into(first));
		TEST_ASSERT(Offer(l, 10, ServerOP_UCSMailMessage, "a") == Route::Send);
		l.LinkLost(20);
		TEST_ASSERT(!l.Linked());
		TEST_ASSERT(l.Hold().Holding());
		TEST_ASSERT(Offer(l, 30, ServerOP_UCSMailMessage, "b") == Route::Held);
		TEST_ASSERT_EQUALS(first.size(), 1u);
		const auto up = l.LinkUp(2020, Into(second));
		TEST_ASSERT(up.held);
		TEST_ASSERT_EQUALS(up.held_ms, 2000u);
		TEST_ASSERT_EQUALS(up.sent, 1u);
		TEST_ASSERT_EQUALS(first.size(), 1u);
		TEST_ASSERT_EQUALS(second.size(), 1u);
		TEST_ASSERT_EQUALS(second[0].second, std::string("b"));
	}

	// a world that never opened a hold (no UCS at all): dropped and counted, as before W5-9
	void LinkNoListenTest()
	{
		hs::ucs::UcsLink l;
		Sent             sent;
		TEST_ASSERT(Offer(l, 5, ServerOP_UCSMailMessage, "x") == Route::Dropped);
		TEST_ASSERT_EQUALS(l.Hold().TakeDropped(), 1u);
		const auto up = l.LinkUp(10, Into(sent));
		TEST_ASSERT(!up.held);
		TEST_ASSERT_EQUALS(up.sent, 0u);
		TEST_ASSERT(sent.empty());
	}

	// UCS later than the hold: what was held is dropped (counted), nothing stale is sent
	void LinkLateUpTest()
	{
		hs::ucs::UcsLink l;
		Sent             sent;
		l.Listening(0);
		TEST_ASSERT(Offer(l, 5, ServerOP_UCSMailMessage, "old") == Route::Held);
		const auto up = l.LinkUp(hs::ucs::kRelayHoldMs + 1, Into(sent));
		TEST_ASSERT_EQUALS(up.sent, 0u);
		TEST_ASSERT(sent.empty());
		TEST_ASSERT_EQUALS(l.Hold().TakeDropped(), 1u);
		TEST_ASSERT(Offer(l, hs::ucs::kRelayHoldMs + 2, ServerOP_UCSMailMessage, "new") == Route::Send);
		TEST_ASSERT_EQUALS(sent.size(), 1u);
	}
};
