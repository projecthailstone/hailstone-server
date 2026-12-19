#pragma once

// Fellowship kits as content (common/hailstone/fellowship_kits.h, docs/server/hailstone-native.md section 5):
// the seed in migration 14's SQL, the domain-23 row format, the checks, the catalog filter and the zone's journal
// check.

#include "common/content_feed.h"
#include "common/hailstone/fellowship_kits.h"
#include "cppunit/cpptest.h"

#include <map>
#include <set>
#include <string>
#include <vector>

class FellowshipKitsTest : public Test::Suite {
public:
	FellowshipKitsTest()
	{
		TEST_ADD(FellowshipKitsTest::SeedTest);
		TEST_ADD(FellowshipKitsTest::SeedEqualsOldArrayTest);
		TEST_ADD(FellowshipKitsTest::RoundTripTest);
		TEST_ADD(FellowshipKitsTest::MaterialTest);
		TEST_ADD(FellowshipKitsTest::BadRowsTest);
		TEST_ADD(FellowshipKitsTest::ValidateKitsTest);
		TEST_ADD(FellowshipKitsTest::CategoryTest);
		TEST_ADD(FellowshipKitsTest::InCategoriesTest);
		TEST_ADD(FellowshipKitsTest::DisabledTest);
		TEST_ADD(FellowshipKitsTest::SortTest);
		TEST_ADD(FellowshipKitsTest::ParseSeedTest);
		TEST_ADD(FellowshipKitsTest::JournalMatchTest);
		TEST_ADD(FellowshipKitsTest::ResolveCleanTest);
		TEST_ADD(FellowshipKitsTest::ResolveNoJournalTest);
		TEST_ADD(FellowshipKitsTest::ResolveMismatchTest);
		TEST_ADD(FellowshipKitsTest::ResolveCategoriesTest);
	}

private:
	using Kit = hailstone::fellowship::Kit;

	struct Old {
		uint8_t  category;
		uint32_t kit_id;
		uint32_t spell_id;
		uint32_t dbstr_id;
	};

	// zone/fellowship.cpp's kFellowshipKits before slice N7a, in its order.
	static const std::vector<Old>& OldArray()
	{
		static const std::vector<Old> rows = {
			{1, 1, 0, 41678}, {7, 7370, 7370, 42297}, {7, 7613, 7613, 42313}, {7, 7354, 7354, 42265},
			{7, 7368, 7368, 42289}, {7, 7367, 7367, 42293}, {7, 7357, 7357, 42271}, {7, 7616, 7616, 41676},
			{7, 7366, 7366, 42291}, {7, 7355, 7355, 42267}, {7, 7371, 7371, 42299}, {7, 7358, 7358, 42273},
			{7, 7369, 7369, 42295}, {7, 7356, 7356, 42269}, {7, 7364, 7364, 42285}, {7, 7359, 7359, 42275},
			{7, 7617, 7617, 41677}, {7, 7362, 7362, 42281}, {7, 7361, 7361, 42279}, {7, 7360, 7360, 42277},
			{6, 7389, 7389, 41569}, {6, 7391, 7391, 41571}, {6, 7372, 7372, 41552}, {6, 7373, 7373, 41553},
			{6, 7387, 7387, 41567}, {6, 7399, 7399, 41579}, {6, 7374, 7374, 41554}, {6, 7388, 7388, 41568},
			{6, 7375, 7375, 41555}, {6, 7394, 7394, 41574}, {6, 7605, 7605, 41584}, {6, 7390, 7390, 41570},
			{6, 7396, 7396, 41576}, {6, 7601, 7601, 41580}, {6, 7376, 7376, 41556}, {6, 7603, 7603, 41582},
			{6, 7386, 7386, 41566}, {6, 7377, 7377, 41557}, {6, 7378, 7378, 41558}, {6, 7379, 7379, 41559},
			{6, 7380, 7380, 41560}, {6, 7381, 7381, 41561}, {6, 7395, 7395, 41575}, {6, 7382, 7382, 41562},
			{6, 7602, 7602, 41581}, {6, 7606, 7606, 41585}, {6, 7397, 7397, 41577}, {6, 7398, 7398, 41578},
			{6, 7392, 7392, 41572}, {6, 7604, 7604, 41583}, {6, 7383, 7383, 41563}, {6, 7384, 7384, 41564},
			{6, 7393, 7393, 41573}, {6, 7385, 7385, 41565},
		};
		return rows;
	}

	static Kit MakeKit(uint32_t id, uint8_t category, const std::string& name = "A kit")
	{
		Kit k;
		k.kit_id   = id;
		k.category = category;
		k.spell_id = id;
		k.dbstr_id = 100;
		k.name     = name;
		return k;
	}

	void SeedTest()
	{
		namespace fs = hailstone::fellowship;
		std::vector<Kit>               kits;
		std::map<uint8_t, std::string> categories;
		std::string                    error;
		TEST_ASSERT(fs::ParseSeed(fs::kSeedSql, kits, categories, error));
		TEST_ASSERT_EQUALS(error, std::string());
		TEST_ASSERT_EQUALS(kits.size(), static_cast<size_t>(54));

		std::map<uint8_t, int> per;
		for (const auto& k : kits) {
			++per[k.category];
			TEST_ASSERT(!k.has_material); // NULL: the rule's item
			TEST_ASSERT(k.enabled);
			TEST_ASSERT(fs::ValidateKit(k, error));
		}
		TEST_ASSERT_EQUALS(per[fs::kCategoryGeneral], 1);
		TEST_ASSERT_EQUALS(per[fs::kCategoryIllusion], 34);
		TEST_ASSERT_EQUALS(per[fs::kCategoryBuff], 19);

		TEST_ASSERT_EQUALS(categories.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(categories[1], std::string("Type: General"));
		TEST_ASSERT_EQUALS(categories[6], std::string("Type: Illusions"));
		TEST_ASSERT_EQUALS(categories[7], std::string("Type: Buffs"));

		std::set<uint8_t> ids;
		for (const auto& [id, label] : categories) {
			ids.insert(id);
		}
		TEST_ASSERT(fs::ValidateKits(kits, ids, error));

		// the quote in a name survives ('' in the SQL)
		const auto* eci = fs::FindKit(kits, 7367);
		TEST_ASSERT(eci != nullptr);
		TEST_ASSERT_EQUALS(eci->name, std::string("Empowered Fellowship: E'ci"));

		// SeedKits is the same list, in catalog order
		TEST_ASSERT_EQUALS(fs::SeedKits().size(), static_cast<size_t>(54));
		TEST_ASSERT_EQUALS(fs::SeedKits().front().kit_id, static_cast<uint32_t>(1));
	}

	void SeedEqualsOldArrayTest()
	{
		namespace fs = hailstone::fellowship;
		const auto& seed = fs::SeedKits();
		const auto& old  = OldArray();
		TEST_ASSERT_EQUALS(seed.size(), old.size());
		for (size_t i = 0; i < old.size() && i < seed.size(); ++i) {
			// the sort column keeps the array's order
			TEST_ASSERT_EQUALS(seed[i].kit_id, old[i].kit_id);
			TEST_ASSERT_EQUALS(seed[i].spell_id, old[i].spell_id);
			TEST_ASSERT_EQUALS(seed[i].dbstr_id, old[i].dbstr_id);
			TEST_ASSERT_EQUALS(static_cast<int>(seed[i].category), static_cast<int>(old[i].category));
			TEST_ASSERT(seed[i].kit_id == seed[i].spell_id || seed[i].spell_id == 0);
		}
	}

	void RoundTripTest()
	{
		namespace fs = hailstone::fellowship;
		std::string error;
		for (const auto& k : fs::SeedKits()) {
			Kit back;
			back.kit_id = k.kit_id;
			TEST_ASSERT(fs::Decode(fs::Encode(k), back, error));
			TEST_ASSERT(back == k);
		}

		Kit k  = MakeKit(7370, 7, "Empowered Fellowship: Bertoxxulous");
		k.sort = -5;
		TEST_ASSERT_EQUALS(fs::Encode(k), std::string("7^7370^100^^1^-5^Empowered Fellowship: Bertoxxulous"));
		k.has_material     = true;
		k.material_item_id = 0;
		k.enabled          = false;
		TEST_ASSERT_EQUALS(fs::Encode(k), std::string("7^7370^100^0^0^-5^Empowered Fellowship: Bertoxxulous"));

		uint32_t id = 0;
		TEST_ASSERT(fs::ParseKitKey("7370", id));
		TEST_ASSERT_EQUALS(id, static_cast<uint32_t>(7370));
		TEST_ASSERT(!fs::ParseKitKey("07370", id));
		TEST_ASSERT(!fs::ParseKitKey("", id));
		TEST_ASSERT(!fs::ParseKitKey("-1", id));
		TEST_ASSERT(!fs::ParseKitKey("4294967296", id));
	}

	void MaterialTest()
	{
		namespace fs = hailstone::fellowship;
		std::string error;
		Kit         k;
		// empty: NULL, the rule's item for a kit with a spell
		TEST_ASSERT(fs::Decode("7^7370^0^^1^0^Kit", k, error));
		TEST_ASSERT(!k.has_material);
		TEST_ASSERT_EQUALS(fs::RequiredItem(k, 9999), static_cast<uint32_t>(9999));
		// 0: free, whatever the rule says
		TEST_ASSERT(fs::Decode("7^7370^0^0^1^0^Kit", k, error));
		TEST_ASSERT(k.has_material);
		TEST_ASSERT_EQUALS(fs::RequiredItem(k, 9999), static_cast<uint32_t>(0));
		// its own item
		TEST_ASSERT(fs::Decode("7^7370^0^1234^1^0^Kit", k, error));
		TEST_ASSERT_EQUALS(fs::RequiredItem(k, 9999), static_cast<uint32_t>(1234));
		// no spell, no material: free (the plain campfire)
		TEST_ASSERT(fs::Decode("1^0^41678^^1^0^Fellowship of Honor", k, error));
		TEST_ASSERT_EQUALS(fs::RequiredItem(k, 9999), static_cast<uint32_t>(0));
	}

	void BadRowsTest()
	{
		namespace fs = hailstone::fellowship;
		std::string error;
		Kit         k;
		TEST_ASSERT(!fs::Decode("", k, error));
		TEST_ASSERT(!fs::Decode("7^7370^0^^1^0", k, error));       // 6 fields
		TEST_ASSERT(!fs::Decode("x^7370^0^^1^0^Kit", k, error));   // category
		TEST_ASSERT(!fs::Decode("256^7370^0^^1^0^Kit", k, error)); // category above a byte
		TEST_ASSERT(!fs::Decode("7^-1^0^^1^0^Kit", k, error));     // spell
		TEST_ASSERT(!fs::Decode("7^1^x^^1^0^Kit", k, error));      // description
		TEST_ASSERT(!fs::Decode("7^1^0^ ^1^0^Kit", k, error));     // material
		TEST_ASSERT(!fs::Decode("7^1^0^^2^0^Kit", k, error));      // enabled
		TEST_ASSERT(!fs::Decode("7^1^0^^1^40000^Kit", k, error));  // sort
		TEST_ASSERT(!error.empty());

		// a name holding '^' decodes (the name is the rest) but fails its check
		TEST_ASSERT(fs::Decode("7^1^0^^1^0^A^B", k, error));
		k.kit_id = 1;
		TEST_ASSERT_EQUALS(k.name, std::string("A^B"));
		TEST_ASSERT(!fs::ValidateKit(k, error));

		k = MakeKit(1, 7);
		TEST_ASSERT(fs::ValidateKit(k, error));
		k.kit_id = 0;
		TEST_ASSERT(!fs::ValidateKit(k, error));
		k = MakeKit(1, 0);
		TEST_ASSERT(!fs::ValidateKit(k, error));
		k = MakeKit(1, 32);
		TEST_ASSERT(!fs::ValidateKit(k, error));
		k = MakeKit(1, 7, "");
		TEST_ASSERT(!fs::ValidateKit(k, error));
		k = MakeKit(1, 7, std::string(63, 'n'));
		TEST_ASSERT(fs::ValidateKit(k, error));
		k = MakeKit(1, 7, std::string(64, 'n'));
		TEST_ASSERT(!fs::ValidateKit(k, error));
		k = MakeKit(1, 7, "line\nend");
		TEST_ASSERT(!fs::ValidateKit(k, error));
		k = MakeKit(1, 7, std::string("nul\0x", 5));
		TEST_ASSERT(!fs::ValidateKit(k, error));
	}

	void ValidateKitsTest()
	{
		namespace fs = hailstone::fellowship;
		std::string             error;
		const std::set<uint8_t> cats = {1, 6, 7};
		std::vector<Kit>        kits = {MakeKit(1, 1), MakeKit(2, 6), MakeKit(3, 7)};
		TEST_ASSERT(fs::ValidateKits(kits, cats, error));
		// a category that is not a row
		kits.push_back(MakeKit(4, 2));
		TEST_ASSERT(!fs::ValidateKits(kits, cats, error));
		TEST_ASSERT(error.find("category 2") != std::string::npos);
		kits.pop_back();
		// an id twice
		kits.push_back(MakeKit(3, 7));
		TEST_ASSERT(!fs::ValidateKits(kits, cats, error));
		kits.pop_back();
		// at most 1,000
		std::vector<Kit> many;
		for (uint32_t i = 1; i <= fs::kMaxKits; ++i) {
			many.push_back(MakeKit(i, 7));
		}
		TEST_ASSERT(fs::ValidateKits(many, cats, error));
		many.push_back(MakeKit(5000, 7));
		TEST_ASSERT(!fs::ValidateKits(many, cats, error));
	}

	void CategoryTest()
	{
		namespace fs = hailstone::fellowship;
		std::string error;
		uint8_t     id = 0;
		TEST_ASSERT(fs::ValidateCategory("6", "Type: Illusions", id, error));
		TEST_ASSERT_EQUALS(static_cast<int>(id), 6);
		TEST_ASSERT(fs::ValidateCategory("31", std::string(64, 'l'), id, error));
		TEST_ASSERT(!fs::ValidateCategory("0", "Zero", id, error));
		TEST_ASSERT(!fs::ValidateCategory("32", "Too high", id, error));
		TEST_ASSERT(!fs::ValidateCategory("x", "Not a number", id, error));
		TEST_ASSERT(!fs::ValidateCategory("1", "", id, error));
		TEST_ASSERT(!fs::ValidateCategory("1", std::string(65, 'l'), id, error));
		TEST_ASSERT(!fs::ValidateCategory("1", "two\r\nlines", id, error));
	}

	void InCategoriesTest()
	{
		namespace fs = hailstone::fellowship;
		const auto& seed  = fs::SeedKits();
		const auto  count = [&](uint32_t mask) { return fs::InCategories(seed, mask).size(); };
		TEST_ASSERT_EQUALS(count(1u << 6), static_cast<size_t>(34));
		TEST_ASSERT_EQUALS(count(1u << 7), static_cast<size_t>(19));
		TEST_ASSERT_EQUALS(count(1u << 1), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(count((1u << 6) | (1u << 7)), static_cast<size_t>(53));
		// live's "1/2" file: Illusions asks for 2, which no kit has
		TEST_ASSERT_EQUALS(count(1u << 2), static_cast<size_t>(0));
		// every category
		TEST_ASSERT_EQUALS(count(0), static_cast<size_t>(54));
		TEST_ASSERT_EQUALS(count(0xFFFFFFFFu), static_cast<size_t>(54));
		// in the list's order
		const auto general = fs::InCategories(seed, 1u << 1);
		TEST_ASSERT_EQUALS(general.front()->kit_id, static_cast<uint32_t>(1));
	}

	void DisabledTest()
	{
		namespace fs = hailstone::fellowship;
		auto kits = fs::SeedKits();
		for (auto& k : kits) {
			if (k.kit_id == 7389) {
				k.enabled = false;
			}
		}
		// the loader keeps it: existing camps resolve it
		const auto* k = fs::FindKit(kits, 7389);
		TEST_ASSERT(k != nullptr);
		TEST_ASSERT_EQUALS(k->spell_id, static_cast<uint32_t>(7389));
		// the catalog skips it
		TEST_ASSERT_EQUALS(fs::InCategories(kits, 1u << 6).size(), static_cast<size_t>(33));
		TEST_ASSERT_EQUALS(fs::InCategories(kits, 0).size(), static_cast<size_t>(53));
		for (const auto* offered : fs::InCategories(kits, 0)) {
			TEST_ASSERT(offered->kit_id != 7389);
		}
		// and it still passes the checks
		std::string error;
		TEST_ASSERT(fs::ValidateKits(kits, {1, 6, 7}, error));
	}

	void SortTest()
	{
		namespace fs = hailstone::fellowship;
		std::vector<Kit> kits = {MakeKit(30, 7), MakeKit(10, 7), MakeKit(20, 7)};
		kits[0].sort = -1;
		fs::SortKits(kits);
		TEST_ASSERT_EQUALS(kits[0].kit_id, static_cast<uint32_t>(30)); // lowest sort
		TEST_ASSERT_EQUALS(kits[1].kit_id, static_cast<uint32_t>(10)); // then by id
		TEST_ASSERT_EQUALS(kits[2].kit_id, static_cast<uint32_t>(20));
	}

	void ParseSeedTest()
	{
		namespace fs = hailstone::fellowship;
		std::vector<Kit>               kits;
		std::map<uint8_t, std::string> cats;
		std::string                    error;
		// backslash escapes and a material
		TEST_ASSERT(fs::ParseSeed(
			"INSERT INTO `hs_fellowship_kits` (a) VALUES (5, 7, 5, 0, 'It\\'s', 12, 0, -3);", kits, cats, error
		));
		TEST_ASSERT_EQUALS(kits.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(kits[0].name, std::string("It's"));
		TEST_ASSERT(kits[0].has_material);
		TEST_ASSERT_EQUALS(kits[0].material_item_id, static_cast<uint32_t>(12));
		TEST_ASSERT(!kits[0].enabled);
		TEST_ASSERT_EQUALS(kits[0].sort, -3);
		// broken tuples
		TEST_ASSERT(!fs::ParseSeed("INSERT INTO `hs_fellowship_kits` (a) VALUES (5, 7, 5, 0, 'open", kits, cats, error));
		TEST_ASSERT(!fs::ParseSeed("INSERT INTO `hs_fellowship_kits` (a) VALUES (5, 7, 5);", kits, cats, error));
		TEST_ASSERT(!fs::ParseSeed("INSERT INTO `hs_fellowship_kit_categories` (a) VALUES (40,'x');", kits, cats, error));
	}

	void JournalMatchTest()
	{
		namespace fs = hailstone::fellowship;
		std::map<std::string, std::string> table = {
			{"1", "1^0^41678^^1^10^Fellowship of Honor"},
			{"7370", "7^7370^42297^^1^20^Empowered Fellowship: Bertoxxulous"},
		};
		fs::Journal journal;
		for (const auto& [key, payload] : table) {
			journal[key] = {3, hs::content::Hash(payload), false};
		}
		journal["9999"] = {2, 0, true}; // a tombstone: absent from the table is right

		auto m = fs::MatchJournal(table, journal, 3);
		TEST_ASSERT(m.Clean());
		TEST_ASSERT_EQUALS(m.taken.size(), static_cast<size_t>(2));
		TEST_ASSERT(fs::MatchJournal(table, journal, 0).Clean()); // 0: any version

		// told an older version than the journal's row: not taken yet
		m = fs::MatchJournal(table, journal, 2);
		TEST_ASSERT_EQUALS(m.mismatched.size(), static_cast<size_t>(2));

		// an edit after the apply
		auto edited    = table;
		edited["7370"] = "7^7370^42297^^0^20^Empowered Fellowship: Bertoxxulous";
		m              = fs::MatchJournal(edited, journal, 3);
		TEST_ASSERT(!m.Clean());
		TEST_ASSERT_EQUALS(m.taken.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(m.mismatched.front(), std::string("7370"));

		// a row added after the apply
		auto added    = table;
		added["7613"] = "7^7613^42313^^1^30^Empowered Fellowship: Celerity";
		m             = fs::MatchJournal(added, journal, 3);
		TEST_ASSERT_EQUALS(m.mismatched.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(m.mismatched.front(), std::string("7613"));

		// a journaled row deleted after the apply
		auto removed = table;
		removed.erase("1");
		m = fs::MatchJournal(removed, journal, 3);
		TEST_ASSERT_EQUALS(m.taken.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(m.mismatched.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(m.mismatched.front(), std::string("1"));

		// a row the journal holds as a tombstone but the table has again
		auto back    = table;
		back["9999"] = "7^9999^0^^1^0^Back";
		TEST_ASSERT(!fs::MatchJournal(back, journal, 3).Clean());
	}

	// A zone read where the table and the journal agree at version 3: kits 1 (general), 7370 (buff, sort 5), 7389
	// (illusion, disabled, sort 2); categories 1, 6 and 7 journaled live.
	static hailstone::fellowship::ZoneLoadInput CleanInput(hailstone::fellowship::ZoneLoadMode mode)
	{
		namespace fs = hailstone::fellowship;
		fs::ZoneLoadInput in;
		in.mode         = mode;
		in.told_version = 3;
		Kit general     = MakeKit(1, fs::kCategoryGeneral, "Fellowship of Honor");
		general.spell_id = 0;
		general.sort     = 9;
		Kit buff         = MakeKit(7370, fs::kCategoryBuff, "Buff");
		buff.sort        = 5;
		Kit illusion     = MakeKit(7389, fs::kCategoryIllusion, "Illusion");
		illusion.sort    = 2;
		illusion.enabled = false;
		for (const auto& k : {general, buff, illusion}) {
			const auto key     = std::to_string(k.kit_id);
			const auto payload = fs::Encode(k);
			in.table[key]      = payload;
			in.kits[key]       = {3, hs::content::Hash(payload), false};
		}
		for (const char* id : {"1", "6", "7"}) {
			in.categories[id] = {1, 0, false};
		}
		return in;
	}

	static std::vector<uint32_t> Ids(const std::vector<Kit>& kits)
	{
		std::vector<uint32_t> ids;
		for (const auto& k : kits) {
			ids.push_back(k.kit_id);
		}
		return ids;
	}

	void ResolveCleanTest()
	{
		namespace fs = hailstone::fellowship;
		using Mode   = fs::ZoneLoadMode;
		using Out    = fs::ZoneLoadOutcome;
		const std::vector<uint32_t> order = {7389, 7370, 1}; // by sort

		for (const auto mode : {Mode::Boot, Mode::BootRetry, Mode::AfterApply}) {
			auto r = fs::ResolveZoneKits(CleanInput(mode));
			TEST_ASSERT(r.outcome == Out::Loaded);
			TEST_ASSERT(r.Clean() && r.Took());
			TEST_ASSERT(Ids(r.kits) == order);
			TEST_ASSERT(!r.kits.front().enabled); // a disabled kit stays in the list
		}

		// told 0: any version
		auto in         = CleanInput(Mode::AfterApply);
		in.told_version = 0;
		TEST_ASSERT(fs::ResolveZoneKits(in).Clean());

		// every kit deleted and applied: a journal of tombstones only is applied content, an empty list (not the seed)
		for (const auto mode : {Mode::Boot, Mode::BootRetry, Mode::AfterApply}) {
			auto gone = CleanInput(mode);
			gone.table.clear();
			for (auto& [key, row] : gone.kits) {
				row.deleted = true;
			}
			auto r = fs::ResolveZoneKits(gone);
			TEST_ASSERT(r.outcome == Out::Loaded);
			TEST_ASSERT(r.kits.empty());
		}
	}

	void ResolveNoJournalTest()
	{
		namespace fs = hailstone::fellowship;
		using Mode   = fs::ZoneLoadMode;
		using Out    = fs::ZoneLoadOutcome;
		const size_t seed = fs::SeedKits().size();

		// no kit rows journaled (never applied): the seed while the list is a boot list, else keep
		auto empty = [](Mode mode) {
			auto in = CleanInput(mode);
			in.kits.clear();
			return fs::ResolveZoneKits(in);
		};
		TEST_ASSERT(empty(Mode::Boot).outcome == Out::Seed);
		TEST_ASSERT_EQUALS(empty(Mode::Boot).kits.size(), seed);
		TEST_ASSERT(!empty(Mode::Boot).Clean()); // read again at the next notice
		TEST_ASSERT(empty(Mode::BootRetry).outcome == Out::Seed);
		TEST_ASSERT(empty(Mode::AfterApply).outcome == Out::Kept);
		TEST_ASSERT(empty(Mode::AfterApply).kits.empty());

		// the journal cannot be read: the seed at boot only
		auto unread = [](Mode mode) {
			auto in          = CleanInput(mode);
			in.journal_read  = false;
			in.journal_error = "hs_content_feed could not be read";
			return fs::ResolveZoneKits(in);
		};
		TEST_ASSERT(unread(Mode::Boot).outcome == Out::Seed);
		TEST_ASSERT(unread(Mode::BootRetry).outcome == Out::Kept);
		TEST_ASSERT(unread(Mode::AfterApply).outcome == Out::Kept);
		TEST_ASSERT(unread(Mode::AfterApply).message.find("could not be read") != std::string::npos);

		// the table cannot be read: likewise
		auto no_table = [](Mode mode) {
			auto in        = CleanInput(mode);
			in.table_read  = false;
			in.table_error = "hs_fellowship_kits could not be read";
			return fs::ResolveZoneKits(in);
		};
		TEST_ASSERT(no_table(Mode::Boot).outcome == Out::Seed);
		TEST_ASSERT(no_table(Mode::BootRetry).outcome == Out::Kept);
		TEST_ASSERT(no_table(Mode::AfterApply).outcome == Out::Kept);
	}

	void ResolveMismatchTest()
	{
		namespace fs = hailstone::fellowship;
		using Mode   = fs::ZoneLoadMode;
		using Out    = fs::ZoneLoadOutcome;

		// kit 7370 edited since the apply: at boot it is left out, after an apply the old list is kept
		for (const auto mode : {Mode::Boot, Mode::BootRetry, Mode::AfterApply}) {
			auto in = CleanInput(mode);
			Kit  k;
			std::string error;
			TEST_ASSERT(fs::Decode(in.table["7370"], k, error));
			k.kit_id        = 7370;
			k.sort          = 99;
			in.table["7370"] = fs::Encode(k);
			auto r           = fs::ResolveZoneKits(in);
			if (mode == Mode::AfterApply) {
				TEST_ASSERT(r.outcome == Out::Kept);
				TEST_ASSERT(r.kits.empty());
				TEST_ASSERT(r.message.find("7370") != std::string::npos);
			}
			else {
				TEST_ASSERT(r.outcome == Out::Partial);
				TEST_ASSERT(!r.Clean() && r.Took());
				TEST_ASSERT(Ids(r.kits) == std::vector<uint32_t>({7389, 1}));
				TEST_ASSERT(r.message.find("7370") != std::string::npos);
			}
		}

		// a row journaled at a version newer than the zone was told: not taken yet
		for (const auto mode : {Mode::Boot, Mode::AfterApply}) {
			auto in            = CleanInput(mode);
			in.kits["1"].version = 4;
			auto r             = fs::ResolveZoneKits(in);
			if (mode == Mode::AfterApply) {
				TEST_ASSERT(r.outcome == Out::Kept);
			}
			else {
				TEST_ASSERT(r.outcome == Out::Partial);
				TEST_ASSERT(Ids(r.kits) == std::vector<uint32_t>({7389, 7370}));
			}
		}

		// a journaled kit the table lost: absent from a boot list, the old list kept after an apply
		auto lost = CleanInput(Mode::Boot);
		lost.table.erase("7389");
		auto r = fs::ResolveZoneKits(lost);
		TEST_ASSERT(r.outcome == Out::Partial);
		TEST_ASSERT(Ids(r.kits) == std::vector<uint32_t>({7370, 1}));
		lost.mode = Mode::AfterApply;
		TEST_ASSERT(fs::ResolveZoneKits(lost).outcome == Out::Kept);

		// a row the table has that the journal lacks (added since): left out at boot
		auto added = CleanInput(Mode::BootRetry);
		added.table["7391"] = fs::Encode(MakeKit(7391, fs::kCategoryIllusion));
		r = fs::ResolveZoneKits(added);
		TEST_ASSERT(r.outcome == Out::Partial);
		TEST_ASSERT_EQUALS(r.kits.size(), static_cast<size_t>(3));
	}

	void ResolveCategoriesTest()
	{
		namespace fs = hailstone::fellowship;
		using Mode   = fs::ZoneLoadMode;
		using Out    = fs::ZoneLoadOutcome;

		// category 6 not live in the journal: the kits are invalid; the seed at boot, keep otherwise
		auto no_six = [](Mode mode, bool tombstone) {
			auto in = CleanInput(mode);
			if (tombstone) {
				in.categories["6"].deleted = true;
			}
			else {
				in.categories.erase("6");
			}
			return fs::ResolveZoneKits(in);
		};
		for (const bool tombstone : {false, true}) {
			TEST_ASSERT(no_six(Mode::Boot, tombstone).outcome == Out::Seed);
			TEST_ASSERT(no_six(Mode::BootRetry, tombstone).outcome == Out::Kept);
			TEST_ASSERT(no_six(Mode::AfterApply, tombstone).outcome == Out::Kept);
			TEST_ASSERT(no_six(Mode::AfterApply, tombstone).message.find("7389") != std::string::npos);
		}

		// a payload that does not decode though its hash matches (the journal was written from it)
		auto bad          = CleanInput(Mode::AfterApply);
		bad.table["7370"] = "not a kit";
		bad.kits["7370"].hash = hs::content::Hash(bad.table["7370"]);
		TEST_ASSERT(fs::ResolveZoneKits(bad).outcome == Out::Kept);
		bad.mode = Mode::Boot;
		TEST_ASSERT(fs::ResolveZoneKits(bad).outcome == Out::Seed);
	}
};
