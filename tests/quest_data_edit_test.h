#pragma once

// The quest data editor contract (common/quest_data_edit.h, docs/server/quest-data.md section 9, slice Q9):
// base_hash, quest-data:put / quest-data:delete over an edit store held in memory (a stale hash is refused, put
// then check then get round trips, the audit row is written in the edit's transaction and a failed edit writes
// neither), and the hs_quest document descriptor of hs-control's change sets (its hooks, journal keys, write order
// beside an item row, and the review rule for a content developer's quest change set).
//
// The schema editors draw their forms from (world quest-data:schema) is pinned by tests/fixtures/quest_data/schema.json:
// a change to the kind registry shows here, and is made on purpose (the fixture updated; a change that is not
// additive also moves the schema's $id and the document format).
//
// The SQL halves (GET_LOCK, the strict transaction, the six tables, hs_audit_log) are checked live by
// utils/quests/smoke/quest_data_put.sh and utils/control/smoke/quest_data_cs.sh.

#include "common/content_changes.h"
#include "common/content_feed.h"
#include "common/dbcore.h"
#include "common/quest_data_compile.h"
#include "common/quest_data_edit.h"
#include "common/quest_data_kinds.h"
#include "common/quest_data_store.h"
#include "cppunit/cpptest.h"

#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace q9test {

// Not canonical on purpose (one line, keys out of order): a put stores the canonical form.
inline const char* kGuard =
	R"({"name": "test/Q9_Guard", "format": 1, "say": [{"actions": [{"kind": "say", "form": "say", "text": "Hail, {name}!"}],)"
	R"( "keywords": [{"text": "hail"}]}], "trade": [{"items": [{"item": 13915, "count": 2}], "actions": [{"kind": "exp", "amount": 100}]}]})";
inline const char* kGuardV2 =
	R"({"name": "test/Q9_Guard", "format": 1, "say": [{"actions": [{"kind": "say", "form": "say", "text": "Move along, {name}."}],)"
	R"( "keywords": [{"text": "hail"}]}]})";

// Drafts and audit rows held in memory, with a transaction: Begin copies, Commit keeps, Rollback drops. Outside a
// transaction (the document hooks inside a publish this test does not run) calls work on what is committed.
struct MemoryState {
	std::map<std::string, std::string>        drafts;
	std::vector<hs::audit::Entry>             audit;
	std::optional<std::map<std::string, std::string>> tx_drafts;
	std::optional<std::vector<hs::audit::Entry>>       tx_audit;
	// other content rows in the same transaction (an item a publish writes beside a quest), by key
	std::map<std::string, std::string>                 items;
	std::optional<std::map<std::string, std::string>>  tx_items;
	bool busy = false, fail_write = false, fail_delete = false, fail_audit = false, fail_commit = false;
	int  locks = 0, unlocks = 0, begins = 0, commits = 0, rollbacks = 0;
	std::vector<std::string> calls;
	std::string              last_by;

	std::map<std::string, std::string>& Drafts() { return tx_drafts ? *tx_drafts : drafts; }
	std::vector<hs::audit::Entry>&      Audit() { return tx_audit ? *tx_audit : audit; }
	std::map<std::string, std::string>& Items() { return tx_items ? *tx_items : items; }
};

class MemoryEditStore final : public hs::quests::data::EditStore {
public:
	explicit MemoryEditStore(std::shared_ptr<MemoryState> s) : m(std::move(s)) {}
	bool Lock(std::string& error) override
	{
		if (m->busy) {
			error = "content is being published (lock hs_content_publish is held): try again";
			return false;
		}
		++m->locks;
		return true;
	}
	void Unlock() override { ++m->unlocks; }
	bool Begin(std::string&) override
	{
		++m->begins;
		m->tx_drafts = m->drafts;
		m->tx_audit  = m->audit;
		m->tx_items  = m->items;
		return true;
	}
	bool Commit(std::string& error) override
	{
		if (m->fail_commit) {
			error = "the commit failed";
			return false;
		}
		++m->commits;
		m->drafts = *m->tx_drafts;
		m->audit  = *m->tx_audit;
		m->items  = *m->tx_items;
		m->tx_drafts.reset();
		m->tx_audit.reset();
		m->tx_items.reset();
		return true;
	}
	void Rollback() override
	{
		if (m->tx_drafts) {
			++m->rollbacks;
		}
		m->tx_drafts.reset();
		m->tx_audit.reset();
		m->tx_items.reset();
	}
	bool GetDraft(const std::string& name, bool for_update, std::string& json, bool& found, std::string&) override
	{
		m->calls.push_back(for_update ? "get for update" : "get");
		const auto it = m->Drafts().find(name);
		found         = it != m->Drafts().end();
		json          = found ? it->second : std::string();
		return true;
	}
	bool WriteDraft(const std::string& canonical, const std::string& by, std::string& error) override
	{
		m->calls.push_back("write");
		if (m->fail_write) {
			error = "a statement failed";
			return false;
		}
		// as the tables do: the rows of the canonical document, read back canonical
		std::string out;
		if (!hs::quests::data::Canonicalize(canonical, out, error)) {
			return false;
		}
		hs::quests::data::Quest q;
		hs::quests::data::Parse(out, q, error);
		m->Drafts()[q.name] = out;
		m->last_by          = by;
		return true;
	}
	bool DeleteDraft(const std::string& name, bool& existed, std::string& error) override
	{
		m->calls.push_back("delete");
		if (m->fail_delete) {
			error = "a statement failed";
			return false;
		}
		existed = m->Drafts().erase(name) > 0;
		return true;
	}
	bool WriteAudit(const hs::audit::Entry& entry, std::string& error) override
	{
		if (m->fail_audit) {
			error = "hs_audit_log refused the row";
			return false;
		}
		m->Audit().push_back(entry);
		return true;
	}

private:
	std::shared_ptr<MemoryState> m;
};

inline std::string CanonicalOf(const char* doc)
{
	std::string out, error;
	hs::quests::data::Canonicalize(doc, out, error);
	return out;
}

inline hs::quests::data::EditRequest Put(const std::string& doc, const std::string& base)
{
	hs::quests::data::EditRequest r;
	r.kind     = hs::quests::data::EditKind::Put;
	r.document = doc;
	std::string error;
	hs::quests::data::ParseBase(base, r.base, error);
	r.by = "quest-data:put (tester)";
	return r;
}

inline hs::quests::data::EditRequest Delete(const std::string& name, const std::string& base)
{
	hs::quests::data::EditRequest r;
	r.kind = hs::quests::data::EditKind::Delete;
	r.name = name;
	std::string error;
	hs::quests::data::ParseBase(base, r.base, error);
	r.by = "quest-data:delete (tester)";
	return r;
}

} // namespace q9test

class QuestDataEditTest : public Test::Suite {
public:
	QuestDataEditTest()
	{
		TEST_ADD(QuestDataEditTest::BaseHashTest);
		TEST_ADD(QuestDataEditTest::PlanTest);
		TEST_ADD(QuestDataEditTest::StaleHashRefusedTest);
		TEST_ADD(QuestDataEditTest::RoundTripTest);
		TEST_ADD(QuestDataEditTest::AuditInTransactionTest);
		TEST_ADD(QuestDataEditTest::DeleteTest);
		TEST_ADD(QuestDataEditTest::ImportAuditTest);
		TEST_ADD(QuestDataEditTest::DescriptorTest);
		TEST_ADD(QuestDataEditTest::ChangeSetTest);
		TEST_ADD(QuestDataEditTest::PublishAllOrNothingTest);
		TEST_ADD(QuestDataEditTest::BrokenDraftTest);
		TEST_ADD(QuestDataEditTest::ReviewRuleTest);
		TEST_ADD(QuestDataEditTest::SchemaStableTest);
	}

private:
	void BaseHashTest()
	{
		namespace qd = hs::quests::data;
		// SHA-256 in lower-case hex, the hash management.md's change set rows use
		TEST_ASSERT_EQUALS(qd::BaseHash("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
		TEST_ASSERT_EQUALS(qd::BaseHash("abc"), hs::content::changes::HexOf(hs::content::changes::CanonicalHash("abc")));

		qd::Base    b;
		std::string e;
		TEST_ASSERT(qd::ParseBase("new", b, e) && b.is_new && b.hash.empty());
		TEST_ASSERT(qd::ParseBase("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD", b, e) && !b.is_new);
		TEST_ASSERT_EQUALS(b.hash, qd::BaseHash("abc"));
		TEST_ASSERT(!qd::ParseBase("", b, e));
		TEST_ASSERT(!qd::ParseBase("New", b, e));
		TEST_ASSERT(!qd::ParseBase("ba7816bf", b, e));
		TEST_ASSERT(!qd::ParseBase(std::string(64, 'g'), b, e));
	}

	void PlanTest()
	{
		namespace qd = hs::quests::data;
		using q9test::Put;
		const auto v1 = q9test::CanonicalOf(q9test::kGuard);
		const auto v2 = q9test::CanonicalOf(q9test::kGuardV2);
		TEST_ASSERT(!v1.empty() && !v2.empty() && v1 != v2);

		// a new quest
		auto r = qd::PlanEdit(Put(q9test::kGuard, "new"), std::nullopt);
		TEST_ASSERT(r.status == qd::EditStatus::Written && r.created && r.name == "test/Q9_Guard");
		TEST_ASSERT(r.after == std::optional<std::string>(v1) && r.after_hash == qd::BaseHash(v1) && !r.before);
		// "new" for a quest that exists
		r = qd::PlanEdit(Put(q9test::kGuard, "new"), v1);
		TEST_ASSERT(r.status == qd::EditStatus::Conflict);
		// an update based on the draft as read
		r = qd::PlanEdit(Put(q9test::kGuardV2, qd::BaseHash(v1)), v1);
		TEST_ASSERT(r.status == qd::EditStatus::Written && !r.created);
		TEST_ASSERT(r.before == std::optional<std::string>(v1) && r.after == std::optional<std::string>(v2));
		// based on another version
		r = qd::PlanEdit(Put(q9test::kGuardV2, qd::BaseHash(v2)), v1);
		TEST_ASSERT(r.status == qd::EditStatus::Conflict);
		// based on a quest removed since
		r = qd::PlanEdit(Put(q9test::kGuardV2, qd::BaseHash(v1)), std::nullopt);
		TEST_ASSERT(r.status == qd::EditStatus::Conflict);
		// the same document again (another layout): nothing to write
		r = qd::PlanEdit(Put(v1, qd::BaseHash(v1)), v1);
		TEST_ASSERT(r.status == qd::EditStatus::Unchanged && r.after_hash == qd::BaseHash(v1));
		// not a quest document: refused whatever the base
		TEST_ASSERT(qd::PlanEdit(Put("{\"format\": 1}", "new"), std::nullopt).status == qd::EditStatus::Invalid);
		TEST_ASSERT(qd::PlanEdit(Put("{\"format\": 1, \"name\": \"../x\"}", "new"), std::nullopt).status == qd::EditStatus::Invalid);
		TEST_ASSERT(qd::PlanEdit(Put("{\"format\": 1, \"name\": \"a\", \"bogus\": 1}", "new"), std::nullopt).status == qd::EditStatus::Invalid);
		TEST_ASSERT(qd::PlanEdit(Put("not json", "new"), std::nullopt).status == qd::EditStatus::Invalid);
	}

	void StaleHashRefusedTest()
	{
		namespace qd = hs::quests::data;
		auto st   = std::make_shared<q9test::MemoryState>();
		const auto v1 = q9test::CanonicalOf(q9test::kGuard);
		st->drafts["test/Q9_Guard"] = v1;
		q9test::MemoryEditStore store(st);

		// another editor changed it since this one read it
		const auto stale = qd::BaseHash(q9test::CanonicalOf(q9test::kGuardV2));
		auto       r     = qd::Edit(store, q9test::Put(q9test::kGuardV2, stale));
		TEST_ASSERT(r.status == qd::EditStatus::Conflict);
		TEST_ASSERT(st->drafts.at("test/Q9_Guard") == v1 && st->audit.empty());
		TEST_ASSERT(st->commits == 0 && st->rollbacks == 1 && st->locks == 1 && st->unlocks == 1);
		// read under the lock, for update, and nothing written
		TEST_ASSERT(st->calls == std::vector<std::string>({"get for update"}));

		// "new" for a quest that exists
		r = qd::Edit(store, q9test::Put(q9test::kGuardV2, "new"));
		TEST_ASSERT(r.status == qd::EditStatus::Conflict && st->drafts.at("test/Q9_Guard") == v1 && st->audit.empty());

		// the publish lock held: nothing read, nothing written
		st->busy = true;
		r        = qd::Edit(store, q9test::Put(q9test::kGuardV2, qd::BaseHash(v1)));
		TEST_ASSERT(r.status == qd::EditStatus::Failed && r.message.find("being published") != std::string::npos);
		TEST_ASSERT(st->drafts.at("test/Q9_Guard") == v1 && st->audit.empty());
		st->busy = false;

		// a document that is no quest is refused before the lock
		const int locks = st->locks;
		r               = qd::Edit(store, q9test::Put("{\"format\": 2, \"name\": \"test/Q9_Guard\"}", qd::BaseHash(v1)));
		TEST_ASSERT(r.status == qd::EditStatus::Invalid && st->locks == locks);
	}

	void RoundTripTest()
	{
		namespace qd = hs::quests::data;
		auto st = std::make_shared<q9test::MemoryState>();
		q9test::MemoryEditStore store(st);

		// put (a new quest, not in canonical layout) ...
		auto r = qd::Edit(store, q9test::Put(q9test::kGuard, "new"));
		TEST_ASSERT(r.status == qd::EditStatus::Written && r.created);
		TEST_ASSERT(st->commits == 1 && st->unlocks == 1);
		TEST_ASSERT_EQUALS(st->last_by, std::string("quest-data:put (tester)"));
		// ... then check: the stored draft compiles ...
		const auto stored = st->drafts.at("test/Q9_Guard");
		TEST_ASSERT_EQUALS(stored, q9test::CanonicalOf(q9test::kGuard));
		const auto compiled = qd::Compile(stored);
		TEST_ASSERT(compiled.ok() && compiled.has_say && compiled.has_trade);
		// ... then get: the canonical JSON and its base_hash, which the put printed
		TEST_ASSERT_EQUALS(r.after_hash, qd::BaseHash(stored));
		// the canonical form puts back as itself
		std::string again, e;
		TEST_ASSERT(qd::Canonicalize(stored, again, e) && again == stored);

		// the next edit is based on that hash
		r = qd::Edit(store, q9test::Put(q9test::kGuardV2, r.after_hash));
		TEST_ASSERT(r.status == qd::EditStatus::Written && !r.created);
		TEST_ASSERT_EQUALS(st->drafts.at("test/Q9_Guard"), q9test::CanonicalOf(q9test::kGuardV2));
		// the same document once more: unchanged, no write, no audit row
		const auto audits = st->audit.size();
		r = qd::Edit(store, q9test::Put(q9test::kGuardV2, r.after_hash));
		TEST_ASSERT(r.status == qd::EditStatus::Unchanged && st->audit.size() == audits && st->commits == 2);
	}

	void AuditInTransactionTest()
	{
		namespace qd = hs::quests::data;
		auto st = std::make_shared<q9test::MemoryState>();
		q9test::MemoryEditStore store(st);

		// one audit row per put, with before and after canonical JSON, committed with the draft
		auto r = qd::Edit(store, q9test::Put(q9test::kGuard, "new"));
		TEST_ASSERT(r.status == qd::EditStatus::Written && st->audit.size() == 1);
		const auto& a = st->audit.front();
		TEST_ASSERT_EQUALS(a.action, std::string("quest_data.put"));
		TEST_ASSERT_EQUALS(a.source, std::string("cli-local"));
		TEST_ASSERT_EQUALS(a.result, std::string("ok"));
		TEST_ASSERT_EQUALS(a.target_type, std::string("hs_quest"));
		TEST_ASSERT_EQUALS(a.target_key, std::string("test/Q9_Guard"));
		TEST_ASSERT_EQUALS(a.admin_name, std::string("quest-data:put (tester)"));
		TEST_ASSERT(!a.before && a.after == std::optional<std::string>(q9test::CanonicalOf(q9test::kGuard)));

		const auto v1 = st->drafts.at("test/Q9_Guard");
		// the audit row cannot be written: the draft is not written either
		st->fail_audit = true;
		r = qd::Edit(store, q9test::Put(q9test::kGuardV2, qd::BaseHash(v1)));
		TEST_ASSERT(r.status == qd::EditStatus::Failed && r.message.find("audit") != std::string::npos);
		TEST_ASSERT(st->drafts.at("test/Q9_Guard") == v1 && st->audit.size() == 1 && st->unlocks == st->locks);
		st->fail_audit = false;
		// the draft cannot be written: no audit row
		st->fail_write = true;
		r = qd::Edit(store, q9test::Put(q9test::kGuardV2, qd::BaseHash(v1)));
		TEST_ASSERT(r.status == qd::EditStatus::Failed && st->drafts.at("test/Q9_Guard") == v1 && st->audit.size() == 1);
		st->fail_write = false;
		// the commit fails: neither
		st->fail_commit = true;
		r = qd::Edit(store, q9test::Put(q9test::kGuardV2, qd::BaseHash(v1)));
		TEST_ASSERT(r.status == qd::EditStatus::Failed && st->drafts.at("test/Q9_Guard") == v1 && st->audit.size() == 1);
		st->fail_commit = false;

		// then it goes through: the second row holds before and after
		r = qd::Edit(store, q9test::Put(q9test::kGuardV2, qd::BaseHash(v1)));
		TEST_ASSERT(r.status == qd::EditStatus::Written && st->audit.size() == 2);
		TEST_ASSERT(st->audit[1].before == std::optional<std::string>(v1));
		TEST_ASSERT(st->audit[1].after == std::optional<std::string>(q9test::CanonicalOf(q9test::kGuardV2)));
		TEST_ASSERT(st->locks == st->unlocks && !st->tx_drafts);
	}

	void DeleteTest()
	{
		namespace qd = hs::quests::data;
		auto st = std::make_shared<q9test::MemoryState>();
		q9test::MemoryEditStore store(st);
		const auto v1 = q9test::CanonicalOf(q9test::kGuard);
		st->drafts["test/Q9_Guard"] = v1;

		// a stale base, "new", a name that is no quest name, a quest that does not exist
		auto r = qd::Edit(store, q9test::Delete("test/Q9_Guard", qd::BaseHash("other")));
		TEST_ASSERT(r.status == qd::EditStatus::Conflict && st->drafts.count("test/Q9_Guard") && st->audit.empty());
		TEST_ASSERT(qd::Edit(store, q9test::Delete("test/Q9_Guard", "new")).status == qd::EditStatus::Invalid);
		TEST_ASSERT(qd::Edit(store, q9test::Delete("../x", qd::BaseHash(v1))).status == qd::EditStatus::Invalid);
		TEST_ASSERT(qd::Edit(store, q9test::Delete("test/Nobody", qd::BaseHash(v1))).status == qd::EditStatus::Conflict);
		// a failed audit row keeps the draft
		st->fail_audit = true;
		TEST_ASSERT(qd::Edit(store, q9test::Delete("test/Q9_Guard", qd::BaseHash(v1))).status == qd::EditStatus::Failed);
		TEST_ASSERT(st->drafts.count("test/Q9_Guard") && st->audit.empty());
		st->fail_audit = false;

		r = qd::Edit(store, q9test::Delete("test/Q9_Guard", qd::BaseHash(v1)));
		TEST_ASSERT(r.status == qd::EditStatus::Written && !st->drafts.count("test/Q9_Guard"));
		TEST_ASSERT(st->audit.size() == 1 && st->audit[0].action == "quest_data.delete");
		TEST_ASSERT(st->audit[0].before == std::optional<std::string>(v1) && !st->audit[0].after);
		TEST_ASSERT(r.after_hash.empty());
	}

	void ImportAuditTest()
	{
		namespace qd = hs::quests::data;
		const auto e = qd::ImportAuditEntry("test/Q9_Guard", std::nullopt, std::string("{}"), "quests:import (tester)", "added");
		TEST_ASSERT_EQUALS(e.action, std::string("quest_data.import"));
		TEST_ASSERT_EQUALS(e.source, std::string("cli-local"));
		TEST_ASSERT_EQUALS(e.target_type, std::string("hs_quest"));
		TEST_ASSERT_EQUALS(e.target_key, std::string("{\"name\":\"test/Q9_Guard\"}"));
		TEST_ASSERT(!e.before && e.after == std::optional<std::string>("{}"));
		const auto long_by = qd::ImportAuditEntry("a", std::nullopt, std::nullopt, std::string(100, 'x'), "");
		TEST_ASSERT_EQUALS(long_by.admin_name.size(), size_t(64));
	}

	void DescriptorTest()
	{
		namespace qd = hs::quests::data;
		namespace cc = hs::content::changes;
		auto st = std::make_shared<q9test::MemoryState>();
		qd::SetEditStoreFactory([st](DBcore&) { return std::make_unique<q9test::MemoryEditStore>(st); });
		struct Reset {
			~Reset() { hs::quests::data::SetEditStoreFactory(nullptr); }
		} reset;

		std::string e;
		if (!cc::FindTable("hs_quest")) {
			TEST_ASSERT(qd::RegisterQuestTable(e));
		}
		TEST_ASSERT(!qd::RegisterQuestTable(e)); // once
		const auto* t = cc::FindTable("hs_quest");
		TEST_ASSERT(t && t->IsDocument() && t->live == cc::Live::Document && t->loaded && t->editable);
		TEST_ASSERT(t->key == std::vector<std::string>({"name"}) && t->section == "quests" && !t->scripts);
		TEST_ASSERT(t->journal_domain == hs::content::kDomainQuests);
		TEST_ASSERT(t->columns == std::vector<std::string>({"document", "name"}));

		// canonical: a quest document named as its key, in canonical form
		const cc::RowValues key{{"name", std::string("test/Q9_Guard")}};
		std::string         canonical;
		TEST_ASSERT(t->document->canonical(key, q9test::kGuard, canonical, e));
		TEST_ASSERT_EQUALS(canonical, q9test::CanonicalOf(q9test::kGuard));
		TEST_ASSERT(!t->document->canonical({{"name", std::string("test/Other")}}, q9test::kGuard, canonical, e));
		TEST_ASSERT(e.find("test/Other") != std::string::npos);
		TEST_ASSERT(!t->document->canonical(key, "{\"format\": 1}", canonical, e));
		TEST_ASSERT(!t->document->canonical({{"name", std::string("../x")}}, q9test::kGuard, canonical, e));
		TEST_ASSERT(!t->document->canonical({{"name", std::nullopt}}, q9test::kGuard, canonical, e));

		// read: the draft, with FOR UPDATE when the publish asks; its hash is the base_hash quest-data:get prints
		DBcore db; // the memory store never touches it
		bool   ok = false;
		auto   cur = cc::ReadCurrent(db, *t, key, true, ok, e);
		TEST_ASSERT(ok && !cur.row);
		st->drafts["test/Q9_Guard"] = canonical;
		cur = cc::ReadCurrent(db, *t, key, true, ok, e);
		TEST_ASSERT(ok && cur.canonical == std::optional<std::string>(canonical));
		TEST_ASSERT(cur.hash && cc::HexOf(*cur.hash) == qd::BaseHash(canonical));
		TEST_ASSERT(st->calls.back() == "get for update");

		// write and remove through the hooks; updated_by is hs-control's
		cc::RowChange c;
		c.table     = "hs_quest";
		c.key       = cc::KeyJson(key);
		c.op        = cc::Op::Update;
		c.base_hash = cur.hash;
		c.base_row  = canonical;
		c.new_row   = q9test::CanonicalOf(q9test::kGuardV2);
		TEST_ASSERT(cc::WriteChange(db, *t, c, {}, e));
		TEST_ASSERT(st->drafts.at("test/Q9_Guard") == *c.new_row && st->last_by == "hs-control");
		// a document for another quest under this key is refused at the write too
		c.new_row = std::string(q9test::kGuard).replace(std::string(q9test::kGuard).find("Q9_Guard"), 8, "Q9_Other");
		TEST_ASSERT(!cc::WriteChange(db, *t, c, {}, e));
		c.op      = cc::Op::Delete;
		c.new_row = std::nullopt;
		TEST_ASSERT(cc::WriteChange(db, *t, c, {}, e) && !st->drafts.count("test/Q9_Guard"));
		// removing what is gone is an error (the publish checked it existed under its lock)
		TEST_ASSERT(!cc::WriteChange(db, *t, c, {}, e));
	}

	void ChangeSetTest()
	{
		namespace qd = hs::quests::data;
		namespace cc = hs::content::changes;
		std::string e;
		if (!cc::FindTable("hs_quest")) {
			TEST_ASSERT(qd::RegisterQuestTable(e));
		}
		// a change set holding a new item and a quest that rewards it
		cc::RowChange quest;
		quest.table   = "hs_quest";
		quest.key     = "{\"name\":\"test/Q9_Guard\"}";
		quest.op      = cc::Op::Insert;
		quest.new_row = q9test::CanonicalOf(q9test::kGuard);
		quest.seq     = 1;
		cc::RowChange item;
		item.table   = "items";
		item.key     = "{\"id\":\"990001\"}";
		item.op      = cc::Op::Insert;
		item.new_row = "{\"id\":\"990001\"}";
		item.seq     = 2;
		// written in one transaction, the item first (a quest is inserted after what it names)
		const std::vector<cc::RowChange> rows{quest, item}; // WriteOrder points into it
		const auto order = cc::WriteOrder(rows);
		TEST_ASSERT(order.size() == 2 && order[0]->table == "items" && order[1]->table == "hs_quest");
		// deleted before it
		quest.op = cc::Op::Delete;
		item.op  = cc::Op::Delete;
		const std::vector<cc::RowChange> dels{item, quest};
		const auto del = cc::WriteOrder(dels);
		TEST_ASSERT(del.size() == 2 && del[0]->table == "hs_quest" && del[1]->table == "items");
		quest.op = cc::Op::Insert;
		item.op  = cc::Op::Insert;

		// the quest is the change set's own journal key (domain 22), not a direct edit
		const auto keys = cc::JournalKeysOf({quest, item});
		TEST_ASSERT(keys.count({hs::content::kDomainQuests, std::string("test/Q9_Guard")}) == 1);
		// a quest row names no column references (the compiler checks its items in the publish's RunApply) and
		// reloads nothing itself (the adopt carries domain 22 to the zones)
		TEST_ASSERT(cc::ReferencesOf({quest}).empty() && cc::OrphansOf({quest}).empty());
		const auto eff = cc::EffectsOf({quest}, false);
		TEST_ASSERT(!eff.quests && eff.npc_types.empty() && !eff.reload_mask);
		// a stale base is a conflict at publish
		cc::RowChange upd = quest;
		upd.op        = cc::Op::Update;
		upd.base_hash = cc::CanonicalHash(*quest.new_row);
		TEST_ASSERT(cc::CheckBase(upd, cc::CanonicalHash(*quest.new_row)) == cc::Conflict::None);
		TEST_ASSERT(cc::CheckBase(upd, cc::CanonicalHash(q9test::CanonicalOf(q9test::kGuardV2))) == cc::Conflict::Changed);
		TEST_ASSERT(cc::CheckBase(quest, cc::CanonicalHash(*quest.new_row)) == cc::Conflict::Exists);
	}

	// hs-control's publish (hs-control/changesets.cpp step 6) writes every row of a change set in WriteOrder inside
	// one transaction and rolls it all back when one write fails. This drives that loop over the memory store: an
	// item row (a stand-in descriptor with hooks on the same store) beside a hs_quest row, so the quest hooks are
	// seen to run inside the caller's transaction (they lock, begin and commit nothing) and a quest that fails takes
	// the item with it.
	void PublishAllOrNothingTest()
	{
		namespace qd = hs::quests::data;
		namespace cc = hs::content::changes;
		auto st = std::make_shared<q9test::MemoryState>();
		qd::SetEditStoreFactory([st](DBcore&) { return std::make_unique<q9test::MemoryEditStore>(st); });
		struct Reset {
			~Reset() { hs::quests::data::SetEditStoreFactory(nullptr); }
		} reset;
		std::string e;
		if (!cc::FindTable("hs_quest")) {
			TEST_ASSERT(qd::RegisterQuestTable(e));
		}
		const auto* quest_table = cc::FindTable("hs_quest");
		const auto* real_items  = cc::FindTable("items");
		TEST_ASSERT(quest_table && real_items);
		if (!quest_table || !real_items) {
			return;
		}
		// the items descriptor (its order, so WriteOrder puts it first) with its rows held in the memory store
		cc::TableInfo items = *real_items;
		auto          hooks = std::make_shared<cc::DocumentHooks>();
		const auto    id_of = [](const cc::RowValues& key) { return key.count("id") && key.at("id") ? *key.at("id") : std::string(); };
		hooks->read = [st, id_of](DBcore&, const cc::RowValues& key, bool, std::optional<std::string>& doc, std::string&) {
			const auto it = st->Items().find(id_of(key));
			doc = it == st->Items().end() ? std::nullopt : std::optional<std::string>(it->second);
			return true;
		};
		hooks->canonical = [](const cc::RowValues&, const std::string& given, std::string& out, std::string&) {
			out = given;
			return true;
		};
		hooks->write = [st, id_of](DBcore&, const cc::RowValues& key, const std::string& doc, bool, std::string&) {
			st->Items()[id_of(key)] = doc;
			return true;
		};
		hooks->remove = [st, id_of](DBcore&, const cc::RowValues& key, std::string& error) {
			if (!st->Items().erase(id_of(key))) {
				error = "no such item";
				return false;
			}
			return true;
		};
		items.document = hooks;

		DBcore     db; // the memory store never touches it
		bool       hooks_inside = true;
		const auto publish = [&](const std::vector<cc::RowChange>& rows, std::string& error) {
			q9test::MemoryEditStore tx(st);
			if (!tx.Begin(error)) {
				return false;
			}
			const int begins = st->begins, commits = st->commits, locks = st->locks;
			bool      ok     = true;
			for (const auto* c : cc::WriteOrder(rows)) {
				const auto* t = c->table == "items" ? &items : cc::FindTable(c->table);
				if (!t || !cc::WriteChange(db, *t, *c, {}, error)) {
					ok = false;
					break;
				}
			}
			// the hooks wrote into this transaction: they took no lock and began or committed nothing of their own
			hooks_inside = hooks_inside && st->begins == begins && st->commits == commits && st->locks == locks &&
				st->tx_drafts.has_value();
			if (!ok) {
				tx.Rollback();
				return false;
			}
			return tx.Commit(error);
		};
		const auto item_row = [](cc::Op op, const char* name) {
			cc::RowChange c;
			c.table = "items";
			c.key   = "{\"id\":\"990001\"}";
			c.op    = op;
			if (op != cc::Op::Delete) {
				c.new_row = fmt::format("{{\"id\":\"990001\",\"Name\":\"{}\"}}", name);
			}
			return c;
		};
		const auto quest_row = [](cc::Op op, std::optional<std::string> doc) {
			cc::RowChange c;
			c.table   = "hs_quest";
			c.key     = "{\"name\":\"test/Q9_Guard\"}";
			c.op      = op;
			c.new_row = std::move(doc);
			return c;
		};
		const auto v1 = q9test::CanonicalOf(q9test::kGuard);
		const auto v2 = q9test::CanonicalOf(q9test::kGuardV2);

		// a new item and a new quest: both
		TEST_ASSERT(publish({quest_row(cc::Op::Insert, v1), item_row(cc::Op::Insert, "Q9 Token")}, e));
		TEST_ASSERT(st->items.at("990001").find("Q9 Token") != std::string::npos && st->drafts.at("test/Q9_Guard") == v1);

		// an item rename and a quest whose document names another quest: neither (the quest is written last, so
		// the item had been written and is rolled back)
		auto other = std::string(q9test::kGuardV2);
		other.replace(other.find("Q9_Guard"), 8, "Q9_Other");
		TEST_ASSERT(!publish({item_row(cc::Op::Update, "Q9 Renamed"), quest_row(cc::Op::Update, other)}, e));
		TEST_ASSERT(st->items.at("990001").find("Q9 Token") != std::string::npos && st->drafts.at("test/Q9_Guard") == v1);
		TEST_ASSERT(!st->drafts.count("test/Q9_Other") && st->rollbacks == 1);

		// an item rename and a quest the database refuses to write: neither
		st->fail_write = true;
		TEST_ASSERT(!publish({item_row(cc::Op::Update, "Q9 Renamed"), quest_row(cc::Op::Update, v2)}, e));
		TEST_ASSERT(st->items.at("990001").find("Q9 Token") != std::string::npos && st->drafts.at("test/Q9_Guard") == v1);
		st->fail_write = false;

		// an item delete and the delete of a quest that is gone: the quest is removed first and fails, the item stays
		st->drafts.erase("test/Q9_Guard");
		TEST_ASSERT(!publish({item_row(cc::Op::Delete, ""), quest_row(cc::Op::Delete, std::nullopt)}, e));
		TEST_ASSERT(st->items.count("990001") == 1 && !st->drafts.count("test/Q9_Guard"));
		st->drafts["test/Q9_Guard"] = v1;

		// the rename and a good quest update: both
		TEST_ASSERT(publish({quest_row(cc::Op::Update, v2), item_row(cc::Op::Update, "Q9 Renamed")}, e));
		TEST_ASSERT(st->items.at("990001").find("Q9 Renamed") != std::string::npos && st->drafts.at("test/Q9_Guard") == v2);
		TEST_ASSERT(!st->tx_drafts && !st->tx_items);
		TEST_ASSERT_MSG(hooks_inside, "a document hook locked, began or committed on its own");
	}

	// A draft whose rows make no document (quest_data_store.h GetDraft with `broken`) reads as BrokenDocument: its
	// hash is the base that replaces or removes it, through the CLI and through a change set.
	void BrokenDraftTest()
	{
		namespace qd = hs::quests::data;
		namespace cc = hs::content::changes;
		const std::string name = "test/Q9_Guard";
		const auto        why  = std::string("hs_quest_action rule 7 seq 1: args is not a JSON object of arguments");
		const auto        bad  = qd::BrokenDocument(name, why);
		TEST_ASSERT_EQUALS(bad, std::string("{\"broken\":\"") + why + "\",\"name\":\"test/Q9_Guard\"}");
		TEST_ASSERT_EQUALS(qd::BrokenDocument(name, why), bad); // the same rows, the same base
		TEST_ASSERT(qd::BaseHash(qd::BrokenDocument(name, "another reason")) != qd::BaseHash(bad));
		std::string out, e;
		TEST_ASSERT(!qd::Canonicalize(bad, out, e)); // never a quest document: a put of it is refused, never "unchanged"

		auto st = std::make_shared<q9test::MemoryState>();
		q9test::MemoryEditStore store(st);
		const auto v1 = q9test::CanonicalOf(q9test::kGuard);

		// put: "new" and a stale hash are refused; the broken draft's hash replaces it
		st->drafts[name] = bad;
		TEST_ASSERT(qd::Edit(store, q9test::Put(q9test::kGuard, "new")).status == qd::EditStatus::Conflict);
		TEST_ASSERT(qd::Edit(store, q9test::Put(q9test::kGuard, qd::BaseHash(v1))).status == qd::EditStatus::Conflict);
		TEST_ASSERT(st->drafts.at(name) == bad && st->audit.empty());
		auto r = qd::Edit(store, q9test::Put(q9test::kGuard, qd::BaseHash(bad)));
		TEST_ASSERT(r.status == qd::EditStatus::Written && !r.created && st->drafts.at(name) == v1);
		TEST_ASSERT(st->audit.size() == 1 && st->audit[0].before == std::optional<std::string>(bad));

		// delete: on the broken draft's hash
		st->drafts[name] = bad;
		TEST_ASSERT(qd::Edit(store, q9test::Delete(name, qd::BaseHash(v1))).status == qd::EditStatus::Conflict);
		r = qd::Edit(store, q9test::Delete(name, qd::BaseHash(bad)));
		TEST_ASSERT(r.status == qd::EditStatus::Written && !st->drafts.count(name));
		TEST_ASSERT(st->audit.size() == 2 && st->audit[1].action == "quest_data.delete" && st->audit[1].before == std::optional<std::string>(bad));

		// a change set: the read hook gives the broken document, and an update based on its hash replaces it
		qd::SetEditStoreFactory([st](DBcore&) { return std::make_unique<q9test::MemoryEditStore>(st); });
		struct Reset {
			~Reset() { hs::quests::data::SetEditStoreFactory(nullptr); }
		} reset;
		if (!cc::FindTable("hs_quest")) {
			TEST_ASSERT(qd::RegisterQuestTable(e));
		}
		const auto* t = cc::FindTable("hs_quest");
		TEST_ASSERT(t != nullptr);
		if (!t) {
			return;
		}
		st->drafts[name] = bad;
		DBcore              db;
		bool                ok = false;
		const cc::RowValues key{{"name", name}};
		auto                cur = cc::ReadCurrent(db, *t, key, true, ok, e);
		TEST_ASSERT(ok && cur.hash && cc::HexOf(*cur.hash) == qd::BaseHash(bad));
		cc::RowChange c;
		c.table     = "hs_quest";
		c.key       = cc::KeyJson(key);
		c.op        = cc::Op::Update;
		c.base_hash = cur.hash;
		c.new_row   = v1;
		TEST_ASSERT(cc::CheckBase(c, cur.hash) == cc::Conflict::None);
		TEST_ASSERT(cc::WriteChange(db, *t, c, {}, e) && st->drafts.at(name) == v1);
	}

	void ReviewRuleTest()
	{
		namespace cc = hs::content::changes;
		// a quest data change set is not a scripts change set: changes.edit drafts it, no quests.edit needed
		cc::SetInfo set;
		set.state      = cc::State::Draft;
		set.created_by = 7;
		set.scripts    = false;
		cc::Who dev;
		dev.id     = 7;
		dev.edit   = true;
		dev.submit = true; // a content developer
		TEST_ASSERT(cc::Decide(cc::Action::Edit, set, dev).allowed);
		// the developer's publish is submitted for review
		auto d = cc::Decide(cc::Action::Publish, set, dev);
		TEST_ASSERT(d.allowed && d.review && d.next == cc::State::Submitted);
		// the developer cannot approve it; an admin can, and publishes it
		set.state = cc::State::Submitted;
		TEST_ASSERT(!cc::Decide(cc::Action::Approve, set, dev).allowed);
		cc::Who admin;
		admin.id      = 1;
		admin.edit    = admin.submit = admin.publish = admin.approve = admin.quests_edit = true;
		TEST_ASSERT(cc::Decide(cc::Action::Approve, set, admin).allowed);
		TEST_ASSERT(!cc::Decide(cc::Action::Publish, set, admin).allowed); // submitted: approve first
		set.state = cc::State::Approved;
		d         = cc::Decide(cc::Action::Publish, set, admin);
		TEST_ASSERT(d.allowed && !d.review && d.next == cc::State::Published);
		// an admin's own change set goes live directly
		cc::SetInfo own;
		own.created_by = 1;
		d              = cc::Decide(cc::Action::Publish, own, admin);
		TEST_ASSERT(d.allowed && !d.review && d.next == cc::State::Published);
	}

	void SchemaStableTest()
	{
#ifndef HS_TEST_FIXTURES
#define HS_TEST_FIXTURES "tests/fixtures"
#endif
		const std::string path   = std::string(HS_TEST_FIXTURES) + "/quest_data/schema.json";
		const std::string schema = hs::quests::data::kinds::SchemaJson();
		TEST_ASSERT(schema.find("\"hailstorm:quest-data/1\"") != std::string::npos);
		if (std::getenv("HS_WRITE_SCHEMA_FIXTURE")) { // regenerate on purpose: HS_WRITE_SCHEMA_FIXTURE=1 tests
			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			out << schema;
		}
		std::ifstream in(path, std::ios::binary);
		TEST_ASSERT_MSG(in.good(), "tests/fixtures/quest_data/schema.json is missing");
		std::ostringstream pinned;
		pinned << in.rdbuf();
		TEST_ASSERT_MSG(
			pinned.str() == schema,
			"quest-data:schema differs from tests/fixtures/quest_data/schema.json: the editor contract changed"
		);
	}
};
