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

// Client resume, slice C5-1 (docs/server/client-resume.md sections 3-5, step5-plan.md 1.1-1.5 and 1.10): every
// struct's size and offsets, the shared hex fixtures (tests/fixtures/hailstone_resume.txt, which the client's
// resume_packets_test.cpp decodes too), token sign and verify (a flipped bit, a wrong key id, an expired token, the
// previous key accepted, an unknown key refused), resume.key, the play-session id, the numbers in the opcode file,
// and the seven step-5 permissions with their role grants.

#include "common/hailstone/resume.h"
#include "common/hailstone_protocol.h"
#include "common/hailstone_resume.h"
#include "hs-control/auth/roles.h"

#include "cppunit/cpptest.h"

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

class HailstoneResumeTest : public Test::Suite {
public:
	HailstoneResumeTest()
	{
		TEST_ADD(HailstoneResumeTest::NumbersTest);
		TEST_ADD(HailstoneResumeTest::SizesTest);
		TEST_ADD(HailstoneResumeTest::FixturesTest);
		TEST_ADD(HailstoneResumeTest::EncoderLimitsTest);
		TEST_ADD(HailstoneResumeTest::ClassifyTest);
		TEST_ADD(HailstoneResumeTest::TokenTest);
		TEST_ADD(HailstoneResumeTest::KeyRingTextTest);
		TEST_ADD(HailstoneResumeTest::KeyRingFileTest);
		TEST_ADD(HailstoneResumeTest::SessionTest);
		TEST_ADD(HailstoneResumeTest::PermissionsTest);
	}

private:
	using Bytes = std::vector<uint8>;

	static std::string Hex(const Bytes& b)
	{
		static const char* d = "0123456789abcdef";
		std::string        out;
		for (uint8 c : b) {
			out += d[c >> 4];
			out += d[c & 15];
		}
		return out;
	}

	static Bytes Unhex(const std::string& h)
	{
		Bytes out;
		for (size_t i = 0; i + 1 < h.size(); i += 2) {
			out.push_back(static_cast<uint8>(std::stoi(h.substr(i, 2), nullptr, 16)));
		}
		return out;
	}

	static std::string ReadSource(const std::string& rel)
	{
		std::ifstream     in(std::string(HS_SOURCE_DIR) + "/" + rel, std::ios::binary);
		std::stringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	static std::map<std::string, std::string> Fixtures()
	{
		std::map<std::string, std::string> out;
		std::istringstream                 in(ReadSource("tests/fixtures/hailstone_resume.txt"));
		std::string                        line;
		while (std::getline(in, line)) {
			if (line.empty() || line[0] == '#') {
				continue;
			}
			const auto sp = line.find(' ');
			if (sp != std::string::npos) {
				out[line.substr(0, sp)] = line.substr(sp + 1);
			}
		}
		return out;
	}

	static hs::resume::Key FixedKey(uint8 id, uint8 first, uint32 created)
	{
		hs::resume::Key k;
		k.id      = id;
		k.created = created;
		for (size_t i = 0; i < k.bytes.size(); ++i) {
			k.bytes[i] = static_cast<uint8>(first + i);
		}
		return k;
	}

	static hs::resume::KeyRing FixtureRing()
	{
		hs::resume::KeyRing ring;
		ring.current  = FixedKey(7, 0x01, 1700000000);
		ring.previous = FixedKey(6, 0x21, 1699000000);
		return ring;
	}

	// The fixture token's fields (tests/fixtures/hailstone_resume.txt), signed with key 7.
	static HailstoneResumeToken FixtureToken()
	{
		HailstoneResumeToken t{};
		t.session      = 0x1122334455667788ull;
		t.character_id = 4242;
		t.account_id   = 77;
		t.zone_id      = 202;
		t.instance_id  = 0;
		t.entity_id    = 1234;
		t.generation   = 3;
		t.caps         = 0xf;
		t.protocol     = 1;
		t.issuer       = 9;
		hs::resume::IssueToken(t, FixtureRing(), 1765584000, 120); // checked in TokenTest (key_id, expires_at)
		return t;
	}

	static Bytes TokenBytes(const HailstoneResumeToken& t)
	{
		Bytes b(sizeof(t));
		std::memcpy(b.data(), &t, sizeof(t));
		return b;
	}

	void NumbersTest()
	{
		// step5-plan.md 1.1 and 1.4
		TEST_ASSERT_EQUALS(HAILSTONE_CAP_RESUME, 8u);
		TEST_ASSERT((HAILSTONE_CLIENT_CAPS_KNOWN & HAILSTONE_CAP_RESUME) != 0);
		TEST_ASSERT((HAILSTONE_SERVER_CAPS & HAILSTONE_CAP_RESUME) == 0); // follows World:HailstoneResume
		TEST_ASSERT_EQUALS(HAILSTONE_PROTOCOL_VERSION, 1);
		TEST_ASSERT_EQUALS(HAILSTONE_MIN_CLIENT_PROTOCOL, 1);
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_MAGIC, 0x53525348u);
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_REQUEST_MAGIC, 0x51525348u);
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_TOKEN_MAGIC, 0x54525348u);
		TEST_ASSERT(std::memcmp(&HAILSTONE_RESUME_MAGIC, "HSRS", 4) == 0);
		TEST_ASSERT(std::memcmp(&HAILSTONE_RESUME_REQUEST_MAGIC, "HSRQ", 4) == 0);
		TEST_ASSERT(std::memcmp(&HAILSTONE_RESUME_TOKEN_MAGIC, "HSRT", 4) == 0);
		// distinct from every magic already in the code (step5-plan.md 1.4)
		const std::set<uint32> taken = {0x47525348, 0x53535348, 0x4c5a5348, 0x43534854, 0x4b485348, 0x4d415348,
			HAILSTONE_CONTENT_REQUEST_MAGIC, HAILSTONE_CONTENT_MAGIC, HAILSTONE_CONTENT_BODY_MAGIC, HAILSTONE_SETTINGS_MAGIC,
			HAILSTONE_SESSION_MAGIC};
		for (uint32 m : {HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_TOKEN_MAGIC}) {
			TEST_ASSERT(taken.count(m) == 0);
		}
		// the opcodes (step5-plan.md 1.2): 0x1443 and 0x1445; 0x1444 stays stock OP_GuildRemove
		const auto conf = ReadSource("utils/patches/patch_RoF2.conf");
		TEST_ASSERT(conf.find("\nOP_HailstoneResume=0x1443\n") != std::string::npos);
		TEST_ASSERT(conf.find("\nOP_HailstoneResumeRequest=0x1445\n") != std::string::npos);
		TEST_ASSERT(conf.find("OP_GuildRemove=0x1444") != std::string::npos);
		size_t uses = 0;
		for (const char* v : {"=0x1443", "=0x1445"}) {
			for (auto at = conf.find(v); at != std::string::npos; at = conf.find(v, at + 1)) {
				++uses;
			}
		}
		TEST_ASSERT_EQUALS(uses, static_cast<size_t>(2));
		// the rules (client-resume.md 3.3) and their defaults
		const auto rules = ReadSource("common/ruletypes.h");
		for (const char* r : {
				 "RULE_BOOL(World, HailstoneResume, false,", "RULE_BOOL(Zone, ResumeHoldLinkDead, true,",
				 "RULE_INT(Zone, ResumeBufferKB, 256,", "RULE_INT(Zone, ResumeHelloPerIPPerS, 500,",
				 "RULE_INT(Zone, ResumeHelloPerCharPerS, 4,", "RULE_INT(Zone, ResumeSilenceMS, 2000,",
				 "RULE_INT(Zone, ResumeTokenLifetimeS, 120,", "RULE_INT(Zone, ResumeRefreshS, 30,",
				 "RULE_INT(Zone, ResumeRequestMinIntervalS, 30,"}) {
			TEST_ASSERT(rules.find(r) != std::string::npos);
		}
		TEST_ASSERT(std::filesystem::path(hs::resume::KeyFileBeside("hs-control/secret.key")) == "hs-control/resume.key");
		TEST_ASSERT(std::filesystem::path(hs::resume::KeyFileBeside("/srv/keys/secret.key")) == "/srv/keys/resume.key");
#ifdef _WIN32
		TEST_ASSERT(std::filesystem::path(hs::resume::KeyFileBeside(R"(D:\keys\secret.key)")) == "D:/keys/resume.key");
#endif
	}

	void SizesTest()
	{
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeHeader), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeTargetHead), static_cast<size_t>(4));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeToken), static_cast<size_t>(96));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeOffer), static_cast<size_t>(116));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeMove), static_cast<size_t>(116));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeAccepted), static_cast<size_t>(24));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeRefused), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeResyncBegin), static_cast<size_t>(24));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeResyncEnd), static_cast<size_t>(20));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeHello), static_cast<size_t>(136));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeFence), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(sizeof(HailstoneResumeResyncRequest), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_OFFER_MAX, static_cast<size_t>(250));
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_MOVE_MAX, static_cast<size_t>(250));
		TEST_ASSERT_EQUALS(HAILSTONE_RESUME_REFUSED_MAX, static_cast<size_t>(83));

		// offsets (client-resume.md 4.1, 4.2, 5.1)
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHeader, format), static_cast<size_t>(4));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHeader, kind), static_cast<size_t>(6));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeTargetHead, host_len), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeTargetHead, port), static_cast<size_t>(2));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, format), static_cast<size_t>(4));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, key_id), static_cast<size_t>(5));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, flags), static_cast<size_t>(6));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, session), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, character_id), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, account_id), static_cast<size_t>(20));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, zone_id), static_cast<size_t>(24));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, instance_id), static_cast<size_t>(28));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, entity_id), static_cast<size_t>(30));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, generation), static_cast<size_t>(32));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, issued_at), static_cast<size_t>(36));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, expires_at), static_cast<size_t>(40));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, caps), static_cast<size_t>(44));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, protocol), static_cast<size_t>(48));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, issuer), static_cast<size_t>(52));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, reserved2), static_cast<size_t>(56));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeToken, mac), static_cast<size_t>(64));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeOffer, flags), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeOffer, silence_ms), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeOffer, window_s), static_cast<size_t>(14));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeOffer, refresh_s), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeOffer, target_count), static_cast<size_t>(18));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeOffer, token), static_cast<size_t>(20));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeMove, move_id), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeMove, flags), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeMove, deadline_s), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeMove, target_count), static_cast<size_t>(18));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeMove, token), static_cast<size_t>(20));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeAccepted, flags), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeAccepted, player_id), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeAccepted, resync_id), static_cast<size_t>(16));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeRefused, reason), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeRefused, retry_ms), static_cast<size_t>(10));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeRefused, has_target), static_cast<size_t>(12));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncBegin, resync_id), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncBegin, scope), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncBegin, reason), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncBegin, spawn_count), static_cast<size_t>(20));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncEnd, resync_id), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncEnd, spawns_sent), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncEnd, id_hash), static_cast<size_t>(16));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHello, flags), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHello, attempt), static_cast<size_t>(12));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHello, move_id), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHello, x), static_cast<size_t>(20));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHello, heading), static_cast<size_t>(32));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHello, target_id), static_cast<size_t>(36));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeHello, token), static_cast<size_t>(40));

		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeFence, move_id), static_cast<size_t>(8));
		TEST_ASSERT_EQUALS(offsetof(HailstoneResumeResyncRequest, reason), static_cast<size_t>(8));
	}

	void FixturesTest()
	{
		using namespace hs::resume;
		const auto fx = Fixtures();
		TEST_ASSERT_EQUALS(static_cast<size_t>(11), fx.size());
		const auto token = FixtureToken();
		TEST_ASSERT_EQUALS(Hex(TokenBytes(token)), fx.at("token"));

		HailstoneResumeOffer offer{};
		offer.silence_ms = 2000;
		offer.window_s   = 90;
		offer.refresh_s  = 30;
		std::memcpy(offer.token, &token, sizeof(token));
		const std::vector<Target> offer_targets = {
			{HAILSTONE_RESUME_ROLE_OWNER, 7000, "192.0.2.10"}, {HAILSTONE_RESUME_ROLE_BACKUP, 7025, "zonehost-2"}};
		TEST_ASSERT_EQUALS(Hex(EncodeOffer(offer, offer_targets)), fx.at("offer"));

		HailstoneResumeMove move{};
		move.move_id    = 5;
		move.flags      = HAILSTONE_RESUME_MOVE_HOT_PATCH;
		move.deadline_s = 30;
		std::memcpy(move.token, &token, sizeof(token));
		TEST_ASSERT_EQUALS(Hex(EncodeMove(move, {{HAILSTONE_RESUME_ROLE_OWNER, 7050, "10.0.0.5"}})), fx.at("move"));

		HailstoneResumeAccepted accepted{};
		accepted.flags     = HAILSTONE_RESUME_ACCEPTED_FAILOVER | HAILSTONE_RESUME_ACCEPTED_SAME_HOST;
		accepted.player_id = 1234;
		accepted.resync_id = 17;
		TEST_ASSERT_EQUALS(Hex(EncodeAccepted(accepted)), fx.at("accepted"));

		HailstoneResumeRefused refused{};
		refused.reason   = HAILSTONE_RESUME_REFUSED_NOT_OWNER;
		refused.retry_ms = 500;
		TEST_ASSERT_EQUALS(
			Hex(EncodeRefused(refused, Target{HAILSTONE_RESUME_ROLE_OWNER, 7000, "zonehost-1"})), fx.at("refused_target")
		);
		refused.reason   = HAILSTONE_RESUME_REFUSED_EXPIRED;
		refused.retry_ms = 0;
		TEST_ASSERT_EQUALS(Hex(EncodeRefused(refused, std::nullopt)), fx.at("refused"));

		HailstoneResumeResyncBegin begin{};
		begin.resync_id   = 17;
		begin.scope       = 0x7f;
		begin.reason      = HAILSTONE_RESYNC_REASON_RECONNECT;
		begin.spawn_count = 250;
		TEST_ASSERT_EQUALS(Hex(EncodeResyncBegin(begin)), fx.at("resync_begin"));

		HailstoneResumeResyncEnd end{};
		end.resync_id   = 17;
		end.spawns_sent = 251;
		end.id_hash     = SpawnIdHash({3, 1, 2});
		TEST_ASSERT_EQUALS(end.id_hash, SpawnIdHash({1, 2, 3}));
		TEST_ASSERT(SpawnIdHash({1, 2, 3}) != SpawnIdHash({1, 2, 4}));
		TEST_ASSERT_EQUALS(Hex(EncodeResyncEnd(end)), fx.at("resync_end"));

		HailstoneResumeHello hello{};
		hello.flags     = HAILSTONE_RESUME_HELLO_SILENCE;
		hello.attempt   = 1;
		hello.x         = 1.5f;
		hello.y         = -2.25f;
		hello.z         = 3.0f;
		hello.heading   = 128.0f;
		hello.target_id = 99;
		std::memcpy(hello.token, &token, sizeof(token));
		TEST_ASSERT_EQUALS(Hex(EncodeHello(hello)), fx.at("hello"));

		HailstoneResumeFence fence{};
		fence.move_id = 5;
		TEST_ASSERT_EQUALS(Hex(EncodeFence(fence)), fx.at("fence"));
		HailstoneResumeResyncRequest ask{};
		ask.reason = HAILSTONE_RESUME_ASK_STALLED;
		TEST_ASSERT_EQUALS(Hex(EncodeResyncRequest(ask)), fx.at("resync_request"));

		// decoding the fixtures gives the fields back
		auto b  = Unhex(fx.at("offer"));
		auto o  = DecodeOffer(b.data(), b.size());
		TEST_ASSERT(o.has_value());
		TEST_ASSERT_EQUALS(o->fields.silence_ms, 2000);
		TEST_ASSERT_EQUALS(o->fields.window_s, 90);
		TEST_ASSERT_EQUALS(o->fields.refresh_s, 30);
		TEST_ASSERT_EQUALS(o->targets.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(o->targets[0].host, std::string("192.0.2.10"));
		TEST_ASSERT_EQUALS(o->targets[0].port, 7000);
		TEST_ASSERT_EQUALS(o->targets[1].role, HAILSTONE_RESUME_ROLE_BACKUP);
		TEST_ASSERT_EQUALS(o->targets[1].host, std::string("zonehost-2"));
		TEST_ASSERT(std::memcmp(o->fields.token, &token, sizeof(token)) == 0);
		// a later format's appended bytes are ignored
		auto longer = b;
		longer.push_back(0xee);
		TEST_ASSERT(DecodeOffer(longer.data(), longer.size()).has_value());
		// cut short: refused
		TEST_ASSERT(!DecodeOffer(b.data(), b.size() - 1).has_value());
		TEST_ASSERT(!DecodeOffer(b.data(), 115).has_value());
		// another kind is not an offer
		b = Unhex(fx.at("move"));
		TEST_ASSERT(!DecodeOffer(b.data(), b.size()).has_value());
		auto m = DecodeMove(b.data(), b.size());
		TEST_ASSERT(m.has_value() && m->fields.move_id == 5 && m->fields.deadline_s == 30 && m->targets.size() == 1);
		TEST_ASSERT_EQUALS(m->targets[0].host, std::string("10.0.0.5"));

		b      = Unhex(fx.at("accepted"));
		auto a = DecodeAccepted(b.data(), b.size());
		TEST_ASSERT(a.has_value() && a->player_id == 1234 && a->resync_id == 17 && a->flags == 9);
		b      = Unhex(fx.at("refused_target"));
		auto r = DecodeRefused(b.data(), b.size());
		TEST_ASSERT(r.has_value() && r->fields.reason == 3 && r->fields.retry_ms == 500 && r->target.has_value());
		TEST_ASSERT_EQUALS(r->target->host, std::string("zonehost-1"));
		TEST_ASSERT_EQUALS(b.size(), static_cast<size_t>(16 + 4 + 10));
		b = Unhex(fx.at("refused"));
		r = DecodeRefused(b.data(), b.size());
		TEST_ASSERT(r.has_value() && r->fields.reason == 2 && !r->target.has_value());
		b       = Unhex(fx.at("resync_begin"));
		auto rb = DecodeResyncBegin(b.data(), b.size());
		TEST_ASSERT(rb.has_value() && rb->resync_id == 17 && rb->scope == 0x7f && rb->reason == 3 && rb->spawn_count == 250);
		b       = Unhex(fx.at("resync_end"));
		auto re = DecodeResyncEnd(b.data(), b.size());
		TEST_ASSERT(re.has_value() && re->spawns_sent == 251 && re->id_hash == SpawnIdHash({1, 2, 3}));
		b       = Unhex(fx.at("hello"));
		auto he = DecodeHello(b.data(), b.size());
		TEST_ASSERT(he.has_value() && he->attempt == 1 && he->x == 1.5f && he->y == -2.25f && he->target_id == 99);
		TEST_ASSERT(std::memcmp(he->token, &token, sizeof(token)) == 0);
		auto hello_long = b;
		hello_long.push_back(0);
		TEST_ASSERT(!DecodeHello(hello_long.data(), hello_long.size()).has_value()); // exactly 136
		TEST_ASSERT(!DecodeHello(b.data(), 135).has_value());
		b = Unhex(fx.at("fence"));
		TEST_ASSERT(DecodeFence(b.data(), b.size())->move_id == 5);
		b = Unhex(fx.at("resync_request"));
		TEST_ASSERT(DecodeResyncRequest(b.data(), b.size())->reason == 2);
		// the fixture token verifies with the fixture keys
		b = Unhex(fx.at("token"));
		TEST_ASSERT(VerifyToken(b.data(), b.size(), FixtureRing(), 1765584000) == TokenStatus::Ok);
	}

	void EncoderLimitsTest()
	{
		using namespace hs::resume;
		HailstoneResumeOffer offer{};
		const std::string    h63(63, 'a');
		// two targets of 63 bytes: exactly 250
		TEST_ASSERT_EQUALS(
			EncodeOffer(offer, {{HAILSTONE_RESUME_ROLE_OWNER, 1, h63}, {HAILSTONE_RESUME_ROLE_BACKUP, 2, h63}}).size(),
			HAILSTONE_RESUME_OFFER_MAX
		);
		TEST_ASSERT(EncodeOffer(offer, {}).empty());
		TEST_ASSERT(EncodeOffer(offer, {{1, 1, "a"}, {2, 2, "b"}, {2, 3, "c"}}).empty());
		TEST_ASSERT(EncodeOffer(offer, {{1, 1, std::string(64, 'a')}}).empty());
		TEST_ASSERT(EncodeOffer(offer, {{1, 1, ""}}).empty());
		TEST_ASSERT(EncodeOffer(offer, {{3, 1, "a"}}).empty());
		TEST_ASSERT(EncodeOffer(offer, {{1, 1, std::string("a\0b", 3)}}).empty());
		HailstoneResumeMove move{};
		TEST_ASSERT(EncodeMove(move, {}).empty());
		HailstoneResumeRefused refused{};
		TEST_ASSERT_EQUALS(
			EncodeRefused(refused, Target{1, 1, h63}).size(), HAILSTONE_RESUME_REFUSED_MAX
		);
		TEST_ASSERT(EncodeRefused(refused, Target{1, 1, ""}).empty());
		// has_target is the encoder's, whatever the fields said
		refused.has_target = 1;
		const auto plain   = EncodeRefused(refused, std::nullopt);
		TEST_ASSERT_EQUALS(plain.size(), static_cast<size_t>(16));
		TEST_ASSERT_EQUALS(plain[12], 0);
		// a target count the bytes do not hold is refused
		auto two                                            = EncodeOffer(offer, {{1, 1, "a"}});
		two[offsetof(HailstoneResumeOffer, target_count)] = 2;
		TEST_ASSERT(!DecodeOffer(two.data(), two.size()).has_value());
		two[offsetof(HailstoneResumeOffer, target_count)] = 0;
		TEST_ASSERT(!DecodeOffer(two.data(), two.size()).has_value());
		// a wrong format
		auto f                                      = EncodeAccepted(HailstoneResumeAccepted{});
		f[offsetof(HailstoneResumeHeader, format)] = 2;
		TEST_ASSERT(!DecodeAccepted(f.data(), f.size()).has_value());
		TEST_ASSERT(!DecodeAccepted(nullptr, 0).has_value());
	}

	void ClassifyTest()
	{
		using namespace hs::resume;
		auto hello = EncodeHello(HailstoneResumeHello{});
		TEST_ASSERT(ClassifyRequest(hello.data(), hello.size()) == RequestClass::Hello);
		TEST_ASSERT(ClassifyRequest(hello.data(), 135) == RequestClass::NotOurs);
		// a hello of another format, even at 136 bytes, or of another size is no client's: dropped with no answer
		// (5.4 step 1), never reason 8
		{
			auto odd                                       = hello;
			odd[offsetof(HailstoneResumeHeader, format)] = 2;
			TEST_ASSERT(ClassifyRequest(odd.data(), odd.size()) == RequestClass::NotOurs);
			auto longer = hello;
			longer.push_back(0);
			TEST_ASSERT(ClassifyRequest(longer.data(), longer.size()) == RequestClass::NotOurs);
		}
		auto fence = EncodeFence(HailstoneResumeFence{});
		TEST_ASSERT(ClassifyRequest(fence.data(), fence.size()) == RequestClass::Fence);
		TEST_ASSERT(ClassifyRequest(fence.data(), 11) == RequestClass::NotOurs);
		{
			auto odd                                       = fence;
			odd[offsetof(HailstoneResumeHeader, format)] = 2;
			TEST_ASSERT(ClassifyRequest(odd.data(), odd.size()) == RequestClass::Unknown);
		}
		auto ask = EncodeResyncRequest(HailstoneResumeResyncRequest{});
		TEST_ASSERT(ClassifyRequest(ask.data(), ask.size()) == RequestClass::ResyncRequest);
		auto other = ask;
		other[0]   = 'X';
		TEST_ASSERT(ClassifyRequest(other.data(), other.size()) == RequestClass::NotOurs);
		other                                          = ask;
		other[offsetof(HailstoneResumeHeader, format)] = 2;
		TEST_ASSERT(ClassifyRequest(other.data(), other.size()) == RequestClass::Unknown);
		other                                        = ask;
		other[offsetof(HailstoneResumeHeader, kind)] = 9;
		TEST_ASSERT(ClassifyRequest(other.data(), other.size()) == RequestClass::Unknown);
		TEST_ASSERT(ClassifyRequest(ask.data(), 7) == RequestClass::NotOurs);
		// a server-to-client packet is not a request
		auto acc = EncodeAccepted(HailstoneResumeAccepted{});
		TEST_ASSERT(ClassifyRequest(acc.data(), acc.size()) == RequestClass::NotOurs);
	}

	void TokenTest()
	{
		using namespace hs::resume;
		const auto ring  = FixtureRing();
		const auto token = FixtureToken();
		auto       b     = TokenBytes(token);
		TEST_ASSERT_EQUALS(token.key_id, 7);
		TEST_ASSERT_EQUALS(token.expires_at, 1765584000u + 120u);

		HailstoneResumeToken out{};
		TEST_ASSERT(VerifyToken(b.data(), b.size(), ring, 1765584000, &out) == TokenStatus::Ok);
		TEST_ASSERT_EQUALS(out.session, 0x1122334455667788ull);
		TEST_ASSERT_EQUALS(out.character_id, 4242u);
		// the last second is good, the next one is not
		TEST_ASSERT(VerifyToken(b.data(), b.size(), ring, 1765584120) == TokenStatus::Ok);
		TEST_ASSERT(VerifyToken(b.data(), b.size(), ring, 1765584121) == TokenStatus::Expired);
		TEST_ASSERT_EQUALS(RefusalFor(TokenStatus::Expired), HAILSTONE_RESUME_REFUSED_EXPIRED);
		TEST_ASSERT_EQUALS(RefusalFor(TokenStatus::Ok), 0);

		// a flipped bit anywhere in the signed bytes or the MAC
		for (size_t i : {8u, 16u, 24u, 30u, 32u, 40u, 44u, 56u, 63u, 64u, 95u}) {
			auto bad = b;
			bad[i] ^= 0x01;
			TEST_ASSERT(VerifyToken(bad.data(), bad.size(), ring, 1765584000) == TokenStatus::BadMac);
			TEST_ASSERT_EQUALS(RefusalFor(TokenStatus::BadMac), HAILSTONE_RESUME_REFUSED_BAD_TOKEN);
		}
		// a wrong key id: one the ring does not hold, and the previous key's id on a token key 7 signed
		auto bad = b;
		bad[5]   = 9;
		TEST_ASSERT(VerifyToken(bad.data(), bad.size(), ring, 1765584000) == TokenStatus::UnknownKey);
		bad[5] = 6;
		TEST_ASSERT(VerifyToken(bad.data(), bad.size(), ring, 1765584000) == TokenStatus::BadMac);
		bad[5] = 0;
		TEST_ASSERT(VerifyToken(bad.data(), bad.size(), ring, 1765584000) == TokenStatus::UnknownKey);
		// magic, format, size
		bad    = b;
		bad[0] = 'X';
		TEST_ASSERT(VerifyToken(bad.data(), bad.size(), ring, 1765584000) == TokenStatus::BadMagic);
		bad    = b;
		bad[4] = 2;
		TEST_ASSERT(VerifyToken(bad.data(), bad.size(), ring, 1765584000) == TokenStatus::BadFormat);
		TEST_ASSERT(VerifyToken(b.data(), 95, ring, 1765584000) == TokenStatus::BadSize);
		TEST_ASSERT(VerifyToken(nullptr, 96, ring, 1765584000) == TokenStatus::BadSize);
		// `out` is filled only for a token whose MAC verified: a forged token naming another character leaves it as
		// it was (status BadMac, UnknownKey, BadFormat), an expired but genuine one fills it
		{
			HailstoneResumeToken forged = token;
			forged.character_id         = 9999;
			auto fb                     = TokenBytes(forged);
			HailstoneResumeToken seen{};
			seen.character_id = 1;
			TEST_ASSERT(VerifyToken(fb.data(), fb.size(), ring, 1765584000, &seen) == TokenStatus::BadMac);
			TEST_ASSERT_EQUALS(seen.character_id, 1u);
			fb[offsetof(HailstoneResumeToken, key_id)] = 9;
			TEST_ASSERT(VerifyToken(fb.data(), fb.size(), ring, 1765584000, &seen) == TokenStatus::UnknownKey);
			TEST_ASSERT_EQUALS(seen.character_id, 1u);
			fb[offsetof(HailstoneResumeToken, format)] = 2;
			TEST_ASSERT(VerifyToken(fb.data(), fb.size(), ring, 1765584000, &seen) == TokenStatus::BadFormat);
			TEST_ASSERT_EQUALS(seen.character_id, 1u);
			TEST_ASSERT(VerifyToken(b.data(), b.size(), ring, 1765584121, &seen) == TokenStatus::Expired);
			TEST_ASSERT_EQUALS(seen.character_id, 4242u);
		}
		for (auto st : {TokenStatus::BadSize, TokenStatus::BadMagic, TokenStatus::BadFormat, TokenStatus::UnknownKey}) {
			TEST_ASSERT_EQUALS(RefusalFor(st), HAILSTONE_RESUME_REFUSED_BAD_TOKEN);
		}

		// the previous key is accepted: a token key 6 signed
		HailstoneResumeToken old = token;
		SignToken(old, *ring.previous);
		TEST_ASSERT_EQUALS(old.key_id, 6);
		auto ob = TokenBytes(old);
		TEST_ASSERT(VerifyToken(ob.data(), ob.size(), ring, 1765584000) == TokenStatus::Ok);
		// after one rotation key 7 is the previous one and still good; key 6 is gone
		const auto once = Rotated(ring, 1765585000);
		TEST_ASSERT_EQUALS(once.current->id, 8);
		TEST_ASSERT_EQUALS(once.previous->id, 7);
		TEST_ASSERT(VerifyToken(b.data(), b.size(), once, 1765584000) == TokenStatus::Ok);
		TEST_ASSERT(VerifyToken(ob.data(), ob.size(), once, 1765584000) == TokenStatus::UnknownKey);
		// after two, key 7 is unknown too
		const auto twice = Rotated(once, 1765586000);
		TEST_ASSERT(VerifyToken(b.data(), b.size(), twice, 1765584000) == TokenStatus::UnknownKey);
		// a token issued with the new current key
		HailstoneResumeToken fresh = token;
		TEST_ASSERT(IssueToken(fresh, twice, 1765586000, 120));
		TEST_ASSERT_EQUALS(fresh.key_id, twice.current->id);
		auto fb = TokenBytes(fresh);
		TEST_ASSERT(VerifyToken(fb.data(), fb.size(), twice, 1765586100) == TokenStatus::Ok);
		// a ring without keys issues nothing and accepts nothing
		TEST_ASSERT(!IssueToken(fresh, KeyRing{}, 1765586000, 120));
		TEST_ASSERT(VerifyToken(fb.data(), fb.size(), KeyRing{}, 1765586100) == TokenStatus::UnknownKey);
		TEST_ASSERT_EQUALS(std::string(TokenStatusName(TokenStatus::BadMac)), std::string("bad signature"));
	}

	void KeyRingTextTest()
	{
		using namespace hs::resume;
		const auto ring = FixtureRing();
		const auto text = FormatKeyRing(ring);
		TEST_ASSERT(text.find("current 7 1700000000 0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20") !=
			std::string::npos);
		KeyRing back;
		std::string error;
		TEST_ASSERT(ParseKeyRing(text, back, error));
		TEST_ASSERT(back.current->bytes == ring.current->bytes && back.current->created == 1700000000);
		TEST_ASSERT(back.previous->id == 6 && back.previous->bytes == ring.previous->bytes);
		TEST_ASSERT(back.Find(7) == &*back.current && back.Find(6) == &*back.previous && !back.Find(5) && !back.Find(0));

		const std::string key = " 1 5 " + std::string(64, 'a') + "\n";
		for (const std::string& broken : std::vector<std::string>{
				 std::string("current") + key,                                  // no format line
				 std::string("format 1\n"),                                       // no current key
				 "format 2\ncurrent" + key,                                       // another format
				 "format 1\ncurrent 0 5 " + std::string(64, 'a') + "\n",          // id 0
				 "format 1\ncurrent 256 5 " + std::string(64, 'a') + "\n",        // id over 255
				 "format 1\ncurrent 1 5 " + std::string(63, 'a') + "\n",          // short key
				 "format 1\ncurrent 1 5 " + std::string(64, 'g') + "\n",          // not hex
				 "format 1\ncurrent" + key + "previous" + key,                    // the same id twice
				 "format 1\ncurrent" + key + "current" + key,                     // two current keys
				 "format 1\ncurrent" + key + "next" + key,                        // unknown entry
				 "format 1\ncurrent 1 5 " + std::string(64, 'a') + " extra\n",    // trailing text
			 }) {
			KeyRing r;
			error.clear();
			TEST_ASSERT(!ParseKeyRing(broken, r, error));
			TEST_ASSERT(!error.empty());
		}
		// comments, blank lines and CRLF are fine; no previous key is fine
		KeyRing r;
		TEST_ASSERT(ParseKeyRing("# x\r\n\r\nformat 1\r\ncurrent" + key, r, error));
		TEST_ASSERT(r.current->id == 1 && !r.previous);

		// rotation: ids count up and wrap 255 to 1; the old previous is dropped; new key bytes are random
		const auto first = Rotated(KeyRing{}, 100);
		TEST_ASSERT(first.current && first.current->id == 1 && first.current->created == 100 && !first.previous);
		KeyRing top;
		top.current = FixedKey(255, 0x01, 5);
		const auto wrapped = Rotated(top, 200);
		TEST_ASSERT(wrapped.current->id == 1 && wrapped.previous->id == 255);
		TEST_ASSERT(wrapped.current->bytes != Rotated(top, 200).current->bytes);
		// due at 7 days
		TEST_ASSERT(!RotationDue(ring, 1700000000 + kKeyRotateSeconds - 1));
		TEST_ASSERT(RotationDue(ring, 1700000000 + kKeyRotateSeconds));
		TEST_ASSERT(RotationDue(KeyRing{}, 0));
		TEST_ASSERT(!RotationDue(ring, 1600000000)); // a clock behind the key's time does not rotate
	}

	void KeyRingFileTest()
	{
		using namespace hs::resume;
		namespace fs = std::filesystem;
		const auto dir = fs::temp_directory_path() / ("hs_resume_test_" + std::to_string(::getpid()));
		std::error_code ec;
		fs::remove_all(dir, ec);
		const auto path = (dir / "sub" / "resume.key").string();

		KeyRing     ring;
		std::string error;
		bool        missing = false, created = false;
		TEST_ASSERT(!LoadKeyRing(path, ring, error, &missing));
		TEST_ASSERT(missing);
		TEST_ASSERT(LoadOrCreateKeyRing(path, 1000, ring, error, &created));
		TEST_ASSERT(created && ring.current && ring.current->id == 1 && !ring.previous);
#ifndef _WIN32
		struct stat st {};
		TEST_ASSERT(::stat(path.c_str(), &st) == 0);
		TEST_ASSERT_EQUALS(static_cast<int>(st.st_mode & 0777), 0600);
#endif
		KeyRing again;
		TEST_ASSERT(LoadOrCreateKeyRing(path, 2000, again, error, &created));
		TEST_ASSERT(!created && again.current->bytes == ring.current->bytes);

		// a zone's view follows a rotation written by another process (here: the same one)
		KeyRingFile file(path);
		TEST_ASSERT(file.Refresh());
		TEST_ASSERT_EQUALS(file.Ring().current->id, 1);
		TEST_ASSERT(SaveKeyRing(path, Rotated(again, 3000), error));
		TEST_ASSERT(file.Refresh());
		TEST_ASSERT_EQUALS(file.Ring().current->id, 2);
		TEST_ASSERT_EQUALS(file.Ring().previous->id, 1);
#ifndef _WIN32
		TEST_ASSERT(::stat(path.c_str(), &st) == 0);
		TEST_ASSERT_EQUALS(static_cast<int>(st.st_mode & 0777), 0600);
#endif
		TEST_ASSERT(!fs::exists(path + ".tmp"));

		// a broken file is never replaced, and a zone keeps the ring it had
		{
			std::ofstream out(path, std::ios::trunc);
			out << "format 1\ncurrent nonsense\n";
		}
		TEST_ASSERT(!LoadOrCreateKeyRing(path, 4000, ring, error, &created));
		TEST_ASSERT(!created);
		std::string why;
		TEST_ASSERT(file.Refresh(&why)); // still holds key 2
		TEST_ASSERT(!why.empty());
		TEST_ASSERT_EQUALS(file.Ring().current->id, 2);
		std::ifstream     in(path);
		std::stringstream ss;
		ss << in.rdbuf();
		TEST_ASSERT(ss.str().find("nonsense") != std::string::npos);

		// a missing file: a ring never read is not usable
		KeyRingFile none((dir / "none.key").string());
		TEST_ASSERT(!none.Refresh());
		TEST_ASSERT(!SaveKeyRing((dir / "x.key").string(), KeyRing{}, error)); // no current key
		fs::remove_all(dir, ec);
	}

	void SessionTest()
	{
		std::set<uint64> seen;
		for (int i = 0; i < 1000; ++i) {
			const auto id = hs::resume::NewSessionId();
			TEST_ASSERT(id != 0);
			seen.insert(id);
		}
		TEST_ASSERT_EQUALS(seen.size(), static_cast<size_t>(1000));

		// world's choice per login (DecideSession): kept only on a zoning login for the same character
		using hs::resume::DecideSession;
		constexpr uint64 kKept  = 0xAAAA0000BBBB1111ull;
		constexpr uint64 kFresh = 0x1234567890ABCDEFull;
		auto draw = []() -> uint64 { return 0x1234567890ABCDEFull; };
		struct Case {
			bool        zoning;
			uint64      kept_session;
			uint32      kept_char;
			uint32      charid;
			uint64      want;
			bool        kept;
			const char* how;
		};
		const Case cases[] = {
			// entering from character select: always new, even with a session kept for this very character
			{false, 0, 0, 42, kFresh, false, "new"},
			{false, kKept, 42, 42, kFresh, false, "new"},
			{false, kKept, 7, 42, kFresh, false, "new"},
			// zoning, same character: kept
			{true, kKept, 42, 42, kKept, true, "kept"},
			// zoning, the entry holds another character's session (a character switch): new, never the other's
			{true, kKept, 7, 42, kFresh, false, "new (zoning, another character's kept)"},
			// zoning with nothing kept (world restarted since the login): new
			{true, 0, 0, 42, kFresh, false, "new (zoning, none kept)"},
			{true, 0, 42, 42, kFresh, false, "new (zoning, none kept)"},
			// character 0 never matches an empty entry
			{true, kKept, 0, 0, kFresh, false, "new (zoning, another character's kept)"},
		};
		for (const auto& c : cases) {
			const auto d = DecideSession(c.zoning, c.kept_session, c.kept_char, c.charid, draw);
			TEST_ASSERT_EQUALS(d.session, c.want);
			TEST_ASSERT_EQUALS(d.kept, c.kept);
			TEST_ASSERT_EQUALS(d.store, !c.kept); // every new session goes into the entry, a kept one is already there
			TEST_ASSERT_EQUALS(std::string(d.how), std::string(c.how));
		}
		// the default draw is NewSessionId: random and non-zero
		TEST_ASSERT(DecideSession(false, 0, 0, 42).session != 0);
	}

	void PermissionsTest()
	{
		using namespace hs::control::auth;
		// step5-plan.md 1.10: the seven step-5 permissions and their role grants
		const std::vector<std::string> seven = {
			"cluster.read", "cluster.manage", "deploy.read", "deploy.run", "deploy.rollback", "backups.read", "backups.run"};
		const auto all = PermissionNames(kAllPermissions);
		TEST_ASSERT_EQUALS(all.size(), static_cast<size_t>(kPermissionCount));
		for (size_t i = 0; i < seven.size(); ++i) {
			TEST_ASSERT_EQUALS(all[15 + i], seven[i]);
		}
		TEST_ASSERT_EQUALS(std::string(PermissionName(kClusterManage)), std::string("cluster.manage"));
		auto has = [](Role r, Permissions p) { return (RolePermissions(r) & p) == p; };
		const Permissions step5 =
			kClusterRead | kClusterManage | kDeployRead | kDeployRun | kDeployRollback | kBackupsRead | kBackupsRun;
		TEST_ASSERT(has(Role::Owner, step5));
		TEST_ASSERT(has(Role::Admin, step5));
		TEST_ASSERT_EQUALS(RolePermissions(Role::Gm) & step5, kClusterRead | kDeployRead);
		TEST_ASSERT_EQUALS(RolePermissions(Role::ContentDeveloper) & step5, static_cast<Permissions>(kDeployRead));
		TEST_ASSERT_EQUALS(RolePermissions(Role::ReadOnly) & step5, static_cast<Permissions>(kDeployRead));
		// POST resume/rotate needs cluster.manage: owner and admin only
		for (auto r : {Role::Gm, Role::ContentDeveloper, Role::ReadOnly}) {
			TEST_ASSERT(!has(r, kClusterManage));
		}
		// the role order the token rules rely on still holds
		TEST_ASSERT(TokenRoleAllowed(Role::Gm, Role::ReadOnly));
		TEST_ASSERT(TokenRoleAllowed(Role::ContentDeveloper, Role::ReadOnly));
		TEST_ASSERT(!TokenRoleAllowed(Role::Gm, Role::ContentDeveloper));
		TEST_ASSERT(LowerRole(Role::Gm, Role::ContentDeveloper) == Role::ReadOnly);
	}
};
