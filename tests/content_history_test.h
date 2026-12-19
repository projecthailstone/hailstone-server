#pragma once

// Slice R6 of the content registry (docs/server/content-registry.md sections 4 and 11): history of every applied row,
// undo and rollback, retention, the registry rebuilt from history at boot, retired records kept across new bases, and
// selective apply. Unit tests have no database: RunApply runs against HistoryStore, a content database in memory that
// keeps history the way SqlApplyStore does (rows as JSON, one entry per changed key per version), and writes real
// segment files under the temp folder.

#include "common/content_apply.h"
#include "common/content_build.h"
#include "common/content_domains.h"
#include "common/content_feed.h"
#include "common/content_history.h"
#include "common/content_publish.h"
#include "common/content_registry.h"
#include "common/content_validate.h"
#include "common/database.h"
#include "common/quest_data_compile.h"
#include "common/quest_data_domain.h"
#include "common/quest_data_refs.h"
#include "common/quest_data_store.h"
#include "common/repositories/items_repository.h"
#include "common/repositories/spells_new_repository.h"
#include "common/strings.h"
#include "cppunit/cpptest.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

class ContentHistoryTest : public Test::Suite {
public:
	ContentHistoryTest()
	{
		TEST_ADD(ContentHistoryTest::HistoryFormatTest);
		TEST_ADD(ContentHistoryTest::HistoryTest);
		TEST_ADD(ContentHistoryTest::RollbackPlanTest);
		TEST_ADD(ContentHistoryTest::RestoreDispatchTest);
		TEST_ADD(ContentHistoryTest::RetentionTest);
		TEST_ADD(ContentHistoryTest::BootRebuildTest);
		TEST_ADD(ContentHistoryTest::AdoptRebuildTest);
		TEST_ADD(ContentHistoryTest::SelectiveApplyTest);
		TEST_ADD(ContentHistoryTest::GroupSelectTest);
		TEST_ADD(ContentHistoryTest::QuestHistoryTest);
		TEST_ADD(ContentHistoryTest::QuestRollbackTest);
		TEST_ADD(ContentHistoryTest::QuestRollbackRefusedTest);
		TEST_ADD(ContentHistoryTest::QuestSelectiveTest);
	}

	~ContentHistoryTest() override
	{
		std::error_code ec;
		std::filesystem::remove_all(Root(), ec);
	}

protected:
	// Every other handler is set aside while these run (a registered SQL handler would query a database that is not
	// there); the test's own kit handler stands in for domain 23. Put back afterwards.
	void setup() override
	{
		hs::content::FreezeDomainHandlers(false);
		m_saved = hs::content::DomainHandlers();
		for (const auto& h : m_saved) {
			hs::content::UnregisterDomainHandler(h.domain);
		}
		Kits().clear();
		Policy().clear();
		QuestDrafts().clear();
		QuestPublished().clear();
		MissingItems().clear();
	}

	void tear_down() override
	{
		hs::content::UnregisterDomainHandler(hs::content::kDomainQuests);
		hs::quests::data::SetPublishStoreFactory({});
		hs::content::UnregisterDomainHandler(hs::content::kDomainKits);
		hs::content::UnregisterDomainHandler(hs::content::kDomainPolicy);
		hs::content::UnregisterDomainHandler(hs::content::kDomainPolicyServer);
		for (const auto& h : m_saved) {
			hs::content::RegisterDomainHandler(h);
		}
		m_saved.clear();
	}

private:
	using Items = ItemsRepository::Items;
	using Rows  = hs::content::Rows;
	using State = hs::content::State;
	using Kind  = hs::content::ApplyKind;

	static constexpr uint64 kSet = 0x5566778899aabbccull;

	std::vector<hs::content::DomainHandler> m_saved;

	static std::string Root()
	{
#ifndef _WIN32
		const auto pid = static_cast<long>(::getpid());
#else
		const long pid = 0;
#endif
		return (std::filesystem::temp_directory_path() / ("hs_content_history_test_" + std::to_string(pid))).string();
	}

	static Items Item(int32 id, const std::string& name, int32 hp = 10)
	{
		auto e = ItemsRepository::NewEntity();
		e.id   = id;
		e.Name = name;
		e.hp   = hp;
		return e;
	}

	static std::string SpellPayload(uint32 id, const std::string& name)
	{
		std::vector<std::string> f(hs::content::kSpellLineFields, "0");
		f[0] = std::to_string(id);
		f[1] = name;
		return Strings::Implode("^", f);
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

	// The items row as history keeps it (every column, as text), and spells_new's from a line.
	static std::string ItemJson(const Items& row)
	{
		hs::content::HistoryRow h;
		for (const auto& a : hs::content::ItemColumnAccessors()) {
			h.emplace_back(a.name, a.text(row));
		}
		return hs::content::HistoryJson({h}, false);
	}

	static std::string SpellJson(const std::string& payload)
	{
		const auto               fields  = Strings::Split(payload, '^');
		const auto               columns = SpellsNewRepository::Columns();
		hs::content::HistoryRow  h;
		for (size_t i = 0; i < columns.size(); ++i) {
			h.emplace_back(columns[i], i < fields.size() ? hs::content::HistoryValue(fields[i]) : std::nullopt);
		}
		return hs::content::HistoryJson({h}, false);
	}

	// ---- domain 23 stands in for a handler domain: key -> name ----

	static std::map<std::string, std::string>& Kits()
	{
		static std::map<std::string, std::string> kits;
		return kits;
	}

	static std::string KitJson(const std::string& key, const std::string& name)
	{
		return hs::content::HistoryJson({{{"kit_id", key}, {"name", name}}}, false);
	}

	static hs::content::DomainHandler KitHandler(bool with_history)
	{
		hs::content::DomainHandler h{hs::content::kDomainKits};
		h.read = [](Database&, Rows& rows, std::string&) {
			for (const auto& [k, v] : Kits()) {
				rows.push_back({hs::content::kDomainKits, k, v});
			}
			return true;
		};
		if (!with_history) {
			return h;
		}
		h.history = [](Database&, const std::vector<std::string>& keys, std::map<std::string, std::string>& out,
			std::string&) {
			for (const auto& k : keys) {
				if (const auto it = Kits().find(k); it != Kits().end()) {
					out[k] = KitJson(k, it->second);
				}
			}
			return true;
		};
		h.payload = [](const std::string& data, std::string& payload, std::string& error) {
			std::vector<hs::content::HistoryRow> rows;
			if (!hs::content::ParseHistoryJson(data, rows, error) || rows.size() != 1) {
				return false;
			}
			payload = **hs::content::FindHistoryValue(rows.front(), "name");
			return true;
		};
		h.restore = [](Database&, const std::string& key, const std::string* data, std::string& error) {
			if (!data) {
				Kits().erase(key);
				return true;
			}
			std::vector<hs::content::HistoryRow> rows;
			if (!hs::content::ParseHistoryJson(*data, rows, error) || rows.size() != 1) {
				return false;
			}
			Kits()[key] = **hs::content::FindHistoryValue(rows.front(), "name");
			return true;
		};
		return h;
	}

	// ---- domains 6 and 24 stand in for the policy table: one table, two rendered rows (key "1"), names "c." for the
	// client's and "s." for the server's ----

	static std::map<std::string, std::string>& Policy()
	{
		static std::map<std::string, std::string> table;
		return table;
	}

	static std::string PolicyRender(const std::map<std::string, std::string>& table, char side)
	{
		std::string out;
		for (const auto& [name, value] : table) {
			if (!name.empty() && name[0] == side) {
				out += name + "=" + value + ";";
			}
		}
		return out;
	}

	static bool PolicyFrom(const std::string& data, std::map<std::string, std::string>& table, std::string& error)
	{
		std::vector<hs::content::HistoryRow> rows;
		if (!hs::content::ParseHistoryJson(data, rows, error)) {
			return false;
		}
		table.clear();
		for (const auto& r : rows) {
			table[**hs::content::FindHistoryValue(r, "name")] = **hs::content::FindHistoryValue(r, "value");
		}
		return true;
	}

	static hs::content::DomainHandler PolicyHandler(uint8 domain)
	{
		const bool                 client = domain == hs::content::kDomainPolicy;
		hs::content::DomainHandler h{domain};
		h.read = client
			? +[](Database&, Rows& rows, std::string&) {
				  if (auto t = PolicyRender(Policy(), 'c'); !t.empty()) {
					  rows.push_back({hs::content::kDomainPolicy, "1", t});
				  }
				  return true;
			  }
			: +[](Database&, Rows& rows, std::string&) {
				  if (auto t = PolicyRender(Policy(), 's'); !t.empty()) {
					  rows.push_back({hs::content::kDomainPolicyServer, "1", t});
				  }
				  return true;
			  };
		h.history = [](Database&, const std::vector<std::string>& keys, std::map<std::string, std::string>& out,
			std::string&) {
			if (std::find(keys.begin(), keys.end(), "1") != keys.end()) {
				std::vector<hs::content::HistoryRow> rows;
				for (const auto& [name, value] : Policy()) {
					rows.push_back({{"name", name}, {"value", value}});
				}
				out["1"] = hs::content::HistoryJson(rows, true);
			}
			return true;
		};
		h.payload = client
			? +[](const std::string& data, std::string& payload, std::string& error) {
				  std::map<std::string, std::string> t;
				  if (!PolicyFrom(data, t, error)) {
					  return false;
				  }
				  payload = PolicyRender(t, 'c');
				  return true;
			  }
			: +[](const std::string& data, std::string& payload, std::string& error) {
				  std::map<std::string, std::string> t;
				  if (!PolicyFrom(data, t, error)) {
					  return false;
				  }
				  payload = PolicyRender(t, 's');
				  return true;
			  };
		h.restore = [](Database&, const std::string&, const std::string* data, std::string& error) {
			if (!data) {
				Policy().clear();
				return true;
			}
			return PolicyFrom(*data, Policy(), error);
		};
		h.group = client ? hs::content::kDomainPolicyServer : hs::content::kDomainPolicy;
		return h;
	}

	// A content database in memory: spells, items, damage shields, the stand-in kits; the journal, version records
	// and history as the SQL store keeps them; transactions that roll back.
	class HistoryStore : public hs::content::ApplyStore {
	public:
		State                                   journal;
		std::map<uint32, std::string>           spells;
		std::map<uint32, Items>                 items;
		std::map<int32, uint8>                  shields;
		std::vector<hs::content::VersionRecord> versions;
		std::map<uint32, int64>                 version_times;
		std::vector<hs::content::HistoryEntry>  history;
		uint32                                  floor      = 0;
		bool                                    history_on = true;
		int64                                   clock      = 1000000;
		// test: after the read, before the history is written, item `race_id` is edited (an edit while the apply runs)
		uint32                                  race_id    = 0;
		int                                     restores   = 0;

		Database& Db() override { return m_db; }
		bool EnsureTables(std::string&) override { return true; }
		bool BeginRead(std::string&) override { return true; }
		void EndRead() override {}
		bool ReadJournal(State& j, std::string&) override
		{
			j = journal;
			return true;
		}
		bool ReadSource(Rows& rows, std::string& error) override
		{
			rows.clear();
			for (const auto& [id, line] : spells) {
				rows.push_back(hs::content::SpellRow(id, line));
			}
			return hs::content::ReadHandlerRows(m_db, rows, error);
		}
		bool ReadServerRows(Rows& rows, std::string&) override
		{
			for (const auto& [id, row] : items) {
				rows.push_back(hs::content::HashedRow(hs::content::kDomainItems, std::to_string(id), ItemHash(row)));
			}
			for (const auto& [id, type] : shields) {
				rows.push_back(hs::content::HashedRow(hs::content::kDomainSpellServer, std::to_string(id), 1000u + type));
			}
			if (race_id && items.count(race_id)) {
				items[race_id].hp += 1; // the table moves on after the read
				race_id = 0;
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
		int ReadItemIds(std::vector<uint32>& ids, std::string&) override
		{
			for (const auto& [id, row] : items) {
				ids.push_back(id);
			}
			return 1;
		}
		bool ReadDamageShields(std::vector<std::pair<int32, uint8>>& out, std::string&) override
		{
			for (const auto& [id, type] : shields) {
				out.emplace_back(id, type);
			}
			return true;
		}
		bool Begin(std::string&) override
		{
			m_saved = Snapshot();
			return true;
		}
		bool Commit(std::string&) override { return true; }
		void Rollback() override { Put(m_saved); }
		bool WriteJournalBody(
			const State& next, const hs::content::Changes& changes, std::string& error, hs::content::ApplyContext* ctx) override
		{
			if (changes.fresh) {
				journal.rows.clear();
			}
			for (const auto& key : changes.keys) {
				auto s = next.rows.at(key);
				s.payload.clear();
				s.resend = false;
				journal.rows[key] = s;
			}
			journal.set_id  = next.set_id;
			journal.version = next.version;
			return !ctx || hs::content::WriteHandlers(*ctx, error);
		}
		bool MarkResend(const std::vector<hs::content::RowKey>&, std::string&) override { return true; }
		int  Lock(uint32, std::string&) override { return 1; }
		void Unlock() override {}
		bool WriteVersionRecord(const hs::content::VersionRecord& v, bool fresh, std::string&) override
		{
			if (fresh) {
				versions.clear();
				version_times.clear();
			}
			versions.push_back(v);
			version_times[v.version] = clock;
			return true;
		}

		// history
		bool HistoryOn() override { return history_on; }
		bool ReadHistoryFloor(uint32& f, std::string&) override
		{
			f = floor;
			return true;
		}
		bool ReadSourceRows(
			uint8 domain, const std::vector<std::string>& keys, std::map<std::string, hs::content::SourceRow>& out,
			std::string&) override
		{
			for (const auto& key : keys) {
				const auto id = Strings::ToUnsignedInt(key);
				hs::content::SourceRow r;
				if (domain == hs::content::kDomainSpells && spells.count(id)) {
					r.data = SpellJson(spells.at(id));
				}
				else if (domain == hs::content::kDomainItems && items.count(id)) {
					r.data = ItemJson(items.at(id));
					r.hash = ItemHash(items.at(id));
				}
				else if (domain == hs::content::kDomainSpellServer && shields.count(static_cast<int32>(id))) {
					const auto type = shields.at(static_cast<int32>(id));
					r.data = hs::content::HistoryJson({{{"spellid", key}, {"type", std::to_string(type)}}}, false);
					r.hash = 1000u + type;
				}
				else {
					continue;
				}
				out[key] = std::move(r);
			}
			return true;
		}
		bool ClearHistory(std::string&) override
		{
			history.clear();
			return true;
		}
		bool InsertHistory(const std::vector<hs::content::HistoryEntry>& entries, std::string&) override
		{
			for (const auto& e : entries) {
				auto it = std::find_if(history.begin(), history.end(), [&](const hs::content::HistoryEntry& h) {
					return h.domain == e.domain && h.key == e.key && h.version == e.version;
				});
				if (it != history.end()) {
					*it = e;
				}
				else {
					history.push_back(e);
				}
			}
			return true;
		}
		bool SetHistoryFloor(uint32 f, std::string&) override
		{
			floor = f;
			return true;
		}
		bool ReadHistoryAt(
			uint8 domain, const std::vector<std::string>& keys, uint32 version, bool live_only,
			std::map<std::string, hs::content::HistoryEntry>& out, std::string&) override
		{
			for (const auto& key : keys) {
				std::vector<hs::content::HistoryEntry> of;
				for (const auto& e : history) {
					if (e.domain == domain && e.key == key) {
						of.push_back(e);
					}
				}
				if (auto e = hs::content::NewestAtOrBelow(of, version, live_only)) {
					out[key] = *e;
				}
			}
			return true;
		}
		bool RestoreRow(uint8 domain, const std::string& key, const std::string* json, std::string& error) override
		{
			++restores;
			const auto id = Strings::ToUnsignedInt(key);
			if (domain == hs::content::kDomainSpells) {
				if (!json) {
					spells.erase(id);
					return true;
				}
				std::string payload;
				bool        hashed = false;
				if (!hs::content::HistoryPayload(domain, *json, payload, hashed, error)) {
					return false;
				}
				spells[id] = payload;
				return true;
			}
			if (domain == hs::content::kDomainItems) {
				if (!json) {
					items.erase(id);
					return true;
				}
				Items row;
				if (!hs::content::HistoryItem(*json, row, error)) {
					return false;
				}
				items[id] = row;
				return true;
			}
			if (domain == hs::content::kDomainSpellServer) {
				if (!json) {
					shields.erase(static_cast<int32>(id));
					return true;
				}
				uint8 type = 0;
				if (!hs::content::HistoryShield(*json, type, error)) {
					return false;
				}
				shields[static_cast<int32>(id)] = type;
				return true;
			}
			error = "not a table of this store";
			return false;
		}
		bool PruneHistory(uint32 days, int64 now, uint32& f, size_t& removed, std::string&) override
		{
			removed = 0;
			std::vector<std::pair<uint32, int64>> times(version_times.begin(), version_times.end());
			const auto cut = hs::content::RetentionCut(times, now ? now : clock, days);
			if (cut == 0 || cut <= f) {
				return true;
			}
			std::vector<hs::content::HistoryMark> marks;
			for (const auto& e : history) {
				marks.push_back(hs::content::HistoryMark{e.Key(), e.version, e.op});
			}
			for (const auto& d : hs::content::RetentionDeletes(marks, cut)) {
				history.erase(
					std::remove_if(history.begin(), history.end(), [&](const hs::content::HistoryEntry& e) {
						return e.Key() == d.key && e.version == d.version;
					}),
					history.end()
				);
				++removed;
			}
			floor = f = cut;
			return true;
		}
		bool ReadKeyHistory(
			uint8 domain, const std::string& key, std::vector<hs::content::KeyHistoryLine>& out, std::string&) override
		{
			for (const auto& e : history) {
				if (e.domain != domain || e.key != key) {
					continue;
				}
				hs::content::KeyHistoryLine l;
				l.version = e.version;
				l.op      = e.op;
				for (const auto& v : versions) {
					if (v.version == e.version) {
						l.known       = true;
						l.applied_by  = v.applied_by;
						l.kind        = v.kind;
						l.rollback_to = v.rollback_to;
						l.note        = v.note;
					}
				}
				out.push_back(l);
			}
			std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.version > b.version; });
			return true;
		}

		size_t HistoryOf(uint8 domain, const std::string& key) const
		{
			return std::count_if(history.begin(), history.end(), [&](const hs::content::HistoryEntry& e) {
				return e.domain == domain && e.key == key;
			});
		}

	private:
		struct Saved {
			State                                   journal;
			std::map<uint32, std::string>           spells;
			std::map<uint32, Items>                 items;
			std::map<int32, uint8>                  shields;
			std::vector<hs::content::VersionRecord> versions;
			std::map<uint32, int64>                 version_times;
			std::vector<hs::content::HistoryEntry>  history;
			uint32                                  floor = 0;
			std::map<std::string, std::string>      kits;
			std::map<std::string, std::string>      quest_drafts;
			hs::quests::data::PublishedMap          quest_published;
		};
		Saved Snapshot() const
		{
			return Saved{
				journal, spells, items, shields, versions, version_times, history, floor, Kits(), QuestDrafts(),
				QuestPublished()
			};
		}
		void Put(const Saved& s)
		{
			journal       = s.journal;
			spells        = s.spells;
			items         = s.items;
			shields       = s.shields;
			versions      = s.versions;
			version_times = s.version_times;
			history       = s.history;
			floor            = s.floor;
			Kits()           = s.kits;
			QuestDrafts()    = s.quest_drafts;
			QuestPublished() = s.quest_published;
		}

		Database m_db; // never connected
		Saved    m_saved;
	};

	static void Stock(HistoryStore& store)
	{
		for (uint32 id = 1; id <= 20; ++id) {
			store.spells[id] = SpellPayload(id, "Spell " + std::to_string(id));
		}
		for (const int id : {1001, 1002, 1003, 1004}) {
			store.items[id] = Item(id, "Item " + std::to_string(id));
		}
		store.shields = {{2, 1}};
	}

	static hs::content::ApplyInput Input(Kind kind, const std::string& root = "", hs::content::Pin served = nullptr)
	{
		hs::content::ApplyInput in;
		in.kind            = kind;
		in.who             = kind == Kind::Boot ? "boot" : "Tester";
		in.feed_loaded     = kind != Kind::Boot;
		in.new_set_id      = kSet;
		in.registry_root   = root;
		in.registry_served = std::move(served);
		in.history_days    = 0; // keep everything unless a test says otherwise
		return in;
	}

	static std::string Fresh(const std::string& name)
	{
		const auto      root = Root() + "/" + name;
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
		return root;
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

	static std::optional<hs::content::HistoryEntry> At(HistoryStore& store, uint8 d, const std::string& key, uint32 v, bool live = false)
	{
		std::map<std::string, hs::content::HistoryEntry> out;
		std::string                                      error;
		store.ReadHistoryAt(d, {key}, v, live, out, error);
		const auto it = out.find(key);
		if (it == out.end()) {
			return std::nullopt;
		}
		return it->second;
	}

	static std::string ItemNameIn(const hs::content::HistoryEntry& e)
	{
		Items       row;
		std::string error;
		return hs::content::HistoryItem(e.data, row, error) ? row.Name : "<" + error + ">";
	}


	// ---- domain 22, quest data (quest-data.md 5.5, slice Q7): the real handler over drafts and hs_quest_published
	// in memory; the transaction of HistoryStore takes them back on a rollback ----

	static std::map<std::string, std::string>& QuestDrafts()
	{
		static std::map<std::string, std::string> drafts;
		return drafts;
	}

	static hs::quests::data::PublishedMap& QuestPublished()
	{
		static hs::quests::data::PublishedMap published;
		return published;
	}

	static std::set<uint32>& MissingItems() // the items table lacks these
	{
		static std::set<uint32> missing;
		return missing;
	}

	class QuestRefs : public hs::quests::data::RefLookup {
	public:
		bool Existing(hs::quests::data::kinds::Ref ref, bool, const std::set<uint32>& ids, std::set<uint32>& out, std::string&) override
		{
			for (const auto id : ids) {
				if (ref != hs::quests::data::kinds::Ref::Item || !MissingItems().count(id)) {
					out.insert(id);
				}
			}
			return true;
		}
		bool StackSizes(const std::set<uint32>& ids, std::map<uint32, int>& out, std::string&) override
		{
			for (const auto id : ids) {
				out[id] = 20;
			}
			return true;
		}
		bool ReferencedNames(std::set<std::string>&, bool& known, std::string&) override
		{
			known = false;
			return true;
		}
	};

	class QuestStore : public hs::quests::data::PublishStore {
	public:
		explicit QuestStore(const hs::content::State* journal) : m_journal(journal) {}
		bool ReadDrafts(std::map<std::string, std::string>& drafts, std::map<std::string, std::string>& broken, std::string&) override
		{
			drafts = QuestDrafts();
			broken.clear();
			return true;
		}
		bool ReadPublished(hs::quests::data::PublishedMap& out, bool with_body, std::string&) override
		{
			out = QuestPublished();
			if (!with_body) {
				for (auto& [name, p] : out) {
					p.body.clear();
				}
			}
			return true;
		}
		bool WritePublished(const std::vector<std::pair<std::string, hs::quests::data::Published>>& rows, std::string&) override
		{
			for (const auto& [name, p] : rows) {
				QuestPublished()[name] = p;
			}
			return true;
		}
		bool WrittenSince(uint32 since, bool& any, std::string&) override
		{
			any = false;
			for (const auto& [name, p] : QuestPublished()) {
				any = any || p.version > since;
			}
			return true;
		}
		bool ReadJournal(hs::quests::data::ExpectedMap& out, std::string&) override
		{
			out = m_journal ? hs::quests::data::ExpectedOf(*m_journal) : hs::quests::data::ExpectedMap{};
			return true;
		}
		hs::quests::data::RefLookup& Refs() override { return m_refs; }
		bool GetDraft(const std::string& name, std::string& json, bool& found, std::string&) override
		{
			const auto it = QuestDrafts().find(name);
			found         = it != QuestDrafts().end();
			json          = found ? it->second : "";
			return true;
		}
		bool WriteDraft(const std::string& json, std::string& error) override
		{
			hs::quests::data::Quest q; // as the SQL store: parsed, its rows replaced, read back canonical
			if (!hs::quests::data::Parse(json, q, error)) {
				return false;
			}
			QuestDrafts()[q.name] = hs::quests::data::Canonical(q);
			++Writes();
			return true;
		}
		bool DeleteDraft(const std::string& name, std::string&) override
		{
			QuestDrafts().erase(name);
			++Writes();
			return true;
		}
		static int& Writes()
		{
			static int writes = 0;
			return writes;
		}

	private:
		const hs::content::State* m_journal;
		QuestRefs                 m_refs;
	};

	// Registers the real domain-22 handler over the in-memory tables (and `store`'s journal for status).
	static bool QuestDomain(const hs::content::State* journal)
	{
		hs::quests::data::SetPublishStoreFactory([journal](Database&) { return std::make_unique<QuestStore>(journal); });
		QuestStore::Writes() = 0;
		std::string error;
		return hs::quests::data::RegisterQuestDataDomain(&error);
	}

	// A quest: hail answered with `text`, item 13915 handed in for `reward`; canonical JSON.
	static std::string QuestJson(const std::string& name, const std::string& text, uint32 reward = 10070)
	{
		const auto json = fmt::format(
			R"({{"format": 1, "name": "{}", "title": "", "return_items": "rule", "enabled": true, "notes": "",)"
			R"( "say": [{{"keywords": [{{"match": "contains", "text": "hail"}}], "stop": true, "conditions": [],)"
			R"( "actions": [{{"kind": "say", "form": "say", "text": "{}"}}]}}],)"
			R"( "trade": [{{"items": [{{"item": 13915, "count": 1}}], "money": {{"platinum": 0, "gold": 0, "silver": 0, "copper": 0}},)"
			R"( "stop": true, "conditions_when": "before", "conditions": [], "actions": [{{"kind": "item", "form": "client", "item": {}}}]}}]}})",
			name,
			text,
			reward
		);
		std::string canonical, error;
		return hs::quests::data::Canonicalize(json, canonical, error) ? canonical : "bad test quest: " + error;
	}

	// The published row of a live quest is its draft compiled, at the journal's hash.
	static bool QuestLive(HistoryStore& store, const std::string& name)
	{
		namespace c = hs::content;
		const auto p = QuestPublished().find(name);
		const auto j = store.journal.rows.find({c::kDomainQuests, name});
		const auto d = QuestDrafts().find(name);
		if (p == QuestPublished().end() || j == store.journal.rows.end() || d == QuestDrafts().end() ||
			p->second.deleted || j->second.deleted) {
			return false;
		}
		const auto compiled = hs::quests::data::Compile(d->second);
		return compiled.ok() && p->second.json_hash == j->second.hash && p->second.json_hash == c::Hash(d->second) &&
			p->second.body == compiled.body && p->second.hash == c::Hash(compiled.body);
	}

	// Gone everywhere: no draft, a journal tombstone, a published tombstone.
	static bool QuestGone(HistoryStore& store, const std::string& name)
	{
		namespace c = hs::content;
		const auto p = QuestPublished().find(name);
		const auto j = store.journal.rows.find({c::kDomainQuests, name});
		return !QuestDrafts().count(name) && j != store.journal.rows.end() && j->second.deleted &&
			p != QuestPublished().end() && p->second.deleted && p->second.body.empty();
	}

	static bool BodySays(const std::string& name, const std::string& text)
	{
		const auto p = QuestPublished().find(name);
		return p != QuestPublished().end() && p->second.body.find(text) != std::string::npos;
	}

	// ---- tests ----

	// Row data: compressed in MariaDB's COMPRESS() format, JSON with nulls and bytes that are not UTF-8; a spell's
	// history gives back its payload; selections parse.
	void HistoryFormatTest()
	{
		namespace c = hs::content;
		std::string json, error;
		TEST_ASSERT(c::PackHistory("").empty());
		TEST_ASSERT(c::UnpackHistory("", json, error) && json.empty());
		const std::string text(5000, 'x');
		const auto        packed = c::PackHistory(text);
		TEST_ASSERT(packed.size() > 4 && packed.size() < text.size());
		TEST_ASSERT_EQUALS(static_cast<int>(static_cast<unsigned char>(packed[0]) | (static_cast<unsigned char>(packed[1]) << 8)), 5000);
		TEST_ASSERT(c::UnpackHistory(packed, json, error));
		TEST_ASSERT_EQUALS(json, text);
		TEST_ASSERT(!c::UnpackHistory("abcdefg", json, error));

		const std::string bad("\xff\xfe" "ok", 4);
		const auto        j = c::HistoryJson({{{"id", std::string("7")}, {"Lore", std::nullopt}, {"raw", bad}}}, false);
		std::vector<c::HistoryRow> rows;
		TEST_ASSERT_MSG(c::ParseHistoryJson(j, rows, error), error.c_str());
		TEST_ASSERT_EQUALS(rows.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(**c::FindHistoryValue(rows[0], "id"), std::string("7"));
		TEST_ASSERT(!*c::FindHistoryValue(rows[0], "`Lore`"));
		TEST_ASSERT_EQUALS(**c::FindHistoryValue(rows[0], "raw"), bad);
		TEST_ASSERT(c::FindHistoryValue(rows[0], "missing") == nullptr);

		// a spell's history row gives back the payload the feed builds (FileLine over spells_new's columns)
		const auto payload = SpellPayload(44, "Test Bolt");
		std::string again;
		bool        hashed = true;
		TEST_ASSERT(c::HistoryPayload(c::kDomainSpells, SpellJson(payload), again, hashed, error));
		TEST_ASSERT(!hashed);
		TEST_ASSERT_EQUALS(again, payload);
		// items are hashed rows: no payload
		TEST_ASSERT(c::HistoryPayload(c::kDomainItems, ItemJson(Item(5, "Five")), again, hashed, error) && hashed);
		// an item's history row builds the same row back
		Items five;
		TEST_ASSERT(c::HistoryItem(ItemJson(Item(5, "Five", 33)), five, error));
		TEST_ASSERT_EQUALS(five.Name, std::string("Five"));
		TEST_ASSERT_EQUALS(five.hp, 33);
		TEST_ASSERT_EQUALS(ItemHash(five), ItemHash(Item(5, "Five", 33)));

		// the generic SQL of a two-part key, and the restore statements
		const auto* t = c::FindHistoryTable(c::kDomainStrings);
		TEST_ASSERT(t != nullptr);
		std::string where;
		const auto  esc = [](const std::string& s) { return s; };
		TEST_ASSERT(c::HistoryKeysWhere(*t, {"6:100", "7:2"}, esc, where, error));
		TEST_ASSERT_EQUALS(where, std::string("(`type`,`id`) IN (('6','100'),('7','2'))"));
		TEST_ASSERT(!c::HistoryKeysWhere(*t, {"6"}, esc, where, error));
		std::vector<std::string> sql;
		const std::string        db_str = c::HistoryJson({{{"type", std::string("6")}, {"id", std::string("100")}, {"value", std::string("Hi")}}}, false);
		TEST_ASSERT(c::HistoryRestoreSql(*t, "6:100", &db_str, esc, sql, error));
		TEST_ASSERT_EQUALS(sql.size(), static_cast<size_t>(2));
		TEST_ASSERT(sql[0].find("DELETE FROM `db_str` WHERE") == 0);
		TEST_ASSERT_EQUALS(sql[1], std::string("INSERT INTO `db_str` (`type`,`id`,`value`) VALUES ('6','100','Hi')"));
		sql.clear();
		TEST_ASSERT(c::HistoryRestoreSql(*t, "6:100", nullptr, esc, sql, error) && sql.size() == 1);
		const auto* zone = c::FindHistoryTable(c::kDomainZones);
		TEST_ASSERT(zone && zone->multi);
		TEST_ASSERT(c::HistoryKeysWhere(*zone, {"9"}, esc, where, error));
		TEST_ASSERT_EQUALS(where, std::string("`zoneidnumber` IN ('9') AND `version` = 0"));
		// a zone goes back by its fed columns only: the row still there is updated (safe points and levels, edited
		// in the table and never journaled, stay), the one gone is inserted whole, the one history lacks deleted
		const std::string zone_json = c::HistoryJson(
			{{{"id", std::string("7")}, {"zoneidnumber", std::string("9")}, {"short_name", std::string("qeynos")},
				{"long_name", std::string("South Qeynos")}, {"expansion", std::string("0")}, {"safe_x", std::string("1")}},
			 {{"id", std::string("8")}, {"zoneidnumber", std::string("9")}, {"short_name", std::string("qeynos")},
				{"long_name", std::string("Old Qeynos")}, {"expansion", std::nullopt}, {"safe_x", std::string("2")}}},
			true
		);
		const std::vector<std::string> now_ids = {"7", "9"};
		sql.clear();
		TEST_ASSERT_MSG(c::HistoryRestoreSql(*zone, "9", &zone_json, esc, sql, error, &now_ids), error.c_str());
		TEST_ASSERT_EQUALS(sql.size(), static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(sql[0], std::string("DELETE FROM `zone` WHERE `zoneidnumber` IN ('9') AND `version` = 0 AND `id` = '9'"));
		TEST_ASSERT_EQUALS(
			sql[1],
			std::string("UPDATE `zone` SET `short_name` = 'qeynos', `long_name` = 'South Qeynos', `expansion` = '0' "
						"WHERE `zoneidnumber` IN ('9') AND `version` = 0 AND `id` = '7'")
		);
		TEST_ASSERT(sql[2].find("INSERT INTO `zone` (`id`,`zoneidnumber`,`short_name`,`long_name`,`expansion`,`safe_x`)") == 0);
		TEST_ASSERT(sql[2].find("'Old Qeynos',NULL,'2'") != std::string::npos);
		sql.clear();
		TEST_ASSERT(!c::HistoryRestoreSql(*zone, "9", &zone_json, esc, sql, error)); // the rows it has now are needed
		sql.clear();
		TEST_ASSERT(c::HistoryRestoreSql(*zone, "9", nullptr, esc, sql, error) && sql.size() == 1); // did not exist
		TEST_ASSERT(sql[0].find("DELETE FROM `zone` WHERE") == 0);

		// selections
		c::Selection s;
		std::string  note;
		TEST_ASSERT(c::ParseSelection("16:1001,1002 spell:* fix the cap", s, note, error));
		TEST_ASSERT(s.Has({16, "1001"}) && s.Has({16, "1002"}) && !s.Has({16, "1003"}));
		TEST_ASSERT(s.Has({2, "44"}));
		TEST_ASSERT_EQUALS(note, std::string("fix the cap"));
		TEST_ASSERT_EQUALS(s.Text(), std::string("2:* 16:1001,1002"));
		c::Selection back;
		TEST_ASSERT(c::ParseSelectionText(s.Text(), back, error));
		TEST_ASSERT_EQUALS(back.Text(), s.Text());
		TEST_ASSERT(c::ParseSelection("items:5", s, note, error) && s.Has({16, "5"}) && note.empty());
		TEST_ASSERT(!c::ParseSelection("99:1", s, note, error));
		TEST_ASSERT(!c::ParseSelection("just a note", s, note, error));
		TEST_ASSERT(!c::ParseSelectionText("16:1 a note", s, error));
		uint8 d = 0;
		TEST_ASSERT(c::ParseDomain("quest", d) && d == c::kDomainQuests);
		TEST_ASSERT(c::ParseDomain("base_data", d) && d == c::kDomainBaseData);
		TEST_ASSERT(!c::ParseDomain("8", d));
	}

	// Every version writes the rows it changed; the first one every row (the baseline); a journal written before
	// history gets its baseline from the next version; the row of a key at a version is the newest entry at or below
	// it; a row edited while the apply ran is never put in history.
	void HistoryTest()
	{
		namespace c = hs::content;
		HistoryStore store;
		Stock(store);

		auto boot = c::RunApply(store, Input(Kind::Boot));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
		TEST_ASSERT(boot.baseline);
		TEST_ASSERT_EQUALS(store.floor, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(boot.history_rows, static_cast<size_t>(20 + 4 + 1));
		TEST_ASSERT_EQUALS(store.history.size(), static_cast<size_t>(25));

		// v2: 1001 renamed; v3: 1003 deleted (retired), 1005 added
		store.items[1001] = Item(1001, "Renamed Cap", 60);
		auto two          = c::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		TEST_ASSERT(!two.baseline);
		TEST_ASSERT_EQUALS(two.history_rows, static_cast<size_t>(1));
		store.items.erase(1003);
		store.items[1005] = Item(1005, "New Boot");
		auto three        = c::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT_MSG(three.ok && three.changed, three.message.c_str());
		TEST_ASSERT_EQUALS(three.history_rows, static_cast<size_t>(2));

		auto e = At(store, c::kDomainItems, "1001", 1);
		TEST_ASSERT(e && e->version == 1 && ItemNameIn(*e) == "Item 1001");
		e = At(store, c::kDomainItems, "1001", 3);
		TEST_ASSERT(e && e->version == 2 && ItemNameIn(*e) == "Renamed Cap");
		e = At(store, c::kDomainItems, "1003", 3);
		TEST_ASSERT(e && e->op == c::kHistoryDelete && !e->has_data);
		e = At(store, c::kDomainItems, "1003", 3, true); // the record it was retired with
		TEST_ASSERT(e && e->version == 1 && ItemNameIn(*e) == "Item 1003");
		e = At(store, c::kDomainItems, "1003", 2);
		TEST_ASSERT(e && e->op == c::kHistoryUpsert);
		TEST_ASSERT(!At(store, c::kDomainItems, "1005", 2)); // did not exist then
		TEST_ASSERT(!At(store, c::kDomainItems, "1040000", 3)); // never existed

		// #content history
		std::vector<c::KeyHistoryLine> lines;
		std::string                    error;
		TEST_ASSERT(store.ReadKeyHistory(c::kDomainItems, "1001", lines, error));
		const auto text = c::KeyHistoryText(c::kDomainItems, "1001", lines, store.floor);
		TEST_ASSERT_MSG(text.find("v2 set by Tester") != std::string::npos, text.c_str());
		TEST_ASSERT_MSG(text.find("v1 set by boot") != std::string::npos, text.c_str());
		lines.clear();
		TEST_ASSERT(store.ReadKeyHistory(c::kDomainItems, "1003", lines, error));
		TEST_ASSERT(c::KeyHistoryText(c::kDomainItems, "1003", lines, store.floor).find("v3 removed") != std::string::npos);

		// an edit between the read and the history write: the row is not the one the version applies; nothing commits
		store.items[1002] = Item(1002, "Edited Boot");
		store.race_id     = 1002;
		const auto versions = store.versions.size();
		auto       raced    = c::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(!raced.ok);
		TEST_ASSERT_MSG(raced.error.find("changed while the apply ran") != std::string::npos, raced.error.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(store.versions.size(), versions);
		TEST_ASSERT_EQUALS(store.HistoryOf(c::kDomainItems, "1002"), static_cast<size_t>(1));

		// a journal written without history (before slice R6) gets the baseline from the next version: every key at the
		// version its row has, tombstones included, and history reaches back to that version
		HistoryStore old;
		Stock(old);
		old.history_on = false;
		TEST_ASSERT(c::RunApply(old, Input(Kind::Boot)).ok);
		old.items.erase(1004);
		TEST_ASSERT(c::RunApply(old, Input(Kind::Apply)).ok); // v2: 1004 retired, no history
		TEST_ASSERT(old.history.empty());
		old.history_on    = true;
		old.items[1001]   = Item(1001, "Baseline Cap");
		auto first        = c::RunApply(old, Input(Kind::Apply));
		TEST_ASSERT_MSG(first.ok && first.changed, first.message.c_str());
		TEST_ASSERT(first.baseline);
		TEST_ASSERT_EQUALS(old.floor, static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(old.history.size(), static_cast<size_t>(25));
		e = At(old, c::kDomainItems, "1002", 3);
		TEST_ASSERT(e && e->version == 1 && ItemNameIn(*e) == "Item 1002");
		e = At(old, c::kDomainItems, "1004", 3);
		TEST_ASSERT(e && e->version == 2 && e->op == c::kHistoryDelete);
		e = At(old, c::kDomainItems, "1001", 3);
		TEST_ASSERT(e && e->version == 3 && ItemNameIn(*e) == "Baseline Cap");
		// before the baseline nothing can be rolled back
		auto too_old = c::RunApply(old, [] {
			auto in           = Input(Kind::Rollback);
			in.target_version = 2;
			return in;
		}());
		TEST_ASSERT(!too_old.ok);
		TEST_ASSERT_MSG(too_old.error.find("reaches back to version 3") != std::string::npos, too_old.error.c_str());
	}

	// Undo and rollback: the rows of every key changed after the target go back as they were (changed ones rewritten,
	// added ones removed, retired ones put back), as a new version of kind 3 or 4. Refused with unapplied edits, and a
	// rollback whose old state fails validation changes no table row and writes no journal row.
	void RollbackPlanTest()
	{
		namespace c = hs::content;

		// the plan alone
		{
			State j;
			j.set_id  = kSet;
			j.version = 4;
			j.rows[{c::kDomainItems, "1"}]  = c::Stored{1, 11, false, false, ""};
			j.rows[{c::kDomainItems, "2"}]  = c::Stored{3, 22, false, false, ""};
			j.rows[{c::kDomainItems, "3"}]  = c::Stored{4, 0, true, false, ""};
			j.rows[{c::kDomainSpells, "9"}] = c::Stored{4, 99, false, false, "x"};
			std::map<c::RowKey, c::HistoryEntry> at;
			c::HistoryEntry two;
			two.domain = c::kDomainItems; two.key = "2"; two.version = 1; two.has_data = true; two.data = "{\"id\":\"2\"}";
			at[two.Key()] = two;
			c::HistoryEntry three = two;
			three.key = "3"; three.data = "{\"id\":\"3\"}";
			at[three.Key()] = three;
			c::RollbackPlan plan;
			std::string     error;
			TEST_ASSERT(c::PlanRollback(j, 2, 1, at, nullptr, plan, error));
			TEST_ASSERT_EQUALS(plan.steps.size(), static_cast<size_t>(3)); // 2, 3 and spell 9 changed after 2
			TEST_ASSERT(plan.steps[0].key == c::RowKey(c::kDomainSpells, "9") && !plan.steps[0].has_data);
			TEST_ASSERT(plan.steps[1].key == c::RowKey(c::kDomainItems, "2") && plan.steps[1].has_data);
			TEST_ASSERT(plan.steps[2].key == c::RowKey(c::kDomainItems, "3") && plan.steps[2].has_data); // retired since: back
			TEST_ASSERT(!c::PlanRollback(j, 4, 1, at, nullptr, plan, error)); // not older
			TEST_ASSERT(!c::PlanRollback(j, 0, 1, at, nullptr, plan, error));
			TEST_ASSERT(!c::PlanRollback(j, 2, 0, at, nullptr, plan, error)); // no history
			TEST_ASSERT(error.find("no content history") != std::string::npos);
			TEST_ASSERT(!c::PlanRollback(j, 2, 3, at, nullptr, plan, error)); // below the floor
			TEST_ASSERT(!c::PlanRollback(j, 2, 1, at, [](uint8 d) { return d != c::kDomainSpells; }, plan, error));
			TEST_ASSERT_MSG(error.find("no way back for domain 2 (spell)") != std::string::npos, error.c_str());
			TEST_ASSERT(plan.steps.empty());
			State dirty_journal = j;
			Rows  src{c::HashedRow(c::kDomainItems, "1", 11), c::HashedRow(c::kDomainItems, "2", 23)};
			const auto dirty = c::UnappliedKeys(dirty_journal, src);
			// 2 differs, spell 9 is gone from the source; 3 is a tombstone the source lacks (applied)
			TEST_ASSERT_EQUALS(dirty.size(), static_cast<size_t>(2));
		}

		const auto root = Fresh("rollback");
		HistoryStore store;
		Stock(store);
		store.items[1002].fr = 200; // stock data out of the clamp range: legacy, a warning only
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
		auto v1 = Load(root, boot.registry);

		// v2: 1001 renamed, 1003 retired, 1005 added, 1002 cleaned up, spell 3 renamed
		store.items[1001] = Item(1001, "Renamed Cap", 60);
		store.items.erase(1003);
		store.items[1005] = Item(1005, "New Boot");
		store.items[1002].fr = 10;
		store.spells[3]   = SpellPayload(3, "Minor Shielding II");
		auto two          = c::RunApply(store, Input(Kind::Apply, root, v1));
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		auto v2 = Load(root, two.registry);

		// refused while the tables hold an unapplied edit; the edit stays
		store.items[1004] = Item(1004, "Half Done");
		auto refused      = c::RunApply(store, Input(Kind::Undo, root, v2));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT_MSG(refused.error.find("1 unapplied edits (item 1004)") != std::string::npos, refused.error.c_str());
		TEST_ASSERT_EQUALS(store.items.at(1004).Name, std::string("Half Done"));
		TEST_ASSERT_EQUALS(store.restores, 0);
		store.items[1004] = Item(1004, "Item 1004");

		// a rollback to v1 would put fr 200 back: now a changed row, judged strictly, refused. No table row changed,
		// no journal row, no version, no history.
		const auto history_before = store.history.size();
		auto       strict         = c::RunApply(store, Input(Kind::Undo, root, v2));
		TEST_ASSERT(!strict.ok);
		TEST_ASSERT(!strict.problems.empty());
		TEST_ASSERT(store.restores > 0); // it did write the rows back, in its transaction
		TEST_ASSERT_EQUALS(store.items.at(1002).fr, 10);
		TEST_ASSERT_EQUALS(store.items.at(1001).Name, std::string("Renamed Cap"));
		TEST_ASSERT(store.items.count(1005) && !store.items.count(1003));
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(store.versions.size(), static_cast<size_t>(2));
		TEST_ASSERT_EQUALS(store.history.size(), history_before);

		// with 1002's old value inside the range, the undo goes through
		{
			auto& h = store.history;
			for (auto& e : h) {
				if (e.domain == c::kDomainItems && e.key == "1002" && e.version == 1) {
					auto row = Item(1002, "Item 1002");
					row.fr   = 20;
					e.data   = ItemJson(row);
				}
			}
		}
		auto undo = c::RunApply(store, Input(Kind::Undo, root, v2));
		TEST_ASSERT_MSG(undo.ok && undo.changed, undo.message.c_str());
		TEST_ASSERT_EQUALS(undo.rollback_to, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(undo.next.version, static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(store.items.at(1001).Name, std::string("Item 1001"));
		TEST_ASSERT_EQUALS(store.items.at(1001).hp, 10);
		TEST_ASSERT(store.items.count(1003));  // retired at v2: back
		TEST_ASSERT(!store.items.count(1005)); // added at v2: gone, so retired now
		TEST_ASSERT(store.journal.rows.at({c::kDomainItems, "1005"}).deleted);
		TEST_ASSERT(!store.journal.rows.at({c::kDomainItems, "1003"}).deleted);
		TEST_ASSERT_EQUALS(store.spells.at(3), SpellPayload(3, "Spell 3"));
		TEST_ASSERT_EQUALS(store.versions.back().kind, static_cast<uint8>(3));
		TEST_ASSERT_EQUALS(store.versions.back().rollback_to, static_cast<uint32>(1));
		// the registry plays by it: 1001 back, 1005 retired but known
		TEST_ASSERT(undo.registry.ready);
		auto v3 = Load(root, undo.registry);
		TEST_ASSERT_EQUALS(Name(v3, 1001), std::string("Item 1001"));
		TEST_ASSERT(v3->ItemRetired(1005));
		TEST_ASSERT(!v3->ItemRetired(1003));
		TEST_ASSERT_EQUALS(std::string(v3->Spell(3).name), std::string("Spell 3"));

		// rollback to v2 (from v3): the renames again, as v4 of kind 4
		auto in           = Input(Kind::Rollback, root, v3);
		in.target_version = 2;
		auto back         = c::RunApply(store, in);
		TEST_ASSERT_MSG(back.ok && back.changed, back.message.c_str());
		TEST_ASSERT_EQUALS(back.next.version, static_cast<uint32>(4));
		TEST_ASSERT_EQUALS(store.items.at(1001).Name, std::string("Renamed Cap"));
		TEST_ASSERT(!store.items.count(1003) && store.items.count(1005));
		TEST_ASSERT_EQUALS(store.versions.back().kind, static_cast<uint8>(4));
		// the feed's answer names it
		c::Feed feed;
		const auto result = feed.Adopt(std::move(back));
		TEST_ASSERT_MSG(result.message.find("rolled back to version 2") != std::string::npos, result.message.c_str());
	}

	// A handler domain goes back through its restore hook; one without a way back refuses the rollback by name.
	void RestoreDispatchTest()
	{
		namespace c = hs::content;
		HistoryStore store;
		Stock(store);
		std::string error;

		// without history and restore: refused
		TEST_ASSERT(c::RegisterDomainHandler(KitHandler(false), &error));
		Kits()["1"] = "Campfire";
		TEST_ASSERT(c::RunApply(store, Input(Kind::Boot)).ok);
		Kits()["1"] = "Bonfire";
		TEST_ASSERT(c::RunApply(store, Input(Kind::Apply)).ok);
		auto no_way = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT(!no_way.ok);
		TEST_ASSERT_MSG(no_way.error.find("no way back for domain 23 (kit)") != std::string::npos, no_way.error.c_str());
		TEST_ASSERT_EQUALS(Kits().at("1"), std::string("Bonfire"));

		// with them: history keeps the rows, undo writes them back through the hook
		c::UnregisterDomainHandler(c::kDomainKits);
		TEST_ASSERT(c::RegisterDomainHandler(KitHandler(true), &error));
		HistoryStore kits;
		Stock(kits);
		Kits().clear();
		Kits()["1"] = "Campfire";
		TEST_ASSERT(c::RunApply(kits, Input(Kind::Boot)).ok);
		TEST_ASSERT_EQUALS(kits.HistoryOf(c::kDomainKits, "1"), static_cast<size_t>(1));
		Kits()["1"] = "Bonfire";
		Kits()["2"] = "Tent";
		auto two    = c::RunApply(kits, Input(Kind::Apply));
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		auto undo = c::RunApply(kits, Input(Kind::Undo));
		TEST_ASSERT_MSG(undo.ok && undo.changed, undo.message.c_str());
		TEST_ASSERT_EQUALS(Kits().size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(Kits().at("1"), std::string("Campfire"));
		TEST_ASSERT_EQUALS(kits.journal.rows.at({c::kDomainKits, "1"}).hash, c::Hash("Campfire"));
		TEST_ASSERT(kits.journal.rows.at({c::kDomainKits, "2"}).deleted);
	}

	// Retention keeps, for each key, the newest entry at or before the cut (and a retired key's last record); the
	// history floor moves to the cut, so undo reaches no further.
	void RetentionTest()
	{
		namespace c = hs::content;
		const c::RowKey a{c::kDomainItems, "1"};
		const c::RowKey r{c::kDomainItems, "2"};
		std::vector<c::HistoryMark> marks = {
			{a, 1, c::kHistoryUpsert}, {a, 3, c::kHistoryUpsert}, {a, 5, c::kHistoryUpsert},
			{r, 1, c::kHistoryUpsert}, {r, 2, c::kHistoryUpsert}, {r, 3, c::kHistoryDelete},
		};
		auto gone = c::RetentionDeletes(marks, 4);
		TEST_ASSERT_EQUALS(gone.size(), static_cast<size_t>(2));
		std::set<std::pair<std::string, uint32>> names;
		for (const auto& g : gone) {
			names.emplace(g.key.second, g.version);
		}
		TEST_ASSERT(names.count({"1", 1}) && names.count({"2", 1}));
		TEST_ASSERT(c::RetentionDeletes(marks, 0).empty());
		TEST_ASSERT_EQUALS(c::RetentionCut({{1, 100}, {2, 200}, {3, 300}}, 300 + 86400, 1), static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(c::RetentionCut({{1, 100}}, 1000, 1), static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(c::RetentionCut({{1, 100}}, 1000000, 0), static_cast<uint32>(0));

		// through applies: a version a day; with Content:HistoryDays 2, the history of 1001 keeps what reaches back
		// to the cut
		HistoryStore store;
		Stock(store);
		const int64 day = 86400;
		store.clock     = 10 * day;
		TEST_ASSERT(c::RunApply(store, Input(Kind::Boot)).ok); // v1, day 10
		for (int v = 2; v <= 5; ++v) {
			store.clock += day;
			store.items[1001] = Item(1001, "Cap v" + std::to_string(v));
			auto in           = Input(Kind::Apply);
			in.history_days   = 2;
			in.now            = store.clock;
			auto out          = c::RunApply(store, in);
			TEST_ASSERT_MSG(out.ok && out.changed, out.message.c_str());
		}
		// day 14, v5: the newest version older than day 12 is v2 (day 11): history of 1001 at v1 goes; v2 stays
		TEST_ASSERT_EQUALS(store.floor, static_cast<uint32>(2));
		TEST_ASSERT(!At(store, c::kDomainItems, "1001", 1));
		auto e = At(store, c::kDomainItems, "1001", 2);
		TEST_ASSERT(e && ItemNameIn(*e) == "Cap v2");
		e = At(store, c::kDomainItems, "1002", 2); // the baseline of an unchanged key stays
		TEST_ASSERT(e && e->version == 1);
		auto in           = Input(Kind::Rollback);
		in.target_version = 1;
		auto too_far      = c::RunApply(store, in);
		TEST_ASSERT(!too_far.ok);
		TEST_ASSERT_MSG(too_far.error.find("reaches back to version 2") != std::string::npos, too_far.error.c_str());
		in.target_version = 2;
		auto ok           = c::RunApply(store, in);
		TEST_ASSERT_MSG(ok.ok && ok.changed, ok.message.c_str());
		TEST_ASSERT_EQUALS(store.items.at(1001).Name, std::string("Cap v2"));

		// a publish (hs-control, which does not read Content:HistoryDays) never prunes: world's applies do
		const auto floor_before = store.floor;
		const auto rows_before  = store.history.size();
		store.clock += 30 * day;
		store.items[1001] = Item(1001, "Published Cap");
		auto pub          = Input(Kind::Publish);
		pub.history_days  = 1;
		pub.now           = store.clock;
		auto published    = c::RunApply(store, pub);
		TEST_ASSERT_MSG(published.ok && published.changed, published.message.c_str());
		TEST_ASSERT_EQUALS(published.history_pruned, static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(store.floor, floor_before);
		TEST_ASSERT_EQUALS(store.history.size(), rows_before + 1);

		// no baseline yet (a journal from before history, then a selective apply first): retention leaves the floor
		// alone, so the next full apply writes the baseline and undo never takes a key with no entry for a new one
		HistoryStore old;
		Stock(old);
		old.history_on = false;
		old.clock      = 10 * day;
		TEST_ASSERT(c::RunApply(old, Input(Kind::Boot)).ok); // v1, no history
		old.clock += day;
		old.items[1004] = Item(1004, "Pre-history Boot");
		TEST_ASSERT(c::RunApply(old, Input(Kind::Apply)).ok); // v2, no history
		old.history_on  = true;
		old.clock      += 60 * day;
		old.items[1001] = Item(1001, "Selected Cap");
		auto sel        = Input(Kind::Apply);
		sel.history_days = 30;
		sel.now          = old.clock;
		std::string error;
		TEST_ASSERT(c::ParseSelectionText("16:1001", sel.only, error));
		auto three = c::RunApply(old, sel); // v3
		TEST_ASSERT_MSG(three.ok && three.changed, three.message.c_str());
		TEST_ASSERT(!three.baseline);
		TEST_ASSERT_EQUALS(old.floor, static_cast<uint32>(0));
		old.clock      += day;
		old.items[1002] = Item(1002, "Changed After");
		auto full       = Input(Kind::Apply);
		full.history_days = 30;
		full.now          = old.clock;
		auto four         = c::RunApply(old, full); // v4: the baseline
		TEST_ASSERT_MSG(four.ok && four.changed, four.message.c_str());
		TEST_ASSERT(four.baseline);
		TEST_ASSERT_EQUALS(old.floor, static_cast<uint32>(4));
		auto undo = c::RunApply(old, Input(Kind::Undo)); // v3 is older than the baseline: refused, nothing deleted
		TEST_ASSERT(!undo.ok);
		TEST_ASSERT(old.items.count(1002) && old.items.at(1002).Name == "Changed After");
	}

	// Boot, the apply refused (the tables hold an invalid edit) and no segments of the journal's version for this
	// build: the version is rebuilt from the tables and history, and its records equal the segments it had. Retired
	// ids keep their records across the new bases (the record history has of them).
	void BootRebuildTest()
	{
		namespace c = hs::content;
		const auto root = Fresh("boot_rebuild");
		HistoryStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
		auto v1 = Load(root, boot.registry);

		store.items[1001] = Item(1001, "Renamed Cap", 60);
		store.items.erase(1003);   // retired at v2
		store.spells.erase(20);    // retired at v2
		store.spells[3] = SpellPayload(3, "Minor Shielding");
		auto two        = c::RunApply(store, Input(Kind::Apply, root, v1));
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		std::vector<EQ::ItemData>       items;
		std::vector<SPDat_Spell_Struct> spells;
		{
			auto v2 = Load(root, two.registry);
			TEST_ASSERT(v2 != nullptr);
			for (const uint32 id : {1001u, 1002u, 1003u, 1004u}) {
				items.push_back(*v2->Item(id));
			}
			for (int32 id = 1; id <= 20; ++id) {
				spells.push_back(v2->Spell(id));
			}
		}
		v1.reset();

		// a new build (or a cleared folder): no segments at all. The tables hold edits that fail validation: 1001
		// without a name, spell 3 changed.
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
		store.items[1001]      = Item(1001, "", 1);
		store.spells[3]        = SpellPayload(3, "Unapplied Shielding");
		auto rebuilt           = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(!rebuilt.ok);
		TEST_ASSERT_MSG(rebuilt.registry.ready, rebuilt.registry.note.c_str());
		TEST_ASSERT_EQUALS(rebuilt.registry.version, static_cast<uint32>(2));
		TEST_ASSERT(rebuilt.registry.built && rebuilt.registry.full);
		TEST_ASSERT_MSG(rebuilt.registry.note.find("from the tables and history") != std::string::npos, rebuilt.registry.note.c_str());
		TEST_ASSERT_EQUALS(rebuilt.rebuilt, static_cast<size_t>(2)); // 1001 and spell 3
		for (const auto& w : rebuilt.warnings) {
			TEST_ASSERT_MSG(w.find("no record to keep") == std::string::npos, w.c_str());
		}
		auto v = Load(root, rebuilt.registry);
		TEST_ASSERT(v != nullptr);
		size_t i = 0;
		for (const uint32 id : {1001u, 1002u, 1003u, 1004u}) {
			const auto* item = v->Item(id);
			TEST_ASSERT(item != nullptr);
			if (item) {
				TEST_ASSERT_MSG(std::memcmp(item, &items[i], sizeof(EQ::ItemData)) == 0, std::to_string(id).c_str());
			}
			++i;
		}
		TEST_ASSERT_EQUALS(Name(v, 1001), std::string("Renamed Cap"));
		TEST_ASSERT(v->ItemRetired(1003));
		for (int32 id = 1; id <= 20; ++id) {
			TEST_ASSERT_MSG(std::memcmp(&v->Spell(id), &spells[id - 1], sizeof(SPDat_Spell_Struct)) == 0, std::to_string(id).c_str());
		}
		TEST_ASSERT(v->SpellRetired(20));
		TEST_ASSERT_EQUALS(std::string(v->Spell(3).name), std::string("Minor Shielding"));

		// without history the same boot refuses to start (no segments, nothing to rebuild from)
		std::filesystem::remove_all(root, ec);
		store.history_on = false;
		auto none        = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(!none.ok && !none.registry.ready);
	}

	// An adopt of a version another process journaled, whose item rows were edited again before world adopted it:
	// the edited rows come from history, so the registry plays by the journal's version instead of staying behind.
	void AdoptRebuildTest()
	{
		namespace c = hs::content;
		const auto root = Fresh("adopt");
		HistoryStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(boot.ok);
		auto v1 = Load(root, boot.registry);

		// "hs-control" publishes v2 (no segments), then the row is edited again
		store.items[1002] = Item(1002, "Published Boot");
		auto pub          = c::RunApply(store, Input(Kind::Publish));
		TEST_ASSERT_MSG(pub.ok && pub.changed, pub.message.c_str());
		TEST_ASSERT_EQUALS(store.HistoryOf(c::kDomainItems, "1002"), static_cast<size_t>(2)); // a publish writes history
		store.items[1002] = Item(1002, "Edited Again");

		auto in           = Input(Kind::Adopt, root, v1);
		in.served_set     = kSet;
		in.served_version = 1;
		auto adopt        = c::RunApply(store, in);
		TEST_ASSERT_MSG(adopt.ok && adopt.changed, adopt.message.c_str());
		TEST_ASSERT_EQUALS(adopt.withheld, static_cast<size_t>(1));
		TEST_ASSERT_MSG(adopt.registry.ready && !adopt.registry.stale, adopt.registry.note.c_str());
		TEST_ASSERT_EQUALS(adopt.registry.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(Name(Load(root, adopt.registry), 1002), std::string("Published Boot"));
	}

	// Selective apply: only the selected keys move; other edits stay unapplied (and a later check still sees them);
	// a full build takes the unselected edited items from history, never from the table.
	void SelectiveApplyTest()
	{
		namespace c = hs::content;
		const auto root = Fresh("selective");
		HistoryStore store;
		Stock(store);
		auto boot = c::RunApply(store, Input(Kind::Boot, root));
		TEST_ASSERT(boot.ok);
		auto v1 = Load(root, boot.registry);

		store.items[1001] = Item(1001, "Mine", 60);
		store.items[1002] = Item(1002, "Someone Else's");
		store.items[1009] = Item(1009, "Someone's New");
		store.spells[3]   = SpellPayload(3, "Half Done Spell");

		auto in = Input(Kind::Apply, root, v1);
		std::string note, error;
		TEST_ASSERT(c::ParseSelection("16:1001 just mine", in.only, note, error));
		in.note  = note;
		auto one = c::RunApply(store, in);
		TEST_ASSERT_MSG(one.ok && one.changed, one.message.c_str());
		TEST_ASSERT_EQUALS(one.changes.keys.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(one.held, static_cast<size_t>(2)); // 1002 and spell 3 (1009 is new: simply left out)
		TEST_ASSERT_EQUALS(store.journal.rows.at({c::kDomainItems, "1001"}).version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(store.journal.rows.at({c::kDomainItems, "1002"}).version, static_cast<uint32>(1));
		TEST_ASSERT(!store.journal.rows.count({c::kDomainItems, "1009"}));
		TEST_ASSERT_EQUALS(store.journal.rows.at({c::kDomainItems, "1002"}).hash, ItemHash(Item(1002, "Item 1002")));
		TEST_ASSERT_EQUALS(one.next.rows.at({c::kDomainSpells, "3"}).payload, SpellPayload(3, "Spell 3"));
		auto v2 = Load(root, one.registry);
		TEST_ASSERT_EQUALS(Name(v2, 1001), std::string("Mine"));
		TEST_ASSERT_EQUALS(Name(v2, 1002), std::string("Item 1002"));
		TEST_ASSERT(v2->Item(1009) == nullptr);
		TEST_ASSERT_EQUALS(std::string(v2->Spell(3).name), std::string("Spell 3"));

		// the others are still unapplied
		auto check = c::RunApply(store, Input(Kind::Check));
		TEST_ASSERT_MSG(check.ok && check.changed, check.message.c_str());
		TEST_ASSERT_EQUALS(check.changes.keys.size(), static_cast<size_t>(3));

		// a whole domain, with a full build (no older segments): 1002's record from history, not the table's edit
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
		auto all = Input(Kind::Apply, root);
		TEST_ASSERT(c::ParseSelectionText("spell:*", all.only, error));
		auto two = c::RunApply(store, all);
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		TEST_ASSERT(two.registry.full);
		auto v3 = Load(root, two.registry);
		TEST_ASSERT_EQUALS(std::string(v3->Spell(3).name), std::string("Half Done Spell"));
		TEST_ASSERT_EQUALS(Name(v3, 1002), std::string("Item 1002"));
		TEST_ASSERT_EQUALS(Name(v3, 1001), std::string("Mine"));

		// without history for the edited rows left out, a selective apply is refused
		HistoryStore bare;
		Stock(bare);
		bare.history_on = false;
		TEST_ASSERT(c::RunApply(bare, Input(Kind::Boot)).ok);
		bare.items[1001] = Item(1001, "Mine");
		bare.items[1002] = Item(1002, "Theirs");
		auto sel         = Input(Kind::Apply);
		TEST_ASSERT(c::ParseSelectionText("16:1001", sel.only, error));
		auto refused = c::RunApply(bare, sel);
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT_MSG(refused.error.find("select them, or revert them") != std::string::npos, refused.error.c_str());
		TEST_ASSERT_EQUALS(bare.journal.version, static_cast<uint32>(1));
		// and kinds that do not take a selection refuse it
		auto bad = Input(Kind::Undo);
		bad.only = sel.only;
		TEST_ASSERT(!c::RunApply(bare, bad).ok);

		// a gap in history (a version applied by a binary that keeps none): the held item's newest entry is older than
		// the journal's version of it, so it is not what that version applied: refused, never rebuilt from it
		HistoryStore gap;
		Stock(gap);
		TEST_ASSERT(c::RunApply(gap, Input(Kind::Boot)).ok); // v1, baseline
		gap.history_on  = false;
		gap.items[1002] = Item(1002, "Applied Without History");
		TEST_ASSERT(c::RunApply(gap, Input(Kind::Apply)).ok); // v2, no entry for 1002
		gap.history_on  = true;
		gap.items[1002] = Item(1002, "Edited Again");
		gap.items[1001] = Item(1001, "Mine");
		auto held       = Input(Kind::Apply);
		TEST_ASSERT(c::ParseSelectionText("16:1001", held.only, error));
		auto no_copy = c::RunApply(gap, held);
		TEST_ASSERT(!no_copy.ok);
		TEST_ASSERT_MSG(no_copy.error.find("as version 2 applied it") != std::string::npos, no_copy.error.c_str());
		TEST_ASSERT_EQUALS(gap.journal.version, static_cast<uint32>(2));

		// a damage shield row the version does not hold (new, left out of the selection) is not in its segments
		const auto shield_root = Fresh("selective_shield");
		HistoryStore sh;
		Stock(sh);
		TEST_ASSERT(c::RunApply(sh, Input(Kind::Boot)).ok);
		sh.shields[5]   = 3; // new, not selected
		sh.items[1001]  = Item(1001, "Mine");
		auto shield_sel = Input(Kind::Apply, shield_root);
		TEST_ASSERT(c::ParseSelectionText("16:1001", shield_sel.only, error));
		auto with_shield = c::RunApply(sh, shield_sel);
		TEST_ASSERT_MSG(with_shield.ok && with_shield.changed, with_shield.message.c_str());
		TEST_ASSERT(with_shield.registry.full);
		auto vs = Load(shield_root, with_shield.registry);
		TEST_ASSERT(vs != nullptr);
		TEST_ASSERT_EQUALS(static_cast<int>(vs->Spell(5).damage_shield_type), 0);
		TEST_ASSERT_EQUALS(static_cast<int>(vs->Spell(2).damage_shield_type), 1);
		TEST_ASSERT_EQUALS(Name(vs, 1001), std::string("Mine"));
	}

	// Domains that share one source (DomainHandler::group, the policy table: 6 and 24): a selection of one while the
	// table holds an edit of the other is refused (its history row would hold that unapplied edit); both together
	// apply, and undo puts both back.
	void GroupSelectTest()
	{
		namespace c = hs::content;
		std::string error;
		TEST_ASSERT_MSG(c::RegisterDomainHandler(PolicyHandler(c::kDomainPolicy), &error), error.c_str());
		TEST_ASSERT_MSG(c::RegisterDomainHandler(PolicyHandler(c::kDomainPolicyServer), &error), error.c_str());
		HistoryStore store;
		Stock(store);
		Policy() = {{"c.fov", "90"}, {"s.xp", "1"}};
		auto boot = c::RunApply(store, Input(Kind::Boot));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());

		Policy()["c.fov"] = "100";
		Policy()["s.xp"]  = "2";
		auto one          = Input(Kind::Apply);
		TEST_ASSERT(c::ParseSelectionText("6:1", one.only, error));
		auto refused = c::RunApply(store, one);
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT_MSG(refused.error.find("select 24:1 as well") != std::string::npos, refused.error.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(1));

		auto both = Input(Kind::Apply);
		TEST_ASSERT(c::ParseSelectionText("6:1 24:1", both.only, error));
		auto two = c::RunApply(store, both);
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		auto undo = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT_MSG(undo.ok && undo.changed, undo.message.c_str());
		TEST_ASSERT_EQUALS(Policy().at("c.fov"), std::string("90"));
		TEST_ASSERT_EQUALS(Policy().at("s.xp"), std::string("1"));

		// a selection of a domain whose partner is unedited moves: the shared row matches both
		Policy()["s.xp"] = "3";
		auto server      = Input(Kind::Apply);
		TEST_ASSERT(c::ParseSelectionText("24:1", server.only, error));
		auto three = c::RunApply(store, server);
		TEST_ASSERT_MSG(three.ok && three.changed, three.message.c_str());
	}
	// ---- domain 22 (slice Q7) ----

	// History of quest data: the baseline holds every quest's canonical JSON (its Hash is the journal's), an apply
	// adds the changed quests' JSON and a delete entry with no data for a removed one; #content history lists them.
	void QuestHistoryTest()
	{
		namespace c = hs::content;
		HistoryStore store;
		Stock(store);
		TEST_ASSERT(QuestDomain(&store.journal));
		const std::string a = "qeynos/Quest_A", b = "qeynos/Quest_B", n = "qeynos2/Quest_N";
		QuestDrafts()[a] = QuestJson(a, "A one");
		QuestDrafts()[b] = QuestJson(b, "B one");

		auto boot = c::RunApply(store, Input(Kind::Boot));
		TEST_ASSERT_MSG(boot.ok, boot.message.c_str());
		TEST_ASSERT(QuestLive(store, a) && QuestLive(store, b));
		for (const auto& name : {a, b}) {
			auto e = At(store, c::kDomainQuests, name, 1);
			TEST_ASSERT(e && e->has_data && e->op == c::kHistoryUpsert);
			TEST_ASSERT_EQUALS(e->data, QuestDrafts().at(name)); // the canonical JSON itself
			TEST_ASSERT_EQUALS(c::Hash(e->data), store.journal.rows.at({c::kDomainQuests, name}).hash);
		}

		QuestDrafts()[a] = QuestJson(a, "A two");
		QuestDrafts().erase(b);
		QuestDrafts()[n] = QuestJson(n, "N one");
		auto two = c::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(2));
		auto a2 = At(store, c::kDomainQuests, a, 2);
		TEST_ASSERT(a2 && a2->version == 2 && a2->data == QuestJson(a, "A two"));
		auto b2 = At(store, c::kDomainQuests, b, 2);
		TEST_ASSERT(b2 && b2->version == 2 && b2->op == c::kHistoryDelete && !b2->has_data);
		auto b1 = At(store, c::kDomainQuests, b, 1, true); // the live entry before it is kept
		TEST_ASSERT(b1 && b1->version == 1 && b1->data == QuestJson(b, "B one"));
		auto n2 = At(store, c::kDomainQuests, n, 2);
		TEST_ASSERT(n2 && n2->data == QuestJson(n, "N one"));
		TEST_ASSERT_EQUALS(store.HistoryOf(c::kDomainQuests, a), static_cast<size_t>(2));
		TEST_ASSERT(QuestGone(store, b) && QuestLive(store, n));

		// an unchanged quest gets no entry
		auto three = c::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(three.ok && !three.changed);
		TEST_ASSERT_EQUALS(store.HistoryOf(c::kDomainQuests, a), static_cast<size_t>(2));

		std::vector<c::KeyHistoryLine> lines;
		std::string                    error;
		TEST_ASSERT(store.ReadKeyHistory(c::kDomainQuests, b, lines, error));
		const auto text = c::KeyHistoryText(c::kDomainQuests, b, lines, 0);
		TEST_ASSERT_MSG(text.find("22 qeynos/Quest_B (quest)") != std::string::npos, text.c_str());
		TEST_ASSERT_MSG(text.find("v2 removed") != std::string::npos && text.find("v1 set") != std::string::npos, text.c_str());
	}

	// Undo and rollback of quest data through the handler's restore: a changed quest gets its old JSON back, a deleted
	// one comes back, an added one is removed; the published table follows in the same version, and a rollback forward
	// puts the later state back.
	void QuestRollbackTest()
	{
		namespace c = hs::content;
		HistoryStore store;
		Stock(store);
		TEST_ASSERT(QuestDomain(&store.journal));
		const std::string a = "qeynos/Quest_A", b = "qeynos/Quest_B", n = "qeynos2/Quest_N";
		QuestDrafts()[a] = QuestJson(a, "A one");
		QuestDrafts()[b] = QuestJson(b, "B one");
		TEST_ASSERT(c::RunApply(store, Input(Kind::Boot)).ok);

		QuestDrafts()[a] = QuestJson(a, "A two", 13305);
		QuestDrafts().erase(b);
		QuestDrafts()[n] = QuestJson(n, "N one");
		auto two = c::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());
		TEST_ASSERT(BodySays(a, "A two"));

		// an unapplied quest edit refuses the undo, and stays
		QuestDrafts()[n] = QuestJson(n, "N half done");
		auto dirty       = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT(!dirty.ok);
		TEST_ASSERT_MSG(dirty.error.find("1 unapplied edits (quest qeynos2/Quest_N)") != std::string::npos, dirty.error.c_str());
		TEST_ASSERT_EQUALS(QuestDrafts().at(n), QuestJson(n, "N half done"));
		TEST_ASSERT_EQUALS(QuestStore::Writes(), 0);
		QuestDrafts()[n] = QuestJson(n, "N one");

		auto undo = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT_MSG(undo.ok && undo.changed, undo.message.c_str());
		TEST_ASSERT_EQUALS(undo.rollback_to, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(undo.restored_rows, static_cast<size_t>(3));
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(store.versions.back().kind, static_cast<uint8>(3));
		TEST_ASSERT(undo.changes.domains & c::DomainBit(c::kDomainQuests));
		TEST_ASSERT_EQUALS(QuestDrafts().at(a), QuestJson(a, "A one"));          // changed: its old JSON
		TEST_ASSERT_EQUALS(QuestDrafts().at(b), QuestJson(b, "B one"));          // deleted: back
		TEST_ASSERT(QuestLive(store, a) && QuestLive(store, b) && QuestGone(store, n)); // added: removed
		TEST_ASSERT(BodySays(a, "A one") && BodySays(b, "B one"));
		TEST_ASSERT_EQUALS(QuestPublished().at(a).version, static_cast<uint32>(3));
		TEST_ASSERT_EQUALS(store.journal.rows.at({c::kDomainQuests, a}).hash, c::Hash(QuestJson(a, "A one")));
		// the undo's own history: the restored JSON at version 3, so a rollback to 3 later finds it
		auto a3 = At(store, c::kDomainQuests, a, 3);
		TEST_ASSERT(a3 && a3->version == 3 && a3->data == QuestJson(a, "A one"));
		auto n3 = At(store, c::kDomainQuests, n, 3);
		TEST_ASSERT(n3 && n3->version == 3 && n3->op == c::kHistoryDelete);

		// rollback to version 2 (kind 4): the later state again
		auto in           = Input(Kind::Rollback);
		in.target_version = 2;
		auto back         = c::RunApply(store, in);
		TEST_ASSERT_MSG(back.ok && back.changed, back.message.c_str());
		TEST_ASSERT_EQUALS(store.journal.version, static_cast<uint32>(4));
		TEST_ASSERT_EQUALS(store.versions.back().kind, static_cast<uint8>(4));
		TEST_ASSERT_EQUALS(store.versions.back().rollback_to, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(QuestDrafts().at(a), QuestJson(a, "A two", 13305));
		TEST_ASSERT(QuestLive(store, a) && QuestGone(store, b) && QuestLive(store, n));
		TEST_ASSERT(BodySays(a, "A two") && BodySays(n, "N one"));

		// a history row that is not the key's quest is refused by the restore, and a bad one too
		std::string error;
		const auto  other = QuestJson(b, "B one");
		TEST_ASSERT(!c::RestoreRow(store.Db(), c::kDomainQuests, a, &other, error));
		TEST_ASSERT_MSG(error.find("names quest qeynos/Quest_B") != std::string::npos, error.c_str());
		const std::string junk = "{\"format\": 1";
		TEST_ASSERT(!c::RestoreRow(store.Db(), c::kDomainQuests, a, &junk, error));
		TEST_ASSERT_MSG(error.find("not a quest document") != std::string::npos, error.c_str());
		TEST_ASSERT_EQUALS(QuestDrafts().at(a), QuestJson(a, "A two", 13305));
	}

	// A rollback whose old quest is invalid now (it gives an item deleted since) is refused with the reason; no draft,
	// journal row, version, history or published row changes.
	void QuestRollbackRefusedTest()
	{
		namespace c = hs::content;
		HistoryStore store;
		Stock(store);
		TEST_ASSERT(QuestDomain(&store.journal));
		const std::string t = "qeynos/Captain_Test", o = "qeynos/Other";
		QuestDrafts()[t] = QuestJson(t, "Gnoll fangs", 5000);
		QuestDrafts()[o] = QuestJson(o, "Other one");
		TEST_ASSERT(c::RunApply(store, Input(Kind::Boot)).ok);
		QuestDrafts()[t] = QuestJson(t, "Gnoll fangs", 10070);
		QuestDrafts()[o] = QuestJson(o, "Other two");
		auto two = c::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT_MSG(two.ok && two.changed, two.message.c_str());

		MissingItems().insert(5000); // item 5000 deleted since version 1
		const auto drafts    = QuestDrafts();
		const auto published = QuestPublished();
		const auto journal   = store.journal;
		const auto history   = store.history.size();
		const auto versions  = store.versions.size();
		auto       undo      = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT(!undo.ok);
		TEST_ASSERT_MSG(undo.error.find("item 5000 does not exist") != std::string::npos, undo.error.c_str());
		TEST_ASSERT_MSG(undo.error.find(t) != std::string::npos, undo.error.c_str());
		TEST_ASSERT(QuestStore::Writes() > 0); // it did write the drafts back, in its transaction
		TEST_ASSERT(QuestDrafts() == drafts);  // other quest too: all or nothing
		TEST_ASSERT_EQUALS(QuestPublished().size(), published.size());
		for (const auto& [name, p] : published) {
			TEST_ASSERT(QuestPublished().at(name).body == p.body && QuestPublished().at(name).version == p.version);
		}
		TEST_ASSERT_EQUALS(store.journal.version, journal.version);
		TEST_ASSERT(store.journal.rows.at({c::kDomainQuests, t}).hash == journal.rows.at({c::kDomainQuests, t}).hash);
		TEST_ASSERT_EQUALS(store.history.size(), history);
		TEST_ASSERT_EQUALS(store.versions.size(), versions);

		// with the item back the same undo goes through
		MissingItems().clear();
		auto again = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT_MSG(again.ok && again.changed, again.message.c_str());
		TEST_ASSERT_EQUALS(QuestDrafts().at(t), QuestJson(t, "Gnoll fangs", 5000));
		TEST_ASSERT(QuestLive(store, t) && QuestLive(store, o) && BodySays(o, "Other one"));
	}

	// A selective apply of one quest keeps the other edited quest at its applied JSON (the keep hook): the published
	// row and the history stay that JSON, the edit stays unapplied in the drafts, and an undo after it is refused.
	void QuestSelectiveTest()
	{
		namespace c = hs::content;
		HistoryStore store;
		Stock(store);
		TEST_ASSERT(QuestDomain(&store.journal));
		const std::string a = "qeynos/Quest_A", b = "qeynos/Quest_B";
		QuestDrafts()[a] = QuestJson(a, "A one");
		QuestDrafts()[b] = QuestJson(b, "B one");
		TEST_ASSERT(c::RunApply(store, Input(Kind::Boot)).ok);
		QuestDrafts()[a] = QuestJson(a, "A two");
		QuestDrafts()[b] = QuestJson(b, "B half done");

		auto        in = Input(Kind::Apply);
		std::string note, error;
		TEST_ASSERT(c::ParseSelection("quest:qeynos/Quest_A mine", in.only, note, error));
		auto one = c::RunApply(store, in);
		TEST_ASSERT_MSG(one.ok && one.changed, one.message.c_str());
		TEST_ASSERT_EQUALS(one.held, static_cast<size_t>(1));
		TEST_ASSERT(BodySays(a, "A two") && BodySays(b, "B one") && !BodySays(b, "half done"));
		TEST_ASSERT_EQUALS(store.journal.rows.at({c::kDomainQuests, b}).version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(QuestDrafts().at(b), QuestJson(b, "B half done"));
		TEST_ASSERT_EQUALS(store.HistoryOf(c::kDomainQuests, b), static_cast<size_t>(1));

		auto undo = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT(!undo.ok);
		TEST_ASSERT_MSG(undo.error.find("quest qeynos/Quest_B") != std::string::npos, undo.error.c_str());

		QuestDrafts()[b] = QuestJson(b, "B one"); // reverted: the undo goes through, b untouched
		auto back        = c::RunApply(store, Input(Kind::Undo));
		TEST_ASSERT_MSG(back.ok && back.changed, back.message.c_str());
		TEST_ASSERT(BodySays(a, "A one") && BodySays(b, "B one"));
		TEST_ASSERT_EQUALS(back.restored_rows, static_cast<size_t>(1));
	}
};
