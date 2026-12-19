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
#include "common/quest_data_edit.h"

#include "common/content_feed.h"
#include "common/dbcore.h"
#include "common/json/json.h"
#include "common/quest_data_store.h"

#include "fmt/format.h"

#include <mutex>

namespace hs::quests::data {

namespace cc = hs::content::changes;

namespace {

constexpr const char* kLockSql = "SELECT GET_LOCK('hs_content_publish', 10)";

class SqlEditStore final : public EditStore {
public:
	explicit SqlEditStore(DBcore& db) : m_db(db) {}

	bool Lock(std::string& error) override
	{
		auto r = m_db.QueryDatabase(std::string(kLockSql), false);
		if (!r.Success() || r.RowCount() == 0 || !r.begin()[0] || std::string(r.begin()[0]) != "1") {
			error = "content is being published (lock hs_content_publish is held): try again";
			return false;
		}
		return true;
	}

	void Unlock() override { m_db.QueryDatabase(std::string("SELECT RELEASE_LOCK('hs_content_publish')"), false); }

	bool Begin(std::string& error) override
	{
		if (!m_db.TransactionBeginStrict().Success()) {
			error = "the transaction could not start";
			return false;
		}
		// GET_LOCK belongs to the session that took it: a reconnect between it and START TRANSACTION would lose it
		auto held = m_db.QueryDatabase(std::string("SELECT IS_USED_LOCK('hs_content_publish') = CONNECTION_ID()"), false);
		if (!held.Success() || held.RowCount() == 0 || !held.begin()[0] || std::string(held.begin()[0]) != "1") {
			m_db.TransactionRollbackStrict();
			error = "the connection was lost after taking lock hs_content_publish: try again";
			return false;
		}
		return true;
	}

	bool Commit(std::string& error) override
	{
		if (m_db.TransactionStrictFailed()) {
			error = "a statement in the transaction failed";
			return false;
		}
		auto r = m_db.TransactionCommitStrict();
		if (!r.Success()) {
			error = "the commit failed: " + r.ErrorMessage();
			return false;
		}
		return true;
	}

	void Rollback() override { m_db.TransactionRollbackStrict(); }

	bool GetDraft(const std::string& name, bool for_update, std::string& json, bool& found, std::string& error) override
	{
		std::string broken;
		if (!data::GetDraft(m_db, name, json, found, error, for_update, &broken)) {
			return false;
		}
		if (!broken.empty()) {
			json = BrokenDocument(name, broken);
		}
		return true;
	}

	bool WriteDraft(const std::string& canonical, const std::string& by, std::string& error) override
	{
		return data::WriteDraft(m_db, std::string_view(canonical), by, error);
	}

	bool DeleteDraft(const std::string& name, bool& existed, std::string& error) override
	{
		return data::DeleteDraft(m_db, name, error, &existed);
	}

	bool WriteAudit(const hs::audit::Entry& entry, std::string& error) override
	{
		return hs::audit::Write(m_db, entry, &error);
	}

private:
	DBcore& m_db;
};

std::mutex       g_factory_mutex;
EditStoreFactory g_factory;

std::unique_ptr<EditStore> StoreFor(DBcore& db)
{
	EditStoreFactory f;
	{
		std::lock_guard<std::mutex> lock(g_factory_mutex);
		f = g_factory;
	}
	return f ? f(db) : MakeSqlEditStore(db);
}

std::string Cut64(const std::string& s) { return s.size() > 64 ? s.substr(0, 64) : s; }

// The quest a document row's key names.
bool KeyName(const cc::RowValues& key, std::string& name, std::string& error)
{
	const auto it = key.find("name");
	if (it == key.end() || !it->second || it->second->empty()) {
		error = "an hs_quest key is {\"name\": \"...\"}";
		return false;
	}
	name = *it->second;
	if (!ValidName(name)) {
		error = fmt::format("'{}' is not a quest name", name);
		return false;
	}
	return true;
}

// A document for the quest `name`, canonical. False with `error` when it is not a quest document or names another.
bool CanonicalFor(const std::string& name, const std::string& given, std::string& canonical, std::string& error)
{
	Quest q;
	if (!Parse(given, q, error)) {
		return false;
	}
	if (q.name != name) {
		error = fmt::format("the document is quest '{}', the row's key '{}'", q.name, name);
		return false;
	}
	canonical = Canonical(q);
	return true;
}

} // namespace

std::string BaseHash(std::string_view canonical)
{
	return cc::HexOf(cc::CanonicalHash(canonical));
}

std::string BrokenDocument(const std::string& name, const std::string& why)
{
	Json::Value v(Json::objectValue);
	v["broken"] = why;
	v["name"]   = name;
	Json::StreamWriterBuilder w;
	w["indentation"] = "";
	return Json::writeString(w, v); // jsoncpp writes an object's keys sorted: the same rows give the same bytes
}

bool ParseBase(std::string_view text, Base& out, std::string& error)
{
	out = {};
	if (text == "new") {
		out.is_new = true;
		return true;
	}
	if (text.size() != 64 || text.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos) {
		error = "the base is \"new\" (a quest that does not exist yet) or the 64 hex digits quest-data:get printed";
		return false;
	}
	out.hash.reserve(64);
	for (char c : text) {
		out.hash += (c >= 'A' && c <= 'F') ? static_cast<char>(c - 'A' + 'a') : c;
	}
	return true;
}

const char* EditStatusName(EditStatus s)
{
	switch (s) {
	case EditStatus::Written: return "written";
	case EditStatus::Unchanged: return "unchanged";
	case EditStatus::Conflict: return "conflict";
	case EditStatus::Invalid: return "invalid";
	case EditStatus::Failed: return "failed";
	}
	return "failed";
}

EditResult PlanEdit(const EditRequest& req, const std::optional<std::string>& current)
{
	EditResult r;
	r.before = current;
	std::string canonical;
	if (req.kind == EditKind::Put) {
		Quest       q;
		std::string error;
		if (!Parse(req.document, q, error)) {
			r.status  = EditStatus::Invalid;
			r.message = "not a quest document: " + error;
			return r;
		}
		r.name    = q.name;
		canonical = Canonical(q);
	}
	else {
		r.name = req.name;
		if (!ValidName(r.name)) {
			r.status  = EditStatus::Invalid;
			r.message = fmt::format("'{}' is not a quest name", r.name);
			return r;
		}
		if (req.base.is_new) {
			r.status  = EditStatus::Invalid;
			r.message = fmt::format("quest {}: a delete is based on the base_hash quest-data:get printed, not \"new\"", r.name);
			return r;
		}
	}

	if (req.base.is_new) {
		if (current) {
			r.status  = EditStatus::Conflict;
			r.message = fmt::format("quest {} already exists: base the put on its base_hash (quest-data:get)", r.name);
			return r;
		}
	}
	else if (!current) {
		r.status  = EditStatus::Conflict;
		r.message = fmt::format("quest {} does not exist (removed since it was read?): nothing written", r.name);
		return r;
	}
	else if (BaseHash(*current) != req.base.hash) {
		r.status  = EditStatus::Conflict;
		r.message = fmt::format("quest {} changed since it was read (base_hash differs): nothing written", r.name);
		return r;
	}

	if (req.kind == EditKind::Delete) {
		r.status  = EditStatus::Written;
		r.message = fmt::format("quest {} removed", r.name);
		return r;
	}
	r.after      = canonical;
	r.after_hash = BaseHash(canonical);
	if (current && *current == canonical) {
		r.status  = EditStatus::Unchanged;
		r.message = fmt::format("quest {} unchanged", r.name);
		return r;
	}
	r.created = !current;
	r.status  = EditStatus::Written;
	r.message = fmt::format("quest {} {}", r.name, r.created ? "added" : "updated");
	return r;
}

hs::audit::Entry AuditEntryOf(const EditRequest& req, const EditResult& result)
{
	hs::audit::Entry e;
	e.source      = req.source;
	e.admin_name  = Cut64(req.by);
	e.action      = req.kind == EditKind::Put ? "quest_data.put" : "quest_data.delete";
	e.result      = "ok";
	e.target_type = kQuestTable;
	e.target_key  = result.name;
	e.before      = result.before;
	e.after       = result.after;
	e.message     = result.message + " (a draft: live after #content apply or a publish)";
	return e;
}

hs::audit::Entry ImportAuditEntry(
	const std::string& name, const std::optional<std::string>& before, const std::optional<std::string>& after,
	const std::string& by, const std::string& message
)
{
	hs::audit::Entry e;
	e.source      = "cli-local";
	e.admin_name  = Cut64(by);
	e.action      = "quest_data.import";
	e.result      = "ok";
	e.target_type = kQuestTable;
	std::string key; // a quest name is [A-Za-z0-9_#./-]; escaped all the same
	for (char c : name) {
		if (c == '"' || c == '\\') {
			key += '\\';
		}
		key += c;
	}
	e.target_key = "{\"name\":\"" + key + "\"}"; // the change sets' key of an hs_quest row
	e.before      = before;
	e.after       = after;
	e.message     = message;
	return e;
}

std::unique_ptr<EditStore> MakeSqlEditStore(DBcore& db)
{
	return std::make_unique<SqlEditStore>(db);
}

void SetEditStoreFactory(EditStoreFactory factory)
{
	std::lock_guard<std::mutex> lock(g_factory_mutex);
	g_factory = std::move(factory);
}

EditResult Edit(EditStore& store, const EditRequest& req)
{
	// a document that is no quest is refused before the lock
	auto pre = PlanEdit(req, std::nullopt);
	if (pre.status == EditStatus::Invalid) {
		return pre;
	}
	const std::string name = pre.name;

	EditResult failed;
	failed.name   = name;
	failed.status = EditStatus::Failed;
	std::string error;
	if (!store.Lock(error)) {
		failed.message = error;
		return failed;
	}
	struct Unlock {
		EditStore& s;
		~Unlock() { s.Unlock(); }
	} unlock{store};

	if (!store.Begin(error)) {
		failed.message = error;
		return failed;
	}
	auto fail = [&](const std::string& why) {
		store.Rollback();
		failed.message = fmt::format("quest {}: {}; nothing written", name, why);
		return failed;
	};

	std::string json;
	bool        found = false;
	if (!store.GetDraft(name, true, json, found, error)) {
		return fail("the draft could not be read: " + error);
	}
	auto r = PlanEdit(req, found ? std::optional<std::string>(json) : std::nullopt);
	if (r.status != EditStatus::Written) {
		store.Rollback();
		return r;
	}

	if (req.kind == EditKind::Put) {
		if (!store.WriteDraft(*r.after, req.by, error)) {
			return fail("the draft could not be written: " + error);
		}
		// what the tables hold now must read back as the document (the store's round trip)
		std::string back;
		bool        back_found = false;
		if (!store.GetDraft(name, true, back, back_found, error)) {
			return fail("the draft could not be read back: " + error);
		}
		if (!back_found || back != *r.after) {
			return fail("the draft read back differs from the document");
		}
	}
	else {
		bool existed = false;
		if (!store.DeleteDraft(name, existed, error)) {
			return fail("the draft could not be removed: " + error);
		}
		if (!existed) {
			return fail("the draft was gone when it was removed");
		}
	}
	if (!store.WriteAudit(AuditEntryOf(req, r), error)) {
		return fail("the audit row could not be written: " + error);
	}
	if (!store.Commit(error)) {
		store.Rollback();
		failed.message = fmt::format("quest {}: {}; nothing written", name, error);
		return failed;
	}
	return r;
}

EditResult Edit(DBcore& db, const EditRequest& req)
{
	auto store = StoreFor(db);
	return Edit(*store, req);
}

// ---- hs-control's document descriptor ----

cc::TableInfo QuestTable()
{
	cc::TableInfo t;
	t.name           = kQuestTable;
	t.section        = "quests";
	t.key            = {"name"};
	t.label          = "name";
	t.order          = 100; // after the items and spells a quest names: inserted after them, deleted before them
	t.journal_domain = hs::content::kDomainQuests;

	auto hooks  = std::make_shared<cc::DocumentHooks>();
	hooks->read = [](DBcore& db, const cc::RowValues& key, bool for_update, std::optional<std::string>& doc,
		std::string& error) {
		std::string name;
		if (!KeyName(key, name, error)) {
			return false;
		}
		std::string json;
		bool        found = false;
		if (!StoreFor(db)->GetDraft(name, for_update, json, found, error)) {
			error = fmt::format("hs_quest {} could not be read: {}", name, error);
			return false;
		}
		doc = found ? std::optional<std::string>(std::move(json)) : std::nullopt;
		return true;
	};
	hooks->canonical = [](const cc::RowValues& key, const std::string& given, std::string& canonical, std::string& error) {
		std::string name;
		return KeyName(key, name, error) && CanonicalFor(name, given, canonical, error);
	};
	hooks->write = [](DBcore& db, const cc::RowValues& key, const std::string& doc, bool, std::string& error) {
		std::string name, canonical;
		if (!KeyName(key, name, error) || !CanonicalFor(name, doc, canonical, error)) {
			return false;
		}
		return StoreFor(db)->WriteDraft(canonical, "hs-control", error);
	};
	hooks->remove = [](DBcore& db, const cc::RowValues& key, std::string& error) {
		std::string name;
		if (!KeyName(key, name, error)) {
			return false;
		}
		bool existed = false;
		if (!StoreFor(db)->DeleteDraft(name, existed, error)) {
			return false;
		}
		if (!existed) {
			error = fmt::format("hs_quest {} no longer exists", name);
			return false;
		}
		return true;
	};
	t.document = std::move(hooks);
	return t;
}

bool RegisterQuestTable(std::string& error)
{
	return cc::RegisterTable(QuestTable(), error);
}

} // namespace hs::quests::data
