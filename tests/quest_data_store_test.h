#pragma once

// Quest data drafts (common/quest_data_store.h, docs/server/quest-data.md slice 1): the canonical JSON, the
// mapping between a document and the six draft tables, and quest_data/ in a quests folder (quests:import reads and
// checks the whole folder before the database; quests:export deletes files of removed quests).

#include "common/database/script_store.h"
#include "common/hs_audit.h"
#include "common/quest_data_store.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <uv.h>

class QuestDataStoreTest : public Test::Suite {
public:
	QuestDataStoreTest()
	{
		TEST_ADD(QuestDataStoreTest::CanonicalExampleTest);
		TEST_ADD(QuestDataStoreTest::CanonicalOrderTest);
		TEST_ADD(QuestDataStoreTest::DefaultsTest);
		TEST_ADD(QuestDataStoreTest::EscapeTest);
		TEST_ADD(QuestDataStoreTest::NameTest);
		TEST_ADD(QuestDataStoreTest::ErrorTest);
		TEST_ADD(QuestDataStoreTest::RowsRoundTripTest);
		TEST_ADD(QuestDataStoreTest::WriteTwiceTest);
		TEST_ADD(QuestDataStoreTest::FromRowsErrorTest);
		TEST_ADD(QuestDataStoreTest::FolderReadTest);
		TEST_ADD(QuestDataStoreTest::FolderBadFileTest);
		TEST_ADD(QuestDataStoreTest::FolderExportTest);
		TEST_ADD(QuestDataStoreTest::ImportExpectTest);
		TEST_ADD(QuestDataStoreTest::ImportAuditTest);
	}

private:
	// quest-data.md section 3.2's example, which is canonical as written
	static std::string Tillin()
	{
		return
			"{\n"
			"\t\"format\": 1,\n"
			"\t\"name\": \"qeynos/Captain_Tillin\",\n"
			"\t\"title\": \"\",\n"
			"\t\"return_items\": \"always\",\n"
			"\t\"enabled\": true,\n"
			"\t\"notes\": \"\",\n"
			"\t\"say\": [\n"
			"\t\t{\n"
			"\t\t\t\"keywords\": [{\"match\": \"contains\", \"text\": \"hail\"}],\n"
			"\t\t\t\"stop\": true,\n"
			"\t\t\t\"conditions\": [],\n"
			"\t\t\t\"actions\": [\n"
			"\t\t\t\t{\"kind\": \"say\", \"form\": \"say\", \"text\": \"Hail, {name}! Spend your time wisely in the city of Qeynos. ...\"}\n"
			"\t\t\t]\n"
			"\t\t}\n"
			"\t],\n"
			"\t\"trade\": [\n"
			"\t\t{\n"
			"\t\t\t\"items\": [{\"item\": 13915, \"count\": 4}],\n"
			"\t\t\t\"money\": {\"platinum\": 0, \"gold\": 0, \"silver\": 0, \"copper\": 0},\n"
			"\t\t\t\"stop\": true,\n"
			"\t\t\t\"conditions_when\": \"before\",\n"
			"\t\t\t\"conditions\": [],\n"
			"\t\t\t\"actions\": [\n"
			"\t\t\t\t{\"kind\": \"say\", \"form\": \"say\", \"text\": \"Very good! One less gnoll the people of Qeynos need to fear. ...\"},\n"
			"\t\t\t\t{\"kind\": \"item\", \"form\": \"client\", \"item\": 10070},\n"
			"\t\t\t\t{\"kind\": \"item\", \"form\": \"client\", \"item\": 10070},\n"
			"\t\t\t\t{\"kind\": \"item\", \"form\": \"client\", \"item\": 10070},\n"
			"\t\t\t\t{\"kind\": \"item\", \"form\": \"client\", \"item\": 10070},\n"
			"\t\t\t\t{\"kind\": \"ding\"},\n"
			"\t\t\t\t{\"kind\": \"faction\", \"form\": \"client\", \"faction\": 219, \"value\": 4, \"temp\": 0},\n"
			"\t\t\t\t{\"kind\": \"exp\", \"amount\": 28000}\n"
			"\t\t\t]\n"
			"\t\t},\n"
			"\t\t{\n"
			"\t\t\t\"items\": [{\"item\": 18912, \"count\": 1}],\n"
			"\t\t\t\"money\": {\"platinum\": 0, \"gold\": 0, \"silver\": 0, \"copper\": 0},\n"
			"\t\t\t\"stop\": true,\n"
			"\t\t\t\"conditions_when\": \"before\",\n"
			"\t\t\t\"conditions\": [],\n"
			"\t\t\t\"actions\": [\n"
			"\t\t\t\t{\"kind\": \"say\", \"form\": \"say\", \"text\": \"So, an assassin has been sent to Qeynos! ...\"},\n"
			"\t\t\t\t{\"kind\": \"ding\"},\n"
			"\t\t\t\t{\"kind\": \"exp\", \"amount\": 500},\n"
			"\t\t\t\t{\"kind\": \"cash_random\", \"form\": \"client\", \"copper\": 10, \"silver\": 10, \"gold\": 10, \"platinum\": 10}\n"
			"\t\t\t]\n"
			"\t\t}\n"
			"\t]\n"
			"}\n";
	}

	// a quest using every part of the format: conditions, notes, money, several keywords and items, nested args
	static std::string Full()
	{
		return
			"{\n"
			"\t\"format\": 1,\n"
			"\t\"name\": \"qeynos2/Aenia_Ghenson\",\n"
			"\t\"title\": \"A rose for Aenia\",\n"
			"\t\"return_items\": \"rule\",\n"
			"\t\"enabled\": false,\n"
			"\t\"notes\": \"converted\\nby hand\",\n"
			"\t\"say\": [\n"
			"\t\t{\n"
			"\t\t\t\"keywords\": [{\"match\": \"contains\", \"text\": \"hail\"}, {\"match\": \"regex\", \"text\": \"^bo+y\"}],\n"
			"\t\t\t\"stop\": false,\n"
			"\t\t\t\"note\": \"the greeting\",\n"
			"\t\t\t\"conditions\": [\n"
			"\t\t\t\t{\"kind\": \"faction\", \"not\": true, \"form\": \"quest\", \"op\": \"le\", \"level\": 5},\n"
			"\t\t\t\t{\"kind\": \"qglobal\", \"name\": \"rose\", \"op\": \"eq\", \"value\": \"1\"}\n"
			"\t\t\t],\n"
			"\t\t\t\"actions\": [\n"
			"\t\t\t\t{\"kind\": \"say\", \"form\": \"quest_say\", \"text\": \"Hello {name}, ask about {link:Behroe|the boy}.\"},\n"
			"\t\t\t\t{\"kind\": \"item_random\", \"items\": [3, 1, 2]},\n"
			"\t\t\t\t{\"kind\": \"spawn\", \"form\": \"unique\", \"npc_type\": 2001, \"grid\": 0, \"x\": 1.5, \"y\": -20, \"z\": 3.25, \"heading\": 128}\n"
			"\t\t\t]\n"
			"\t\t},\n"
			"\t\t{\n"
			"\t\t\t\"keywords\": [],\n"
			"\t\t\t\"stop\": true,\n"
			"\t\t\t\"conditions\": [],\n"
			"\t\t\t\"actions\": []\n"
			"\t\t}\n"
			"\t],\n"
			"\t\"trade\": [\n"
			"\t\t{\n"
			"\t\t\t\"items\": [{\"item\": 1001, \"count\": 2}, {\"item\": 13915, \"count\": 1}],\n"
			"\t\t\t\"money\": {\"platinum\": 5, \"gold\": 0, \"silver\": 0, \"copper\": 7},\n"
			"\t\t\t\"stop\": true,\n"
			"\t\t\t\"conditions_when\": \"after\",\n"
			"\t\t\t\"conditions\": [\n"
			"\t\t\t\t{\"kind\": \"level\", \"op\": \"ge\", \"value\": 55}\n"
			"\t\t\t],\n"
			"\t\t\t\"actions\": [\n"
			"\t\t\t\t{\"kind\": \"hook\", \"name\": \"escort_free\"},\n"
			"\t\t\t\t{\"kind\": \"qglobal_set\", \"form\": \"tar\", \"name\": \"rose\", \"value\": \"2\", \"options\": 0, \"duration\": \"F\", \"npc\": 0, \"char\": \"self\", \"zone\": \"self\"},\n"
			"\t\t\t\t{\"kind\": \"zz_new\", \"text\": \"t\", \"alpha\": {\"z\": [true, null], \"a\": 1}, \"beta\": -0.5}\n"
			"\t\t\t]\n"
			"\t\t}\n"
			"\t]\n"
			"}\n";
	}

	static std::string Canon(const std::string& json)
	{
		std::string out, error;
		if (!hs::quests::data::Canonicalize(json, out, error)) {
			return "ERROR: " + error;
		}
		return out;
	}

	static bool Refused(const std::string& json, const std::string& part)
	{
		hs::quests::data::Quest q;
		std::string             error;
		if (hs::quests::data::Parse(json, q, error)) {
			return false;
		}
		return error.find(part) != std::string::npos;
	}

	// a minimal document with one say rule whose body is the given text
	static std::string WithSayRule(const std::string& rule)
	{
		return "{\"format\": 1, \"name\": \"a/b\", \"say\": [" + rule + "]}";
	}
	static std::string WithTradeRule(const std::string& rule)
	{
		return "{\"format\": 1, \"name\": \"a/b\", \"trade\": [" + rule + "]}";
	}

	void CanonicalExampleTest()
	{
		// the design's example and a full document are canonical: parse then write gives the same bytes
		TEST_ASSERT_EQUALS(Canon(Tillin()), Tillin());
		TEST_ASSERT_EQUALS(Canon(Full()), Full());
		// and writing twice changes nothing
		TEST_ASSERT_EQUALS(Canon(Canon(Full())), Full());
	}

	void CanonicalOrderTest()
	{
		// keys in any order, one line, no spaces, CRLF, 4.0 for 4, unsorted items, args in another order
		const std::string scrambled =
			"{\"trade\":[{\"actions\":[{\"temp\":0,\"value\":4,\"faction\":219,\"form\":\"client\",\"kind\":\"faction\"},"
			"{\"amount\":28000.0,\"kind\":\"exp\"}],\"stop\":true,\"conditions\":[],"
			"\"items\":[{\"count\":4,\"item\":13915},{\"item\":20}],\"conditions_when\":\"before\","
			"\"money\":{\"copper\":3}}],\r\n\"name\":\"z/q\",\"format\":1,\"enabled\":true}";
		const std::string expected =
			"{\n"
			"\t\"format\": 1,\n"
			"\t\"name\": \"z/q\",\n"
			"\t\"title\": \"\",\n"
			"\t\"return_items\": \"rule\",\n"
			"\t\"enabled\": true,\n"
			"\t\"notes\": \"\",\n"
			"\t\"say\": [],\n"
			"\t\"trade\": [\n"
			"\t\t{\n"
			"\t\t\t\"items\": [{\"item\": 20, \"count\": 1}, {\"item\": 13915, \"count\": 4}],\n"
			"\t\t\t\"money\": {\"platinum\": 0, \"gold\": 0, \"silver\": 0, \"copper\": 3},\n"
			"\t\t\t\"stop\": true,\n"
			"\t\t\t\"conditions_when\": \"before\",\n"
			"\t\t\t\"conditions\": [],\n"
			"\t\t\t\"actions\": [\n"
			"\t\t\t\t{\"kind\": \"faction\", \"form\": \"client\", \"faction\": 219, \"value\": 4, \"temp\": 0},\n"
			"\t\t\t\t{\"kind\": \"exp\", \"amount\": 28000}\n"
			"\t\t\t]\n"
			"\t\t}\n"
			"\t]\n"
			"}\n";
		TEST_ASSERT_EQUALS(Canon(scrambled), expected);

		// args not in the fixed list come after it, by byte order, nested objects too ("z" is listed, "a" is not)
		hs::quests::data::Quest q;
		std::string             error;
		TEST_ASSERT(hs::quests::data::Parse(Full(), q, error));
		TEST_ASSERT_EQUALS(q.trade[0].actions[2].args, std::string("{\"text\":\"t\",\"alpha\":{\"z\":[true,null],\"a\":1},\"beta\":-0.5}"));
		// the args column form: compact, no kind
		TEST_ASSERT_EQUALS(q.say[0].conditions[0].args, std::string("{\"not\":true,\"form\":\"quest\",\"op\":\"le\",\"level\":5}"));
		// array order is kept (it is data); hand-in items are sorted (they have no order)
		TEST_ASSERT_EQUALS(q.say[0].actions[1].args, std::string("{\"items\":[3,1,2]}"));
	}

	void DefaultsTest()
	{
		hs::quests::data::Quest q;
		std::string             error;
		TEST_ASSERT(hs::quests::data::Parse("{\"format\":1,\"name\":\"x\",\"say\":[{\"keywords\":[{\"text\":\"hi\"}]}],\"trade\":[{\"items\":[{\"item\":5}]}]}", q, error));
		TEST_ASSERT_EQUALS(q.return_items, std::string("rule"));
		TEST_ASSERT(q.enabled);
		TEST_ASSERT(q.say[0].stop);
		TEST_ASSERT_EQUALS(q.say[0].keywords[0].match, std::string("contains"));
		TEST_ASSERT_EQUALS(q.trade[0].items[0].count, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(q.trade[0].conditions_when, std::string("before"));
		// a Quest built in code writes like a parsed one
		hs::quests::data::Quest built;
		built.name = "x";
		hs::quests::data::Rule say;
		say.keywords.push_back({"contains", "hi"});
		built.say.push_back(say);
		hs::quests::data::Rule trade;
		trade.items.push_back({5, 1});
		built.trade.push_back(trade);
		TEST_ASSERT_EQUALS(hs::quests::data::Canonical(built), hs::quests::data::Canonical(q));
	}

	void EscapeTest()
	{
		// quotes, backslash, control characters, NUL, UTF-8 and a surrogate pair survive and write one way
		const std::string doc = WithSayRule(
			"{\"keywords\":[{\"text\":\"a\\\"b\\\\c\"}],\"actions\":[{\"kind\":\"say\",\"text\":\"l1\\nl2\\t\\u0001\\u0000 \\u00e9 \\ud83d\\ude00 ]] \\/\"}]}"
		);
		hs::quests::data::Quest q;
		std::string             error;
		TEST_ASSERT(hs::quests::data::Parse(doc, q, error));
		TEST_ASSERT_EQUALS(q.say[0].keywords[0].text, std::string("a\"b\\c"));
		const auto canon = hs::quests::data::Canonical(q);
		TEST_ASSERT(canon.find("\"text\": \"a\\\"b\\\\c\"") != std::string::npos);
		TEST_ASSERT(canon.find("\"l1\\nl2\\t\\u0001\\u0000 \xC3\xA9 \xF0\x9F\x98\x80 ]] /\"") != std::string::npos);
		TEST_ASSERT_EQUALS(Canon(canon), canon);
		// the args column keeps the NUL as an escape, so it is valid JSON text without a raw NUL
		TEST_ASSERT(q.say[0].actions[0].args.find('\0') == std::string::npos);
	}

	void NameTest()
	{
		using hs::quests::data::ValidName;
		TEST_ASSERT(ValidName("qeynos/Captain_Tillin"));
		TEST_ASSERT(ValidName("global/#Guard-1.x"));
		TEST_ASSERT(ValidName(std::string(64, 'a')));
		TEST_ASSERT(!ValidName(std::string(65, 'a')));
		TEST_ASSERT(!ValidName(""));
		TEST_ASSERT(!ValidName("/abs"));
		TEST_ASSERT(!ValidName("a//b"));
		TEST_ASSERT(!ValidName("a/"));
		TEST_ASSERT(!ValidName("a/../b"));
		TEST_ASSERT(!ValidName(".hidden/b"));
		TEST_ASSERT(!ValidName("a/.b"));
		TEST_ASSERT(!ValidName("a b"));
		TEST_ASSERT(!ValidName("a\\b"));
		TEST_ASSERT(!ValidName("caf\xC3\xA9"));
		// a folder part named like a quest's file: "a.json/b" needs the folder quest_data/a.json, the file of "a"
		TEST_ASSERT(!ValidName("a.json/b"));
		TEST_ASSERT(!ValidName("x/a.json/b"));
		TEST_ASSERT(ValidName("a.json"));   // file quest_data/a.json.json
		TEST_ASSERT(ValidName("a.jsonx/b"));
		TEST_ASSERT(ValidName("a/b.json"));

		TEST_ASSERT_EQUALS(hs::quests::data::FileKey("qeynos/Captain_Tillin"), std::string("quest_data/qeynos/Captain_Tillin.json"));
		std::string name;
		TEST_ASSERT(hs::quests::data::NameOfFileKey("quest_data/qeynos/Captain_Tillin.json", name));
		TEST_ASSERT_EQUALS(name, std::string("qeynos/Captain_Tillin"));
		TEST_ASSERT(!hs::quests::data::NameOfFileKey("quest_data/x.txt", name));
		TEST_ASSERT(!hs::quests::data::NameOfFileKey("quest_data/.json", name));
		TEST_ASSERT(!hs::quests::data::NameOfFileKey("qeynos/x.json", name));
		TEST_ASSERT(!hs::quests::data::NameOfFileKey("quest_data/a b.json", name));
		TEST_ASSERT(!hs::quests::data::NameOfFileKey("quest_data/a.json/b.json", name));
	}

	void ErrorTest()
	{
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\"", "not valid JSON"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\"} {}", "not valid JSON"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"name\":\"y\"}", "not valid JSON"));      // duplicate key
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\" /* c */}", "not valid JSON"));             // comment
		TEST_ASSERT(Refused("[]", "must be an object"));
		TEST_ASSERT(Refused("{\"name\":\"x\"}", "\"format\" is missing"));
		TEST_ASSERT(Refused("{\"format\":2,\"name\":\"x\"}", "not a known format"));
		TEST_ASSERT(Refused("{\"format\":1}", "\"name\" is missing"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"../x\"}", "not a quest name"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"rev\":3}", "unknown key \"rev\""));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"enabled\":1}", "enabled: must be true or false"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"return_items\":\"never\"}", "return_items: \"never\" is not one of"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"title\":\"" + std::string(129, 't') + "\"}", "title: longer than 128"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"title\":\"\xC3\x28\"}", "not valid UTF-8"));
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"title\":\"\xED\xA0\x80\"}", "not valid UTF-8")); // a surrogate
		TEST_ASSERT(Refused("{\"format\":1,\"name\":\"x\",\"say\":{}}", "say: must be an array"));
		// 128 two-byte characters fit a VARCHAR(128)
		hs::quests::data::Quest q;
		std::string             error;
		std::string             wide;
		for (int i = 0; i < 128; i++) {
			wide += "\xC3\xA9";
		}
		TEST_ASSERT(hs::quests::data::Parse("{\"format\":1,\"name\":\"x\",\"title\":\"" + wide + "\"}", q, error));

		// say rules
		TEST_ASSERT(Refused(WithSayRule("{\"items\":[]}"), "say[0]: unknown key \"items\""));
		TEST_ASSERT(Refused(WithSayRule("{\"keywords\":[{\"text\":\"\"}]}"), "say[0].keywords[0].text: is empty"));
		TEST_ASSERT(Refused(WithSayRule("{\"keywords\":[{\"match\":\"glob\",\"text\":\"a\"}]}"), "is not one of"));
		TEST_ASSERT(Refused(WithSayRule("{\"keywords\":[{\"text\":\"" + std::string(256, 'k') + "\"}]}"), "longer than 255"));
		TEST_ASSERT(Refused(WithSayRule("{\"note\":7}"), "say[0].note: must be a string"));
		TEST_ASSERT(Refused(WithSayRule("{\"actions\":[{\"text\":\"x\"}]}"), "say[0].actions[0]: \"kind\" is missing"));
		TEST_ASSERT(Refused(WithSayRule("{\"actions\":[{\"kind\":\"Say\"}]}"), "is not a kind name"));
		TEST_ASSERT(Refused(WithSayRule("{\"conditions\":[1]}"), "say[0].conditions[0]: must be an object"));
		// trade rules
		TEST_ASSERT(Refused(WithTradeRule("{\"keywords\":[]}"), "trade[0]: unknown key \"keywords\""));
		TEST_ASSERT(Refused(WithTradeRule("{\"items\":[{\"item\":5},{\"item\":5,\"count\":2}]}"), "item 5 is listed twice"));
		TEST_ASSERT(Refused(WithTradeRule("{\"items\":[{\"item\":5,\"count\":0}]}"), "count: must be a whole number from 1"));
		TEST_ASSERT(Refused(WithTradeRule("{\"items\":[{\"item\":5,\"count\":1.5}]}"), "count: must be a whole number"));
		TEST_ASSERT(Refused(WithTradeRule("{\"items\":[{\"item\":-1}]}"), "item: must be a whole number"));
		TEST_ASSERT(Refused(WithTradeRule("{\"items\":[{\"count\":1}]}"), "\"item\" is missing"));
		TEST_ASSERT(Refused(WithTradeRule("{\"money\":{\"copper\":4294967296}}"), "money.copper"));
		TEST_ASSERT(Refused(WithTradeRule("{\"money\":{\"pp\":1}}"), "unknown key \"pp\""));
		TEST_ASSERT(Refused(WithTradeRule("{\"conditions_when\":\"during\"}"), "conditions_when"));
		TEST_ASSERT(Refused(WithTradeRule("{\"actions\":[{\"kind\":\"exp\",\"amount\":1e999}]}"), "")); // not a finite number

		// a condition's or action's args must fit the TEXT args column (65535 bytes), checked before any write:
		// {"text":"<n>"} is n + 11 bytes in canonical form
		const auto action = [](size_t n) {
			return WithSayRule("{\"actions\":[{\"kind\":\"say\",\"text\":\"" + std::string(n, 'a') + "\"}]}");
		};
		TEST_ASSERT(hs::quests::data::Parse(action(65535 - 11), q, error));
		TEST_ASSERT_EQUALS(q.say.at(0).actions.at(0).args.size(), size_t(65535));
		TEST_ASSERT(Refused(action(65535 - 10), "say[0].actions[0]: arguments are 65536 bytes, more than 65535"));
		TEST_ASSERT(Refused(
			WithTradeRule("{\"conditions\":[{\"kind\":\"flag\",\"text\":\"" + std::string(70000, 'c') + "\"}]}"),
			"trade[0].conditions[0]: arguments are"
		));
	}

	// shuffles every table, as a database may return rows in any order
	static void Shuffle(hs::quests::data::Tables& t, unsigned seed)
	{
		std::mt19937 g(seed);
		std::shuffle(t.quests.begin(), t.quests.end(), g);
		std::shuffle(t.rules.begin(), t.rules.end(), g);
		std::shuffle(t.keywords.begin(), t.keywords.end(), g);
		std::shuffle(t.handins.begin(), t.handins.end(), g);
		std::shuffle(t.conds.begin(), t.conds.end(), g);
		std::shuffle(t.actions.begin(), t.actions.end(), g);
	}

	void RowsRoundTripTest()
	{
		hs::quests::data::Quest a, b;
		std::string             error;
		TEST_ASSERT(hs::quests::data::Parse(Tillin(), a, error));
		TEST_ASSERT(hs::quests::data::Parse(Full(), b, error));

		hs::quests::data::Tables t;
		uint32                   next = 100;
		hs::quests::data::ToRows(a, 7, next, t);
		hs::quests::data::ToRows(b, 3, next, t);
		TEST_ASSERT_EQUALS(t.quests.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(t.rules.size(), static_cast<size_t>(6));
		TEST_ASSERT_EQUALS(next, static_cast<uint32>(106));
		TEST_ASSERT_EQUALS(t.keywords.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(t.handins.size(), static_cast<size_t>(4));
		TEST_ASSERT_EQUALS(t.conds.size(), static_cast<size_t>(3));
		// seq numbers start at 1 per parent
		TEST_ASSERT_EQUALS(t.rules[0].seq, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(t.rules[1].seq, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(t.rules[2].seq, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(t.rules[1].event, std::string("trade"));

		for (unsigned seed = 1; seed <= 5; seed++) {
			auto shuffled = t;
			Shuffle(shuffled, seed);
			std::map<std::string, hs::quests::data::Quest> back;
			TEST_ASSERT(hs::quests::data::FromRows(shuffled, back, error));
			TEST_ASSERT_EQUALS(back.size(), static_cast<size_t>(2));
			// JSON to rows to JSON is byte-identical
			TEST_ASSERT_EQUALS(hs::quests::data::Canonical(back["qeynos/Captain_Tillin"]), Tillin());
			TEST_ASSERT_EQUALS(hs::quests::data::Canonical(back["qeynos2/Aenia_Ghenson"]), Full());
		}

		// seq gaps (a hand edit in SQL) keep the order
		auto gaps = t;
		for (auto& r : gaps.actions) {
			r.seq *= 10;
		}
		std::map<std::string, hs::quests::data::Quest> back;
		TEST_ASSERT(hs::quests::data::FromRows(gaps, back, error));
		TEST_ASSERT_EQUALS(hs::quests::data::Canonical(back["qeynos/Captain_Tillin"]), Tillin());

		// args written by hand in SQL, spaced and out of order, read back canonical
		auto hand = t;
		for (auto& r : hand.actions) {
			if (r.kind == "faction") {
				r.args = "{ \"temp\" : 0, \"value\": 4.0, \"faction\": 219, \"form\": \"client\" }";
			}
		}
		TEST_ASSERT(hs::quests::data::FromRows(hand, back, error));
		TEST_ASSERT_EQUALS(hs::quests::data::Canonical(back["qeynos/Captain_Tillin"]), Tillin());
	}

	void WriteTwiceTest()
	{
		// WriteDraft deletes a quest's rules and inserts them again with new ids: the document is the same
		hs::quests::data::Quest q;
		std::string             error;
		TEST_ASSERT(hs::quests::data::Parse(Full(), q, error));
		hs::quests::data::Tables first, second;
		uint32                   next = 1;
		hs::quests::data::ToRows(q, 1, next, first);
		std::map<std::string, hs::quests::data::Quest> back;
		TEST_ASSERT(hs::quests::data::FromRows(first, back, error));
		const auto once = hs::quests::data::Canonical(back.begin()->second);

		next = 9000;
		hs::quests::data::ToRows(back.begin()->second, 1, next, second);
		TEST_ASSERT(hs::quests::data::FromRows(second, back, error));
		TEST_ASSERT_EQUALS(hs::quests::data::Canonical(back.begin()->second), once);
		TEST_ASSERT_EQUALS(once, Full());
	}

	void FromRowsErrorTest()
	{
		hs::quests::data::Quest q;
		std::string             error;
		TEST_ASSERT(hs::quests::data::Parse(Tillin(), q, error));
		hs::quests::data::Tables t;
		uint32                   next = 1;
		hs::quests::data::ToRows(q, 1, next, t);
		std::map<std::string, hs::quests::data::Quest> out;

		auto orphan = t;
		orphan.rules[0].quest_id = 99;
		TEST_ASSERT(!hs::quests::data::FromRows(orphan, out, error));
		TEST_ASSERT(error.find("belongs to no quest") != std::string::npos);

		auto child = t;
		child.actions[0].rule_id = 77;
		TEST_ASSERT(!hs::quests::data::FromRows(child, out, error));
		TEST_ASSERT(error.find("rule 77, which does not exist") != std::string::npos);

		auto say_handin = t;
		say_handin.handins.push_back({1, 5, 1}); // rule 1 is the say rule
		TEST_ASSERT(!hs::quests::data::FromRows(say_handin, out, error));
		TEST_ASSERT(error.find("say rule 1") != std::string::npos);

		auto trade_keyword = t;
		trade_keyword.keywords.push_back({2, 1, "contains", "x"});
		TEST_ASSERT(!hs::quests::data::FromRows(trade_keyword, out, error));

		auto bad_args = t;
		bad_args.actions[0].args = "[1]";
		TEST_ASSERT(!hs::quests::data::FromRows(bad_args, out, error));
		TEST_ASSERT(error.find("not a JSON object") != std::string::npos);
		bad_args.actions[0].args = "{\"kind\":\"x\"}";
		TEST_ASSERT(!hs::quests::data::FromRows(bad_args, out, error));

		auto bad_name = t;
		bad_name.quests[0].name = "../x";
		TEST_ASSERT(!hs::quests::data::FromRows(bad_name, out, error));
		TEST_ASSERT(error.find("not a valid document") != std::string::npos);

		auto empty_keyword = t;
		empty_keyword.keywords[0].text = "";
		TEST_ASSERT(!hs::quests::data::FromRows(empty_keyword, out, error));
	}

	// --- quests folders ---

	struct TempDir {
		std::filesystem::path path;
		TempDir()
		{
			static int n = 0;
			path = std::filesystem::temp_directory_path() / ("hs_quest_data_test_" + std::to_string(::uv_os_getpid()) + "_" + std::to_string(++n));
			std::filesystem::remove_all(path);
			std::filesystem::create_directories(path);
		}
		~TempDir()
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
		void Put(const std::string& key, const std::string& body) const
		{
			const auto p = path / key;
			std::filesystem::create_directories(p.parent_path());
			std::ofstream f(p, std::ios::binary | std::ios::trunc);
			f << body;
		}
		std::string Get(const std::string& key) const
		{
			std::ifstream      f(path / key, std::ios::binary);
			std::ostringstream s;
			s << f.rdbuf();
			return s.str();
		}
		bool Has(const std::string& key) const { return std::filesystem::exists(path / key); }
	};

	void FolderReadTest()
	{
		TempDir d;
		d.Put("qeynos/Captain_Tillin.lua", "quest.data(\"qeynos/Captain_Tillin\")\n");
		d.Put("lua_modules/items.lua", "return {}\n");
		d.Put(".git/HEAD", "ref\n");
		d.Put("quest_data/qeynos/Captain_Tillin.json", Tillin());
		// a hand-written file is stored canonical
		d.Put("quest_data/z/q.json", "{\"format\":1,\"name\":\"z/q\"}");

		hs::quests::ScriptStore::Folder f;
		std::string                     error;
		TEST_ASSERT(hs::quests::ScriptStore::ReadFolder(d.path.string(), f, error));
		TEST_ASSERT_EQUALS(f.scripts.size(), static_cast<size_t>(2)); // quest_data/ and .git are not scripts
		TEST_ASSERT(f.scripts.count("qeynos/Captain_Tillin.lua") == 1);
		TEST_ASSERT_EQUALS(f.data.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(f.data["qeynos/Captain_Tillin"], Tillin());
		TEST_ASSERT_EQUALS(f.data["z/q"], Canon("{\"format\":1,\"name\":\"z/q\"}"));
	}

	// a bad file anywhere fails the read, which Import does before its first database statement: nothing changes
	void FolderBadFileTest()
	{
		auto refused = [](const std::string& key, const std::string& body, const std::string& part) {
			TempDir d;
			d.Put("qeynos/Captain_Tillin.lua", "-- script\n");
			d.Put("quest_data/qeynos/Captain_Tillin.json", Tillin());
			d.Put(key, body);
			hs::quests::ScriptStore::Folder f;
			std::string                     error;
			const bool                      ok = hs::quests::ScriptStore::ReadFolder(d.path.string(), f, error);
			return !ok && error.find(part) != std::string::npos;
		};
		TEST_ASSERT(refused("quest_data/a/b.json", "{\"format\":1,\"name\":\"a/b\"", "not valid JSON"));
		TEST_ASSERT(refused("quest_data/a/b.json", "{\"format\":1,\"name\":\"a/c\"}", "holds quest [a/c]"));
		TEST_ASSERT(refused("quest_data/README.md", "notes", "is not a quest data file"));
		TEST_ASSERT(refused("quest_data/a b.json", "{}", "is not a quest data file"));
		TEST_ASSERT(refused("quest_data/a/b.json", WithTradeRule("{\"items\":[{\"item\":0}]}"), "trade[0].items[0].item"));
		TEST_ASSERT(refused("quest_data/a.json/b.json", "{\"format\":1,\"name\":\"a.json/b\"}", "is not a quest data file"));
	}

	void FolderExportTest()
	{
		hs::quests::ScriptStore::Folder f;
		f.scripts["qeynos/Captain_Tillin.lua"] = "quest.data(\"qeynos/Captain_Tillin\")\n";
		f.data["qeynos/Captain_Tillin"]       = Tillin();
		f.data["qeynos2/Aenia_Ghenson"]       = Full();

		TempDir d;
		d.Put("quest_data/old/Removed.json", "{}");     // a quest deleted since the last export
		d.Put("old/Removed.lua", "-- gone\n");          // a script deleted since
		d.Put("quest_data/qeynos2/Aenia_Ghenson.json", "{}"); // changed
		d.Put(".git/config", "keep\n");

		hs::quests::ScriptStore::Report report;
		std::string                     error;
		TEST_ASSERT(hs::quests::ScriptStore::WriteFolder(d.path.string(), f, report, error));
		TEST_ASSERT_EQUALS(report.added, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(report.removed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(report.data_added, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(report.data_changed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(report.data_removed, static_cast<size_t>(1));
		TEST_ASSERT(!d.Has("quest_data/old/Removed.json"));
		TEST_ASSERT(!d.Has("quest_data/old")); // emptied folders go too
		TEST_ASSERT(!d.Has("old/Removed.lua"));
		TEST_ASSERT(d.Has(".git/config"));
		TEST_ASSERT_EQUALS(d.Get("quest_data/qeynos/Captain_Tillin.json"), Tillin());
		TEST_ASSERT_EQUALS(d.Get("quest_data/qeynos2/Aenia_Ghenson.json"), Full());

		// export, import, export: the second import reads what was written, the second export changes nothing
		hs::quests::ScriptStore::Folder back;
		TEST_ASSERT(hs::quests::ScriptStore::ReadFolder(d.path.string(), back, error));
		TEST_ASSERT(back.scripts == f.scripts);
		TEST_ASSERT(back.data == f.data);
		hs::quests::ScriptStore::Report again;
		TEST_ASSERT(hs::quests::ScriptStore::WriteFolder(d.path.string(), back, again, error));
		TEST_ASSERT_EQUALS(again.same, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(again.data_same, static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(again.added + again.changed + again.removed, static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(again.data_added + again.data_changed + again.data_removed, static_cast<size_t>(0));
	}
	// quests:import --expect (quest-data.md 11.7): what the database holds against the folder a Q8 batch was
	// converted from; any script or draft that differs, is missing or is extra is named
	void ImportExpectTest()
	{
		using Store = hs::quests::ScriptStore;
		Store::Folder expect;
		expect.scripts["qeynos/Captain_Tillin.lua"] = "quest.data(\"qeynos/Captain_Tillin\")\n";
		expect.scripts["global/global_player.lua"]  = "-- player\n";
		expect.data["qeynos/Captain_Tillin"]       = Tillin();

		std::map<std::string, std::string> index, drafts;
		for (const auto& [k, body] : expect.scripts) {
			index[k] = Store::Checksum(body);
		}
		drafts = expect.data;
		TEST_ASSERT(Store::Differences(index, drafts, expect).empty());

		// a publish since: one script changed, one added, a draft changed and one added
		auto i2 = index, d2 = drafts;
		i2["qeynos/Captain_Tillin.lua"] = Store::Checksum("-- edited\n");
		i2["qeynos2/New.lua"]           = Store::Checksum("-- new\n");
		d2["qeynos/Captain_Tillin"]     = Full();
		d2["z/q"]                       = Canon("{\"format\":1,\"name\":\"z/q\"}");
		const std::vector<std::string> want{
			"qeynos/Captain_Tillin.lua", "qeynos2/New.lua", "quest_data/qeynos/Captain_Tillin.json", "quest_data/z/q.json"
		};
		TEST_ASSERT(Store::Differences(i2, d2, expect) == want);

		// deletes since
		auto i3 = index, d3 = drafts;
		i3.erase("global/global_player.lua");
		d3.clear();
		const std::vector<std::string> gone{"global/global_player.lua", "quest_data/qeynos/Captain_Tillin.json"};
		TEST_ASSERT(Store::Differences(i3, d3, expect) == gone);
	}

	// the audit row of each draft an import writes or deletes (quest-data.md 9)
	void ImportAuditTest()
	{
		using Store = hs::quests::ScriptStore;
		auto add = Store::DraftAudit("qeynos/Captain_Tillin", std::nullopt, Tillin(), "quests:import (eq)", "/q/after");
		TEST_ASSERT_EQUALS(add.action, std::string("quest_data.import"));
		TEST_ASSERT_EQUALS(add.source, std::string("cli-local"));
		TEST_ASSERT_EQUALS(add.admin_name, std::string("quests:import (eq)"));
		TEST_ASSERT_EQUALS(add.target_type, std::string("hs_quest"));
		TEST_ASSERT_EQUALS(add.target_key, std::string("{\"name\":\"qeynos/Captain_Tillin\"}"));
		TEST_ASSERT(!add.before.has_value());
		TEST_ASSERT(add.after.has_value() && *add.after == Tillin());
		TEST_ASSERT(add.message.find("added") == 0);
		TEST_ASSERT(add.message.find("/q/after") != std::string::npos);

		auto change = Store::DraftAudit("a/b", Full(), Tillin(), "w", "d");
		TEST_ASSERT(change.before.has_value() && *change.before == Full());
		TEST_ASSERT(change.message.find("changed") == 0);

		auto del = Store::DraftAudit("a/b", Full(), std::nullopt, "w", "d");
		TEST_ASSERT(!del.after.has_value());
		TEST_ASSERT(del.message.find("removed") == 0);
	}
};
