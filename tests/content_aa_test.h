#pragma once

// Slice R5 of the content registry (docs/server/content-registry.md 6.4 and 9.3): AAs live. The four AA tables are
// journaled as domains 18-21; a version that changed any of them writes an AA file built from the rows it holds
// (AaForState), checked by the rules of 6.4 (CheckAa, CheckAaDeletes); zones build their maps from it
// (AA::BuildAlternateAdvancement, as the old table loader did) and resend only the abilities that changed
// (AaChangedAbilities, ClientContentQueue::AddAbilities). RunApply runs against AaStore, a content database in memory,
// and writes real segment files under the temp folder.

#include "common/content_aa.h"
#include "common/content_apply.h"
#include "common/content_build.h"
#include "common/content_feed.h"
#include "common/content_history.h"
#include "common/content_publish.h"
#include "common/content_registry.h"
#include "common/content_validate.h"
#include "common/database.h"
#include "common/item_refresh.h"
#include "common/repositories/items_repository.h"
#include "common/strings.h"
#include "cppunit/cpptest.h"
#include "zone/aa_build.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

class ContentAaTest : public Test::Suite {
public:
	ContentAaTest()
	{
		TEST_ADD(ContentAaTest::AaFileTest);
		TEST_ADD(ContentAaTest::AaValidateTest);
		TEST_ADD(ContentAaTest::AaBuildTest);
		TEST_ADD(ContentAaTest::AaResendTest);
		TEST_ADD(ContentAaTest::AaResetTest);
		TEST_ADD(ContentAaTest::AaPublishTest);
		TEST_ADD(ContentAaTest::AaKeyHashSqlTest);
	}

	~ContentAaTest() override
	{
		std::error_code ec;
		std::filesystem::remove_all(Root(), ec);
	}

private:
	using AaData = hs::content::AaData;
	using Items  = ItemsRepository::Items;
	using Rows   = hs::content::Rows;
	using State  = hs::content::State;
	using Kind   = hs::content::ApplyKind;

	static constexpr uint64 kSet = 0x5a5a00001234aa55ull;

	static std::string Root()
	{
#ifndef _WIN32
		const auto pid = static_cast<long>(::getpid());
#else
		const long pid = 0;
#endif
		return (std::filesystem::temp_directory_path() / ("hs_content_aa_test_" + std::to_string(pid))).string();
	}

	// ---- rows ----

	static AaData::Ability Ability(uint32 id, int32 first_rank, uint8 enabled = 1, const std::string& name = "")
	{
		AaData::Ability a;
		a.id            = id;
		a.name          = name.empty() ? "Ability " + std::to_string(id) : name;
		a.classes       = 0xFFFF;
		a.races         = 0xFFFF;
		a.deities       = 0x1FFFF;
		a.first_rank_id = first_rank;
		a.enabled       = enabled;
		a.type          = 1;
		a.category      = -1;
		return a;
	}

	static AaData::Rank Rank(uint32 id, int32 prev, int32 next, int32 cost = 3)
	{
		AaData::Rank r;
		r.id               = id;
		r.upper_hotkey_sid = -1;
		r.lower_hotkey_sid = -1;
		r.title_sid        = -1;
		r.desc_sid         = -1;
		r.cost             = cost;
		r.level_req        = 1;
		r.spell            = -1;
		r.prev_id          = prev;
		r.next_id          = next;
		return r;
	}

	// Ability 7 (ranks 100 -> 101, a max-HP effect on each), ability 8 (rank 200), rank 101 needs one point of 8.
	static AaData StockAa()
	{
		AaData aa;
		aa.abilities = {Ability(7, 100), Ability(8, 200)};
		aa.ranks     = {Rank(100, -1, 101), Rank(101, 100, -1), Rank(200, -1, -1, 1)};
		aa.effects   = {{100, 1, 69, 50, 0}, {101, 1, 69, 100, 0}, {200, 1, 2, 5, 0}};
		aa.prereqs   = {{101, 8, 1}};
		return aa;
	}

	static std::string AbilityText(const AaData::Ability& a)
	{
		return fmt::format(
			"{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", a.id, a.name, a.category, a.classes, a.races,
			a.drakkin_heritage, a.deities, a.status, a.type, a.charges, a.grant_only, a.first_rank_id, a.enabled,
			a.reset_on_death, a.auto_grant_enabled
		);
	}

	static std::string RankText(const AaData::Rank& r)
	{
		return fmt::format(
			"{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", r.id, r.upper_hotkey_sid, r.lower_hotkey_sid, r.title_sid,
			r.desc_sid, r.cost, r.level_req, r.spell, r.spell_type, r.recast_time, r.expansion, r.prev_id, r.next_id
		);
	}

	// Domains 18-21 as SQL would hash them: one hash per key (a rank's effects and prerequisites together).
	static void AaRows(const AaData& aa, Rows& rows)
	{
		namespace c = hs::content;
		for (const auto& a : aa.abilities) {
			rows.push_back(c::HashedRow(c::kDomainAaAbility, std::to_string(a.id), c::Hash(AbilityText(a))));
		}
		for (const auto& r : aa.ranks) {
			rows.push_back(c::HashedRow(c::kDomainAaRank, std::to_string(r.id), c::Hash(RankText(r))));
		}
		std::map<uint32, std::string> effects, prereqs;
		for (const auto& e : aa.effects) {
			effects[e.rank_id] += fmt::format("{}|{}|{}|{};", e.slot, e.effect_id, e.base1, e.base2);
		}
		for (const auto& p : aa.prereqs) {
			prereqs[p.rank_id] += fmt::format("{}|{};", p.aa_id, p.points);
		}
		for (const auto& [rank, text] : effects) {
			rows.push_back(c::HashedRow(c::kDomainAaRankEffect, std::to_string(rank), c::Hash(text)));
		}
		for (const auto& [rank, text] : prereqs) {
			rows.push_back(c::HashedRow(c::kDomainAaRankPrereq, std::to_string(rank), c::Hash(text)));
		}
	}

	static uint64 ItemHash(const Items& row)
	{
		std::string text;
		for (const auto& col : hs::content::ItemColumnKinds()) {
			text += hs::content::FindItemColumn(col.name)->text(row);
			text += '\x1f';
		}
		return hs::content::Hash(text);
	}

	// A content database in memory: a few spells, one item, the AA tables (hashed as domains 18-21 unless aa_hashed
	// is off: a server before slice R5).
	class AaStore : public hs::content::ApplyStore {
	public:
		State                  journal;
		Rows                   source;
		std::map<uint32, Items> items;
		AaData                 aa;
		bool                   aa_hashed = true;
		int                    aa_reads  = 0;

		Database& Db() override { return m_db; }
		bool EnsureTables(std::string&) override { return true; }
		bool BeginRead(std::string&) override { return true; }
		void EndRead() override {}
		bool ReadJournal(State& j, std::string&) override
		{
			j = journal;
			return true;
		}
		bool ReadSource(Rows& rows, std::string&) override
		{
			rows = source;
			return true;
		}
		bool Begin(std::string&) override
		{
			m_pending = journal;
			return true;
		}
		bool Commit(std::string&) override { return true; }
		void Rollback() override { journal = m_pending; }
		bool WriteJournalBody(const State& next, const hs::content::Changes& changes, std::string&, hs::content::ApplyContext*) override
		{
			if (changes.fresh) {
				journal.rows.clear();
			}
			for (const auto& key : changes.keys) {
				auto s = next.rows.at(key);
				s.payload.clear();
				journal.rows[key] = s;
			}
			journal.set_id  = next.set_id;
			journal.version = next.version;
			return true;
		}
		bool MarkResend(const std::vector<hs::content::RowKey>&, std::string&) override { return true; }
		int  Lock(uint32, std::string&) override { return 1; }
		void Unlock() override {}
		bool ReadServerRows(Rows& rows, std::string&) override
		{
			for (const auto& [id, row] : items) {
				rows.push_back(hs::content::HashedRow(hs::content::kDomainItems, std::to_string(id), ItemHash(row)));
			}
			if (aa_hashed) {
				AaRows(aa, rows);
			}
			return true;
		}
		bool ReadItems(const std::vector<uint32>& ids, const std::function<void(const Items&)>& each, std::string& error) override
		{
			for (const auto id : ids) {
				const auto it = items.find(id);
				if (it == items.end()) {
					error = "items could not be read";
					return false;
				}
				each(it->second);
			}
			return true;
		}
		bool ReadAa(AaData& out, std::string&) override
		{
			++aa_reads;
			out = aa;
			return true;
		}

	private:
		Database m_db; // never connected
		State    m_pending;
	};

	static hs::content::Row Spell(uint32 id)
	{
		std::vector<std::string> f(hs::content::kSpellLineFields, "0");
		f[0] = std::to_string(id);
		f[1] = "Spell " + std::to_string(id);
		return hs::content::SpellRow(id, Strings::Implode("^", f));
	}

	static void Stock(AaStore& store)
	{
		store.source.clear();
		for (uint32 id = 1; id <= 5; ++id) {
			store.source.push_back(Spell(id));
		}
		auto item  = ItemsRepository::NewEntity();
		item.id    = 1001;
		item.Name  = "Cloth Cap";
		store.items[1001] = item;
		store.aa          = StockAa();
	}

	static hs::content::ApplyInput Input(Kind kind, const std::string& root, hs::content::Pin served = nullptr)
	{
		hs::content::ApplyInput in;
		in.kind            = kind;
		in.who             = kind == Kind::Boot ? "boot" : "Tester";
		in.feed_loaded     = kind != Kind::Boot;
		in.new_set_id      = kSet;
		in.registry_root   = root;
		in.registry_served = std::move(served);
		return in;
	}

	static hs::content::Pin Load(const std::string& root, const hs::content::RegistryOutcome& r)
	{
		std::string error;
		auto        v = hs::content::LoadPublished(root, r.set_id, r.version, r.build_hash, error);
		if (!v) {
			std::fprintf(stderr, "load version %u: %s\n", r.version, error.c_str());
		}
		return v;
	}

	static const AaData::Rank* FindRank(const AaData& aa, uint32 id)
	{
		for (const auto& r : aa.ranks) {
			if (r.id == id) {
				return &r;
			}
		}
		return nullptr;
	}

	static bool HasAbility(const AaData& aa, uint32 id)
	{
		return std::any_of(aa.abilities.begin(), aa.abilities.end(), [&](const auto& a) { return a.id == id; });
	}

	static bool HasError(const hs::content::Findings& f, uint8 domain, const std::string& key, const std::string& text)
	{
		return std::any_of(f.begin(), f.end(), [&](const hs::content::Finding& x) {
			return x.error && x.domain == domain && x.key == key && x.Text().find(text) != std::string::npos;
		});
	}

	static bool HasWarning(const hs::content::Findings& f, uint8 domain, const std::string& key, const std::string& text)
	{
		return std::any_of(f.begin(), f.end(), [&](const hs::content::Finding& x) {
			return !x.error && x.domain == domain && x.key == key && x.Text().find(text) != std::string::npos;
		});
	}

	// ---- tests ----

	// Domains 18-21 are journaled with the rest, and the AA file of each version holds the rows that version holds: a
	// boot writes them, a change of an AA row writes a new AA file (and only then: an item change writes the older
	// one again), new rows join, a delete of an applied ability or rank is refused, an unjournaled store (before R5)
	// serves the tables as they are, and a held row comes from history instead of its table.
	void AaFileTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/file";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		AaStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
		TEST_ASSERT_MSG(boot.registry.ready, boot.registry.note.c_str());
		TEST_ASSERT(boot.registry.aa_rebuilt);
		TEST_ASSERT(store.journal.rows.count(c::RowKey{c::kDomainAaAbility, "7"}));
		TEST_ASSERT(store.journal.rows.count(c::RowKey{c::kDomainAaRank, "101"}));
		TEST_ASSERT(store.journal.rows.count(c::RowKey{c::kDomainAaRankEffect, "100"}));
		TEST_ASSERT(store.journal.rows.count(c::RowKey{c::kDomainAaRankPrereq, "101"}));
		auto v1 = Load(root, boot.registry);
		TEST_ASSERT(v1 != nullptr);
		TEST_ASSERT_EQUALS(v1->Aa().abilities.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(v1->Aa().ranks.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(v1->Aa().effects.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(FindRank(v1->Aa(), 101)->cost, 3);

		// a rank's cost: a new version whose AA file has it, and the ability is the one that changed
		store.aa.ranks[1].cost = 4;
		auto cost              = c::RunApply(store, Input(Kind::Apply, root, v1));
		TEST_ASSERT_MSG(cost.ok, cost.message.c_str());
		TEST_ASSERT(cost.changed);
		TEST_ASSERT_MSG(cost.registry.ready && cost.registry.built, cost.registry.note.c_str());
		TEST_ASSERT(cost.registry.aa_rebuilt);
		TEST_ASSERT(cost.message.find("AA file rebuilt") != std::string::npos);
		auto v2 = Load(root, cost.registry);
		TEST_ASSERT(v2 != nullptr);
		TEST_ASSERT_EQUALS(v2->Number(), static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(FindRank(v2->Aa(), 101)->cost, 4);
		const auto changed = c::AaChangedAbilities(v1->Aa(), v2->Aa());
		TEST_ASSERT_EQUALS(changed.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(changed.front(), static_cast<uint32>(7));

		// an item only: the AA tables are not read for the build, the AA file is the older one again
		store.items[1001].hp = 5;
		const int reads      = store.aa_reads;
		auto      item       = c::RunApply(store, Input(Kind::Apply, root, v2));
		TEST_ASSERT_MSG(item.ok && item.registry.ready, item.message.c_str());
		TEST_ASSERT(!item.registry.aa_rebuilt);
		TEST_ASSERT_EQUALS(store.aa_reads, reads);
		auto v3 = Load(root, item.registry);
		TEST_ASSERT(v3 != nullptr);
		TEST_ASSERT_EQUALS(FindRank(v3->Aa(), 101)->cost, 4);
		TEST_ASSERT(c::AaChangedAbilities(v2->Aa(), v3->Aa()).empty());

		// a new ability with its rank and effect joins
		store.aa.abilities.push_back(Ability(9, 300));
		store.aa.ranks.push_back(Rank(300, -1, -1));
		store.aa.effects.push_back({300, 1, 69, 10, 0});
		auto added = c::RunApply(store, Input(Kind::Apply, root, v3));
		TEST_ASSERT_MSG(added.ok && added.registry.ready, added.message.c_str());
		auto v4 = Load(root, added.registry);
		TEST_ASSERT(v4 != nullptr);
		TEST_ASSERT(HasAbility(v4->Aa(), 9));
		TEST_ASSERT(FindRank(v4->Aa(), 300) != nullptr);
		TEST_ASSERT(c::AaChangedAbilities(v3->Aa(), v4->Aa()) == std::vector<uint32>{9});

		// an applied ability deleted: refused, nothing journaled
		const auto before = store.journal.version;
		auto       kept   = store.aa;
		store.aa.abilities.pop_back();
		auto gone = c::RunApply(store, Input(Kind::Apply, root, v4));
		TEST_ASSERT(!gone.ok);
		TEST_ASSERT_MSG(gone.message.find("enabled = 0") != std::string::npos, gone.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, before);
		store.aa = kept;

		// disabled instead: applied, and the file keeps the row (zones skip it)
		store.aa.abilities.back().enabled = 0;
		auto off = c::RunApply(store, Input(Kind::Apply, root, v4));
		TEST_ASSERT_MSG(off.ok && off.registry.ready, off.message.c_str());
		auto v5 = Load(root, off.registry);
		TEST_ASSERT(v5 != nullptr && HasAbility(v5->Aa(), 9));
		TEST_ASSERT(c::AaChangedAbilities(v4->Aa(), v5->Aa()) == std::vector<uint32>{9});

		// AaForState: a table row the target does not hold is left out; a held key comes from history, all its rows
		{
			State target;
			target.set_id  = kSet;
			target.version = 3;
			for (const auto& k : {
					 c::RowKey{c::kDomainAaAbility, "7"}, c::RowKey{c::kDomainAaRank, "100"}, c::RowKey{c::kDomainAaRank, "101"},
					 c::RowKey{c::kDomainAaRankEffect, "100"}}) {
				target.rows[k].version = 1;
			}
			std::map<c::RowKey, std::string> held;
			held[c::RowKey{c::kDomainAaRank, "101"}] = R"([{"id":"101","upper_hotkey_sid":"-1","lower_hotkey_sid":"-1","title_sid":"-1","desc_sid":"-1","cost":"3","level_req":"1","spell":"-1","spell_type":"0","recast_time":"0","expansion":"0","prev_id":"100","next_id":"-1"}])";
			held[c::RowKey{c::kDomainAaRankEffect, "100"}] =
				R"([{"rank_id":"100","slot":"1","effect_id":"69","base1":"25","base2":"0"},{"rank_id":"100","slot":"2","effect_id":"2","base1":"1","base2":"0"}])";
			AaData      out;
			std::string error;
			TEST_ASSERT_MSG(c::AaForState(store.aa, target, held, out, error), error.c_str());
			TEST_ASSERT_EQUALS(out.abilities.size(), static_cast<size_t>(1)); // 8 and 9 are not in the target
			TEST_ASSERT_EQUALS(out.ranks.size(), static_cast<size_t>(2));
			TEST_ASSERT_EQUALS(FindRank(out, 101)->cost, 3); // history's, not the table's 4
			TEST_ASSERT_EQUALS(out.effects.size(), static_cast<size_t>(2));
			TEST_ASSERT_EQUALS(out.effects[0].base1, 25);
			TEST_ASSERT_EQUALS(out.effects[1].slot, static_cast<uint32>(2));
			TEST_ASSERT(out.prereqs.empty());

			// a target with no AA rows (a journal from before R5): the tables as they are
			State old;
			old.set_id  = kSet;
			old.version = 3;
			TEST_ASSERT(c::AaForState(store.aa, old, {}, out, error));
			TEST_ASSERT_EQUALS(out.abilities.size(), store.aa.abilities.size());
		}

		// a server whose store does not hash AAs (before R5): nothing is journaled, a full build reads the tables
		{
			const std::string root2 = Root() + "/unhashed";
			std::filesystem::remove_all(root2, ec);
			AaStore plain;
			Stock(plain);
			plain.aa_hashed = false;
			auto b = c::RunApply(plain, Input(Kind::Boot, root2));
			TEST_ASSERT_MSG(b.ok && b.registry.ready, b.message.c_str());
			TEST_ASSERT(!c::AaJournaled(plain.journal));
			auto v = Load(root2, b.registry);
			TEST_ASSERT(v != nullptr);
			TEST_ASSERT_EQUALS(v->Aa().abilities.size(), static_cast<size_t>(2));
		}

		// the file itself round-trips
		{
			AaData      parsed;
			std::string error;
			const auto  body = c::SerializeAa(v5->Aa());
			TEST_ASSERT(c::ParseAa(reinterpret_cast<const uint8*>(body.data()), body.size(), parsed, error));
			TEST_ASSERT(c::AaChangedAbilities(v5->Aa(), parsed).empty());
		}
	}

	// The rules of 6.4, each failing once, at the strictness of the rows involved.
	void AaValidateTest()
	{
		namespace c = hs::content;
		const std::unordered_set<uint32> spells  = {1, 2, 3};
		// (type, id): title 1, upper hotkey 2, lower hotkey 3, description 4; 501 is a string of type 6 only
		const std::set<std::pair<int32, int32>> strings = {{4, 500}, {1, 500}, {6, 501}};

		std::map<c::RowKey, c::RowClass> classes;
		const auto ctx_for = [&](bool check_all = false) {
			c::AaCheckContext ctx;
			ctx.check_all = check_all;
			ctx.spells    = &spells;
			ctx.strings   = &strings;
			ctx.class_of  = [&](uint8 d, const std::string& key) -> std::optional<c::RowClass> {
				const auto it = classes.find(c::RowKey{d, key});
				return it == classes.end() ? std::optional<c::RowClass>() : it->second;
			};
			return ctx;
		};
		const auto all_as = [&](const AaData& aa, c::RowClass cls) {
			classes.clear();
			for (const auto& a : aa.abilities) {
				classes[c::RowKey{c::kDomainAaAbility, std::to_string(a.id)}] = cls;
			}
			for (const auto& r : aa.ranks) {
				classes[c::RowKey{c::kDomainAaRank, std::to_string(r.id)}] = cls;
			}
			for (const auto& e : aa.effects) {
				classes[c::RowKey{c::kDomainAaRankEffect, std::to_string(e.rank_id)}] = cls;
			}
			for (const auto& p : aa.prereqs) {
				classes[c::RowKey{c::kDomainAaRankPrereq, std::to_string(p.rank_id)}] = cls;
			}
		};

		// the stock rows pass
		{
			const auto aa = StockAa();
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			TEST_ASSERT_EQUALS(c::CheckAa(aa, ctx_for(), f), static_cast<size_t>(0));
			TEST_ASSERT(f.empty());
		}

		// a chain: the first rank missing; a loop; a rank of another ability; prev_id that disagrees
		{
			auto aa = StockAa();
			aa.abilities[0].first_rank_id = 999;
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "7", "rank 999 does not exist"));
		}
		{
			auto aa = StockAa();
			aa.ranks[1].next_id = 100; // 101 -> 100: a loop
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "7", "loop"));
		}
		{
			auto aa = StockAa();
			aa.ranks[2].next_id = 101; // 200 -> 101, which ability 7 owns
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "8", "chain of ability 7"));
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "7", "chain of ability 8"));
		}
		// the same the other way round: the changed ability has the lower id and starts on an unchanged ability's
		// chain (a copied row); the unchanged owner walks second
		{
			auto aa = StockAa();
			aa.abilities.insert(aa.abilities.begin(), Ability(5, 100));
			all_as(aa, c::RowClass::kUnchanged);
			classes[c::RowKey{c::kDomainAaAbility, "5"}] = c::RowClass::kAdded;
			c::Findings f;
			TEST_ASSERT(c::CheckAa(aa, ctx_for(), f) > 0);
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "5", "rank 100 on its chain is on the chain of ability 7"));
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "7", "chain of ability 5"));
			// a changed rank on the shared chain judges it too, with both abilities unchanged
			all_as(aa, c::RowClass::kUnchanged);
			classes[c::RowKey{c::kDomainAaRank, "101"}] = c::RowClass::kChanged;
			c::Findings g;
			c::CheckAa(aa, ctx_for(), g);
			TEST_ASSERT(HasError(g, c::kDomainAaAbility, "5", "chain of ability 7"));
			// all unchanged: not judged; disabled, the copy walks no chain
			all_as(aa, c::RowClass::kUnchanged);
			c::Findings h;
			c::CheckAa(aa, ctx_for(), h);
			TEST_ASSERT(h.empty());
			aa.abilities[0].enabled = 0;
			all_as(aa, c::RowClass::kAdded);
			c::Findings i;
			TEST_ASSERT_EQUALS(c::CheckAa(aa, ctx_for(), i), static_cast<size_t>(0));
		}
		// enabled is 0 or 1: zones build only 1 (aa_build.cpp), so another value is refused on a changed row, a
		// warning on an unchanged one, and walks no chain
		{
			auto aa = StockAa();
			aa.abilities[0].enabled = 2;
			all_as(aa, c::RowClass::kUnchanged);
			classes[c::RowKey{c::kDomainAaAbility, std::to_string(aa.abilities[0].id)}] = c::RowClass::kChanged;
			c::Findings f;
			TEST_ASSERT(c::CheckAa(aa, ctx_for(), f) > 0);
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, std::to_string(aa.abilities[0].id), "neither 0 nor 1"));
			all_as(aa, c::RowClass::kBaseline);
			c::Findings g;
			c::CheckAa(aa, ctx_for(), g);
			TEST_ASSERT(HasWarning(g, c::kDomainAaAbility, std::to_string(aa.abilities[0].id), "neither 0 nor 1"));
		}

		// rows zones build no maps from: refused when the change touched AA rows, a warning otherwise
		{
			auto aa = StockAa();
			aa.prereqs.clear();
			all_as(aa, c::RowClass::kUnchanged);
			auto ctx    = ctx_for();
			ctx.touched = true;
			c::Findings f;
			TEST_ASSERT_EQUALS(c::CheckAa(aa, ctx, f), static_cast<size_t>(1));
			TEST_ASSERT(HasError(f, c::kDomainAaRankPrereq, "(all)", "no rank prerequisite"));
			aa.abilities[0].enabled = 0;
			aa.abilities[1].enabled = 0;
			c::Findings g;
			c::CheckAa(aa, ctx, g);
			TEST_ASSERT(HasError(g, c::kDomainAaAbility, "(all)", "no enabled ability"));
			c::Findings h;
			TEST_ASSERT_EQUALS(c::CheckAa(aa, ctx_for(), h), static_cast<size_t>(0));
			TEST_ASSERT(HasWarning(h, c::kDomainAaRankPrereq, "(all)", "no rank prerequisite"));
			// no AA rows at all: a server without AAs
			c::Findings none;
			TEST_ASSERT_EQUALS(c::CheckAa(AaData{}, ctx, none), static_cast<size_t>(0));
			TEST_ASSERT(none.empty());
		}
		{
			auto aa = StockAa();
			aa.ranks[1].prev_id = 55;
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaRank, "101", "prev_id 55"));
		}

		// a chain is judged at the strictest of its rows: the ability unchanged, one of its ranks changed
		{
			auto aa = StockAa();
			aa.ranks[1].next_id = 100;
			all_as(aa, c::RowClass::kUnchanged);
			classes[c::RowKey{c::kDomainAaRank, "101"}] = c::RowClass::kChanged;
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "7", "loop"));
			// all unchanged: not judged; with check all a warning
			all_as(aa, c::RowClass::kUnchanged);
			c::Findings g;
			c::CheckAa(aa, ctx_for(), g);
			TEST_ASSERT(g.empty());
			c::CheckAa(aa, ctx_for(true), g);
			TEST_ASSERT(HasWarning(g, c::kDomainAaAbility, "7", "loop"));
			// baseline (the first apply that journals AAs): a warning
			all_as(aa, c::RowClass::kBaseline);
			c::Findings h;
			TEST_ASSERT_EQUALS(c::CheckAa(aa, ctx_for(), h), static_cast<size_t>(0));
			TEST_ASSERT(HasWarning(h, c::kDomainAaAbility, "7", "loop"));
		}

		// a disabled ability's chain is not walked
		{
			auto aa = StockAa();
			aa.abilities[0].first_rank_id = 999;
			aa.abilities[0].enabled       = 0;
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			TEST_ASSERT_EQUALS(c::CheckAa(aa, ctx_for(), f), static_cast<size_t>(0));
		}

		// a rank: its id, its timer, its spell, its strings (a warning)
		{
			auto aa = StockAa();
			aa.ranks[0].spell_type = 100;
			aa.ranks[1].spell      = 44;
			aa.ranks[2].title_sid  = 501; // only a type 6 string 501: blank
			aa.ranks[2].desc_sid   = 500;
			aa.ranks[2].upper_hotkey_sid = 500; // 500 is of types 1 and 4, not 2
			aa.ranks.push_back(Rank(50000, -1, -1));
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaRank, "100", "spell_type"));
			TEST_ASSERT(HasError(f, c::kDomainAaRank, "101", "spell 44 does not exist"));
			TEST_ASSERT(HasError(f, c::kDomainAaRank, "50000", "must be 1 to 49998"));
			TEST_ASSERT(HasWarning(f, c::kDomainAaRank, "200", "title_sid"));
			TEST_ASSERT(!HasWarning(f, c::kDomainAaRank, "200", "desc_sid"));
			TEST_ASSERT(HasWarning(f, c::kDomainAaRank, "200", "upper_hotkey_sid"));
			TEST_ASSERT(!HasWarning(f, c::kDomainAaRank, "200", "lower_hotkey_sid"));
			TEST_ASSERT(!HasError(f, c::kDomainAaRank, "200", "sid"));
			// spell 0 and -1 are "none"; a live spell passes
			aa.ranks[1].spell = 2;
			c::Findings g;
			c::CheckAa(aa, ctx_for(), g);
			TEST_ASSERT(!HasError(g, c::kDomainAaRank, "101", "spell"));
		}

		// an effect whose value holds a spell id (kSpellIdEffects) names a missing spell
		{
			const auto& e  = c::SpellIdEffects().front();
			auto        aa = StockAa();
			c::AaData::Effect bad{100, 2, e.effect, 0, 0};
			(e.slot == c::EffectSlot::kLimit ? bad.base2 : bad.base1) = 77;
			aa.effects.push_back(bad);
			all_as(aa, c::RowClass::kChanged);
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaRankEffect, "100", "spell 77"));
		}

		// a prerequisite names an ability that does not exist; classes past 16
		{
			auto aa = StockAa();
			aa.prereqs.push_back({100, 4242, 1});
			aa.abilities[1].classes = 0x10000;
			all_as(aa, c::RowClass::kAdded);
			c::Findings f;
			c::CheckAa(aa, ctx_for(), f);
			TEST_ASSERT(HasError(f, c::kDomainAaRankPrereq, "100", "ability 4242"));
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "8", "classes"));
		}

		// a delete of an applied ability or rank is refused; of a rank's effects (its key gone) it is not
		{
			State journal, next;
			c::Changes changes;
			for (const auto& k : {
					 c::RowKey{c::kDomainAaAbility, "7"}, c::RowKey{c::kDomainAaRank, "100"},
					 c::RowKey{c::kDomainAaRankEffect, "100"}}) {
				journal.rows[k].version = 1;
				next.rows[k].version    = 2;
				next.rows[k].deleted    = true;
				changes.keys.push_back(k);
			}
			c::Findings f;
			TEST_ASSERT_EQUALS(c::CheckAaDeletes(journal, next, changes, f), static_cast<size_t>(2));
			TEST_ASSERT(HasError(f, c::kDomainAaAbility, "7", "enabled = 0"));
			TEST_ASSERT(HasError(f, c::kDomainAaRank, "100", "enabled = 0"));
		}

		// through an apply: a changed rank with a timer of 100 is refused, nothing journaled
		{
			const std::string root = Root() + "/validate";
			std::error_code   ec;
			std::filesystem::remove_all(root, ec);
			AaStore store;
			Stock(store);
			auto boot = c::RunApply(store, Input(Kind::Boot, root));
			TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
			const auto v = store.journal.version;
			store.aa.ranks[2].spell_type = 100;
			auto bad = c::RunApply(store, Input(Kind::Apply, root, Load(root, boot.registry)));
			TEST_ASSERT(!bad.ok);
			TEST_ASSERT_MSG(bad.message.find("spell_type") != std::string::npos, bad.message.c_str());
			TEST_ASSERT_EQUALS(store.journal.version, v);
			// and a check says so too
			auto check = c::RunApply(store, Input(Kind::Check, ""));
			TEST_ASSERT(!check.ok);
			store.aa.ranks[2].spell_type = 0;
			store.aa.ranks[2].cost       = 2;
			auto good = c::RunApply(store, Input(Kind::Check, ""));
			TEST_ASSERT_MSG(good.ok, good.message.c_str());
			TEST_ASSERT_MSG(good.message.find("AA rows: 0 added, 1 changed") != std::string::npos, good.message.c_str());
		}
	}

	// ---- the old loader (ZoneDatabase::LoadAlternateAdvancementAbilities and Zone::LoadAlternateAdvancement before
	// slice R5), on repository rows instead of table reads ----

	struct OldRows {
		std::vector<AaAbilityRepository::AaAbility>         abilities;
		std::vector<AaRanksRepository::AaRanks>             ranks;
		std::vector<AaRankEffectsRepository::AaRankEffects> effects;
		std::vector<AaRankPrereqsRepository::AaRankPrereqs> prereqs;
	};

	static bool OldLoad(const OldRows& in, AA::AbilityMap& abilities, AA::RankMap& ranks)
	{
		abilities.clear();
		for (const auto& e : in.abilities) {
			if (e.enabled != 1) {
				continue; // GetWhere("`enabled` = 1")
			}
			auto a                = new AA::Ability;
			a->id                 = e.id;
			a->name               = e.name;
			a->category           = e.category;
			a->classes            = e.classes << 1;
			a->races              = e.races;
			a->deities            = e.deities;
			a->drakkin_heritage   = e.drakkin_heritage;
			a->status             = e.status;
			a->type               = e.type;
			a->charges            = e.charges;
			a->grant_only         = e.grant_only;
			a->reset_on_death     = e.reset_on_death;
			a->auto_grant_enabled = e.auto_grant_enabled;
			a->first_rank_id      = e.first_rank_id;
			a->first              = nullptr;
			abilities[a->id]      = std::unique_ptr<AA::Ability>(a);
		}
		if (abilities.empty()) {
			return false;
		}
		ranks.clear();
		for (const auto& e : in.ranks) {
			auto r              = new AA::Rank;
			r->id               = e.id;
			r->upper_hotkey_sid = e.upper_hotkey_sid;
			r->lower_hotkey_sid = e.lower_hotkey_sid;
			r->title_sid        = e.title_sid;
			r->desc_sid         = e.desc_sid;
			r->cost             = e.cost;
			r->level_req        = e.level_req;
			r->spell            = e.spell;
			r->spell_type       = e.spell_type;
			r->recast_time      = e.recast_time;
			r->next_id          = e.next_id;
			r->expansion        = e.expansion;
			r->base_ability     = nullptr;
			r->total_cost       = 0;
			r->prev_id          = -1;
			r->next             = nullptr;
			r->prev             = nullptr;
			r->current_value    = 0; // left unset by the old loader for a rank on no chain
			ranks[r->id]        = std::unique_ptr<AA::Rank>(r);
		}
		if (ranks.empty() || in.effects.empty()) {
			return false;
		}
		for (const auto& e : in.effects) {
			AA::RankEffect f;
			f.slot        = e.slot;
			f.effect_id   = e.effect_id;
			f.base_value  = e.base1;
			f.limit_value = e.base2;
			if (f.slot < 1) {
				continue;
			}
			if (ranks.count(e.rank_id) > 0) {
				ranks[e.rank_id]->effects.push_back(f);
			}
		}
		if (in.prereqs.empty()) {
			return false;
		}
		for (const auto& e : in.prereqs) {
			if (e.aa_id <= 0 || e.points <= 0) {
				continue;
			}
			if (ranks.count(e.rank_id) > 0) {
				ranks[e.rank_id]->prereqs[e.aa_id] = e.points;
			}
		}
		const auto get = [&](int id) -> AA::Rank* {
			const auto it = ranks.find(id);
			return it == ranks.end() ? nullptr : it->second.get();
		};
		for (const auto& ability : abilities) {
			ability.second->first = get(ability.second->first_rank_id);
			AA::Rank* current = ability.second->first;
			int       i       = 1;
			int       prev_id = -1;
			while (current) {
				current->prev_id       = prev_id;
				current->prev          = get(current->prev_id);
				current->next          = get(current->next_id);
				current->base_ability  = ability.second.get();
				current->current_value = i;
				if (current->prev) {
					current->total_cost = current->cost + current->prev->total_cost;
					for (auto& prev_prereq : current->prev->prereqs) {
						auto iter = current->prereqs.find(prev_prereq.first);
						if (iter == current->prereqs.end()) {
							current->prereqs[prev_prereq.first] = prev_prereq.second;
						}
						else {
							current->prereqs[iter->first] = std::max(iter->second, prev_prereq.second);
						}
					}
				}
				else {
					current->prev_id    = -1;
					current->total_cost = current->cost;
				}
				if (!current->next) {
					current->next_id = -1;
				}
				i++;
				prev_id = current->id;
				current = current->next;
			}
		}
		return true;
	}

	static int Id(const AA::Rank* r) { return r ? static_cast<int>(r->id) : -2; }
	static int Id(const AA::Ability* a) { return a ? static_cast<int>(a->id) : -2; }

	// Every field and link of two built maps is the same (pointers compared by the id they point at).
	static bool SameMaps(const AA::AbilityMap& a1, const AA::RankMap& r1, const AA::AbilityMap& a2, const AA::RankMap& r2, std::string& why)
	{
		if (a1.size() != a2.size() || r1.size() != r2.size()) {
			why = fmt::format("sizes {} {} vs {} {}", a1.size(), r1.size(), a2.size(), r2.size());
			return false;
		}
		for (const auto& [id, x] : a1) {
			const auto it = a2.find(id);
			if (it == a2.end()) {
				why = fmt::format("ability {} missing", id);
				return false;
			}
			const auto& y = *it->second;
			if (std::tie(x->id, x->name, x->category, x->classes, x->races, x->deities, x->drakkin_heritage, x->status,
					x->type, x->charges, x->grant_only, x->reset_on_death, x->auto_grant_enabled, x->first_rank_id) !=
				std::tie(y.id, y.name, y.category, y.classes, y.races, y.deities, y.drakkin_heritage, y.status, y.type,
					y.charges, y.grant_only, y.reset_on_death, y.auto_grant_enabled, y.first_rank_id) ||
				Id(x->first) != Id(y.first)) {
				why = fmt::format("ability {} differs", id);
				return false;
			}
		}
		for (const auto& [id, x] : r1) {
			const auto it = r2.find(id);
			if (it == r2.end()) {
				why = fmt::format("rank {} missing", id);
				return false;
			}
			const auto& y = *it->second;
			if (std::tie(x->id, x->upper_hotkey_sid, x->lower_hotkey_sid, x->title_sid, x->desc_sid, x->cost,
					x->level_req, x->spell, x->spell_type, x->recast_time, x->prev_id, x->next_id, x->current_value,
					x->expansion, x->total_cost, x->prereqs) !=
				std::tie(y.id, y.upper_hotkey_sid, y.lower_hotkey_sid, y.title_sid, y.desc_sid, y.cost, y.level_req,
					y.spell, y.spell_type, y.recast_time, y.prev_id, y.next_id, y.current_value, y.expansion,
					y.total_cost, y.prereqs) ||
				Id(x->prev) != Id(y.prev) || Id(x->next) != Id(y.next) || Id(x->base_ability) != Id(y.base_ability) ||
				x->effects.size() != y.effects.size()) {
				why = fmt::format("rank {} differs", id);
				return false;
			}
			for (size_t i = 0; i < x->effects.size(); ++i) {
				const auto& e = x->effects[i];
				const auto& f = y.effects[i];
				if (std::tie(e.slot, e.effect_id, e.base_value, e.limit_value) !=
					std::tie(f.slot, f.effect_id, f.base_value, f.limit_value)) {
					why = fmt::format("rank {} effect {} differs", id, i);
					return false;
				}
			}
		}
		return true;
	}

	// The maps BuildAlternateAdvancement makes from the AA file's rows are the old loader's from the same table rows:
	// disabled abilities, slot 0 effects and empty prerequisites left out, chains linked, costs summed, prerequisites
	// inherited; and both refuse the same empty tables.
	void AaBuildTest()
	{
		OldRows rows;
		const auto ability = [](uint32 id, int32 first, uint8 enabled, int32 classes) {
			auto e          = AaAbilityRepository::NewEntity();
			e.id            = id;
			e.name          = "Ability " + std::to_string(id);
			e.first_rank_id = first;
			e.enabled       = enabled;
			e.classes       = classes;
			e.grant_only    = id == 3 ? 1 : 0;
			e.category      = 2;
			e.type          = 3;
			e.charges       = id == 2 ? 5 : 0;
			return e;
		};
		const auto rank = [](uint32 id, int32 prev, int32 next, int32 cost) {
			auto e        = AaRanksRepository::NewEntity();
			e.id          = id;
			e.prev_id     = prev;
			e.next_id     = next;
			e.cost        = cost;
			e.level_req   = static_cast<int32>(id % 50);
			e.spell       = id == 12 ? 3 : -1;
			e.spell_type  = id == 12 ? 7 : 0;
			e.recast_time = id == 12 ? 600 : 0;
			e.title_sid   = static_cast<int32>(id);
			e.desc_sid    = static_cast<int32>(id);
			return e;
		};
		rows.abilities = {ability(1, 10, 1, 0x7FFF), ability(2, 20, 1, 2), ability(3, 30, 0, 4), ability(4, 99, 1, 8)};
		// ability 1: 10 -> 11 -> 12 (prev_id on 12 wrong: the link fixes it); 2: 20 alone (next names a missing rank);
		// 3 disabled; 4: its first rank is missing; 40 belongs to no chain
		rows.ranks = {rank(10, -1, 11, 1), rank(11, 10, 12, 2), rank(12, 3, -1, 3), rank(20, -1, 777, 5),
					  rank(30, -1, -1, 1), rank(40, -1, -1, 9)};
		const auto effect = [](uint32 rank, uint32 slot, int32 id, int32 b1, int32 b2) {
			auto e      = AaRankEffectsRepository::NewEntity();
			e.rank_id   = rank;
			e.slot      = slot;
			e.effect_id = id;
			e.base1     = b1;
			e.base2     = b2;
			return e;
		};
		rows.effects = {effect(10, 1, 69, 10, 0), effect(10, 2, 2, 5, 1), effect(11, 0, 69, 99, 0), effect(11, 1, 69, 20, 0),
						effect(12, 1, 69, 30, 0), effect(999, 1, 69, 1, 0)};
		const auto prereq = [](uint32 rank, int32 aa, int32 points) {
			auto e    = AaRankPrereqsRepository::NewEntity();
			e.rank_id = rank;
			e.aa_id   = aa;
			e.points  = points;
			return e;
		};
		rows.prereqs = {prereq(10, 2, 1), prereq(11, 2, 3), prereq(11, 4, 1), prereq(12, 2, 2), prereq(12, 0, 5),
						prereq(20, 1, 0)};

		AA::AbilityMap old_abilities, new_abilities;
		AA::RankMap    old_ranks, new_ranks;
		TEST_ASSERT(OldLoad(rows, old_abilities, old_ranks));
		const auto aa = hs::content::AaDataFromRows(rows.abilities, rows.ranks, rows.effects, rows.prereqs);
		std::string error;
		TEST_ASSERT_MSG(AA::BuildAlternateAdvancement(aa, new_abilities, new_ranks, &error), error.c_str());
		std::string why;
		TEST_ASSERT_MSG(SameMaps(old_abilities, old_ranks, new_abilities, new_ranks, why), why.c_str());

		// a spot check of what both did
		TEST_ASSERT_EQUALS(new_abilities.size(), static_cast<size_t>(3)); // 3 is disabled
		TEST_ASSERT_EQUALS(new_abilities[1]->classes, 0x7FFF << 1);
		TEST_ASSERT_EQUALS(new_ranks[12]->total_cost, 6);
		TEST_ASSERT_EQUALS(new_ranks[12]->current_value, 3);
		TEST_ASSERT_EQUALS(new_ranks[12]->prev_id, 11);
		TEST_ASSERT_EQUALS(new_ranks[12]->prereqs[2], 3); // the highest of 11's 3 and its own 2
		TEST_ASSERT_EQUALS(new_ranks[12]->prereqs[4], 1); // inherited
		TEST_ASSERT_EQUALS(new_ranks[11]->effects.size(), static_cast<size_t>(1)); // slot 0 left out
		TEST_ASSERT_EQUALS(new_ranks[20]->next_id, -1);
		TEST_ASSERT(new_ranks[20]->prereqs.empty());
		TEST_ASSERT(new_abilities[4]->first == nullptr);

		// the AA file in between changes nothing
		{
			hs::content::AaData parsed;
			const auto          body = hs::content::SerializeAa(aa);
			TEST_ASSERT(hs::content::ParseAa(reinterpret_cast<const uint8*>(body.data()), body.size(), parsed, error));
			AA::AbilityMap a3;
			AA::RankMap    r3;
			TEST_ASSERT(AA::BuildAlternateAdvancement(parsed, a3, r3));
			TEST_ASSERT_MSG(SameMaps(old_abilities, old_ranks, a3, r3, why), why.c_str());
		}

		// both refuse empty tables, and the maps come back empty
		for (int which = 0; which < 4; ++which) {
			OldRows less = rows;
			if (which == 0) {
				for (auto& a : less.abilities) {
					a.enabled = 0;
				}
			}
			else if (which == 1) {
				less.ranks.clear();
			}
			else if (which == 2) {
				less.effects.clear();
			}
			else {
				less.prereqs.clear();
			}
			AA::AbilityMap oa, na;
			AA::RankMap    orr, nr;
			const bool     old_ok = OldLoad(less, oa, orr);
			const bool     new_ok = AA::BuildAlternateAdvancement(
				hs::content::AaDataFromRows(less.abilities, less.ranks, less.effects, less.prereqs), na, nr
			);
			TEST_ASSERT(!old_ok && !new_ok);
			TEST_ASSERT(na.empty() && nr.empty());
		}
	}

	// Only the abilities whose rows changed are resent (an ability's own row, or a rank on its chain with its effects
	// and prerequisites), and the points and exp bar go once, after every ability queued.
	void AaResendTest()
	{
		namespace c   = hs::content;
		const auto aa = StockAa();
		TEST_ASSERT(c::AaChangedAbilities(aa, aa).empty());

		auto name = aa;
		name.abilities[1].name = "Renamed";
		TEST_ASSERT(c::AaChangedAbilities(aa, name) == std::vector<uint32>{8});

		auto effect = aa;
		effect.effects[0].base1 = 150; // rank 100, ability 7
		TEST_ASSERT(c::AaChangedAbilities(aa, effect) == std::vector<uint32>{7});

		auto prereq = aa;
		prereq.prereqs[0].points = 2; // rank 101, ability 7
		TEST_ASSERT(c::AaChangedAbilities(aa, prereq) == std::vector<uint32>{7});

		auto more = aa;
		more.effects.push_back({200, 2, 2, 1, 0}); // a second effect on rank 200, ability 8
		TEST_ASSERT(c::AaChangedAbilities(aa, more) == std::vector<uint32>{8});

		auto off = aa;
		off.abilities[0].enabled = 0;
		TEST_ASSERT(c::AaChangedAbilities(aa, off) == std::vector<uint32>{7});

		auto stray = aa;
		stray.ranks.push_back(Rank(400, -1, -1)); // on no chain: nobody's
		stray.effects.push_back({400, 1, 69, 1, 0});
		TEST_ASSERT(c::AaChangedAbilities(aa, stray).empty());

		auto relinked = aa;
		relinked.ranks[1].next_id = 200; // 101 now leads into 8's rank: 7 changed (its rank row did)
		TEST_ASSERT(c::AaChangedAbilities(aa, relinked) == std::vector<uint32>{7});

		auto added = aa;
		added.abilities.push_back(Ability(9, 300));
		TEST_ASSERT(c::AaChangedAbilities(aa, added) == std::vector<uint32>{9});
		TEST_ASSERT(c::AaChangedAbilities(added, aa) == std::vector<uint32>{9});

		// the queue: item slots, then abilities, then the points once
		using Kind = c::ClientContentQueue::Kind;
		c::ClientContentQueue q;
		q.AddSlots({2, 23});
		q.AddAbilities({7, 8});
		TEST_ASSERT_EQUALS(q.Size(), static_cast<size_t>(5));
		// another change before the client got them: 8 is not queued twice, 9 joins, the points move behind it
		q.AddAbilities({8, 9});
		TEST_ASSERT_EQUALS(q.Size(), static_cast<size_t>(6));
		const auto all = q.Take(100);
		TEST_ASSERT(q.Empty());
		std::vector<std::pair<Kind, int32>> got;
		for (const auto& e : all) {
			got.emplace_back(e.kind, e.id);
		}
		const std::vector<std::pair<Kind, int32>> want = {
			{Kind::ItemSlot, 2}, {Kind::ItemSlot, 23}, {Kind::AaAbility, 7}, {Kind::AaAbility, 8},
			{Kind::AaAbility, 9}, {Kind::AaPoints, 0},
		};
		TEST_ASSERT(got == want);

		// spread over ticks: the points come last, once
		c::ClientContentQueue spread;
		spread.AddAbilities({1, 2, 3});
		size_t points = 0, abilities = 0;
		bool   points_last = true;
		while (!spread.Empty()) {
			for (const auto& e : spread.Take(1)) {
				if (e.kind == Kind::AaPoints) {
					++points;
				}
				else {
					++abilities;
					points_last = points_last && points == 0;
				}
			}
		}
		TEST_ASSERT_EQUALS(points, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(abilities, static_cast<size_t>(3));
		TEST_ASSERT(points_last);

		// nothing changed: nothing queued
		c::ClientContentQueue none;
		none.AddAbilities({});
		TEST_ASSERT(none.Empty());
	}

	// Slice R5b: when a client's AA table is cleared and sent again in full, the kind-5 packet, the queue's order.
	void AaResetTest()
	{
		namespace c   = hs::content;
		const auto aa = StockAa();

		// what needs a reset
		TEST_ASSERT(!c::AaNeedsTableReset(aa, aa));
		auto off = aa;
		off.abilities[0].enabled = 0;
		TEST_ASSERT(c::AaNeedsTableReset(aa, off));
		TEST_ASSERT(!c::AaNeedsTableReset(off, aa)); // enabled again: resending the ability is enough
		auto gone = aa;
		gone.abilities.erase(gone.abilities.begin());
		TEST_ASSERT(c::AaNeedsTableReset(aa, gone));
		auto classes = aa;
		classes.abilities[1].classes &= ~(1 << 3);
		TEST_ASSERT(c::AaNeedsTableReset(aa, classes));
		auto wider = aa;
		wider.abilities[1].classes = 0x1FFFF; // a bit added: the new rows are resent
		TEST_ASSERT(!c::AaNeedsTableReset(aa, wider));
		auto races = aa;
		races.abilities[0].races = 1;
		TEST_ASSERT(c::AaNeedsTableReset(aa, races));
		auto deities = aa;
		deities.abilities[0].deities = 1;
		TEST_ASSERT(c::AaNeedsTableReset(aa, deities));
		auto heritage = aa;
		heritage.abilities[0].drakkin_heritage = 1; // was 0: nothing taken away
		TEST_ASSERT(!c::AaNeedsTableReset(aa, heritage));
		TEST_ASSERT(c::AaNeedsTableReset(heritage, aa));
		auto status = aa;
		status.abilities[0].status = 80;
		TEST_ASSERT(c::AaNeedsTableReset(aa, status));
		TEST_ASSERT(!c::AaNeedsTableReset(status, aa));
		auto category = aa;
		category.abilities[0].category = 10;
		TEST_ASSERT(c::AaNeedsTableReset(aa, category));
		auto first = aa;
		first.abilities[0].first_rank_id = 101;
		TEST_ASSERT(c::AaNeedsTableReset(aa, first));
		auto cut = aa;
		cut.ranks[0].next_id = -1; // 101 leaves 7's chain
		TEST_ASSERT(c::AaNeedsTableReset(aa, cut));
		auto longer = aa;
		longer.ranks[1].next_id = 102;
		longer.ranks.push_back(Rank(102, 101, -1));
		TEST_ASSERT(!c::AaNeedsTableReset(aa, longer));
		auto expansion = aa;
		expansion.ranks[1].expansion = 9;
		TEST_ASSERT(c::AaNeedsTableReset(aa, expansion));
		// edits that keep every row visible: cost, effects, prerequisites, names, a new ability
		auto cost = aa;
		cost.ranks[0].cost = 4;
		cost.effects[0].base1 = 150;
		cost.prereqs[0].points = 2;
		cost.abilities[1].name = "Renamed";
		cost.abilities.push_back(Ability(9, 300));
		cost.ranks.push_back(Rank(300, -1, -1));
		TEST_ASSERT(!c::AaNeedsTableReset(aa, cost));
		// a disabled ability changing is nobody's row
		auto off_classes = off;
		off_classes.abilities[0].classes = 1;
		TEST_ASSERT(!c::AaNeedsTableReset(off, off_classes));
		// zones build only enabled = 1: another nonzero value hides the ability as 0 does
		auto two = aa;
		two.abilities[0].enabled = 2;
		TEST_ASSERT(c::AaNeedsTableReset(aa, two));
		TEST_ASSERT(!c::AaNeedsTableReset(two, aa));
		TEST_ASSERT(!c::AaEnabled(two.abilities[0]));
		TEST_ASSERT(c::AaEnabled(aa.abilities[0]));

		// at zone-in: a zoning client whose cache is behind the zone's last reset (or the first version it played
		// by), or of another set (above the zone's version), is reset; a login from character select, a client at or
		// above the floor, and a zone without the feed are not
		TEST_ASSERT(c::AaZoneInNeedsReset(true, 9, 10, 12));
		TEST_ASSERT(c::AaZoneInNeedsReset(true, 0, 10, 12));
		TEST_ASSERT(c::AaZoneInNeedsReset(true, 13, 10, 12));
		TEST_ASSERT(!c::AaZoneInNeedsReset(true, 10, 10, 12));
		TEST_ASSERT(!c::AaZoneInNeedsReset(true, 12, 10, 12));
		TEST_ASSERT(!c::AaZoneInNeedsReset(false, 9, 10, 12));
		TEST_ASSERT(!c::AaZoneInNeedsReset(true, 0, 0, 0));

		// the wire: the 40-byte header, kind 5, set and to, the rest 0, then u32 tables
		TEST_ASSERT_EQUALS(HAILSTONE_CAP_LIVE_TABLES, static_cast<uint32>(4));
		TEST_ASSERT((HAILSTONE_SERVER_CAPS & HAILSTONE_CAP_LIVE_TABLES) != 0);
		TEST_ASSERT((HAILSTONE_CLIENT_CAPS_KNOWN & HAILSTONE_CAP_LIVE_TABLES) != 0);
		TEST_ASSERT_EQUALS(HAILSTONE_CONTENT_KIND_RESET, static_cast<uint16>(5));
		TEST_ASSERT_EQUALS(HAILSTONE_CONTENT_RESET_AA, static_cast<uint32>(1));
		const auto packet = c::Feed::Reset(kSet, 77, HAILSTONE_CONTENT_RESET_AA);
		TEST_ASSERT_EQUALS(packet.size(), sizeof(HailstoneContentHeader) + 4);
		HailstoneContentHeader h{};
		memcpy(&h, packet.data(), sizeof(h));
		TEST_ASSERT_EQUALS(h.magic, HAILSTONE_CONTENT_MAGIC);
		TEST_ASSERT_EQUALS(h.format, HAILSTONE_CONTENT_FORMAT);
		TEST_ASSERT_EQUALS(h.kind, HAILSTONE_CONTENT_KIND_RESET);
		TEST_ASSERT_EQUALS(h.set, kSet);
		TEST_ASSERT_EQUALS(h.from, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(h.to, static_cast<uint32>(77));
		TEST_ASSERT_EQUALS(h.piece, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(h.pieces, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(h.total_size, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(h.raw_size, static_cast<uint32>(0));
		const uint8 tables[4] = {0x01, 0x00, 0x00, 0x00}; // little-endian
		TEST_ASSERT(memcmp(packet.data() + 40, tables, 4) == 0);
		const uint8 head[8] = {'H', 'S', 'C', 'F', 0x01, 0x00, 0x05, 0x00};
		TEST_ASSERT(memcmp(packet.data(), head, 8) == 0);

		// the queue: AA entries still waiting go (they would precede the reset), item slots stay; then the reset,
		// every ability, the points once
		using Kind = c::ClientContentQueue::Kind;
		c::ClientContentQueue q;
		q.AddSlots({2});
		q.AddAbilities({8, 9});
		q.AddSlots({23});
		q.AddTableReset({7, 8, 9});
		std::vector<std::pair<Kind, int32>> got;
		for (const auto& e : q.Take(100)) {
			got.emplace_back(e.kind, e.id);
		}
		const std::vector<std::pair<Kind, int32>> want = {
			{Kind::ItemSlot, 2}, {Kind::ItemSlot, 23}, {Kind::AaReset, 0}, {Kind::AaAbility, 7},
			{Kind::AaAbility, 8}, {Kind::AaAbility, 9}, {Kind::AaPoints, 0},
		};
		TEST_ASSERT(got == want);
		TEST_ASSERT(q.Empty());

		// a second reset before the first went: one reset, the table once; a later change goes behind it
		c::ClientContentQueue twice;
		twice.AddTableReset({7, 8});
		twice.AddTableReset({7, 8});
		twice.AddAbilities({8, 9});
		got.clear();
		for (const auto& e : twice.Take(100)) {
			got.emplace_back(e.kind, e.id);
		}
		const std::vector<std::pair<Kind, int32>> want_twice = {
			{Kind::AaReset, 0}, {Kind::AaAbility, 7}, {Kind::AaAbility, 8}, {Kind::AaAbility, 9}, {Kind::AaPoints, 0},
		};
		TEST_ASSERT(got == want_twice);

		// spread over ticks: the reset first, the points last
		c::ClientContentQueue spread;
		spread.AddTableReset({1, 2, 3});
		std::vector<Kind> order;
		while (!spread.Empty()) {
			for (const auto& e : spread.Take(1)) {
				order.push_back(e.kind);
			}
		}
		TEST_ASSERT_EQUALS(order.size(), static_cast<size_t>(5));
		TEST_ASSERT(order.front() == Kind::AaReset);
		TEST_ASSERT(order.back() == Kind::AaPoints);
	}

	// hs-control's publish of an AA change set (management.md slice M6b): the change set's rows are written in the
	// publish's transaction, then RunApply kind publish (no registry root: world's adopt builds the AA file) judges
	// the AA rows the next state holds with CheckAa. A broken chain or the delete of an applied ability is refused
	// and nothing is journaled; a valid edit moves the version with its rank's key.
	void AaPublishTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/publish";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		AaStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
		const auto publish = [] {
			auto in       = Input(Kind::Publish, "");
			in.who        = "hs-control:tester";
			in.force_bump = true;
			return in;
		};
		const auto has = [](const std::vector<std::string>& lines, const std::string& text) {
			return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; });
		};

		// an ability whose first rank does not exist: refused, the journal untouched
		auto       journal = store.journal;
		const auto kept    = store.aa;
		store.aa.abilities[0].first_rank_id = 999;
		auto bad = c::RunApply(store, publish());
		TEST_ASSERT(!bad.ok);
		TEST_ASSERT_MSG(has(bad.problems, "rank 999 does not exist"), bad.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, journal.version);
		store.aa = kept;

		// an applied ability deleted: refused ("disable it")
		store.aa.abilities.pop_back();
		auto gone = c::RunApply(store, publish());
		TEST_ASSERT(!gone.ok);
		TEST_ASSERT_MSG(gone.message.find("enabled = 0") != std::string::npos, gone.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, journal.version);
		store.aa = kept;

		// a rank's cost and an effect's value: published, one version, the two keys moved and no segment written
		store.aa.ranks[1].cost       = 5;
		store.aa.effects[0].base1    = 75;
		auto ok = c::RunApply(store, publish());
		TEST_ASSERT_MSG(ok.ok, ok.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, journal.version + 1);
		TEST_ASSERT(!ok.registry.kept);
		TEST_ASSERT(std::find(ok.changes.keys.begin(), ok.changes.keys.end(), c::RowKey{c::kDomainAaRank, "101"}) != ok.changes.keys.end());
		TEST_ASSERT(std::find(ok.changes.keys.begin(), ok.changes.keys.end(), c::RowKey{c::kDomainAaRankEffect, "100"}) != ok.changes.keys.end());
		TEST_ASSERT_EQUALS(ok.changes.keys.size(), static_cast<size_t>(2));

		// nothing changed: a publish still moves the version (force_bump), with no AA key
		auto empty = c::RunApply(store, publish());
		TEST_ASSERT_MSG(empty.ok, empty.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, journal.version + 2);
		TEST_ASSERT(empty.changes.keys.empty());
	}

	// hs-control's publish reads one AA journal key's hash (ReadAaKeyHash, slice M6b) with the journal's own query
	// narrowed to that key: the same columns, order, MD5 and fold, only a WHERE on the key column before any GROUP BY.
	// A drift between the two would mark every AA change set as carrying direct edits, or hide one.
	void AaKeyHashSqlTest()
	{
		namespace c = hs::content;
		const std::vector<std::pair<uint8, std::string>> keys{
			{c::kDomainAaAbility, "id"}, {c::kDomainAaRank, "id"}, {c::kDomainAaRankEffect, "rank_id"}, {c::kDomainAaRankPrereq, "rank_id"},
		};
		for (const auto& [d, key] : keys) {
			const auto all   = c::AaHashSql(d);
			const auto where = fmt::format(" WHERE `{}` = 4242", key);
			const auto group = all.find(" GROUP BY ");
			const auto want  = group == std::string::npos ? all + where : all.substr(0, group) + where + all.substr(group);
			TEST_ASSERT(!all.empty());
			TEST_ASSERT_EQUALS(c::AaKeyHashSql(d, "4242"), want);
			auto negative = want;
			negative.replace(negative.find(" = 4242") + 3, 4, "-1");
			TEST_ASSERT_EQUALS(c::AaKeyHashSql(d, "-1"), negative);
			// grouped by the key (effects, prerequisites) exactly when a key holds many rows
			TEST_ASSERT_EQUALS(group != std::string::npos, d == c::kDomainAaRankEffect || d == c::kDomainAaRankPrereq);
		}
		// not a key: nothing to run
		TEST_ASSERT(c::AaKeyHashSql(c::kDomainAaRank, "").empty());
		TEST_ASSERT(c::AaKeyHashSql(c::kDomainAaRank, "1 OR 1").empty());
		TEST_ASSERT(c::AaKeyHashSql(c::kDomainAaRank, "-").empty());
		TEST_ASSERT(c::AaKeyHashSql(c::kDomainAaRank, "12345678901").empty());
		TEST_ASSERT(c::AaKeyHashSql(c::kDomainSpells, "1").empty());
	}
};
