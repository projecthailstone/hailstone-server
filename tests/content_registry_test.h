#pragma once

// The content registry library (common/content_registry.h, common/content_build.h; docs/server/content-registry.md
// section 7, slice R1): segment headers, the item overlay, the spell index, changed-since lists, pins and manifests.
// Files go to a folder under the system temp directory, removed at the end.

#include "common/content_build.h"
#include "common/content_publish.h"
#include "common/content_registry.h"
#include "common/content_swap.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

class ContentRegistryTest : public Test::Suite {
public:
	ContentRegistryTest()
	{
		TEST_ADD(ContentRegistryTest::HeaderTest);
		TEST_ADD(ContentRegistryTest::ItemOverlayTest);
		TEST_ADD(ContentRegistryTest::SpellIndexTest);
		TEST_ADD(ContentRegistryTest::ChangedSinceTest);
		TEST_ADD(ContentRegistryTest::PinTest);
		TEST_ADD(ContentRegistryTest::ManifestTest);
		TEST_ADD(ContentRegistryTest::AaTest);
		TEST_ADD(ContentRegistryTest::RepublishTest);
		TEST_ADD(ContentRegistryTest::SpellLimitTest);
		TEST_ADD(ContentRegistryTest::RetireTest);
		TEST_ADD(ContentRegistryTest::ThreadPinsTest);
		TEST_ADD(ContentRegistryTest::SideBySideTest);
	}

	~ContentRegistryTest() override
	{
		std::error_code ec;
		std::filesystem::remove_all(Root(), ec);
	}

private:
	using Manifest     = hs::content::Manifest;
	using ManifestFile = hs::content::ManifestFile;
	using Written      = hs::content::WrittenSegment;
	using Writer       = hs::content::SegmentWriter;

	static constexpr uint64 kBuild = 0x0badc0ffee123456ull;

	static std::string Root()
	{
#ifndef _WIN32
		const auto pid = static_cast<long>(::getpid());
#else
		const long pid = 0;
#endif
		return (std::filesystem::temp_directory_path() / ("hs_content_registry_test_" + std::to_string(pid))).string();
	}

	static EQ::ItemData MakeItem(uint32 id, const char* name, int32 hp)
	{
		EQ::ItemData item{};
		item.ID = id;
		std::snprintf(item.Name, sizeof(item.Name), "%s", name);
		item.HP = hp;
		return item;
	}

	static SPDat_Spell_Struct MakeSpell(int id, const char* name)
	{
		SPDat_Spell_Struct s{};
		s.id = id;
		std::snprintf(s.name, sizeof(s.name), "%s", name);
		return s;
	}

	static ManifestFile File(const Written& w, uint32 version)
	{
		ManifestFile f;
		f.present   = true;
		f.name      = w.name;
		f.version   = version;
		f.body_hash = w.body_hash;
		return f;
	}

	static hs::content::AaData SampleAa()
	{
		hs::content::AaData aa;
		hs::content::AaData::Ability a;
		a.id            = 7;
		a.name          = "Innate Strength";
		a.classes       = 65535;
		a.first_rank_id = 100;
		a.enabled       = 1;
		a.charges       = -1;
		aa.abilities.push_back(a);
		hs::content::AaData::Rank r;
		r.id      = 100;
		r.cost    = 2;
		r.next_id = 101;
		r.prev_id = -1;
		aa.ranks.push_back(r);
		aa.effects.push_back({100, 1, 4, 2, 0});
		aa.prereqs.push_back({100, 3, 1});
		return aa;
	}

	// Writes the items base of `version` over items, plus retired ids.
	static bool ItemsBase(
		Writer& w, uint32 version, const std::vector<EQ::ItemData>& items, std::vector<uint32> retired, Written& out)
	{
		uint32 max_id = 0;
		for (const auto& i : items) {
			max_id = std::max(max_id, i.ID);
		}
		std::string error;
		return w.WriteItemsBase(
			version, static_cast<uint32>(items.size()), max_id,
			[&](EQ::FixedMemoryHashSet<EQ::ItemData>& hash) {
				for (const auto& i : items) {
					hash.insert(i.ID, i);
				}
			},
			std::move(retired), out, error);
	}

	static bool SpellsBase(Writer& w, uint32 version, uint32 count, std::vector<uint32> retired, Written& out)
	{
		std::vector<SPDat_Spell_Struct> recs(count);
		for (uint32 i = 0; i < count; ++i) {
			recs[i] = MakeSpell(static_cast<int>(i), ("Spell " + std::to_string(i)).c_str());
		}
		std::string error;
		return w.WriteSpellsBase(version, recs.data(), count, std::move(retired), out, error);
	}

	static Manifest NewManifest(uint64 set, uint32 version)
	{
		Manifest m;
		m.set_id     = set;
		m.version    = version;
		m.build_hash = kBuild;
		return m;
	}

	static hs::content::ItemDeltaRecord ItemDelta(uint32 id, uint32 version, bool retired, int32 hp)
	{
		hs::content::ItemDeltaRecord r;
		r.id      = id;
		r.version = version;
		r.retired = retired;
		r.record  = MakeItem(id, ("Item " + std::to_string(id)).c_str(), hp);
		return r;
	}

	static hs::content::SpellDeltaRecord SpellDelta(uint32 id, uint32 version, bool retired, const char* name)
	{
		hs::content::SpellDeltaRecord r;
		r.id      = id;
		r.version = version;
		r.retired = retired;
		r.record  = MakeSpell(static_cast<int>(id), name);
		return r;
	}

	// The fixture most tests share (set 0x10): version 1 is a pure base; version 3 lies over it with
	// items: 1002 changed at 2 (hp 99), 1001 retired at 3, 2000 new at 3
	// version 4 lies over it with spells: 3 changed at 2, 8 retired at 4, 45000 new at 4 (items delta as version 3's,
	// written again for version 4).
	static constexpr uint64 kSet = 0x10;

	bool BuildFixture()
	{
		Writer      w(Root(), kSet, kBuild);
		std::string error;
		Written     ib, sb, aa1, id3, aa3, id4, sd4, aa4;
		const std::vector<EQ::ItemData> items = {
			MakeItem(1001, "Rusty Sword", 10), MakeItem(1002, "Cloth Cap", 5), MakeItem(1005, "Old Boot", 1)};
		if (!ItemsBase(w, 1, items, {1005}, ib) || !SpellsBase(w, 1, 10, {7}, sb) ||
			!w.WriteAa(1, SampleAa(), aa1, error)) {
			return false;
		}
		Manifest m1    = NewManifest(kSet, 1);
		m1.items_base  = File(ib, 1);
		m1.spells_base = File(sb, 1);
		m1.aa          = File(aa1, 1);
		if (!w.WriteManifest(m1, error)) {
			return false;
		}

		std::vector<hs::content::ItemDeltaRecord> idelta = {
			ItemDelta(1002, 2, false, 99), ItemDelta(1001, 3, true, 10), ItemDelta(2000, 3, false, 7)};
		if (!w.WriteItemsDelta(3, 1, idelta, id3, error) || !w.WriteAa(3, SampleAa(), aa3, error)) {
			return false;
		}
		Manifest m3    = NewManifest(kSet, 3);
		m3.items_base  = File(ib, 1);
		m3.items_delta = File(id3, 3);
		m3.spells_base = File(sb, 1);
		m3.aa          = File(aa3, 3);
		if (!w.WriteManifest(m3, error)) {
			return false;
		}

		std::vector<hs::content::SpellDeltaRecord> sdelta = {
			SpellDelta(45000, 4, false, "Far Spell"), SpellDelta(3, 2, false, "Spell 3 Changed"),
			SpellDelta(8, 4, true, "Spell 8")};
		if (!w.WriteItemsDelta(4, 1, idelta, id4, error) || !w.WriteSpellsDelta(4, 1, sdelta, sd4, error) ||
			!w.WriteAa(4, SampleAa(), aa4, error)) {
			return false;
		}
		Manifest m4     = NewManifest(kSet, 4);
		m4.items_base   = File(ib, 1);
		m4.items_delta  = File(id4, 4);
		m4.spells_base  = File(sb, 1);
		m4.spells_delta = File(sd4, 4);
		m4.aa           = File(aa4, 4);
		return w.WriteManifest(m4, error);
	}

	hs::content::Pin LoadFixture(uint32 version)
	{
		static bool built = false;
		if (!built) {
			std::error_code ec;
			std::filesystem::remove_all(Root(), ec);
			built = BuildFixture();
			if (!built) {
				return nullptr;
			}
		}
		hs::content::Registry r(Root());
		std::string           error;
		if (!r.Prepare(kSet, version, kBuild, error)) {
			std::fprintf(stderr, "fixture version %u: %s\n", version, error.c_str());
			return nullptr;
		}
		r.SwapPrepared();
		return r.Current();
	}

	static void Flip(const std::string& path, uint64 at)
	{
		std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
		f.seekg(static_cast<std::streamoff>(at));
		char c = 0;
		f.read(&c, 1);
		c = static_cast<char>(c ^ 0x5a);
		f.seekp(static_cast<std::streamoff>(at));
		f.write(&c, 1);
	}

	void HeaderTest()
	{
		using namespace hs::content;
		SegmentHeader h;
		h.kind          = kSegmentItemsDelta;
		h.set_id        = 0x0123456789abcdefull;
		h.version       = 42;
		h.base_version  = 40;
		h.record_size   = RecordSize(kSegmentItemsDelta);
		h.record_count  = 3;
		h.retired_count = 1;
		h.max_id        = 2000;
		h.build_hash    = kBuild;
		h.body_hash     = 0xfeedfacecafebeefull;
		h.body_size     = 4096;
		uint8 raw[kSegmentHeaderSize];
		EncodeHeader(h, raw);
		TEST_ASSERT(raw[0] == 'H' && raw[1] == 'S' && raw[2] == 'R' && raw[3] == 'G');
		const SegmentHeader d = DecodeHeader(raw);
		TEST_ASSERT(d.magic == kSegmentMagic && d.format == kSegmentFormat && d.kind == h.kind);
		TEST_ASSERT(d.set_id == h.set_id && d.version == 42 && d.base_version == 40);
		TEST_ASSERT(d.record_size == h.record_size && d.record_count == 3 && d.retired_count == 1);
		TEST_ASSERT(d.max_id == 2000 && d.build_hash == kBuild && d.body_hash == h.body_hash && d.body_size == 4096);

		SegmentExpect expect;
		expect.kind       = kSegmentItemsDelta;
		expect.set_id     = h.set_id;
		expect.build_hash = kBuild;
		const uint64 size = kSegmentHeaderSize + h.body_size;
		std::string  error;
		TEST_ASSERT(CheckHeader(d, expect, size, error));

		auto refused = [&](SegmentHeader bad, uint64 file_size) {
			std::string why;
			return !CheckHeader(bad, expect, file_size, why) && !why.empty();
		};
		SegmentHeader bad = d;
		bad.magic         = 0x12345678;
		TEST_ASSERT(refused(bad, size));
		bad        = d;
		bad.format = 2;
		TEST_ASSERT(refused(bad, size));
		bad      = d;
		bad.kind = kSegmentSpellsDelta;
		TEST_ASSERT(refused(bad, size));
		bad        = d;
		bad.set_id = 1;
		TEST_ASSERT(refused(bad, size));
		bad             = d;
		bad.record_size = h.record_size + 4;
		TEST_ASSERT(refused(bad, size));
		bad            = d;
		bad.build_hash = kBuild + 1;
		TEST_ASSERT(refused(bad, size));
		TEST_ASSERT(refused(d, size + 1));
		TEST_ASSERT(refused(d, size - 1));
		TEST_ASSERT(refused(d, 10));

		// The writer reads back what it wrote and refuses to rename a file whose body does not hash right.
		const uint64 set = 0x20;
		Writer       w(Root(), set, kBuild);
		Written      out;
		TEST_ASSERT(w.WriteAa(5, SampleAa(), out, error));
		const std::string good = w.Dir() + "/" + SegmentName(kSegmentAa, 5, kBuild);
		TEST_ASSERT(std::filesystem::exists(good));
		TEST_ASSERT(!std::filesystem::exists(good + ".tmp"));
		TEST_ASSERT(out.name == SegmentName(kSegmentAa, 5, kBuild));

		w.after_write = [](const std::string& tmp) { Flip(tmp, kSegmentHeaderSize + 2); };
		error.clear();
		TEST_ASSERT(!w.WriteAa(6, SampleAa(), out, error));
		TEST_ASSERT(error.find("not published") != std::string::npos);
		const std::string bad_file = w.Dir() + "/" + SegmentName(kSegmentAa, 6, kBuild);
		TEST_ASSERT(!std::filesystem::exists(bad_file));
		TEST_ASSERT(!std::filesystem::exists(bad_file + ".tmp"));

		// A header changed on disk after writing is refused by the writer too.
		w.after_write = [](const std::string& tmp) { Flip(tmp, 9); }; // set id
		TEST_ASSERT(!w.WriteAa(7, SampleAa(), out, error));
		w.after_write = nullptr;

		// A reader refuses a file whose header does not match the manifest.
		auto mapping = Mapping::Open(good, error);
		TEST_ASSERT(mapping != nullptr);
		TEST_ASSERT(mapping->Header().kind == kSegmentAa && mapping->Header().version == 5);
		TEST_ASSERT(mapping->Size() == kSegmentHeaderSize + mapping->Header().body_size);
		TEST_ASSERT(Mapping::Open(w.Dir() + "/no-such-file", error) == nullptr);

		// The fixture loads; a manifest whose body hash differs from a file's is refused.
		TEST_ASSERT(LoadFixture(1) != nullptr);
		Manifest m;
		std::string text;
		{
			std::ifstream in(Root() + "/" + SetDirName(kSet) + "/" + ManifestName(1, kBuild));
			text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}
		TEST_ASSERT(ParseManifest(text, m, error));
		Manifest wrong = m;
		wrong.aa.body_hash ^= 1;
		TEST_ASSERT(Version::Load(Root() + "/" + SetDirName(kSet), wrong, error) == nullptr);
		TEST_ASSERT(error.find("body hash") != std::string::npos);
		wrong        = m;
		wrong.set_id = 0x11;
		TEST_ASSERT(Version::Load(Root() + "/" + SetDirName(kSet), wrong, error) == nullptr);
		wrong            = m;
		wrong.build_hash = kBuild ^ 1;
		TEST_ASSERT(Version::Load(Root() + "/" + SetDirName(kSet), wrong, error) == nullptr);
		TEST_ASSERT(Version::Load(Root() + "/" + SetDirName(kSet), m, error) != nullptr);
	}

	void ItemOverlayTest()
	{
		auto base = LoadFixture(1);
		auto v    = LoadFixture(3);
		TEST_ASSERT(base != nullptr && v != nullptr);
		if (!base || !v) {
			return;
		}
		TEST_ASSERT(base->Number() == 1 && base->BaseNumber() == 1 && base->SetId() == kSet);
		TEST_ASSERT(base->BuildHash() == kBuild);
		TEST_ASSERT(base->Item(1002) && base->Item(1002)->HP == 5);
		TEST_ASSERT(base->Item(2000) == nullptr);
		TEST_ASSERT(base->ItemRetired(1005) && !base->ItemRetired(1001));
		TEST_ASSERT(base->ItemMaxId() == 1005);

		TEST_ASSERT(v->Number() == 3 && v->BaseNumber() == 1);
		// The delta wins.
		TEST_ASSERT(v->Item(1002) && v->Item(1002)->HP == 99 && v->Item(1002)->ID == 1002);
		TEST_ASSERT(!v->ItemRetired(1002));
		TEST_ASSERT(v->ItemSince(1002) == 2);
		// A retired item is returned and flagged.
		TEST_ASSERT(v->Item(1001) && v->ItemRetired(1001));
		TEST_ASSERT(v->Item(1005) && v->ItemRetired(1005) && v->ItemSince(1005) == 1);
		// A new id beyond the base's max is found.
		TEST_ASSERT(v->Item(2000) && v->Item(2000)->HP == 7 && v->ItemMaxId() == 2000);
		TEST_ASSERT(v->Item(1003) == nullptr && v->Item(0) == nullptr && v->Item(5000) == nullptr);
		TEST_ASSERT(v->ItemSince(1003) == 0);

		// NextItem walks the union in id order, as IterateItems does.
		std::vector<uint32> seen;
		uint32              id = 0;
		while (const EQ::ItemData* item = v->NextItem(&id)) {
			seen.push_back(item->ID);
		}
		TEST_ASSERT((seen == std::vector<uint32>{1001, 1002, 1005, 2000}));
		id = 1003;
		TEST_ASSERT(v->NextItem(&id)->ID == 1005 && id == 1006);
		TEST_ASSERT(v->NextItem(nullptr) == nullptr);

		// The empty version.
		hs::content::Version empty;
		id = 0;
		TEST_ASSERT(empty.Item(1) == nullptr && empty.NextItem(&id) == nullptr && empty.SpellCount() == 0);
	}

	void SpellIndexTest()
	{
		auto v = LoadFixture(4);
		TEST_ASSERT(v != nullptr);
		if (!v) {
			return;
		}
		TEST_ASSERT(v->SpellBaseNumber() == 1);
		TEST_ASSERT(v->SpellCount() == 45001);
		TEST_ASSERT(std::string(v->Spell(2).name) == "Spell 2" && v->SpellSince(2) == 1);
		TEST_ASSERT(std::string(v->Spell(3).name) == "Spell 3 Changed" && v->SpellSince(3) == 2);
		TEST_ASSERT(std::string(v->Spell(45000).name) == "Far Spell" && v->Spell(45000).id == 45000);
		TEST_ASSERT(v->SpellSince(45000) == 4);
		// Ids the version lacks give a zeroed record.
		TEST_ASSERT(v->Spell(20000).id == 0 && v->Spell(20000).name[0] == '\0' && v->SpellSince(20000) == 0);
		TEST_ASSERT(v->Spell(-1).name[0] == '\0' && v->Spell(45001).name[0] == '\0');
		// Retired: 7 in the base, 8 in the delta.
		TEST_ASSERT(v->SpellRetired(7) && v->SpellRetired(8) && !v->SpellRetired(3) && !v->SpellRetired(45000));
		TEST_ASSERT(!v->SpellRetired(-5) && !v->SpellRetired(50000));
		TEST_ASSERT(std::string(v->Spell(7).name) == "Spell 7");

		auto base = LoadFixture(3);
		TEST_ASSERT(base && base->SpellCount() == 10 && std::string(base->Spell(3).name) == "Spell 3");
	}

	void ChangedSinceTest()
	{
		auto v = LoadFixture(4);
		TEST_ASSERT(v != nullptr);
		if (!v) {
			return;
		}
		bool all = true;
		// One version behind.
		auto items = v->ItemsChangedSince(3, &all);
		TEST_ASSERT(!all && items.empty());
		auto spells = v->SpellsChangedSince(3, &all);
		TEST_ASSERT(!all && (spells == std::vector<uint32>{8, 45000}));
		// Several versions behind.
		items = v->ItemsChangedSince(2, &all);
		TEST_ASSERT(!all && (items == std::vector<uint32>{1001, 2000}));
		items = v->ItemsChangedSince(1, &all);
		TEST_ASSERT(!all && (items == std::vector<uint32>{1001, 1002, 2000}));
		spells = v->SpellsChangedSince(1, &all);
		TEST_ASSERT(!all && (spells == std::vector<uint32>{3, 8, 45000}));
		// Up to date.
		TEST_ASSERT(v->ItemsChangedSince(4, &all).empty() && !all);
		// Before the base: everything.
		items = v->ItemsChangedSince(0, &all);
		TEST_ASSERT(all && items.empty());

		// Across a new base: version 6 has new bases at 5 and an items delta at 6.
		using namespace hs::content;
		Writer      w(Root(), kSet, kBuild);
		Written     ib, sb, idelta, aa;
		std::string error;
		TEST_ASSERT(ItemsBase(w, 5, {MakeItem(1002, "Cloth Cap", 99), MakeItem(2000, "New", 7)}, {}, ib));
		TEST_ASSERT(SpellsBase(w, 5, 12, {}, sb));
		TEST_ASSERT(w.WriteItemsDelta(6, 5, {ItemDelta(1002, 6, false, 120)}, idelta, error));
		TEST_ASSERT(w.WriteAa(6, SampleAa(), aa, error));
		Manifest m     = NewManifest(kSet, 6);
		m.items_base   = File(ib, 5);
		m.items_delta  = File(idelta, 6);
		m.spells_base  = File(sb, 5);
		m.aa           = File(aa, 6);
		TEST_ASSERT(w.WriteManifest(m, error));
		auto v6 = LoadFixture(6);
		TEST_ASSERT(v6 != nullptr);
		if (!v6) {
			return;
		}
		TEST_ASSERT(v6->BaseNumber() == 5 && v6->Item(1002)->HP == 120 && v6->Item(1001) == nullptr);
		items = v6->ItemsChangedSince(4, &all);
		TEST_ASSERT(all && items.empty());
		spells = v6->SpellsChangedSince(4, &all);
		TEST_ASSERT(all);
		items = v6->ItemsChangedSince(5, &all);
		TEST_ASSERT(!all && (items == std::vector<uint32>{1002}));
		spells = v6->SpellsChangedSince(5, &all);
		TEST_ASSERT(!all && spells.empty());
	}

	void PinTest()
	{
		using namespace hs::content;
		const std::string root = Root() + "/pins";
		const uint64      set  = 0x30;
		Writer            w(root, set, kBuild);
		std::string       error;

		Registry r(root);
		r.SetRetireKeep(std::chrono::milliseconds(0)); // RetireTest covers the keep
		// Nothing published yet: OpenCurrent gives up after its wait.
		TEST_ASSERT(!r.OpenCurrent(std::chrono::seconds(0), error));
		TEST_ASSERT(error.find("current") != std::string::npos);

		auto publish = [&](uint32 version, int32 hp) {
			Written ib, sb, aa;
			if (!ItemsBase(w, version, {MakeItem(1001, "Rusty Sword", hp)}, {}, ib) ||
				!SpellsBase(w, version, 4, {}, sb) || !w.WriteAa(version, SampleAa(), aa, error)) {
				return false;
			}
			Manifest m    = NewManifest(set, version);
			m.items_base  = File(ib, version);
			m.spells_base = File(sb, version);
			m.aa          = File(aa, version);
			return w.WriteManifest(m, error) && Writer::WriteCurrent(root, {set, version, kBuild}, error);
		};

		const int live0 = Mapping::Live();
		TEST_ASSERT(publish(1, 10));
		TEST_ASSERT(r.OpenCurrent(std::chrono::seconds(1), error));
		Pin p1 = r.Current();
		TEST_ASSERT(p1 && p1->Number() == 1 && p1->Item(1001)->HP == 10);
		const int live1 = Mapping::Live();
		TEST_ASSERT(live1 > live0);

		TEST_ASSERT(!r.SwapPrepared()); // nothing prepared
		TEST_ASSERT(publish(2, 20));
		TEST_ASSERT(r.Prepare(set, 2, kBuild, error));
		TEST_ASSERT(r.HasPrepared() && r.Current()->Number() == 1);
		TEST_ASSERT(r.SwapPrepared());
		TEST_ASSERT(!r.HasPrepared() && r.Current()->Number() == 2 && r.Current()->Item(1001)->HP == 20);

		// The old version stays mapped while a pin is held, even with its files deleted.
		TEST_ASSERT(Mapping::Live() > live1);
		std::filesystem::remove(w.Dir() + "/" + SegmentName(kSegmentItemsBase, 1, kBuild));
		std::filesystem::remove(w.Dir() + "/" + SegmentName(kSegmentSpellsBase, 1, kBuild));
		Pin copy = p1; // a second holder, as a Lua_Item would keep
		p1.reset();
		TEST_ASSERT(copy->Item(1001)->HP == 10 && std::string(copy->Item(1001)->Name) == "Rusty Sword");
		TEST_ASSERT(std::string(copy->Spell(2).name) == "Spell 2");
		// It unmaps when the last pin goes: the registry keeps the outgoing version until a later release.
		copy.reset();
		TEST_ASSERT(Mapping::Live() > live1 && r.RetiredCount() == 1);
		r.ReleaseRetired();
		TEST_ASSERT(Mapping::Live() == live1 && r.RetiredCount() == 0);

		// A failed prepare leaves the current version alone; DropPrepared drops a prepared one.
		TEST_ASSERT(!r.Prepare(set, 9, kBuild, error));
		TEST_ASSERT(r.Current()->Number() == 2 && !r.HasPrepared());
		TEST_ASSERT(r.Prepare(set, 2, kBuild, error));
		r.DropPrepared();
		TEST_ASSERT(!r.HasPrepared());

		// The process registry sets Now() at its swap.
		auto& instance = Registry::Instance();
		instance.SetRoot(root);
		TEST_ASSERT(instance.OpenCurrent(std::chrono::seconds(1), error));
		TEST_ASSERT(Now().Number() == 2 && Now().Item(1001)->HP == 20);
		TEST_ASSERT(&Now() == instance.Current().get());
	}

	void ManifestTest()
	{
		using namespace hs::content;
		TEST_ASSERT(SegmentName(kSegmentItemsBase, 40, kBuild) == "items.base.40." + Hex16(kBuild));
		TEST_ASSERT(SegmentName(kSegmentSpellsDelta, 42, kBuild) == "spells.delta.42.0badc0ffee123456");
		TEST_ASSERT(SegmentName(kSegmentAa, 42, kBuild) == "aa.42.0badc0ffee123456");
		TEST_ASSERT(ManifestName(42, kBuild) == "v42.0badc0ffee123456.manifest");
		TEST_ASSERT(SetDirName(0x0123456789abcdefull) == "0123456789abcdef");

		Manifest m      = NewManifest(0x0123456789abcdefull, 42);
		auto     named  = [&](uint16 kind, uint32 v, uint64 hash) {
            ManifestFile f;
            f.present   = true;
            f.name      = SegmentName(kind, v, kBuild);
            f.version   = v;
            f.body_hash = hash;
            return f;
		};
		m.items_base   = named(kSegmentItemsBase, 40, 1);
		m.items_delta  = named(kSegmentItemsDelta, 42, 2);
		m.spells_base  = named(kSegmentSpellsBase, 40, 3);
		m.spells_delta = named(kSegmentSpellsDelta, 42, 4);
		m.aa           = named(kSegmentAa, 42, 5);
		const std::string text = FormatManifest(m);
		TEST_ASSERT(text.find("set=0123456789abcdef\nversion=42\n") == 0);
		TEST_ASSERT(text.find("items_base=items.base.40.0badc0ffee123456 0000000000000001\n") != std::string::npos);

		Manifest    p;
		std::string error;
		TEST_ASSERT(ParseManifest(text, p, error));
		TEST_ASSERT(p.set_id == m.set_id && p.version == 42 && p.build_hash == kBuild);
		TEST_ASSERT(p.items_base.present && p.items_base.version == 40 && p.items_base.body_hash == 1);
		TEST_ASSERT(p.items_delta.present && p.items_delta.name == m.items_delta.name);
		TEST_ASSERT(p.spells_delta.body_hash == 4 && p.aa.version == 42);

		// Missing delta lines are allowed.
		Manifest no_delta     = m;
		no_delta.items_delta  = {};
		no_delta.spells_delta = {};
		TEST_ASSERT(ParseManifest(FormatManifest(no_delta), p, error));
		TEST_ASSERT(!p.items_delta.present && !p.spells_delta.present && p.items_base.present);

		// Unknown keys, comments, blank lines and CRLF are ignored.
		TEST_ASSERT(ParseManifest("# made by world\r\n\nfuture_thing=1\n" + text + "zones=12\n", p, error));
		TEST_ASSERT(p.version == 42 && p.aa.present);

		auto refused = [&](const std::string& t) {
			Manifest    q;
			std::string why;
			return !ParseManifest(t, q, why) && !why.empty();
		};
		TEST_ASSERT(refused("garbage\n" + text));
		TEST_ASSERT(refused(text + "=x\n"));
		TEST_ASSERT(refused(FormatManifest(Manifest{})));                // no files
		Manifest no_aa = m;
		no_aa.aa       = {};
		TEST_ASSERT(refused(FormatManifest(no_aa)));                      // aa is required
		Manifest no_base  = m;
		no_base.items_base = {};
		TEST_ASSERT(refused(FormatManifest(no_base)));                    // a base is required
		std::string bad_set = text;
		bad_set.replace(bad_set.find("set=") + 4, 2, "zz");
		TEST_ASSERT(refused(bad_set));
		TEST_ASSERT(refused(text + "aa=aa.42.0badc0ffee123456 0000000000000005\n")); // twice
		TEST_ASSERT(refused("set=0123456789abcdef\nversion=4x\n"));
		// Names carry the build hash: a file of another build is refused.
		Manifest other_build      = m;
		other_build.aa.name       = SegmentName(kSegmentAa, 42, kBuild ^ 0xff);
		TEST_ASSERT(refused(FormatManifest(other_build)));
		// A file named for another kind, or a delta for another version, or a base from the future.
		Manifest wrong_kind       = m;
		wrong_kind.items_base.name = SegmentName(kSegmentSpellsBase, 40, kBuild);
		TEST_ASSERT(refused(FormatManifest(wrong_kind)));
		Manifest old_delta         = m;
		old_delta.items_delta.name = SegmentName(kSegmentItemsDelta, 41, kBuild);
		TEST_ASSERT(refused(FormatManifest(old_delta)));
		Manifest future_base        = m;
		future_base.spells_base.name = SegmentName(kSegmentSpellsBase, 43, kBuild);
		TEST_ASSERT(refused(FormatManifest(future_base)));
		TEST_ASSERT(refused(text.substr(0, text.find("items_base=")) +
			"items_base=items.base.40.0badc0ffee123456\n")); // no hash

		// "current".
		CurrentLine c{0x0123456789abcdefull, 42, kBuild};
		TEST_ASSERT(FormatCurrent(c) == "0123456789abcdef 42 0badc0ffee123456\n");
		CurrentLine back;
		TEST_ASSERT(ParseCurrent(FormatCurrent(c), back, error));
		TEST_ASSERT(back.set_id == c.set_id && back.version == 42 && back.build_hash == kBuild);
		TEST_ASSERT(!ParseCurrent("0123456789abcdef 42\n", back, error));
		TEST_ASSERT(!ParseCurrent("0123456789abcdef x 0badc0ffee123456\n", back, error));
		TEST_ASSERT(!ParseCurrent("", back, error));

		uint64 hv = 0;
		TEST_ASSERT(ParseHex16("FFFFFFFFFFFFFFFF", hv) && hv == ~0ull);
		TEST_ASSERT(!ParseHex16("123", hv) && !ParseHex16("ggggggggggggggg0", hv));
	}

	void AaTest()
	{
		using namespace hs::content;
		AaData            aa   = SampleAa();
		AaData::Ability   b;
		b.id                 = 9;
		b.name               = ""; // empty names are allowed
		b.enabled            = 0;  // disabled abilities are written too
		b.reset_on_death     = 1;
		b.auto_grant_enabled = 1;
		b.grant_only         = 1;
		b.drakkin_heritage   = 127;
		b.deities            = 131071;
		aa.abilities.push_back(b);
		const std::string body = SerializeAa(aa);
		// Fixed widths: 4 counts, abilities 46 + name, ranks 52, effects 20, prereqs 12.
		TEST_ASSERT(body.size() == 16 + (46 + 15) + 46 + 52 + 20 + 12);

		AaData      back;
		std::string error;
		TEST_ASSERT(ParseAa(reinterpret_cast<const uint8*>(body.data()), body.size(), back, error));
		TEST_ASSERT(back.abilities.size() == 2 && back.ranks.size() == 1 && back.effects.size() == 1);
		TEST_ASSERT(back.abilities[0].name == "Innate Strength" && back.abilities[0].charges == -1);
		TEST_ASSERT(back.abilities[0].first_rank_id == 100 && back.abilities[0].enabled == 1);
		TEST_ASSERT(back.abilities[1].name.empty() && back.abilities[1].enabled == 0);
		TEST_ASSERT(back.abilities[1].reset_on_death == 1 && back.abilities[1].deities == 131071);
		TEST_ASSERT(back.ranks[0].prev_id == -1 && back.ranks[0].next_id == 101 && back.ranks[0].cost == 2);
		TEST_ASSERT(back.effects[0].rank_id == 100 && back.effects[0].effect_id == 4 && back.effects[0].base1 == 2);
		TEST_ASSERT(back.prereqs.size() == 1 && back.prereqs[0].aa_id == 3 && back.prereqs[0].points == 1);

		// Truncated or padded bodies are refused.
		TEST_ASSERT(!ParseAa(reinterpret_cast<const uint8*>(body.data()), body.size() - 1, back, error));
		std::string longer = body + '\0';
		TEST_ASSERT(!ParseAa(reinterpret_cast<const uint8*>(longer.data()), longer.size(), back, error));
		std::string huge = body;
		huge[0]          = '\xff';
		huge[1]          = '\xff';
		TEST_ASSERT(!ParseAa(reinterpret_cast<const uint8*>(huge.data()), huge.size(), back, error));

		// Through a version: the AA rows are parsed and the file need not stay mapped.
		auto v = LoadFixture(4);
		TEST_ASSERT(v && v->Aa().abilities.size() == 1 && v->Aa().abilities[0].id == 7);
		TEST_ASSERT(v && v->Aa().prereqs.size() == 1 && v->Aa().ranks[0].id == 100);
	}

	// Review finding 1: a published file is never replaced; a version published again (slices 2-3b: version 0 at
	// every boot) is unpublished first, and OpenCurrent reads "current" again until the new version is complete.
	void RepublishTest()
	{
		using namespace hs::content;
		const std::string root = Root() + "/republish";
		const uint64      set  = 0x40;
		Writer            w(root, set, kBuild);
		std::string       error;

		Written ib, sb, aa;
		auto    manifest = [&]() {
			Manifest m    = NewManifest(set, 0);
			m.items_base  = File(ib, 0);
			m.spells_base = File(sb, 0);
			m.aa          = File(aa, 0);
			return m;
		};
		TEST_ASSERT(ItemsBase(w, 0, {MakeItem(1001, "Rusty Sword", 10)}, {}, ib));
		TEST_ASSERT(SpellsBase(w, 0, 4, {}, sb) && w.WriteAa(0, SampleAa(), aa, error));
		const Manifest old_manifest = manifest();
		TEST_ASSERT(w.WriteManifest(old_manifest, error));
		TEST_ASSERT(Writer::WriteCurrent(root, {set, 0, kBuild}, error));

		// Publishing a name that exists fails and leaves the published file alone.
		Written again;
		error.clear();
		TEST_ASSERT(!w.WriteAa(0, AaData{}, again, error));
		TEST_ASSERT(error.find("already published") != std::string::npos);
		TEST_ASSERT(!std::filesystem::exists(w.Dir() + "/" + SegmentName(kSegmentAa, 0, kBuild) + ".tmp"));
		error.clear();
		TEST_ASSERT(!w.WriteManifest(old_manifest, error));
		TEST_ASSERT(error.find("already published") != std::string::npos);

		Registry r(root);
		TEST_ASSERT(r.OpenCurrent(std::chrono::seconds(0), error));
		TEST_ASSERT(r.Current()->Item(1001)->HP == 10 && r.Current()->Aa().abilities.size() == 1);
		Pin old = r.Current();

		// World's boot rebuild: "current" goes first, so a zone starting now waits.
		TEST_ASSERT(Writer::RemoveCurrent(root, error));
		TEST_ASSERT(Writer::RemoveCurrent(root, error)); // absent is fine
		TEST_ASSERT(!r.OpenCurrent(std::chrono::seconds(0), error));
		TEST_ASSERT(error.find("current") != std::string::npos);

		// A zone that read the old manifest before it went finds a replaced segment refused, not mixed in.
		TEST_ASSERT(w.Unpublish(0, error));
		TEST_ASSERT(!std::filesystem::exists(w.Dir() + "/" + ManifestName(0, kBuild)));
		TEST_ASSERT(ItemsBase(w, 0, {MakeItem(1001, "Rusty Sword", 20)}, {}, ib));
		TEST_ASSERT(Version::Load(w.Dir(), old_manifest, error) == nullptr);
		TEST_ASSERT(error.find("body hash") != std::string::npos);

		// A zone that still finds the old "current" (here written back to model it) retries until world finishes.
		TEST_ASSERT(Writer::WriteCurrent(root, {set, 0, kBuild}, error));
		TEST_ASSERT(!r.OpenCurrent(std::chrono::seconds(0), error)); // no manifest yet
		TEST_ASSERT(error.find("manifest") != std::string::npos);
		bool        finished = false;
		std::string world_error;
		std::thread world([&]() {
			std::this_thread::sleep_for(std::chrono::milliseconds(600));
			hs::content::AaData two = SampleAa();
			two.abilities.push_back(two.abilities[0]);
			two.abilities[1].id = 8;
			finished = SpellsBase(w, 0, 6, {}, sb) && w.WriteAa(0, two, aa, world_error) &&
				w.WriteManifest(manifest(), world_error);
		});
		const bool opened = r.OpenCurrent(std::chrono::seconds(10), error);
		world.join();
		TEST_ASSERT(finished);
		TEST_ASSERT(opened);
		if (opened) {
			TEST_ASSERT(r.Current()->Item(1001)->HP == 20 && r.Current()->SpellCount() == 6);
			TEST_ASSERT(r.Current()->Aa().abilities.size() == 2);
		}
		// A process that still maps the old files keeps the old inodes.
		TEST_ASSERT(old->Item(1001)->HP == 10 && old->SpellCount() == 4);
	}

	// Review finding 2: a spell id above kMaxSpellId is refused by the writer and, in a damaged body, by the reader,
	// as an error rather than an allocation of the size it names.
	void SpellLimitTest()
	{
		using namespace hs::content;
		const std::string root = Root() + "/limit";
		const uint64      set  = 0x50;
		Writer            w(root, set, kBuild);
		std::string       error;

		Written ib, sb, sd, aa;
		TEST_ASSERT(!w.WriteSpellsDelta(1, 0, {SpellDelta(kMaxSpellId + 1, 1, false, "Too Far")}, sd, error));
		TEST_ASSERT(error.find("limit") != std::string::npos);
		TEST_ASSERT(!std::filesystem::exists(w.Dir() + "/" + SegmentName(kSegmentSpellsDelta, 1, kBuild)));

		TEST_ASSERT(ItemsBase(w, 0, {MakeItem(1001, "Rusty Sword", 10)}, {}, ib) && SpellsBase(w, 0, 4, {}, sb));
		TEST_ASSERT(w.WriteSpellsDelta(1, 0, {SpellDelta(kMaxSpellId, 1, false, "Edge")}, sd, error));
		TEST_ASSERT(w.WriteAa(1, SampleAa(), aa, error));
		Manifest m     = NewManifest(set, 1);
		m.items_base   = File(ib, 0);
		m.spells_base  = File(sb, 0);
		m.spells_delta = File(sd, 1);
		m.aa           = File(aa, 1);
		TEST_ASSERT(w.WriteManifest(m, error));

		Registry r(root);
		TEST_ASSERT(r.Prepare(set, 1, kBuild, error));
		TEST_ASSERT(r.Prepared() && r.Prepared()->SpellCount() == static_cast<int32>(kMaxSpellId + 1));
		r.DropPrepared();

		// Damage the delta's only index id (bodies are not hashed on read): 0x40000000 would ask for ~16 GB.
		const std::string path = w.Dir() + "/" + sd.name;
		{
			std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
			const char   id[4] = {0, 0, 0, 0x40};
			f.seekp(static_cast<std::streamoff>(kSegmentHeaderSize));
			f.write(id, 4);
		}
		error.clear();
		bool threw    = false;
		bool prepared = true;
		try {
			prepared = r.Prepare(set, 1, kBuild, error);
		}
		catch (...) {
			threw = true;
		}
		TEST_ASSERT(!threw && !prepared);
		TEST_ASSERT(error.find("limit") != std::string::npos);
	}

	// Review findings 3 and 4: an outgoing version outlives the swap that retired it (Now() is unpinned), and a
	// registry that sets Now() clears it when destroyed.
	void RetireTest()
	{
		using namespace hs::content;
		const std::string root = Root() + "/retire";
		const uint64      set  = 0x60;
		Writer            w(root, set, kBuild);
		std::string       error;

		auto publish = [&](uint32 version, int32 hp) {
			Written ib, sb, aa;
			if (!ItemsBase(w, version, {MakeItem(1001, "Rusty Sword", hp)}, {}, ib) ||
				!SpellsBase(w, version, 4, {}, sb) || !w.WriteAa(version, SampleAa(), aa, error)) {
				return false;
			}
			Manifest m    = NewManifest(set, version);
			m.items_base  = File(ib, version);
			m.spells_base = File(sb, version);
			m.aa          = File(aa, version);
			return w.WriteManifest(m, error) && Writer::WriteCurrent(root, {set, version, kBuild}, error);
		};
		TEST_ASSERT(publish(1, 10) && publish(2, 20) && publish(3, 30));

		const int live0 = Mapping::Live();
		{
			// sets_now: this registry drives Now() as the process registry does.
			Registry r(root, true);
			TEST_ASSERT(r.Prepare(set, 1, kBuild, error) && r.SwapPrepared());
			// A pointer taken through Now() before the swap, as another thread or a cached lookup would hold it.
			const EQ::ItemData* before = Now().Item(1001);
			TEST_ASSERT(before && before->HP == 10);

			// Default keep: the outgoing version stays mapped after the swap, with no pin anywhere.
			TEST_ASSERT(r.Prepare(set, 2, kBuild, error) && r.SwapPrepared());
			TEST_ASSERT(Now().Item(1001)->HP == 20 && r.RetiredCount() == 1);
			TEST_ASSERT(before->HP == 10 && std::string(before->Name) == "Rusty Sword");
			r.ReleaseRetired(); // within the keep: nothing goes
			TEST_ASSERT(r.RetiredCount() == 1 && before->HP == 10);

			// Keep 0: released by the next swap or release, never by the swap that retired it.
			r.SetRetireKeep(std::chrono::milliseconds(0));
			const EQ::ItemData* second = Now().Item(1001);
			TEST_ASSERT(r.Prepare(set, 3, kBuild, error) && r.SwapPrepared());
			TEST_ASSERT(r.RetiredCount() == 1 && second->HP == 20 && Now().Item(1001)->HP == 30);
			r.ReleaseRetired();
			TEST_ASSERT(r.RetiredCount() == 0);
			TEST_ASSERT(&Now() == r.Current().get());
		}
		// Destroyed: Now() no longer points into it, and every mapping is gone.
		TEST_ASSERT(Now().Number() == 0 && Now().Item(1001) == nullptr && Now().SpellCount() == 0);
		TEST_ASSERT(Mapping::Live() == live0);

		// The process registry is the one that sets Now() again.
		auto& instance = Registry::Instance();
		instance.SetRoot(root);
		TEST_ASSERT(instance.OpenCurrent(std::chrono::seconds(1), error));
		TEST_ASSERT(Now().Number() == 3 && &Now() == instance.Current().get());
	}

	// Slice H5-2 (zone-hosts.md 4.8): each thread keeps its own current and prepared version and its own Now(); the
	// mappings are shared, so one version prepared by two threads is mapped once, and a version stays mapped while
	// any thread still holds it.
	void ThreadPinsTest()
	{
		using namespace hs::content;
		const std::string root = Root() + "/threads";
		const uint64      set  = 0x70;
		Writer            w(root, set, kBuild);
		std::string       error;

		auto publish = [&](uint32 version, int32 hp) {
			Written ib, sb, aa;
			if (!ItemsBase(w, version, {MakeItem(1001, "Rusty Sword", hp)}, {}, ib) ||
				!SpellsBase(w, version, 4, {}, sb) || !w.WriteAa(version, SampleAa(), aa, error)) {
				return false;
			}
			Manifest m    = NewManifest(set, version);
			m.items_base  = File(ib, version);
			m.spells_base = File(sb, version);
			m.aa          = File(aa, version);
			return w.WriteManifest(m, error) && Writer::WriteCurrent(root, {set, version, kBuild}, error);
		};
		TEST_ASSERT(publish(1, 10) && publish(2, 20) && publish(3, 30));

		const int live0 = Mapping::Live();
		{
			Registry r(root, true); // sets Now(), as the process registry does
			r.SetRetireKeep(std::chrono::milliseconds(0));

			TEST_ASSERT(r.Prepare(set, 1, kBuild, error) && r.SwapPrepared());
			const int per_version = Mapping::Live() - live0; // the mappings one version takes
			TEST_ASSERT(per_version > 0);
			TEST_ASSERT(Now().Number() == 1 && Now().Item(1001)->HP == 10);

			// Thread A: before its own swap it reads the newest version any thread swapped to; then its own.
			uint32 a_before = 0, a_after = 0, main_seen = 0;
			int    a_live   = 0;
			Pin    a_pin;
			std::thread([&] {
				a_before = Now().Number();
				if (r.Prepare(set, 2, kBuild, error) && r.SwapPrepared()) {
					a_after = Now().Number();
					a_pin   = r.Current();
				}
				a_live = Mapping::Live();
				r.ForgetThread();
			}).join();
			main_seen = Now().Number();
			TEST_ASSERT(a_before == 1 && a_after == 2);
			TEST_ASSERT(main_seen == 1 && r.Current()->Number() == 1); // this thread did not swap
			TEST_ASSERT(a_live == live0 + 2 * per_version);

			// Thread B prepares the same version later: the mapping A made serves it (no new mapping).
			const Version* b_version = nullptr;
			int            b_before  = 0, b_after = 0;
			std::thread([&] {
				b_before = Mapping::Live();
				if (r.Prepare(set, 2, kBuild, error) && r.SwapPrepared()) {
					b_version = &Now();
				}
				b_after = Mapping::Live();
				r.ForgetThread();
			}).join();
			TEST_ASSERT(b_version == a_pin.get());
			TEST_ASSERT(b_after == b_before);
			TEST_ASSERT(r.CachedCount() == 2);

			// A thread with no swap of its own gets the newest one from Current() too (world's apply worker).
			uint32 helper = 0;
			std::thread([&] { helper = r.Current() ? r.Current()->Number() : 0; }).join();
			TEST_ASSERT(helper == 2);

			// Two threads prepare version 3 at once: one load, one mapping set.
			std::atomic<int> ok{0};
			std::vector<const Version*> got(2, nullptr);
			std::vector<std::thread>    both;
			for (int t = 0; t < 2; ++t) {
				both.emplace_back([&, t] {
					std::string e;
					if (r.Prepare(set, 3, kBuild, e) && r.SwapPrepared() && Now().Item(1001)->HP == 30) {
						got[t] = &Now();
						++ok;
					}
					r.ReleaseRetired();
					r.ForgetThread();
				});
			}
			for (auto& t : both) {
				t.join();
			}
			TEST_ASSERT(ok == 2 && got[0] == got[1]);
			TEST_ASSERT(r.ThreadCount() == 1); // only this thread still holds pins

			// Version 1 stays mapped while this thread holds it, whatever the others did and released.
			a_pin.reset();
			r.ReleaseRetired();
			TEST_ASSERT(Now().Number() == 1 && Now().Item(1001)->HP == 10);
			// Versions 2 and 3: version 3 is the process fallback (the newest swap), version 2 is held by nobody.
			TEST_ASSERT(Mapping::Live() == live0 + 2 * per_version);

			// This thread moves on and releases its old version; then forgets its pins.
			TEST_ASSERT(r.Prepare(set, 3, kBuild, error) && r.SwapPrepared());
			TEST_ASSERT(Mapping::Live() == live0 + 2 * per_version); // version 1 retired, kept until a release
			r.ReleaseRetired();
			TEST_ASSERT(Mapping::Live() == live0 + per_version);
			r.ForgetThread();
			TEST_ASSERT(r.ThreadCount() == 0);
		}
		TEST_ASSERT(Mapping::Live() == live0);
		TEST_ASSERT(Now().Number() == 0);

		// The process fallback, once replaced, gets the full retire keep even when its last other owner is gone:
		// thread Z2 swaps to version 2 and ends, the keep runs out for its retired current, and only the fallback
		// holds version 2. Another thread then swaps to version 3: version 2 must stay mapped for the keep (a
		// thread that never swapped may still read it through Now()), not be unmapped by the swap.
		{
			Registry r(root, false);
			r.SetRetireKeep(std::chrono::milliseconds(0));
			TEST_ASSERT(r.Prepare(set, 1, kBuild, error) && r.SwapPrepared());
			const int per_version = Mapping::Live() - live0;
			TEST_ASSERT(per_version > 0);

			bool z2 = false;
			std::thread([&] {
				std::string e;
				z2 = r.Prepare(set, 2, kBuild, e) && r.SwapPrepared();
				r.ForgetThread();
			}).join();
			TEST_ASSERT(z2);
			r.ReleaseRetired(); // Z2's retired current goes; the fallback alone holds version 2
			TEST_ASSERT(r.RetiredCount() == 0);
			TEST_ASSERT(r.Current()->Number() == 1 && Mapping::Live() == live0 + 2 * per_version);

			r.SetRetireKeep(std::chrono::hours(1));
			bool z1 = false;
			std::thread([&] {
				std::string e;
				z1 = r.Prepare(set, 3, kBuild, e) && r.SwapPrepared();
				r.ForgetThread();
			}).join();
			TEST_ASSERT(z1);
			// versions 1 (this thread), 2 (retired fallback, kept) and 3 (the new fallback) are all mapped
			TEST_ASSERT(Mapping::Live() == live0 + 3 * per_version);
			r.ReleaseRetired();
			TEST_ASSERT(Mapping::Live() == live0 + 3 * per_version); // still within the keep

			r.SetRetireKeep(std::chrono::milliseconds(0));
			r.ReleaseRetired();
			TEST_ASSERT(Mapping::Live() == live0 + 2 * per_version); // version 2 goes once its keep ends
			r.ForgetThread();
		}
		TEST_ASSERT(Mapping::Live() == live0);

		// The process registry is the one that sets Now() again.
		auto& instance = Registry::Instance();
		instance.SetRoot(root);
		TEST_ASSERT(instance.OpenCurrent(std::chrono::seconds(1), error));
		TEST_ASSERT(Now().Number() == 3 && &Now() == instance.Current().get());
	}

	// Slice D5-2b (docs/server/hot-patch-ops.md 4.5): two builds side by side, each on its own segments. Build A
	// (kBuild) and build B (another layout) publish the same content version; each has its own "current"; a process
	// never maps the other layout's segments; world's notice naming B makes a zone of A take A's segments of that
	// version; pruning by one build keeps the other's current version.
	void SideBySideTest()
	{
		using namespace hs::content;
		const std::string root = Root() + "/side-by-side";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);
		const uint64 set    = 0x77;
		const uint64 kA     = kBuild;
		const uint64 kA2    = kBuild ^ 0x10; // A's layout under other item rules
		const uint64 kB     = 0x00feedfacecafe01ull;
		const auto   reads_a = [=](uint64 b) { return b == kA || b == kA2; };
		const auto   reads_b = [=](uint64 b) { return b == kB; };
		std::string  error;

		// one version (items, spells, AAs) of a build, with item 1001's HP telling the builds apart
		const auto publish = [&](uint64 build, uint32 version, int32 hp, bool legacy) {
			Writer  w(root, set, build);
			Written ib, sb, aa;
			if (!ItemsBase(w, version, {MakeItem(1001, "Rusty Sword", hp)}, {}, ib) ||
				!SpellsBase(w, version, 4, {}, sb) || !w.WriteAa(version, SampleAa(), aa, error)) {
				return false;
			}
			Manifest m    = NewManifest(set, version);
			m.build_hash  = build;
			m.items_base  = File(ib, version);
			m.spells_base = File(sb, version);
			m.aa          = File(aa, version);
			return w.WriteManifest(m, error) && Writer::WriteCurrent(root, {set, version, build}, error, legacy);
		};
		TEST_ASSERT_MSG(publish(kA, 5, 10, true), error.c_str());  // world A: its own and the legacy copy
		TEST_ASSERT_MSG(publish(kB, 5, 20, false), error.c_str()); // build-segments of release B: its own only
		TEST_ASSERT(std::filesystem::exists(root + "/" + CurrentName(kA)));
		TEST_ASSERT(std::filesystem::exists(root + "/" + CurrentName(kB)));
		{
			std::ifstream in(root + "/" + kCurrentName);
			std::string   text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			CurrentLine   c;
			TEST_ASSERT(ParseCurrent(text, c, error) && c.build_hash == kA); // B's run left the legacy copy alone
		}
		TEST_ASSERT_EQUALS(AllCurrent(root).size(), static_cast<size_t>(3));

		// each build opens its own
		Registry ra(root);
		ra.SetBuild(kA, reads_a);
		TEST_ASSERT_MSG(ra.OpenCurrent(std::chrono::seconds(0), error), error.c_str());
		TEST_ASSERT(ra.Current()->BuildHash() == kA && ra.Current()->Item(1001)->HP == 10);
		Registry rb(root);
		rb.SetBuild(kB, reads_b);
		TEST_ASSERT_MSG(rb.OpenCurrent(std::chrono::seconds(0), error), error.c_str());
		TEST_ASSERT(rb.Current()->BuildHash() == kB && rb.Current()->Item(1001)->HP == 20);

		// another layout's segments are refused, by name and by build
		TEST_ASSERT(!ra.Prepare(set, 5, kB, error));
		TEST_ASSERT(error.find("another content layout") != std::string::npos);
		TEST_ASSERT(error.find(Hex16(kB)) != std::string::npos && error.find(Hex16(kA)) != std::string::npos);
		TEST_ASSERT(ra.Reads(kA2) && !ra.Reads(kB) && !rb.Reads(kA));
		TEST_ASSERT_EQUALS(ra.BuildFor(kB), kA);
		TEST_ASSERT_EQUALS(ra.BuildFor(kA2), kA2);
		TEST_ASSERT_EQUALS(ra.BuildFor(0), static_cast<uint64>(0));
		{
			Registry plain(root); // no build set (tests, tools): any build, the legacy name, as before D5-2b
			TEST_ASSERT(plain.Reads(kB) && plain.BuildFor(kB) == kB);
			TEST_ASSERT(plain.OpenCurrent(std::chrono::seconds(0), error) && plain.Current()->BuildHash() == kA);
		}

		// a process of A's layout under other item rules (no current.<kA2>) takes A's; B's never
		{
			Registry r2(root);
			r2.SetBuild(kA2, reads_a);
			CurrentLine c;
			TEST_ASSERT_MSG(FindCurrent(root, kA2, reads_a, c, error), error.c_str());
			TEST_ASSERT(c.build_hash == kA);
			TEST_ASSERT(r2.OpenCurrent(std::chrono::seconds(0), error) && r2.Current()->BuildHash() == kA);
		}
		// a third layout finds nothing it reads, and says whose there are
		{
			CurrentLine c;
			TEST_ASSERT(!FindCurrent(root, 0x1234, [](uint64 b) { return b == 0x1234; }, c, error));
			TEST_ASSERT(error.find("another layout") != std::string::npos);
			TEST_ASSERT(error.find(Hex16(kB)) != std::string::npos);
		}

		// a world from before D5-2b writes only "current": a zone of its layout boots from it, another layout's does not
		std::filesystem::remove(root + "/" + CurrentName(kA), ec);
		{
			CurrentLine c;
			TEST_ASSERT_MSG(FindCurrent(root, kA, reads_a, c, error), error.c_str());
			TEST_ASSERT(c.build_hash == kA);
		}
		TEST_ASSERT(Writer::WriteCurrent(root, {set, 5, kA}, error));

		// RemoveCurrent of a build: its own "current" and the legacy copy when that names it; B's stays
		TEST_ASSERT(Writer::RemoveCurrent(root, kB, error));
		TEST_ASSERT(!std::filesystem::exists(root + "/" + CurrentName(kB)));
		TEST_ASSERT(std::filesystem::exists(root + "/" + kCurrentName)); // names A
		TEST_ASSERT(Writer::WriteCurrent(root, {set, 5, kB}, error, false));
		TEST_ASSERT(Writer::RemoveCurrent(root, kA, error));
		TEST_ASSERT(!std::filesystem::exists(root + "/" + kCurrentName));
		TEST_ASSERT(std::filesystem::exists(root + "/" + CurrentName(kB)));
		TEST_ASSERT(Writer::WriteCurrent(root, {set, 5, kA}, error));

		// world (build B) names B's version 6 to a zone of A: the zone prepares A's version 6
		TEST_ASSERT_MSG(publish(kA, 6, 11, true), error.c_str());
		TEST_ASSERT_MSG(publish(kB, 6, 21, false), error.c_str());
		{
			ZoneSwap      swap(ra);
			VersionNotice n;
			n.set_id = n.registry_set = set;
			n.version = n.registry_version = 6;
			n.build_hash                   = kB;
			TEST_ASSERT_MSG(swap.Offer(n, 5, 0, 1000), swap.Error().c_str());
			const auto done = swap.Swap(5, 0, 1000);
			TEST_ASSERT(done && done->registry_swapped);
			TEST_ASSERT(ra.Current()->BuildHash() == kA && ra.Current()->Number() == 6);
			TEST_ASSERT(ra.Current()->Item(1001)->HP == 11);

			// a version B has that A's build-segments did not make: not taken, with the reason
			n.version = n.registry_version = 7;
			TEST_ASSERT_MSG(publish(kB, 7, 22, false), error.c_str());
			TEST_ASSERT(!swap.Offer(n, 6, 0, 1000));
			TEST_ASSERT(swap.Error().find("another content layout") != std::string::npos);
			TEST_ASSERT(swap.Error().find("no manifest") != std::string::npos);
			TEST_ASSERT(ra.Current()->Number() == 6);
		}

		// pruning by A (keep: A's version 6, nothing older kept by time) leaves every version a "current" names:
		// B's version 7 (current.<B>); B's 5 and 6 and A's 5 go
		{
			Manifest    keep;
			std::string why;
			TEST_ASSERT(ReadPublishedManifest(root, set, 6, kA, keep, why));
			const size_t removed = PruneSegments(root, keep, std::chrono::seconds(0), nullptr);
			TEST_ASSERT(removed > 0);
			const std::string dir = root + "/" + SetDirName(set);
			TEST_ASSERT(std::filesystem::exists(dir + "/" + ManifestName(6, kA)));
			TEST_ASSERT(std::filesystem::exists(dir + "/" + ManifestName(7, kB)));
			TEST_ASSERT(std::filesystem::exists(dir + "/" + SegmentName(kSegmentItemsBase, 7, kB)));
			TEST_ASSERT(!std::filesystem::exists(dir + "/" + ManifestName(5, kA)));
			TEST_ASSERT(!std::filesystem::exists(dir + "/" + ManifestName(6, kB)));
			Registry again(root);
			again.SetBuild(kB, reads_b);
			TEST_ASSERT_MSG(again.OpenCurrent(std::chrono::seconds(0), error), error.c_str());
			TEST_ASSERT(again.Current()->Number() == 7 && again.Current()->Item(1001)->HP == 22);
		}

		// once B's layout is retired (its "current" files withdrawn: RetireLayout, D5-6's commit or rollback), the
		// next prune by A no longer keeps B's version 7
		{
			TEST_ASSERT_MSG(WithdrawBootVersion(root, reads_b, error), error.c_str());
			TEST_ASSERT(!std::filesystem::exists(root + "/" + CurrentName(kB)));
			TEST_ASSERT(std::filesystem::exists(root + "/" + CurrentName(kA)));
			Manifest    keep;
			std::string why;
			TEST_ASSERT(ReadPublishedManifest(root, set, 6, kA, keep, why));
			TEST_ASSERT(PruneSegments(root, keep, std::chrono::seconds(0), nullptr) > 0);
			const std::string dir = root + "/" + SetDirName(set);
			TEST_ASSERT(std::filesystem::exists(dir + "/" + ManifestName(6, kA)));
			TEST_ASSERT(!std::filesystem::exists(dir + "/" + ManifestName(7, kB)));
			TEST_ASSERT(!std::filesystem::exists(dir + "/" + SegmentName(kSegmentItemsBase, 7, kB)));
		}
		ra.ForgetThread();
		rb.ForgetThread();
	}
};
