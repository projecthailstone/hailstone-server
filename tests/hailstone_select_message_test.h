#pragma once

// Character-select messages (common/hailstone/select_message.h, docs/server/hailstone-native.md section 7, slice
// W5-4n): the numbers registered in step5-plan.md section 1, the packet's bytes as the client reads them, the
// client's reading rules, the UTF-8 clip and the gating (only a client that negotiated bit 4 is sent 0x1446).

#include "common/emu_opcodes.h"
#include "common/hailstone/caps.h"
#include "common/hailstone/select_message.h"
#include "common/hailstone_resume.h"
#include "common/hs_world_warm.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

class HailstoneSelectMessageTest : public Test::Suite {
	using Bytes = std::vector<uint8>;

public:
	HailstoneSelectMessageTest()
	{
		TEST_ADD(HailstoneSelectMessageTest::NumbersTest);
		TEST_ADD(HailstoneSelectMessageTest::EncodeTest);
		TEST_ADD(HailstoneSelectMessageTest::DecodeTest);
		TEST_ADD(HailstoneSelectMessageTest::ClipTest);
		TEST_ADD(HailstoneSelectMessageTest::GatingTest);
		TEST_ADD(HailstoneSelectMessageTest::WorldSendsBeforeZoneUnavailTest);
		TEST_ADD(HailstoneSelectMessageTest::OplistNumbersTest);
	}

private:
	static std::string ReadSource(const std::string& rel)
	{
		std::ifstream     in(std::string(HS_SOURCE_DIR) + "/" + rel, std::ios::binary);
		std::stringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	void NumbersTest()
	{
		// step5-plan.md 1.1, 1.2 and 1.4; fixed: the client (W5-4nc) uses the same numbers
		TEST_ASSERT_EQUALS(HAILSTONE_CAP_SELECT_MESSAGE, 16u);
		TEST_ASSERT((HAILSTONE_CLIENT_CAPS_KNOWN & HAILSTONE_CAP_SELECT_MESSAGE) != 0);
		TEST_ASSERT((HAILSTONE_SERVER_CAPS & HAILSTONE_CAP_SELECT_MESSAGE) != 0); // every Hailstorm world offers it
		for (uint32 other : {HAILSTONE_CAP_CONTENT_FEED, HAILSTONE_CAP_POLICY, HAILSTONE_CAP_LIVE_TABLES, HAILSTONE_CAP_RESUME}) {
			TEST_ASSERT((other & HAILSTONE_CAP_SELECT_MESSAGE) == 0);
		}
		TEST_ASSERT_EQUALS(HAILSTONE_SELECT_MESSAGE_MAGIC, 0x4d535348u);
		TEST_ASSERT(std::memcmp(&HAILSTONE_SELECT_MESSAGE_MAGIC, "HSSM", 4) == 0);
		const std::set<uint32> taken = {0x47525348, 0x53535348, 0x4c5a5348, 0x43534854, 0x4b485348, 0x4d415348,
			0x4c435348, 0x535A5348, 0x445A5348, 0x50545348, HAILSTONE_CONTENT_REQUEST_MAGIC, HAILSTONE_CONTENT_MAGIC,
			HAILSTONE_CONTENT_BODY_MAGIC, HAILSTONE_SETTINGS_MAGIC, HAILSTONE_SESSION_MAGIC, HAILSTONE_RESUME_MAGIC,
			HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_TOKEN_MAGIC};
		TEST_ASSERT(taken.count(HAILSTONE_SELECT_MESSAGE_MAGIC) == 0);
		TEST_ASSERT_EQUALS(HAILSTONE_SELECT_MESSAGE_FORMAT, 1);
		TEST_ASSERT_EQUALS(HAILSTONE_SELECT_MESSAGE_MAX_TEXT, 480);
		TEST_ASSERT_EQUALS(HAILSTONE_SELECT_MESSAGE_REPLACES_NEXT, 1);
		TEST_ASSERT_EQUALS(HAILSTONE_SELECT_REASON_OTHER, 0);
		TEST_ASSERT_EQUALS(HAILSTONE_SELECT_REASON_STILL_ONLINE, 1);
		TEST_ASSERT_EQUALS(sizeof(HailstoneSelectMessageHeader), static_cast<size_t>(12));
		// the opcode, 0x1446, used once in the RoF2 table
		const auto conf = ReadSource("utils/patches/patch_RoF2.conf");
		TEST_ASSERT(conf.find("\nOP_HailstoneSelectMessage=0x1446\n") != std::string::npos);
		size_t uses = 0;
		for (auto at = conf.find("=0x1446"); at != std::string::npos; at = conf.find("=0x1446", at + 1)) {
			++uses;
		}
		TEST_ASSERT_EQUALS(uses, static_cast<size_t>(1));
	}

	void EncodeTest()
	{
		const std::string text = hs::warm::kRefusalText;
		TEST_ASSERT_EQUALS(text, std::string("This character is still logged in elsewhere. Try again in a few seconds."));
		const auto b = hs::select_message::Encode(
			HAILSTONE_SELECT_REASON_STILL_ONLINE, HAILSTONE_SELECT_MESSAGE_REPLACES_NEXT, text
		);
		TEST_ASSERT_EQUALS(b.size(), 12 + text.size());
		const Bytes head = {'H', 'S', 'S', 'M', 1, 0, 1, 0, 1, 0, static_cast<uint8>(text.size()), 0};
		TEST_ASSERT(Bytes(b.begin(), b.begin() + 12) == head);
		TEST_ASSERT(std::string(b.begin() + 12, b.end()) == text);

		// another reason and no flags; an empty text is a header alone
		const auto e = hs::select_message::Encode(7, 0, "");
		const Bytes empty = {'H', 'S', 'S', 'M', 1, 0, 7, 0, 0, 0, 0, 0};
		TEST_ASSERT(e == empty);

		// a long text is clipped to the limit and the length says so
		const auto l = hs::select_message::Encode(0, 0, std::string(1000, 'x'));
		TEST_ASSERT_EQUALS(l.size(), static_cast<size_t>(12 + 480));
		TEST_ASSERT_EQUALS(l[10], static_cast<uint8>(480 & 0xff));
		TEST_ASSERT_EQUALS(l[11], static_cast<uint8>(480 >> 8));
	}

	void DecodeTest()
	{
		const std::string text = "Ünïcode ok";
		const auto        b    = hs::select_message::Encode(1, 1, text);
		auto              m    = hs::select_message::Decode(b.data(), b.size());
		TEST_ASSERT(m.has_value());
		TEST_ASSERT_EQUALS(m->format, 1);
		TEST_ASSERT_EQUALS(m->reason, 1);
		TEST_ASSERT_EQUALS(m->flags, 1);
		TEST_ASSERT(m->text == text);

		// a later format keeps the header and appends after the text: read and ignore the rest
		Bytes later = b;
		later[4] = 2;
		later.push_back(0xAA);
		later.push_back(0xBB);
		m = hs::select_message::Decode(later.data(), later.size());
		TEST_ASSERT(m.has_value());
		TEST_ASSERT_EQUALS(m->format, 2);
		TEST_ASSERT(m->text == text);

		// refused: short, another magic, format 0, a length past the end, no data
		TEST_ASSERT(!hs::select_message::Decode(b.data(), 11).has_value());
		Bytes wrong = b;
		wrong[3] = 'X';
		TEST_ASSERT(!hs::select_message::Decode(wrong.data(), wrong.size()).has_value());
		Bytes zero = b;
		zero[4] = 0;
		TEST_ASSERT(!hs::select_message::Decode(zero.data(), zero.size()).has_value());
		TEST_ASSERT(!hs::select_message::Decode(b.data(), b.size() - 1).has_value());
		TEST_ASSERT(!hs::select_message::Decode(nullptr, 12).has_value());

		// an empty text is a valid message (the client uses its own words for the reason)
		const auto e = hs::select_message::Encode(1, 0, "");
		m = hs::select_message::Decode(e.data(), e.size());
		TEST_ASSERT(m.has_value() && m->text.empty());
	}

	void ClipTest()
	{
		using hs::select_message::Clip;
		TEST_ASSERT(Clip("abc", 3) == "abc");
		TEST_ASSERT(Clip("abcd", 3) == "abc");
		// "é" is 2 bytes (C3 A9), "€" 3 (E2 82 AC): never cut inside one
		TEST_ASSERT(Clip("a\xC3\xA9", 2) == "a");
		TEST_ASSERT(Clip("a\xC3\xA9", 3) == "a\xC3\xA9");
		TEST_ASSERT(Clip("\xE2\x82\xAC\xE2\x82\xAC", 4) == "\xE2\x82\xAC");
		TEST_ASSERT(Clip("\xE2\x82\xAC\xE2\x82\xAC", 5) == "\xE2\x82\xAC");
		TEST_ASSERT(Clip("\xE2\x82\xAC\xE2\x82\xAC", 6) == "\xE2\x82\xAC\xE2\x82\xAC");
		TEST_ASSERT(Clip("\xE2\x82\xAC", 0).empty());
		// the clipped text always decodes as whole characters at the packet limit
		std::string many;
		for (int i = 0; i < 200; ++i) {
			many += "\xE2\x82\xAC";
		}
		const auto c = Clip(many);
		TEST_ASSERT(c.size() <= HAILSTONE_SELECT_MESSAGE_MAX_TEXT);
		TEST_ASSERT_EQUALS(c.size() % 3, static_cast<size_t>(0));
	}

	// world's negotiation (common/hailstone/caps.h, what Client::GetHailstoneCaps and SendHailstoneHandshake call):
	// what the client advertised, what this connection's handshake offered (world's caps masked by hs-control's
	// release.caps) and what world offers now
	static uint32 Negotiated(uint32 client, uint32 release_mask = 0xffffffffu, uint32 server = HAILSTONE_SERVER_CAPS)
	{
		return hs::caps::Negotiated(client, hs::caps::Offered(server, release_mask), server);
	}

	void GatingTest()
	{
		using hs::select_message::Sends;
		// a stock RoF2 client sends no hello: caps 0, whatever world offers
		TEST_ASSERT_EQUALS(Negotiated(0), 0u);
		TEST_ASSERT(!Sends(Negotiated(0)));
		TEST_ASSERT(!Sends(hs::caps::Negotiated(0, 0xffffffffu, 0xffffffffu)));
		// a Hailstone build before W5-4nc advertises bits 0-3 only
		TEST_ASSERT(!Sends(Negotiated(HAILSTONE_CAP_CONTENT_FEED | HAILSTONE_CAP_POLICY | HAILSTONE_CAP_LIVE_TABLES | HAILSTONE_CAP_RESUME)));
		// a client with bit 4
		TEST_ASSERT(Sends(Negotiated(HAILSTONE_CAP_SELECT_MESSAGE)));
		TEST_ASSERT(Sends(Negotiated(HAILSTONE_CLIENT_CAPS_KNOWN)));
		// before the handshake was sent (offered 0) nothing is negotiated
		TEST_ASSERT(!Sends(hs::caps::Negotiated(HAILSTONE_CLIENT_CAPS_KNOWN, 0, HAILSTONE_SERVER_CAPS)));
		// during a hot patch with a release that does not know bit 4, it is not offered and not sent
		TEST_ASSERT(!Sends(Negotiated(HAILSTONE_CLIENT_CAPS_KNOWN, HAILSTONE_CLIENT_CAPS_KNOWN & ~HAILSTONE_CAP_SELECT_MESSAGE)));
		// a world without the bit now (a bit lost after the handshake is gone)
		TEST_ASSERT(!Sends(hs::caps::Negotiated(HAILSTONE_CLIENT_CAPS_KNOWN, HAILSTONE_SERVER_CAPS, HAILSTONE_CAP_LIVE_TABLES)));
		TEST_ASSERT(!Sends(0));
		TEST_ASSERT(Sends(HAILSTONE_CAP_SELECT_MESSAGE));

		// caps.held leaves bit 4 out (hot-patch-ops.md 4.1 rule 5): it is used only at character select
		TEST_ASSERT_EQUALS(HAILSTONE_CAPS_SELECT_ONLY, HAILSTONE_CAP_SELECT_MESSAGE);
		TEST_ASSERT_EQUALS(hs::caps::Held(HAILSTONE_CLIENT_CAPS_KNOWN), HAILSTONE_CLIENT_CAPS_KNOWN & ~HAILSTONE_CAP_SELECT_MESSAGE);
		TEST_ASSERT_EQUALS(hs::caps::Held(HAILSTONE_CAP_RESUME | HAILSTONE_CAP_POLICY), HAILSTONE_CAP_RESUME | HAILSTONE_CAP_POLICY);
		TEST_ASSERT_EQUALS(hs::caps::Held(0), 0u);

		// world uses these functions, not copies of the rules
		const auto header = ReadSource("world/client.h");
		TEST_ASSERT(header.find("GetHailstoneCaps() const { return hs::caps::Negotiated(m_hailstone_caps, m_hailstone_offered_caps, HailstoneServerCaps()); }") != std::string::npos);
		const auto src = ReadSource("world/client.cpp");
		TEST_ASSERT(src.find("h->caps                = hs::caps::Offered(HailstoneServerCaps(), WorldControlLink::ReleaseCapsMask());") != std::string::npos);
		TEST_ASSERT(src.find("cle->SetHailstoneCaps(hs::caps::Held(GetHailstoneCaps()));") != std::string::npos);
		TEST_ASSERT(src.find("if (!hs::select_message::Sends(GetHailstoneCaps())) {") != std::string::npos);
	}

	void WorldSendsBeforeZoneUnavailTest()
	{
		// the refusal in Client::ProcessLeaseWait sends the message first, then OP_ZoneUnavail to every client
		const auto src   = ReadSource("world/client.cpp");
		const auto fn    = src.find("void Client::ProcessLeaseWait()");
		TEST_ASSERT(fn != std::string::npos);
		const auto send  = src.find("SendHailstoneSelectMessage(", fn);
		const auto unav  = src.find("TellClientZoneUnavailable();", fn);
		const auto next  = src.find("\nvoid Client::", fn + 1);
		TEST_ASSERT(send != std::string::npos && unav != std::string::npos);
		TEST_ASSERT(send < unav && unav < next);
		// both in the refusal's own branch, which returns right after them
		const auto refuse = src.find("if (decision == hs::warm::Enter::Refuse) {", fn);
		TEST_ASSERT(refuse != std::string::npos && refuse < send);
		const auto ret = src.find("return;", unav);
		TEST_ASSERT(ret != std::string::npos && ret < next);
		TEST_ASSERT(src.substr(refuse, ret - refuse).find("\n\t}") == std::string::npos); // the branch has not closed
		TEST_ASSERT(src.find("HAILSTONE_SELECT_REASON_STILL_ONLINE, HAILSTONE_SELECT_MESSAGE_REPLACES_NEXT, hs::warm::kRefusalText", fn) < unav);
	}
	void OplistNumbersTest()
	{
		// hot-patch-ops.md 4.2.2: EmuOpcode numbers travel between releases (RezzPlayer_Struct.rezzopcode), so they
		// never move. These are their numbers on phase2/step5-zone-hosts; an entry inserted above them fails here.
		TEST_ASSERT_EQUALS(static_cast<int>(OP_RezzComplete), 568);
		TEST_ASSERT_EQUALS(static_cast<int>(OP_RezzRequest), 569);
		// new opcodes go in the [append-only] section, the last one of emu_oplist.h; this slice's is there
		const auto list  = ReadSource("common/emu_oplist.h");
		const auto begin = list.find("// [append-only] begin");
		const auto end   = list.find("// [append-only] end");
		TEST_ASSERT(begin != std::string::npos && end != std::string::npos && begin < end);
		TEST_ASSERT(list.find("N(", end) == std::string::npos); // nothing after the section
		const auto at = list.find("N(OP_HailstoneSelectMessage),");
		TEST_ASSERT(at > begin && at < end);
		TEST_ASSERT_EQUALS(list.find("N(OP_HailstoneSelectMessage),", at + 1), std::string::npos);
		TEST_ASSERT(static_cast<int>(OP_HailstoneSelectMessage) > static_cast<int>(OP_FindMarketSpawn));
	}
};
