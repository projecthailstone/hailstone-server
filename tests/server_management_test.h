#pragma once
#include "common/hs_live_ops.h"

// The in-game Server Management window answered natively (slice N8c): the 0x143a / 0x143b wire format as
// hailstone.lua and the client (src/net/server_management_packets.{h,cpp}) have it, the edits as the script read
// them, the authorization (GM status, linked admin role, the review rule) and the messages between zone, world and
// hs-control.

#include "cppunit/cpptest.h"

#include "common/hailstone/server_management.h"
#include "hs-control/auth/roles.h"
#include "hs-control/ingame_rules.h"

#include <cstring>
#include <string>
#include <vector>

class ServerManagementTest : public Test::Suite {
public:
	ServerManagementTest()
	{
		TEST_ADD(ServerManagementTest::ParseOpenTest);
		TEST_ADD(ServerManagementTest::OperationsTest);
		TEST_ADD(ServerManagementTest::ParseSaveTest);
		TEST_ADD(ServerManagementTest::ParseDropTest);
		TEST_ADD(ServerManagementTest::ReplyTest);
		TEST_ADD(ServerManagementTest::RevisionTest);
		TEST_ADD(ServerManagementTest::MinStatusTest);
		TEST_ADD(ServerManagementTest::PrepareEditsTest);
		TEST_ADD(ServerManagementTest::ApplyEditsTest);
		TEST_ADD(ServerManagementTest::AuthorizeTest);
		TEST_ADD(ServerManagementTest::JsonTest);
		TEST_ADD(ServerManagementTest::WindowTest);
		TEST_ADD(ServerManagementTest::LinkedTest);
		TEST_ADD(ServerManagementTest::CallerTest);
		TEST_ADD(ServerManagementTest::StatusOfTest);
		TEST_ADD(ServerManagementTest::AuditTest);
		TEST_ADD(ServerManagementTest::EditTextTest);
		TEST_ADD(ServerManagementTest::SameAsSeenTest);
		TEST_ADD(ServerManagementTest::ControlAnswersTest);
	}

private:
	using Bytes = std::vector<uint8>;
	using Entry = hs::policy::Entry;

	static void Le16(Bytes& b, uint16 v) { b.push_back(v & 0xFF); b.push_back(v >> 8); }
	static void Le32(Bytes& b, uint32 v)
	{
		for (int i = 0; i < 4; ++i) {
			b.push_back((v >> (8 * i)) & 0xFF);
		}
	}
	static void Text(Bytes& b, const std::string& s) { b.insert(b.end(), s.begin(), s.end()); }

	// The client's encode_server_management_open / _save.
	static Bytes Header(uint16 action, uint32 id)
	{
		Bytes b = {'H', 'S', 'A', 'M', 1, 0};
		Le16(b, action);
		Le32(b, id);
		return b;
	}
	static Bytes Save(uint32 id, uint32 revision, const std::vector<hs::management::Edit>& edits)
	{
		Bytes b = Header(2, id);
		Le32(b, revision);
		Le16(b, static_cast<uint16>(edits.size()));
		for (const auto& e : edits) {
			b.push_back(static_cast<uint8>(e.section.size()));
			b.push_back(static_cast<uint8>(e.name.size()));
			Le16(b, static_cast<uint16>(e.value.size()));
			Text(b, e.section);
			Text(b, e.name);
			Text(b, e.value);
		}
		return b;
	}

	void OperationsTest()
	{
		namespace hm = hs::management;
		auto bytes = Save(9, 1, {{"draft_npc","target","12"},{"draft_npc","before","A"},{"draft_npc","after","B"}});
		bytes[6] = 4;
		hm::Request r, copy;
		std::string why;
		TEST_ASSERT(hm::ParseRequest(bytes.data(), bytes.size(), r) == hm::Parse::Ok);
		TEST_ASSERT(r.action == hm::Action::Draft);
		TEST_ASSERT(hm::RequestFromJson(hm::RequestJson(r), copy, why) && copy.action == r.action && copy.edits == r.edits);
		hm::Linked admin{true, 1, "Admin", "admin", true, true, true, true};
		TEST_ASSERT(hm::Authorize(r.action, 255, 200, admin, why) == hm::Route::Submit);
		std::string line = "hello there";
		TEST_ASSERT(!hm::ReplaceOnce(line, "hello", "bye", false));
		TEST_ASSERT(!hm::ReplaceOnce(line, "e", "bye", true));
		TEST_ASSERT(hm::ReplaceOnce(line, "hello", "bye", true) && line == "bye there");
		TEST_ASSERT(hm::ReplaceOnce(line, "bye there", "npc", false) && line == "npc");
		const hs::live::Target target{7, 4, 1, 2, 56};
		TEST_ASSERT(target.Matches(target));
		for (int i = 0; i < 5; ++i) {
			auto moved = target;
			if (i == 0) ++moved.character;
			if (i == 1) ++moved.zone;
			if (i == 2) ++moved.instance;
			if (i == 3) ++moved.server;
			if (i == 4) ++moved.session;
			TEST_ASSERT(!target.Matches(moved));
		}
		uint32_t n;
		TEST_ASSERT(hs::live::Number("50", n) && n == 50);
		TEST_ASSERT(!hs::live::Number("-1", n) && !hs::live::Number("1x", n));
		TEST_ASSERT(!hs::live::Filter("bad'name") && hs::live::Filter("zonehost-1"));
	}

	void ParseOpenTest()
	{
		namespace hm = hs::management;
		hm::Request r;
		const auto  open = Header(1, 7);
		TEST_ASSERT(hm::ParseRequest(open.data(), open.size(), r) == hm::Parse::Ok);
		TEST_ASSERT(r.action == hm::Action::Open);
		TEST_ASSERT_EQUALS(r.id, 7u);
		TEST_ASSERT(r.edits.empty());

		auto longer = open;
		longer.push_back(0); // an open with a body: answered Invalid, as the script
		TEST_ASSERT(hm::ParseRequest(longer.data(), longer.size(), r) == hm::Parse::Malformed);
		TEST_ASSERT(r.action == hm::Action::Open);
		TEST_ASSERT_EQUALS(r.id, 7u);
	}

	void ParseSaveTest()
	{
		namespace hm = hs::management;
		hm::Request r;
		const auto  save = Save(9, 0xA1B2C3D4, {{"qol", "npc_level", "off"}, {"commands", "blocked_message", "No."}});
		TEST_ASSERT(hm::ParseRequest(save.data(), save.size(), r) == hm::Parse::Ok);
		TEST_ASSERT(r.action == hm::Action::Save);
		TEST_ASSERT_EQUALS(r.id, 9u);
		TEST_ASSERT_EQUALS(r.revision, 0xA1B2C3D4u);
		TEST_ASSERT_EQUALS(r.edits.size(), static_cast<size_t>(2));
		TEST_ASSERT(r.edits[0] == (hm::Edit{"qol", "npc_level", "off"}));
		TEST_ASSERT(r.edits[1] == (hm::Edit{"commands", "blocked_message", "No."}));

		const auto empty_value = Save(9, 1, {{"commands", "allow", ""}}); // a value may be empty (c >= 0)
		TEST_ASSERT(hm::ParseRequest(empty_value.data(), empty_value.size(), r) == hm::Parse::Ok);
		TEST_ASSERT(r.edits.size() == 1 && r.edits[0].value.empty());

		// trailing bytes, a short edit, no edits, a name of 0 or 49 bytes, a value over 8192: Malformed
		auto trailing = save;
		trailing.push_back('x');
		TEST_ASSERT(hm::ParseRequest(trailing.data(), trailing.size(), r) == hm::Parse::Malformed);
		const Bytes cut(save.begin(), save.end() - 1);
		TEST_ASSERT(hm::ParseRequest(cut.data(), cut.size(), r) == hm::Parse::Malformed);
		auto none = Header(2, 9);
		Le32(none, 1);
		Le16(none, 0);
		TEST_ASSERT(hm::ParseRequest(none.data(), none.size(), r) == hm::Parse::Malformed);
		const auto short_save = Header(2, 9); // a save without its revision and count
		TEST_ASSERT(hm::ParseRequest(short_save.data(), short_save.size(), r) == hm::Parse::Malformed);
		const auto long_name = Save(9, 1, {{"qol", std::string(49, 'a'), "on"}});
		TEST_ASSERT(hm::ParseRequest(long_name.data(), long_name.size(), r) == hm::Parse::Malformed);
		auto no_name = Save(9, 1, {{"qol", "x", "on"}});
		no_name[19] = 0; // key size 0
		TEST_ASSERT(hm::ParseRequest(no_name.data(), no_name.size(), r) == hm::Parse::Malformed);
		const auto long_value = Save(9, 1, {{"tlos", "allow", std::string(8193, 'a')}});
		TEST_ASSERT(hm::ParseRequest(long_value.data(), long_value.size(), r) == hm::Parse::Malformed);
		std::vector<hm::Edit> many(65, hm::Edit{"qol", "npc_level", "on"});
		const auto too_many = Save(9, 1, many);
		TEST_ASSERT(hm::ParseRequest(too_many.data(), too_many.size(), r) == hm::Parse::Malformed);
	}

	void ParseDropTest()
	{
		namespace hm = hs::management;
		hm::Request r;
		auto        bad_magic = Header(1, 1);
		bad_magic[0]          = 'X';
		TEST_ASSERT(hm::ParseRequest(bad_magic.data(), bad_magic.size(), r) == hm::Parse::Drop);
		auto version = Header(1, 1);
		version[4]   = 2;
		TEST_ASSERT(hm::ParseRequest(version.data(), version.size(), r) == hm::Parse::Drop);
		const auto zero_id = Header(1, 0);
		TEST_ASSERT(hm::ParseRequest(zero_id.data(), zero_id.size(), r) == hm::Parse::Drop);
		const auto action = Header(3, 1);
		TEST_ASSERT(hm::ParseRequest(action.data(), action.size(), r) == hm::Parse::Drop);
		const auto open = Header(1, 1);
		TEST_ASSERT(hm::ParseRequest(open.data(), 11, r) == hm::Parse::Drop);
		TEST_ASSERT(hm::ParseRequest(nullptr, 12, r) == hm::Parse::Drop);
		Bytes huge = Header(2, 1);
		huge.resize(hm::kMaxText + hm::kSaveHeaderSize + 1);
		TEST_ASSERT(hm::ParseRequest(huge.data(), huge.size(), r) == hm::Parse::Drop);
	}

	void ReplyTest()
	{
		namespace hm = hs::management;
		// the script's reply: WriteInt32(0, magic), WriteInt16(4, 1), (6, action), WriteInt32(8, id),
		// WriteInt16(12, status), WriteInt32(14, revision), WriteInt16(18, size), the text
		const auto ok = hm::EncodeReply(hm::Action::Open, 5, hm::Status::Ok, 0x01020304, "[qol]\n");
		Bytes      want = Header(1, 5);
		Le16(want, 0);
		Le32(want, 0x01020304);
		Le16(want, 6);
		Text(want, "[qol]\n");
		TEST_ASSERT(Bytes(ok.begin(), ok.end()) == want);

		// an ok never carries revision 0 (the client drops it); an error carries 0 and printable text only
		const auto ok0 = hm::EncodeReply(hm::Action::Open, 5, hm::Status::Ok, 0, "");
		TEST_ASSERT_EQUALS(ok0.size(), hm::kReplyHeaderSize);
		uint32 rev = 0;
		std::memcpy(&rev, ok0.data() + 14, 4);
		TEST_ASSERT_EQUALS(rev, 1u);
		const auto err = hm::EncodeReply(hm::Action::Save, 6, hm::Status::Denied, 99, "no\naccess");
		TEST_ASSERT_EQUALS(err.substr(hm::kReplyHeaderSize), std::string("no?access"));
		std::memcpy(&rev, err.data() + 14, 4);
		TEST_ASSERT_EQUALS(rev, 0u);
		TEST_ASSERT_EQUALS(static_cast<uint8>(err[12]), 1);
		const auto long_err = hm::EncodeReply(hm::Action::Save, 6, hm::Status::Invalid, 0, std::string(500, 'x'));
		TEST_ASSERT_EQUALS(long_err.size(), hm::kReplyHeaderSize + hm::kMaxMessage);
		// an ok text over 16 KiB is not sent: Unavailable instead
		const auto big = hm::EncodeReply(hm::Action::Open, 6, hm::Status::Ok, 3, std::string(hm::kMaxText + 1, 'a'));
		TEST_ASSERT_EQUALS(static_cast<uint8>(big[12]), static_cast<uint8>(hm::Status::Unavailable));
		const auto max = hm::EncodeReply(hm::Action::Open, 6, hm::Status::Ok, 3, std::string(hm::kMaxText, 'a'));
		TEST_ASSERT_EQUALS(max.size(), hm::kReplyHeaderSize + hm::kMaxText);
	}

	void RevisionTest()
	{
		namespace hm = hs::management;
		const std::vector<Entry> a = {{"map", "vanilla", "on"}, {"qol", "npc_level", "off"}};
		const std::vector<Entry> b = {{"map", "vanilla", "on"}, {"qol", "npc_level", "on"}};
		TEST_ASSERT(hm::Revision(a) != 0u);
		TEST_ASSERT(hm::Revision({}) != 0u);
		TEST_ASSERT_EQUALS(hm::Revision(a), hm::Revision(std::vector<Entry>{a[1], a[0]})); // order does not matter
		TEST_ASSERT(hm::Revision(a) != hm::Revision(b));
		// a server key is part of what the editor shows
		auto c = a;
		c.push_back({"client", "min_build", "0.9.0"});
		TEST_ASSERT(hm::Revision(a) != hm::Revision(c));
	}

	void MinStatusTest()
	{
		namespace hm = hs::management;
		TEST_ASSERT(hm::MinStatus({}) == std::optional<int>(200));
		TEST_ASSERT(hm::MinStatus({{"management", "min_status", "80"}}) == std::optional<int>(80));
		TEST_ASSERT(hm::MinStatus({{"management", "min_status", "080"}}) == std::optional<int>(80));
		TEST_ASSERT(!hm::MinStatus({{"management", "min_status", "0"}}));
		TEST_ASSERT(!hm::MinStatus({{"management", "min_status", "32768"}}));
		TEST_ASSERT(!hm::MinStatus({{"management", "min_status", "lots"}}));
		TEST_ASSERT(!hm::MinStatus({{"management", "min_status", ""}}));
		TEST_ASSERT(hm::MinStatusOfClientForm("") == std::optional<int>(200));
		TEST_ASSERT(hm::MinStatusOfClientForm("[qol]\nnpc_level = on\n\n[management]\nmin_status = 150\n") == std::optional<int>(150));
		TEST_ASSERT(hm::MinStatusOfClientForm("[map]\nvanilla = on\n") == std::optional<int>(200));
		TEST_ASSERT(!hm::MinStatusOfClientForm("not a cfg"));
	}

	void PrepareEditsTest()
	{
		namespace hm = hs::management;
		std::vector<Entry> out;
		std::string        error;
		// lower-cased names, values trimmed, the message stored in quotes as the script wrote it
		TEST_ASSERT(hm::PrepareEdits(
			{{"QOL", "Npc_Level", "  off "}, {"commands", "blocked_message", "Not here; ask a GM"}}, out, error
		));
		TEST_ASSERT_EQUALS(out.size(), static_cast<size_t>(2));
		TEST_ASSERT(out[0] == (Entry{"qol", "npc_level", "off"}));
		TEST_ASSERT(out[1] == (Entry{"commands", "blocked_message", "\"Not here; ask a GM\""}));

		// an unknown key or section, a key twice, a control character: the script's message
		TEST_ASSERT(!hm::PrepareEdits({{"qol", "npc_lvl", "on"}}, out, error));
		TEST_ASSERT_EQUALS(error, std::string("Invalid or duplicate setting: [qol]"));
		TEST_ASSERT(!hm::PrepareEdits({{"custom", "thing", "on"}}, out, error));
		TEST_ASSERT_EQUALS(error, std::string("Invalid or duplicate setting: [unknown]"));
		TEST_ASSERT(!hm::PrepareEdits({{"qol", "npc_level", "on"}, {"QOL", "npc_level", "off"}}, out, error));
		TEST_ASSERT_EQUALS(error, std::string("Invalid or duplicate setting: [qol]"));
		TEST_ASSERT(!hm::PrepareEdits({{"qol", "npc_level", "on\x01"}}, out, error));

		// a bad value of a known key: the policy's own message
		TEST_ASSERT(!hm::PrepareEdits({{"qol", "npc_level", "maybe"}}, out, error));
		TEST_ASSERT(error.find("Invalid setting: qol.npc_level") == 0);
		TEST_ASSERT(!hm::PrepareEdits({{"client", "deny", "on"}}, out, error)); // use [client] min_build
		TEST_ASSERT(error.find("client.deny") != std::string::npos);
		TEST_ASSERT(!hm::PrepareEdits({{"management", "min_status", "0"}}, out, error));
		TEST_ASSERT(hm::PrepareEdits({{"client", "min_build", "0.9.0"}, {"management", "min_status", "100"}}, out, error));
		TEST_ASSERT_EQUALS(out.size(), static_cast<size_t>(2));
	}

	void ApplyEditsTest()
	{
		namespace hm = hs::management;
		const std::vector<Entry> table = {{"qol", "npc_level", "on"}, {"map", "vanilla", "off"}};
		std::vector<Entry>       changed;
		auto after = hm::ApplyEdits(table, {{"qol", "npc_level", "on"}, {"map", "vanilla", "on"}, {"qol", "npc_class", "off"}}, changed);
		TEST_ASSERT_EQUALS(changed.size(), static_cast<size_t>(2));
		TEST_ASSERT(changed[0] == (Entry{"map", "vanilla", "on"}));
		TEST_ASSERT(changed[1] == (Entry{"qol", "npc_class", "off"}));
		const std::vector<Entry> want = {{"map", "vanilla", "on"}, {"qol", "npc_class", "off"}, {"qol", "npc_level", "on"}};
		TEST_ASSERT(after == want);
		after = hm::ApplyEdits(table, {{"qol", "npc_level", "on"}}, changed);
		TEST_ASSERT(changed.empty()); // nothing to change: no change set
	}

	void AuthorizeTest()
	{
		namespace hm = hs::management;
		hm::Linked admin{true, 3, "alice", "admin", true, true, true};
		hm::Linked dev{true, 4, "bob", "content_developer", true, true, false};
		hm::Linked gm{true, 5, "carol", "gm", true, false, false};
		hm::Linked none;
		std::string m;
		// GM status first: below 1 or below min_status (default 200), or an unreadable min_status: denied
		TEST_ASSERT(hm::Authorize(hm::Action::Open, 199, 200, admin, m) == hm::Route::Denied);
		TEST_ASSERT_EQUALS(m, std::string(hm::kDeniedMessage));
		TEST_ASSERT(hm::Authorize(hm::Action::Open, 0, 0, admin, m) == hm::Route::Denied);
		TEST_ASSERT(hm::Authorize(hm::Action::Open, 255, std::nullopt, admin, m) == hm::Route::Denied);
		// then the linked admin account
		TEST_ASSERT(hm::Authorize(hm::Action::Open, 255, 200, none, m) == hm::Route::Denied);
		TEST_ASSERT_EQUALS(m, std::string(hm::kNotLinkedMessage));
		TEST_ASSERT(hm::Authorize(hm::Action::Open, 255, 200, admin, m) == hm::Route::Read);
		TEST_ASSERT(hm::Authorize(hm::Action::Open, 200, 200, gm, m) == hm::Route::Read);
		// the review rule: owner and admin publish, a content developer submits, a GM role cannot change it
		TEST_ASSERT(hm::Authorize(hm::Action::Save, 255, 200, admin, m) == hm::Route::Publish);
		TEST_ASSERT(hm::Authorize(hm::Action::Save, 255, 200, dev, m) == hm::Route::Submit);
		TEST_ASSERT(hm::Authorize(hm::Action::Save, 255, 200, gm, m) == hm::Route::Denied);
		TEST_ASSERT(m.find("gm role") != std::string::npos);
		TEST_ASSERT(hm::Authorize(hm::Action::Save, 80, 50, dev, m) == hm::Route::Submit);
		hm::Linked reader{true, 6, "dave", "read_only", true, false, false};
		TEST_ASSERT(hm::Authorize(hm::Action::Save, 255, 200, reader, m) == hm::Route::Denied);
		TEST_ASSERT(hm::SubmittedMessage(41).find("change set #41") != std::string::npos);
	}

	void JsonTest()
	{
		namespace hm = hs::management;
		hm::Request r;
		r.action   = hm::Action::Save;
		r.id       = 12;
		r.revision = 0xFFFFFFFF;
		r.edits    = {{"qol", "npc_level", "off"}, {"commands", "blocked_message", "a \"quote\""}};
		hm::Request back;
		std::string error;
		TEST_ASSERT(hm::RequestFromJson(hm::RequestJson(r), back, error));
		TEST_ASSERT(back.action == r.action && back.id == r.id && back.revision == r.revision && back.edits == r.edits);
		auto j = hm::RequestJson(r);
		j["id"] = 0;
		TEST_ASSERT(!hm::RequestFromJson(j, back, error));
		j = hm::RequestJson(r);
		j["edits"] = nlohmann::json::array();
		TEST_ASSERT(!hm::RequestFromJson(j, back, error)); // a save has edits
		j["action"] = "open";
		TEST_ASSERT(hm::RequestFromJson(j, back, error));
		j["action"] = "close";
		TEST_ASSERT(!hm::RequestFromJson(j, back, error));

		hm::Reply rep{hm::Action::Open, 3, hm::Status::Ok, 77, "[qol]\nnpc_level = on\n"};
		hm::Reply rb;
		TEST_ASSERT(hm::ReplyFromJson(hm::ReplyJson(rep), rb, error));
		TEST_ASSERT(rb.action == rep.action && rb.id == 3 && rb.status == hm::Status::Ok && rb.revision == 77 && rb.text == rep.text);
		auto rj      = hm::ReplyJson(rep);
		rj["status"] = 6;
		TEST_ASSERT(!hm::ReplyFromJson(rj, rb, error));
	}

	void WindowTest()
	{
		namespace hm = hs::management;
		hm::RequestWindow w;
		for (uint32 i = 0; i < hm::kMaxRequests; ++i) {
			TEST_ASSERT(w.Allow(1000 + i));
		}
		TEST_ASSERT(!w.Allow(2000));
		TEST_ASSERT(w.FirstOver());
		TEST_ASSERT(!w.Allow(2001));
		TEST_ASSERT(!w.FirstOver());
		TEST_ASSERT(w.Allow(1000 + hm::kWindowSeconds * 1000));
	}

	void LinkedTest()
	{
		namespace auth = hs::control::auth;
		namespace ig   = hs::control::ingame;
		TEST_ASSERT(!ig::LinkedOf(std::nullopt).found);
		auth::Account a;
		a.id   = 7;
		a.name = "alice";
		a.role = auth::Role::Owner;
		auto l = ig::LinkedOf(a);
		TEST_ASSERT(l.found && l.read && l.edit && l.publish && l.id == 7 && l.role == "owner");
		a.role = auth::Role::Admin;
		l      = ig::LinkedOf(a);
		TEST_ASSERT(l.edit && l.publish);
		a.role = auth::Role::ContentDeveloper;
		l      = ig::LinkedOf(a);
		TEST_ASSERT(l.read && l.edit && !l.publish); // submits for review
		a.role = auth::Role::Gm;
		l      = ig::LinkedOf(a);
		TEST_ASSERT(l.read && !l.edit && !l.publish);
		a.role = auth::Role::ReadOnly;
		l      = ig::LinkedOf(a);
		TEST_ASSERT(l.found && l.read && !l.edit);
		a.role     = auth::Role::Owner;
		a.disabled = true;
		TEST_ASSERT(!ig::LinkedOf(a).found);
		a.disabled = false;
		// approve is its own permission (changes.approve), as the GUI's actor reads it, not publish's copy
		for (auto role : {auth::Role::Owner, auth::Role::Admin, auth::Role::ContentDeveloper, auth::Role::Gm, auth::Role::ReadOnly}) {
			a.role = role;
			l      = ig::LinkedOf(a);
			TEST_ASSERT_EQUALS(l.approve, (auth::AccountPermissions(role, 0) & auth::kChangesApprove) != 0);
			TEST_ASSERT_EQUALS(l.publish, (auth::AccountPermissions(role, 0) & auth::kChangesPublish) != 0);
		}
	}

	void EditTextTest()
	{
		namespace hm = hs::management;
		std::string error;
		TEST_ASSERT(hm::CheckEditText({{"commands", "blocked_message", "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80"}}, error));
		TEST_ASSERT(hm::CheckEditText({}, error));
		// Latin-1 0xE9: refused (JSON would turn it into U+FFFD and store a changed value)
		TEST_ASSERT(!hm::CheckEditText({{"commands", "blocked_message", "caf\xe9"}}, error));
		TEST_ASSERT_EQUALS(error, std::string("Invalid or duplicate setting: [commands]"));
		TEST_ASSERT(!hm::CheckEditText({{"QOL", "npc_level", "\xc0\xaf"}}, error)); // overlong
		TEST_ASSERT_EQUALS(error, std::string("Invalid or duplicate setting: [qol]"));
		TEST_ASSERT(!hm::CheckEditText({{"qol", "npc\xff", "on"}}, error));
		TEST_ASSERT(!hm::CheckEditText({{"s\xed\xa0\x80", "x", "on"}}, error)); // a surrogate
		TEST_ASSERT_EQUALS(error, std::string("Invalid or duplicate setting: [unknown]"));
		TEST_ASSERT(!hm::CheckEditText({{"qol", "npc_level", "\xe2\x82"}}, error)); // cut short
		TEST_ASSERT(!hm::CheckEditText({{"qol", "npc_level", "\xf4\x90\x80\x80"}}, error)); // above U+10FFFF
		// PrepareEdits refuses it too (hs-control's check of what world forwards)
		std::vector<hs::policy::Entry> out;
		TEST_ASSERT(!hm::PrepareEdits({{"commands", "blocked_message", "caf\xe9"}}, out, error));
		TEST_ASSERT_EQUALS(error, std::string("Invalid or duplicate setting: [commands]"));
	}

	void SameAsSeenTest()
	{
		namespace hm = hs::management;
		TEST_ASSERT(hm::SameAsSeen(std::nullopt, std::nullopt));                       // still no row: an insert
		TEST_ASSERT(hm::SameAsSeen(std::string("on"), std::string("on")));             // the row the revision saw
		TEST_ASSERT(!hm::SameAsSeen(std::string("on"), std::string("off")));           // published meanwhile
		TEST_ASSERT(!hm::SameAsSeen(std::nullopt, std::string("on")));                 // inserted meanwhile
		TEST_ASSERT(!hm::SameAsSeen(std::string("on"), std::nullopt));                 // deleted meanwhile
		TEST_ASSERT(!hm::SameAsSeen(std::string(""), std::nullopt));
	}

	void ControlAnswersTest()
	{
		hs::management::ControlAnswers c;
		TEST_ASSERT(!c.Silent());
		TEST_ASSERT(c.TimedOut()); // the first timeout on a connection that never answered: logged once
		TEST_ASSERT(c.Silent());
		TEST_ASSERT(!c.TimedOut());
		c.Connected(); // a new hs-control
		TEST_ASSERT(!c.Silent());
		c.Answered();
		TEST_ASSERT(!c.TimedOut()); // one that answered before is slow, not old
		TEST_ASSERT(!c.Silent());
		c.Connected();
		TEST_ASSERT(c.TimedOut());
		c.Answered(); // a late answer clears it
		TEST_ASSERT(!c.Silent());
	}

	void CallerTest()
	{
		namespace ig = hs::control::ingame;
		ig::Caller c;
		std::string error;
		nlohmann::json body{
			{"op", "ingame.policy"}, {"account_id", 12}, {"account", "gmacct"}, {"character_id", 34},
			{"character", "Gmchar"}, {"status", 255}, {"zone", "qeynos2"},
		};
		TEST_ASSERT(ig::CallerFromJson(body, c, error));
		TEST_ASSERT(c.account_id == 12 && c.character_id == 34 && c.status == 255 && c.account == "gmacct" &&
			c.character == "Gmchar" && c.zone == "qeynos2");
		body["status"] = -5;
		TEST_ASSERT(ig::CallerFromJson(body, c, error));
		TEST_ASSERT_EQUALS(c.status, -5);
		body["account_id"] = 0;
		TEST_ASSERT(!ig::CallerFromJson(body, c, error));
		body["account_id"] = "12";
		TEST_ASSERT(!ig::CallerFromJson(body, c, error));
		body["account_id"] = 12;
		body.erase("character");
		TEST_ASSERT(!ig::CallerFromJson(body, c, error));

		hs::management::Linked linked{true, 3, "alice", "admin", true, true, true};
		ig::Caller             who;
		who.account   = "gmacct";
		who.character = "Gmchar";
		TEST_ASSERT_EQUALS(ig::ActorName(linked, who), std::string("alice (Gmchar)"));
		TEST_ASSERT_EQUALS(ig::ActorName(hs::management::Linked{}, who), std::string("gmacct (Gmchar)"));
		who.character = std::string(80, 'c');
		TEST_ASSERT_EQUALS(ig::ActorName(linked, who).size(), static_cast<size_t>(64));
	}

	void StatusOfTest()
	{
		namespace hm = hs::management;
		namespace ig = hs::control::ingame;
		TEST_ASSERT(ig::StatusOf(409, "busy") == hm::Status::Busy);
		TEST_ASSERT(ig::StatusOf(409, "conflict") == hm::Status::Conflict);
		TEST_ASSERT(ig::StatusOf(422, "validation_failed") == hm::Status::Invalid);
		TEST_ASSERT(ig::StatusOf(400, "invalid") == hm::Status::Invalid);
		TEST_ASSERT(ig::StatusOf(403, "forbidden") == hm::Status::Denied);
		TEST_ASSERT(ig::StatusOf(500, "db_error") == hm::Status::Unavailable);
	}

	void AuditTest()
	{
		namespace hm = hs::management;
		namespace ig = hs::control::ingame;
		ig::Caller c;
		c.account_id   = 12;
		c.account      = "gmacct";
		c.character_id = 34;
		c.character    = "Gmchar";
		c.status       = 255;
		c.zone         = "qeynos2";
		const auto e = ig::AuditEntry(hm::Linked{true, 3, "alice", "admin", true, true, true}, c, hm::Action::Save, "ok", "published change set #5 (qol.npc_level)", 5);
		TEST_ASSERT_EQUALS(e.source, std::string("ingame"));
		TEST_ASSERT_EQUALS(e.action, std::string("ingame.policy.save"));
		TEST_ASSERT(e.admin_id && *e.admin_id == 3u);
		TEST_ASSERT_EQUALS(e.admin_name, std::string("alice (Gmchar)"));
		TEST_ASSERT_EQUALS(e.role, std::string("admin"));
		TEST_ASSERT_EQUALS(e.target_type, std::string("hs_client_policy"));
		TEST_ASSERT(e.changeset_id && *e.changeset_id == 5u);
		TEST_ASSERT(e.message.find("game account gmacct [12]") != std::string::npos);
		const auto d = ig::AuditEntry(hm::Linked{}, c, hm::Action::Open, "denied", hm::kNotLinkedMessage);
		TEST_ASSERT(!d.admin_id);
		TEST_ASSERT_EQUALS(d.result, std::string("denied"));
		TEST_ASSERT_EQUALS(d.action, std::string("ingame.policy.open"));
	}
};
