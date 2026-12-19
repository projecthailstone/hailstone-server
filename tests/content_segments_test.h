#pragma once

// Slice R3c of the content registry (docs/server/content-registry.md 7.1, 7.4, 8.1 and 8.2): every apply writes
// the segments of the version it makes, a delta over the last one or a new base past Content:RegistryCompactPercent;
// the boot reuses published segments or builds them, and refuses when there are none and the tables cannot be
// applied; world sends the version again to zones that have not taken it. Unit tests have no database: RunApply
// runs against SegmentStore, a content database in memory, and writes real segment files under the temp folder.

#include "common/content_acks.h"
#include "common/content_apply.h"
#include "common/content_build.h"
#include "common/content_feed.h"
#include "common/content_publish.h"
#include "common/content_registry.h"
#include "common/content_swap.h"
#include "common/content_validate.h"
#include "common/database.h"
#include "common/repositories/items_repository.h"
#include "common/strings.h"
#include "cppunit/cpptest.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

class ContentSegmentsTest : public Test::Suite {
public:
	ContentSegmentsTest()
	{
		TEST_ADD(ContentSegmentsTest::CompactTest);
		TEST_ADD(ContentSegmentsTest::BootRuleTest);
		TEST_ADD(ContentSegmentsTest::AckTest);
		TEST_ADD(ContentSegmentsTest::StaleBootTest);
		TEST_ADD(ContentSegmentsTest::UnmappedTest);
		TEST_ADD(ContentSegmentsTest::RefusedApplyTest);
		TEST_ADD(ContentSegmentsTest::SwapTest);
		TEST_ADD(ContentSegmentsTest::VersionRecordTest);
		TEST_ADD(ContentSegmentsTest::BuildSegmentsTest);
	}

	~ContentSegmentsTest() override
	{
		std::error_code ec;
		std::filesystem::remove_all(Root(), ec);
	}

private:
	using Items = ItemsRepository::Items;
	using Rows  = hs::content::Rows;
	using State = hs::content::State;
	using Kind  = hs::content::ApplyKind;

	static constexpr uint64 kSet = 0x1122334455667788ull;

	static std::string Root()
	{
#ifndef _WIN32
		const auto pid = static_cast<long>(::getpid());
#else
		const long pid = 0;
#endif
		return (std::filesystem::temp_directory_path() / ("hs_content_segments_test_" + std::to_string(pid))).string();
	}

	static Items Item(int32 id, const std::string& name, int32 hp = 0)
	{
		auto e = ItemsRepository::NewEntity();
		e.id   = id;
		e.Name = name;
		e.hp   = hp;
		return e;
	}

	static std::string SpellPayload(uint32 id, const std::string& name, const std::map<int, std::string>& set = {})
	{
		std::vector<std::string> f(hs::content::kSpellLineFields, "0");
		f[0] = std::to_string(id);
		f[1] = name;
		for (const auto& [i, v] : set) {
			f[i] = v;
		}
		return Strings::Implode("^", f);
	}

	static hs::content::Row Spell(uint32 id, const std::string& name = "", const std::map<int, std::string>& set = {})
	{
		return hs::content::SpellRow(id, SpellPayload(id, name.empty() ? "Spell " + std::to_string(id) : name, set));
	}

	// The row as SQL would hash it: the built columns' text.
	static uint64 ItemHash(const Items& row)
	{
		std::string text;
		for (const auto& c : hs::content::ItemColumnKinds()) {
			text += hs::content::FindItemColumn(c.name)->text(row);
			text += '\x1f';
		}
		return hs::content::Hash(text);
	}

	// A content database in memory: the feed's domains, items, damage shields, AAs; the version records written.
	class SegmentStore : public hs::content::ApplyStore {
	public:
		State                                  journal;
		Rows                                   source;
		std::map<uint32, Items>                items;
		std::map<int32, uint8>                 damage_shields;
		hs::content::AaData                    aa;
		std::vector<hs::content::VersionRecord> versions;
		uint32                                 noted_registry = 0;
		uint32                                 resend_marks   = 0;
		bool                                   fail_commit    = false;
		int                                    item_reads     = 0;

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
			m_records = versions;
			return true;
		}
		bool Commit(std::string& error) override
		{
			if (fail_commit) {
				journal  = m_pending;
				versions = m_records;
				error    = "the journal could not be committed: test";
				return false;
			}
			return true;
		}
		void Rollback() override
		{
			journal  = m_pending;
			versions = m_records;
		}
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
		bool MarkResend(const std::vector<hs::content::RowKey>&, std::string&) override
		{
			++resend_marks;
			return true;
		}
		int  Lock(uint32, std::string&) override { return 1; }
		void Unlock() override {}

		bool ReadServerRows(Rows& rows, std::string&) override
		{
			for (const auto& [id, row] : items) {
				rows.push_back(hs::content::HashedRow(hs::content::kDomainItems, std::to_string(id), ItemHash(row)));
			}
			for (const auto& [id, type] : damage_shields) {
				rows.push_back(hs::content::HashedRow(hs::content::kDomainSpellServer, std::to_string(id), 1000u + type));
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
				++item_reads;
				each(it->second);
			}
			return true;
		}
		bool ReadDamageShields(std::vector<std::pair<int32, uint8>>& out, std::string&) override
		{
			for (const auto& [id, type] : damage_shields) {
				out.emplace_back(id, type);
			}
			return true;
		}
		bool ReadAa(hs::content::AaData& out, std::string&) override
		{
			out = aa;
			return true;
		}
		bool WriteVersionRecord(const hs::content::VersionRecord& v, bool, std::string&) override
		{
			versions.push_back(v);
			return true;
		}
		bool NoteRegistry(uint64, uint32 version, uint64, std::string&) override
		{
			noted_registry = version;
			return true;
		}

	private:
		Database                                m_db; // never connected
		State                                   m_pending;
		std::vector<hs::content::VersionRecord> m_records;
	};

	static void Stock(SegmentStore& store)
	{
		// 20 spells: two changed records stay under RegistryCompactPercent of the spells base
		store.source.clear();
		for (uint32 id = 1; id <= 20; ++id) {
			store.source.push_back(id == 3 ? Spell(3, "Minor Shielding") : Spell(id));
		}
		for (const int id : {1001, 1002, 1003, 1004}) {
			store.items[id] = Item(id, "Item " + std::to_string(id), 10);
		}
		store.damage_shields = {{2, 1}};
		hs::content::AaData::Ability a;
		a.id            = 7;
		a.name          = "Innate Strength";
		a.first_rank_id = 100;
		a.enabled       = 1;
		store.aa.abilities.push_back(a);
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
		in.compact_percent = 25;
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

	static std::string Name(const hs::content::Pin& v, uint32 id)
	{
		const auto* item = v ? v->Item(id) : nullptr;
		return item ? item->Name : "";
	}

	static bool ManifestExists(const std::string& root, uint32 version, uint64 build)
	{
		return std::filesystem::exists(
			root + "/" + hs::content::SetDirName(kSet) + "/" + hs::content::ManifestName(version, build));
	}

	// ---- tests ----

	// A delta grows with each version until it passes RegistryCompactPercent of its base: that apply writes a new
	// base and no delta. A retired item keeps its record across it.
	void CompactTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/compact";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
		TEST_ASSERT_MSG(boot.registry.ready, boot.registry.note.c_str());
		TEST_ASSERT(boot.registry.built && boot.registry.full);
		TEST_ASSERT(boot.registry.items_base && boot.registry.spells_base);
		TEST_ASSERT_EQUALS(boot.registry.version, static_cast<uint32>(1));
		auto v1 = Load(root, boot.registry);
		TEST_ASSERT(v1 != nullptr);
		TEST_ASSERT_EQUALS(v1->ItemBaseCount(), static_cast<uint32>(4));
		TEST_ASSERT_EQUALS(std::string(v1->Spell(3).name), std::string("Minor Shielding"));
		TEST_ASSERT_EQUALS(static_cast<int>(v1->Spell(2).damage_shield_type), 1);
		TEST_ASSERT_EQUALS(v1->Aa().abilities.size(), static_cast<size_t>(1));

		// one item of four: 1 * 100 is not past 25% of 4, a delta
		store.items[1001] = Item(1001, "Renamed Cap", 60);
		auto one          = c::RunApply(store, Input(Kind::Apply, root, v1));
		TEST_ASSERT_MSG(one.ok, one.message.c_str());
		TEST_ASSERT(one.registry.ready && one.registry.built && !one.registry.full);
		TEST_ASSERT(!one.registry.items_base);
		TEST_ASSERT_EQUALS(one.registry.item_delta, static_cast<uint32>(1));
		TEST_ASSERT(!one.registry.spells_base);
		TEST_ASSERT_EQUALS(one.registry.spell_delta, static_cast<uint32>(0));
		auto v2 = Load(root, one.registry);
		TEST_ASSERT(v2 != nullptr);
		TEST_ASSERT_EQUALS(v2->BaseNumber(), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(Name(v2, 1001), std::string("Renamed Cap"));
		TEST_ASSERT_EQUALS(v2->Item(1001)->HP, 60);
		TEST_ASSERT_EQUALS(Name(v2, 1002), std::string("Item 1002"));
		// the old version's files are still there (another zone may still map them)
		TEST_ASSERT(ManifestExists(root, 1, one.registry.build_hash));

		// a second item, and 1003 deleted (a retirement): the delta would hold 3 of 4, a new base instead
		store.items[1002] = Item(1002, "Renamed Boot", 5);
		store.items.erase(1003);
		auto two = c::RunApply(store, Input(Kind::Apply, root, v2));
		TEST_ASSERT_MSG(two.ok, two.message.c_str());
		TEST_ASSERT(two.registry.ready && two.registry.items_base);
		TEST_ASSERT_EQUALS(two.registry.item_delta, static_cast<uint32>(0));
		c::Manifest m;
		std::string error;
		TEST_ASSERT(c::ReadPublishedManifest(root, kSet, 3, two.registry.build_hash, m, error));
		TEST_ASSERT_EQUALS(m.items_base.version, static_cast<uint32>(3));
		TEST_ASSERT(!m.items_delta.present);
		TEST_ASSERT_EQUALS(m.spells_base.version, static_cast<uint32>(1)); // spells did not change
		auto v3 = Load(root, two.registry);
		TEST_ASSERT(v3 != nullptr);
		TEST_ASSERT_EQUALS(v3->BaseNumber(), static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(Name(v3, 1001), std::string("Renamed Cap"));
		TEST_ASSERT_EQUALS(Name(v3, 1002), std::string("Renamed Boot"));
		TEST_ASSERT_EQUALS(Name(v3, 1003), std::string("Item 1003")); // retired: still returned
		TEST_ASSERT(v3->ItemRetired(1003));
		TEST_ASSERT(!v3->ItemRetired(1004));
		bool all = false;
		v3->ItemsChangedSince(2, &all);
		TEST_ASSERT(all); // a zone at version 2 treats every item as changed across the new base

		// spells: a changed spells_new row and a changed damage shield rebuild their records in a delta; a deleted
		// spell is retired and keeps its record
		store.source[2]          = Spell(3, "Major Shielding");
		store.damage_shields[2] = 4;
		store.source.pop_back(); // spell 20
		auto three = c::RunApply(store, Input(Kind::Apply, root, v3));
		TEST_ASSERT_MSG(three.ok, three.message.c_str());
		TEST_ASSERT_EQUALS(three.registry.spell_delta, static_cast<uint32>(3));
		TEST_ASSERT(!three.registry.spells_base);
		auto v4 = Load(root, three.registry);
		TEST_ASSERT(v4 != nullptr);
		TEST_ASSERT_EQUALS(std::string(v4->Spell(3).name), std::string("Major Shielding"));
		TEST_ASSERT_EQUALS(static_cast<int>(v4->Spell(2).damage_shield_type), 4);
		TEST_ASSERT_EQUALS(v4->SpellSince(3), static_cast<uint32>(4));
		TEST_ASSERT_EQUALS(v4->SpellSince(1), static_cast<uint32>(1));
		TEST_ASSERT(v4->SpellRetired(20));
		TEST_ASSERT(!v4->SpellRetired(19));
		TEST_ASSERT_EQUALS(std::string(v4->Spell(20).name), std::string("Spell 20"));

		// old files go once no current manifest names them and they are older than the keep
		c::Manifest keep;
		TEST_ASSERT(c::ReadPublishedManifest(root, kSet, 4, three.registry.build_hash, keep, error));
		const size_t pruned = c::PruneSegments(root, keep, std::chrono::seconds(0), nullptr);
		TEST_ASSERT(pruned > 0);
		TEST_ASSERT(!ManifestExists(root, 1, three.registry.build_hash));
		TEST_ASSERT(ManifestExists(root, 4, three.registry.build_hash));
		TEST_ASSERT(Load(root, three.registry) != nullptr); // everything version 4 names is kept
	}

	// The boot rules of 7.4: a boot with nothing changed reuses the published segments; one with changes builds;
	// a failed boot apply serves the journal's segments when they exist, and is not ready (world refuses to start)
	// when they do not. A version that changed no item or spell plays by the last segments. A manifest is written
	// only after the journal commits.
	void BootRuleTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/boot";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto first = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(first.ok && first.registry.ready && first.registry.built);
		TEST_ASSERT_EQUALS(store.noted_registry, static_cast<uint32>(1));
		c::CurrentLine cur;
		{
			std::string text, error;
			std::ifstream in(root + "/current");
			std::getline(in, text);
			TEST_ASSERT(c::ParseCurrent(text, cur, error));
			TEST_ASSERT_EQUALS(cur.version, static_cast<uint32>(1));
			TEST_ASSERT_EQUALS(cur.set_id, kSet);
		}

		// a restart with nothing changed: the same version, the segments reused, nothing read for them
		store.item_reads = 0;
		auto again       = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(again.ok && !again.changed);
		TEST_ASSERT(again.registry.ready && again.registry.reused && !again.registry.built);
		TEST_ASSERT_EQUALS(again.registry.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(store.item_reads, 0);
		TEST_ASSERT(again.message.find("segments of version 1 reused") != std::string::npos);

		// an edit made while the server was down: the boot applies it and builds version 2 over version 1
		store.items[1004] = Item(1004, "Boot Edit", 10);
		auto edited       = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(edited.ok && edited.changed);
		TEST_ASSERT(edited.registry.built && !edited.registry.full);
		TEST_ASSERT_EQUALS(edited.registry.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(Name(Load(root, edited.registry), 1004), std::string("Boot Edit"));

		// a version that changed no item or spell (a string) plays by the last segments
		store.source.push_back(c::StringRow(6, 3, "Shields you."));
		auto text = c::RunApply(store, Input(Kind::Apply, root));
		TEST_ASSERT(text.ok && text.changed);
		TEST_ASSERT_EQUALS(text.next.version, static_cast<uint32>(3));
		TEST_ASSERT(text.registry.ready && text.registry.reused);
		TEST_ASSERT_EQUALS(text.registry.version, static_cast<uint32>(2));
		TEST_ASSERT(!ManifestExists(root, 3, text.registry.build_hash));

		// a journal that does not commit leaves no manifest and no segments of its version
		store.items[1001] = Item(1001, "Never Applied", 10);
		store.fail_commit = true;
		auto lost         = c::RunApply(store, Input(Kind::Apply, root));
		TEST_ASSERT(!lost.ok);
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(3));
		TEST_ASSERT(!ManifestExists(root, 4, text.registry.build_hash));
		TEST_ASSERT(!std::filesystem::exists(
			root + "/" + c::SetDirName(kSet) + "/" + c::SegmentName(c::kSegmentItemsDelta, 4, text.registry.build_hash)));
		store.fail_commit = false;
		store.items[1001] = Item(1001, "Item 1001", 10);

		// the tables hold an edit that fails validation: the boot serves the journal's version and its segments
		auto broken        = Item(1002, "Broken", 10);
		broken.clickeffect = 99999; // a spell that does not exist: refused for a changed row
		store.items[1002]  = broken;
		auto refused       = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT(refused.restored.has_value());
		TEST_ASSERT_EQUALS(refused.restored->version, static_cast<uint32>(3));
		TEST_ASSERT_MSG(refused.registry.ready, refused.registry.note.c_str());
		TEST_ASSERT(refused.registry.reused);
		TEST_ASSERT_EQUALS(refused.registry.version, static_cast<uint32>(2));

		// ... and with the segment folder gone (a new build, or the folder cleared) there is nothing to serve
		std::filesystem::remove_all(root, ec);
		auto none = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(!none.ok);
		TEST_ASSERT(none.registry.kept && !none.registry.ready);
		TEST_ASSERT(none.registry.note.find("content version 3 has no segments for build") == 0);

		// fixed: the boot builds the journal's version from scratch (new bases)
		store.items[1002] = Item(1002, "Item 1002", 10);
		auto fixed        = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(fixed.ok && !fixed.changed);
		TEST_ASSERT(fixed.registry.ready && fixed.registry.built && fixed.registry.full);
		TEST_ASSERT_EQUALS(fixed.registry.version, static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(Name(Load(root, fixed.registry), 1004), std::string("Boot Edit"));

		// another build (an item build rule changed): its own segments, the version stays
		auto rules                   = Input(Kind::Boot, root);
		rules.rules.disable_no_drop  = true;
		auto other                   = c::RunApply(store, rules);
		TEST_ASSERT(other.ok && !other.changed);
		TEST_ASSERT(other.registry.built && other.registry.full);
		TEST_ASSERT(other.registry.build_hash != fixed.registry.build_hash);
		TEST_ASSERT_EQUALS(other.registry.version, static_cast<uint32>(3));
	}

	// World's record of the zones: a zone behind gets the version again every ack period, until it takes it.
	void AckTest()
	{
		using Mark = hs::content::RegistryMark;
		hs::content::ZoneAcks acks;
		const uint64          ack = 15000;
		const Mark            r5{kSet, 5, 0xB};
		const Mark            r4{kSet, 4, 0xB};
		acks.Expect(kSet, 5, r5, {1, 2, 3}, 0, ack);
		TEST_ASSERT_EQUALS(acks.Count(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(acks.Took(), static_cast<size_t>(0));

		acks.Taken(1, kSet, 5, r5, true, "", 100, ack);
		acks.Taken(2, kSet, 4, r4, false, "no manifest", 200, ack);
		TEST_ASSERT(acks.Current(1));
		TEST_ASSERT(!acks.Current(2));
		TEST_ASSERT_EQUALS(acks.Zones().at(2).reason, std::string("no manifest"));
		TEST_ASSERT(acks.Due(10000, ack).empty());

		auto due = acks.Due(15000, ack);
		TEST_ASSERT((due == std::vector<uint32>{2, 3}));
		TEST_ASSERT(acks.Due(16000, ack).empty()); // not again until another period passed
		due = acks.Due(30000, ack);
		TEST_ASSERT((due == std::vector<uint32>{2, 3}));
		TEST_ASSERT_EQUALS(acks.Zones().at(3).resends, static_cast<uint32>(2));

		// zone 2 takes it; an old ack from zone 3 does not count
		acks.Taken(2, kSet, 5, r5, true, "", 31000, ack);
		acks.Taken(3, kSet, 4, r4, true, "", 31000, ack);
		TEST_ASSERT(acks.Current(2));
		TEST_ASSERT(!acks.Current(3));
		TEST_ASSERT_EQUALS(acks.Took(), static_cast<size_t>(2));
		TEST_ASSERT((acks.Due(45000, ack) == std::vector<uint32>{3}));

		// a zone that connects is expected to answer too; one that leaves is forgotten
		acks.Connected(4, 46000, ack);
		acks.Gone(3);
		TEST_ASSERT_EQUALS(acks.Count(), static_cast<size_t>(3));
		TEST_ASSERT((acks.Due(61000, ack) == std::vector<uint32>{4}));
		acks.Taken(4, kSet, 5, r5, true, "", 61500, ack);
		TEST_ASSERT_EQUALS(acks.Took(), acks.Count());

		// a new version: everyone is behind again, from now
		const Mark r6{kSet, 6, 0xB};
		acks.Expect(kSet, 6, r6, {1, 2, 4}, 70000, ack);
		TEST_ASSERT_EQUALS(acks.Took(), static_cast<size_t>(0));
		TEST_ASSERT(acks.Due(80000, ack).empty());
		TEST_ASSERT_EQUALS(acks.Due(85000, ack).size(), static_cast<size_t>(3));
		for (const uint32 id : {1u, 2u, 4u}) {
			acks.Taken(id, kSet, 6, r6, true, "", 86000, ack);
		}
		TEST_ASSERT_EQUALS(acks.Took(), acks.Count());

		// the same content version with new segments (an apply published what an earlier one could not): a zone
		// still on the old segments is behind and gets the version again
		const Mark r6b{kSet, 6, 0xC};
		acks.Expect(kSet, 6, r6b, {1, 2, 4}, 90000, ack);
		TEST_ASSERT_EQUALS(acks.Took(), static_cast<size_t>(0));
		TEST_ASSERT((acks.Due(105000, ack) == std::vector<uint32>{1, 2, 4}));
		acks.Taken(1, kSet, 6, r6b, true, "", 106000, ack);
		acks.Taken(2, kSet, 6, r6, true, "", 106000, ack); // answered, but still on the old segments
		TEST_ASSERT(acks.Current(1));
		TEST_ASSERT(!acks.Current(2));
		// a zone already past the version counts, whatever segments it names
		acks.Taken(4, kSet, 7, Mark{kSet, 7, 0xB}, true, "", 106000, ack);
		TEST_ASSERT(acks.Current(4));
		// a version message that names no segments (world has none) compares the content version only
		acks.Expect(kSet, 6, Mark{}, {1, 2, 4}, 107000, ack);
		TEST_ASSERT_EQUALS(acks.Took(), acks.Count());

		// slice D5-2b: a zone of another release (another content layout) maps its own build's segments of the
		// version named. Without a reads check it is behind; with one, the same registry version in a build world
		// does not read counts, and a build world reads (other item rules, same layout) is still behind
		acks.Expect(kSet, 6, r6b, {1, 2, 4}, 108000, ack);
		acks.Taken(1, kSet, 6, r6b, true, "", 108100, ack);
		acks.Taken(2, kSet, 6, Mark{kSet, 6, 0xD}, true, "", 108100, ack); // another layout
		acks.Taken(4, kSet, 6, r6, true, "", 108100, ack);                 // world's layout, old rules
		TEST_ASSERT(!acks.Current(2));
		acks.SetReads([](uint64 b) { return b == 0xB || b == 0xC; });
		TEST_ASSERT(acks.Current(1));
		TEST_ASSERT(acks.Current(2));
		TEST_ASSERT(!acks.Current(4));
		acks.Taken(2, kSet, 6, Mark{kSet, 5, 0xD}, true, "", 108200, ack); // another layout, an older version
		TEST_ASSERT(!acks.Current(2));

		// the clock: monotonic milliseconds, wider than Timer's 32 bits
		const uint64 a = hs::content::SteadyMs();
		const uint64 b = hs::content::SteadyMs();
		TEST_ASSERT(b >= a);
	}

	// Design 7.4 and owner answer 17: a failed boot serves only segments no item or spell row was journaled after.
	// The journal's version N changed items, but its manifest was never written (world stopped between the commit
	// and the manifest); the tables now hold an edit that fails validation: world must not start with version N-1's
	// items under content version N. An adopt in the same state keeps the older segments, stale.
	void StaleBootTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/stale";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto first = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(first.ok && first.registry.ready);
		store.items[1001] = Item(1001, "Committed Edit", 10);
		auto edit = c::RunApply(store, Input(Kind::Apply, root));
		TEST_ASSERT(edit.ok && edit.registry.ready && edit.registry.built);
		TEST_ASSERT_EQUALS(edit.registry.version, static_cast<uint32>(2));
		// the manifest of version 2 is lost: the journal says 2, the newest manifest is 1
		std::filesystem::remove(
			root + "/" + c::SetDirName(kSet) + "/" + c::ManifestName(2, edit.registry.build_hash), ec);
		TEST_ASSERT(!ManifestExists(root, 2, edit.registry.build_hash));

		auto broken        = Item(1002, "Broken", 10);
		broken.clickeffect = 99999;
		store.items[1002]  = broken;
		auto refused       = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT(refused.registry.kept);
		TEST_ASSERT_MSG(!refused.registry.ready, refused.registry.note.c_str());
		TEST_ASSERT(!refused.registry.stale);
		TEST_ASSERT(refused.registry.note.find("content version 2 has no segments for build") == 0);
		TEST_ASSERT(refused.registry.note.find("version 1, predates") != std::string::npos);

		// an adopt (another process wrote the journal) keeps playing version 1, stale, and says it needs an apply
		auto adopt = c::RunApply(store, Input(Kind::Adopt, root));
		TEST_ASSERT_MSG(adopt.ok, adopt.message.c_str());
		TEST_ASSERT_MSG(adopt.registry.ready, adopt.registry.note.c_str());
		TEST_ASSERT(adopt.registry.stale);
		TEST_ASSERT_EQUALS(adopt.registry.version, static_cast<uint32>(1));

		// fixed: the boot builds version 2 again
		store.items[1002] = Item(1002, "Item 1002", 10);
		auto fixed        = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT_MSG(fixed.ok, fixed.message.c_str());
		TEST_ASSERT_MSG(fixed.registry.ready && fixed.registry.built, fixed.registry.note.c_str());
		TEST_ASSERT_EQUALS(fixed.registry.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(Name(Load(root, fixed.registry), 1001), std::string("Committed Edit"));
	}

	// Design 7.4: segments that are not usable are built again. A manifest whose segment is gone is not reused: a
	// boot with valid tables builds new bases for the same version (the unusable files go first); with tables that
	// fail validation there is nothing to serve.
	void UnmappedTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/unmapped";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto first = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(first.ok && first.registry.ready && first.registry.built);
		const auto build = first.registry.build_hash;
		const auto base  = root + "/" + c::SetDirName(kSet) + "/" + c::SegmentName(c::kSegmentItemsBase, 1, build);
		TEST_ASSERT(std::filesystem::exists(base));

		// the items base is gone, the manifest is not: tables that fail validation cannot rebuild it
		std::filesystem::remove(base, ec);
		auto broken        = Item(1002, "Broken", 10);
		broken.clickeffect = 99999;
		store.items[1002]  = broken;
		auto refused       = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT_MSG(!refused.registry.ready, refused.registry.note.c_str());
		TEST_ASSERT(refused.registry.note.find("version 1 does not map") != std::string::npos);

		// valid tables: version 1 again, new bases, and it maps
		store.items[1002] = Item(1002, "Item 1002", 10);
		auto rebuilt      = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT_MSG(rebuilt.ok, rebuilt.message.c_str());
		TEST_ASSERT_MSG(rebuilt.registry.ready, rebuilt.registry.note.c_str());
		TEST_ASSERT(rebuilt.registry.built && rebuilt.registry.full && !rebuilt.registry.reused);
		TEST_ASSERT_MSG(rebuilt.registry.note.find("version 1 could not be mapped") != std::string::npos, rebuilt.registry.note.c_str());
		TEST_ASSERT_EQUALS(rebuilt.registry.version, static_cast<uint32>(1));
		TEST_ASSERT(std::filesystem::exists(base));
		TEST_ASSERT_EQUALS(Name(Load(root, rebuilt.registry), 1002), std::string("Item 1002"));

		// and the next restart reuses them
		auto again = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(again.ok && again.registry.ready && again.registry.reused);
	}

	// A refused apply leaves the registry as it was: what it planned is not reported (world would call it not ready).
	void RefusedApplyTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/refused";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto first = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(first.ok && first.registry.ready);
		store.items[1001]  = Item(1001, "Good Edit", 10);
		auto broken        = Item(1002, "Broken", 10);
		broken.clickeffect = 99999;
		store.items[1002]  = broken;
		auto refused       = c::RunApply(store, Input(Kind::Apply, root));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT(!refused.registry.kept && !refused.registry.ready);
		TEST_ASSERT(refused.registry.note.empty());
		TEST_ASSERT(!ManifestExists(root, 2, first.registry.build_hash));
	}

	// The zone's prepare and swap (content-registry.md 8.3) with a registry of the test's own and two pairs: a pair
	// that fails drops everything prepared and the swap waits for the retry; the retry swaps the registry first, then
	// the pairs in order, and names the spells that changed; a newer notice merges with one still waiting; segments
	// that do not map prepare no pair.
	void SwapTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/swap";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto first = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(first.ok && first.registry.ready);
		const auto build = first.registry.build_hash;

		const auto notice = [&](uint32 version, uint32 registry_version, uint32 domains) {
			c::VersionNotice n;
			n.set_id           = kSet;
			n.version          = version;
			n.domains          = domains;
			n.registry_set     = kSet;
			n.registry_version = registry_version;
			n.build_hash       = build;
			return n;
		};
		const uint32 spells = c::DomainBit(c::kDomainSpells);
		const uint64 retry  = 5000;

		c::Registry registry(root);
		c::ZoneSwap swap(registry);
		std::vector<std::string> log;
		bool                     b_fails = false;
		swap.AddPair({spells, [&](std::string&) { log.push_back("A prepare"); return true; },
			[&] { log.push_back("A swap"); }, [&] { log.push_back("A drop"); }});
		swap.AddPair({spells, [&](std::string& e) { log.push_back("B prepare"); if (b_fails) { e = "B failed"; } return !b_fails; },
			[&] { log.push_back("B swap"); }, [&] { log.push_back("B drop"); }});
		swap.AddPair({c::DomainBit(c::kDomainItems), [&](std::string&) { log.push_back("C prepare"); return true; },
			[&] { log.push_back("C swap"); }, [&] { log.push_back("C drop"); }});

		// the first notice at zone boot: the registry is prepared and swapped, no pair (no domain named, none served)
		TEST_ASSERT(swap.Offer(notice(1, 1, 0), 0, 1000, retry));
		TEST_ASSERT(swap.Prepared() && registry.HasPrepared());
		TEST_ASSERT(log.empty());
		auto one = swap.Swap(0, 1000, retry);
		TEST_ASSERT(one.has_value());
		TEST_ASSERT(one->registry_swapped && one->all_spells && one->all_items);
		TEST_ASSERT(registry.Current() && registry.Current()->Number() == 1);
		TEST_ASSERT(!swap.Waiting());
		TEST_ASSERT(!swap.Swap(1, 1100, retry).has_value()); // nothing waits

		// version 2 changes spell 3
		store.source[2] = Spell(3, "Changed Shielding");
		auto two        = c::RunApply(store, Input(Kind::Apply, root, registry.Current()));
		TEST_ASSERT(two.ok && two.registry.ready && two.registry.version == 2);

		// pair B fails: A (prepared first) is dropped, so is the registry's prepared version; nothing swaps
		b_fails = true;
		TEST_ASSERT(!swap.Offer(notice(2, 2, spells), 1, 2000, retry));
		TEST_ASSERT_EQUALS(swap.Error(), std::string("B failed"));
		TEST_ASSERT((log == std::vector<std::string>{"A prepare", "B prepare", "A drop"}));
		TEST_ASSERT(!registry.HasPrepared() && !swap.Prepared() && swap.Waiting());
		TEST_ASSERT_EQUALS(swap.RetryAt(), static_cast<uint64>(7000));
		bool failed = false;
		TEST_ASSERT(!swap.Swap(1, 6999, retry, &failed).has_value());
		TEST_ASSERT(!failed);
		TEST_ASSERT_EQUALS(registry.Current()->Number(), static_cast<uint32>(1));

		// the retry comes and fails again: dropped again, the next retry later
		log.clear();
		TEST_ASSERT(!swap.Swap(1, 7000, retry, &failed).has_value());
		TEST_ASSERT(failed);
		TEST_ASSERT((log == std::vector<std::string>{"A prepare", "B prepare", "A drop"}));
		TEST_ASSERT_EQUALS(swap.RetryAt(), static_cast<uint64>(12000));

		// a newer notice (an items change) while version 2 waits: it replaces it, and both notices' domains count
		log.clear();
		TEST_ASSERT(!swap.Offer(notice(3, 2, c::DomainBit(c::kDomainItems)), 1, 8000, retry));
		TEST_ASSERT_EQUALS(swap.Pending().version, static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(swap.Pending().domains, spells | c::DomainBit(c::kDomainItems));
		TEST_ASSERT((log == std::vector<std::string>{"A prepare", "B prepare", "A drop"})); // C never prepared

		// B works now: at the retry everything prepares; the swap runs the registry, then A, B, C in order
		b_fails = false;
		log.clear();
		auto three = swap.Swap(1, 13000, retry, &failed);
		TEST_ASSERT(!failed);
		TEST_ASSERT(three.has_value());
		TEST_ASSERT((log == std::vector<std::string>{"A prepare", "B prepare", "C prepare", "A swap", "B swap", "C swap"}));
		TEST_ASSERT(three->registry_swapped && !three->all_spells);
		TEST_ASSERT((three->changed_spells == std::unordered_set<uint32>{3}));
		TEST_ASSERT(!three->all_items && three->changed_items.empty()); // a spell-only version changes no item
		TEST_ASSERT_EQUALS(three->notice.version, static_cast<uint32>(3));
		TEST_ASSERT(three->outgoing && three->outgoing->Number() == 1);
		TEST_ASSERT_EQUALS(registry.Current()->Number(), static_cast<uint32>(2));
		TEST_ASSERT(swap.Error().empty() && !swap.Waiting());

		// segments that do not exist: the registry's prepare fails first and no pair prepares
		log.clear();
		TEST_ASSERT(!swap.Offer(notice(4, 99, spells), 3, 20000, retry));
		TEST_ASSERT(swap.Error().find("the segments of registry version 99 did not prepare") == 0);
		TEST_ASSERT(log.empty());
		TEST_ASSERT_EQUALS(registry.Current()->Number(), static_cast<uint32>(2));
		// a newer notice naming segments that exist takes over; the registry is already there, so no registry swap
		auto good = notice(5, 2, 0);
		TEST_ASSERT(swap.Offer(good, 3, 21000, retry));
		auto five = swap.Swap(3, 21000, retry);
		TEST_ASSERT(five.has_value() && !five->registry_swapped);
		TEST_ASSERT_EQUALS(five->notice.domains, spells); // the waiting notice's domains are kept
		TEST_ASSERT((log == std::vector<std::string>{"A prepare", "B prepare", "A swap", "B swap"}));

		// a version that moved and names no domain changes every domain for the pairs
		TEST_ASSERT_EQUALS(c::ZoneSwap::PairDomains(notice(6, 2, 0), 5), c::kEveryDomain);
		TEST_ASSERT_EQUALS(c::ZoneSwap::PairDomains(notice(6, 2, 0), 0), static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(c::ZoneSwap::PairDomains(notice(5, 2, 0), 5), static_cast<uint32>(0));
	}

	// hs_content_versions gets one row per written version, in the journal's transaction, with the kind's number.
	void VersionRecordTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/records";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(boot.ok);
		store.items[1001] = Item(1001, "Noted", 10);
		auto in           = Input(Kind::Apply, root);
		in.note           = "registry smoke";
		auto apply        = c::RunApply(store, in);
		TEST_ASSERT(apply.ok);
		TEST_ASSERT_EQUALS(store.versions.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(static_cast<int>(store.versions[0].kind), 2);
		TEST_ASSERT_EQUALS(static_cast<int>(store.versions[1].kind), 1);
		TEST_ASSERT_EQUALS(store.versions[1].note, std::string("registry smoke"));
		TEST_ASSERT_EQUALS(store.versions[1].changed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(store.versions[1].domains, c::DomainBit(c::kDomainItems));

		c::VersionRecord v;
		v.set_id     = 7;
		v.version    = 3;
		v.applied_by = "Tester";
		v.kind       = 1;
		v.note       = "it's";
		const auto sql = c::VersionSql(v, true, [](const std::string& s) {
			std::string out;
			for (const char ch : s) {
				if (ch == '\'') {
					out += '\\';
				}
				out += ch;
			}
			return out;
		});
		TEST_ASSERT_EQUALS(sql.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(sql[0], std::string("DELETE FROM hs_content_versions"));
		TEST_ASSERT(sql[1].find("REPLACE INTO hs_content_versions") == 0);
		TEST_ASSERT(sql[1].find("'it\\'s'") != std::string::npos);
		TEST_ASSERT(sql[1].find(", NULL, ") != std::string::npos); // rollback_to
		TEST_ASSERT(sql[2].find("UPDATE hs_content_meta SET applied_by = 'Tester'") == 0);
	}

	// Slice D5-2b, `world content:build-segments`: an adopt with segments_only builds another build's segments of the
	// journal's version and writes its current.<build>, and nothing else: no resend marks, no meta note, the legacy
	// "current" and the running build's files untouched (no pruning).
	void BuildSegmentsTest()
	{
		namespace c            = hs::content;
		const std::string root = Root() + "/build-segments";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		SegmentStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(boot.ok && boot.registry.ready);
		store.items[1001] = Item(1001, "Edited", 10);
		auto in   = Input(Kind::Apply, root);
		in.segment_keep_minutes = 0;
		auto edit = c::RunApply(store, in);
		TEST_ASSERT(edit.ok && edit.registry.ready && edit.registry.version == 2);
		const uint64 running = edit.registry.build_hash;
		const uint32 noted   = store.noted_registry;
		const uint32 marks   = store.resend_marks;

		// the other release: here another build hash through the item rules (its layout would do the same)
		auto other                    = Input(Kind::Adopt, root);
		other.who                     = "build-segments";
		other.segments_only           = true;
		other.feed_loaded             = false;
		other.rules.disable_no_drop   = true;
		other.segment_keep_minutes    = 0;
		const uint64 build            = c::BuildHash(other.rules);
		TEST_ASSERT(build != running);
		auto built = c::RunApply(store, other);
		TEST_ASSERT_MSG(built.ok, built.message.c_str());
		TEST_ASSERT_MSG(built.registry.ready && built.registry.built, built.registry.note.c_str());
		TEST_ASSERT_EQUALS(built.registry.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(built.registry.build_hash, build);
		TEST_ASSERT_EQUALS(built.registry.pruned, static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(store.noted_registry, noted);
		TEST_ASSERT_EQUALS(store.resend_marks, marks);
		TEST_ASSERT(ManifestExists(root, 2, build));
		TEST_ASSERT(ManifestExists(root, 2, running)); // the running build's, even with no keep time
		TEST_ASSERT_EQUALS(Name(Load(root, built.registry), 1001), std::string("Edited"));

		const auto line = [&](const std::string& name) {
			std::ifstream f(root + "/" + name);
			std::string   text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
			c::CurrentLine l;
			std::string    error;
			return c::ParseCurrent(text, l, error) ? l : c::CurrentLine{};
		};
		TEST_ASSERT_EQUALS(line(c::CurrentName(build)).build_hash, build);
		TEST_ASSERT_EQUALS(line(c::CurrentName(build)).version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(line(c::kCurrentName).build_hash, running); // the legacy copy stays the running world's
		TEST_ASSERT_EQUALS(line(c::CurrentName(running)).build_hash, running);

		// again: reused, nothing written
		auto again = c::RunApply(store, other);
		TEST_ASSERT(again.ok && again.registry.ready && again.registry.reused && !again.registry.built);

		// the running world's next apply prunes, and keeps the other build's current version
		store.items[1002] = Item(1002, "Edited too", 10);
		auto next = c::RunApply(store, in);
		TEST_ASSERT(next.ok && next.registry.ready && next.registry.version == 3);
		TEST_ASSERT(ManifestExists(root, 2, build));
		TEST_ASSERT(!ManifestExists(root, 2, running));

		// only for adopt
		auto wrong          = Input(Kind::Apply, root);
		wrong.segments_only = true;
		auto refused        = c::RunApply(store, wrong);
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT(refused.error.find("segments only is for adopt") != std::string::npos);
	}
};
