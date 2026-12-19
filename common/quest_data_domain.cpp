#include "common/quest_data_domain.h"

#include "common/content_domains.h"
#include "common/database.h"
#include "common/database/engine_ddl.h"
#include "common/eqemu_logsys.h"
#include "common/quest_data_refs.h"
#include "common/quest_data_store.h"
#include "common/strings.h"

#include "fmt/format.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <set>

namespace hs::quests::data {

namespace c = hs::content;

namespace {

// --- the SQL store ---

std::string Col(MySQLRequestRow& row, int len_index, int value_index)
{
	const char* v = row[value_index];
	const char* n = row[len_index];
	if (!v) {
		return {};
	}
	return std::string(v, n ? Strings::ToUnsignedBigInt(n) : std::strlen(v));
}

class SqlPublishStore : public PublishStore {
public:
	explicit SqlPublishStore(Database& db) : m_db(db), m_refs(db) {}

	bool ReadDrafts(
		std::map<std::string, std::string>& drafts, std::map<std::string, std::string>& broken, std::string& error
	) override
	{
		return ReadDraftsEach(m_db, drafts, broken, error);
	}

	bool ReadPublished(PublishedMap& out, bool with_body, std::string& error) override
	{
		out.clear();
		auto r = m_db.QueryDatabase(fmt::format(
			"SELECT name, version, json_hash, hash, deleted, has_say, has_trade, hooks{} FROM {}",
			with_body ? ", LENGTH(body), body" : "",
			kPublishedTable
		));
		if (!r.Success()) {
			error = fmt::format("{} could not be read: {}", kPublishedTable, r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			Published p;
			p.version   = Strings::ToUnsignedInt(row[1] ? row[1] : "0");
			p.json_hash = Strings::ToUnsignedBigInt(row[2] ? row[2] : "0");
			p.hash      = Strings::ToUnsignedBigInt(row[3] ? row[3] : "0");
			p.deleted   = Strings::ToInt(row[4] ? row[4] : "0") != 0;
			p.has_say   = Strings::ToInt(row[5] ? row[5] : "0") != 0;
			p.has_trade = Strings::ToInt(row[6] ? row[6] : "0") != 0;
			p.hooks     = row[7] ? row[7] : "";
			if (with_body) {
				p.body = Col(row, 8, 9);
			}
			out.emplace(row[0] ? row[0] : "", std::move(p));
		}
		return true;
	}

	bool ReadJournal(ExpectedMap& out, std::string& error) override
	{
		out.clear();
		auto r = m_db.QueryDatabase(fmt::format(
			"SELECT row_key, hash FROM hs_content_feed WHERE domain = {} AND deleted = 0", c::kDomainQuests
		));
		if (!r.Success()) {
			error = fmt::format("hs_content_feed could not be read: {}", r.ErrorMessage());
			return false;
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			out[row[0] ? row[0] : ""].json_hash = Strings::ToUnsignedBigInt(row[1] ? row[1] : "0");
		}
		return true;
	}

	bool WritePublished(const std::vector<std::pair<std::string, Published>>& rows, std::string& error) override
	{
		// in statements of about 1 MiB (max_allowed_packet is 16 MiB by default; a body is at most a few KiB)
		constexpr size_t kStatementBytes = 1 << 20;
		const std::string head = fmt::format(
			"INSERT INTO {} (name, version, json_hash, hash, deleted, has_say, has_trade, hooks, body) VALUES ",
			kPublishedTable
		);
		const std::string tail =
			" ON DUPLICATE KEY UPDATE version = VALUES(version), json_hash = VALUES(json_hash), hash = VALUES(hash), "
			"deleted = VALUES(deleted), has_say = VALUES(has_say), has_trade = VALUES(has_trade), "
			"hooks = VALUES(hooks), body = VALUES(body)";

		std::string sql;
		const auto  flush = [&]() -> bool {
			if (sql.empty()) {
				return true;
			}
			auto r = m_db.QueryDatabase(head + sql + tail, false);
			sql.clear();
			if (!r.Success()) {
				error = fmt::format("{} could not be written: {}", kPublishedTable, r.ErrorMessage());
				return false;
			}
			return true;
		};
		for (const auto& [name, p] : rows) {
			if (!sql.empty()) {
				sql += ",";
			}
			sql += fmt::format(
				"('{}', {}, {}, {}, {}, {}, {}, '{}', '{}')",
				m_db.Escape(name),
				p.version,
				p.json_hash,
				p.hash,
				p.deleted ? 1 : 0,
				p.has_say ? 1 : 0,
				p.has_trade ? 1 : 0,
				m_db.Escape(p.hooks),
				m_db.Escape(p.body)
			);
			if (sql.size() >= kStatementBytes && !flush()) {
				return false;
			}
		}
		if (!flush()) {
			return false;
		}
		if (m_db.TransactionStrictFailed()) {
			error = fmt::format("{} could not be written: a statement in the transaction failed", kPublishedTable);
			return false;
		}
		return true;
	}

	bool WrittenSince(uint32 since, bool& any, std::string& error) override
	{
		auto r = m_db.QueryDatabase(fmt::format("SELECT 1 FROM {} WHERE version > {} LIMIT 1", kPublishedTable, since));
		if (!r.Success()) {
			error = fmt::format("{} could not be read: {}", kPublishedTable, r.ErrorMessage());
			return false;
		}
		any = r.RowCount() > 0;
		return true;
	}

	RefLookup& Refs() override { return m_refs; }

	bool GetDraft(const std::string& name, std::string& json, bool& found, std::string& error) override
	{
		return data::GetDraft(m_db, name, json, found, error);
	}

	bool WriteDraft(const std::string& json, std::string& error) override
	{
		return data::WriteDraft(m_db, std::string_view(json), "restore", error);
	}

	bool DeleteDraft(const std::string& name, std::string& error) override
	{
		return data::DeleteDraft(m_db, name, error);
	}

private:
	Database&   m_db;
	DbRefLookup m_refs;
};

PublishStoreFactory& Factory()
{
	static PublishStoreFactory factory;
	return factory;
}

std::unique_ptr<PublishStore> MakeStore(Database& db)
{
	if (const auto& f = Factory()) {
		return f(db);
	}
	return MakeSqlPublishStore(db);
}

// --- one apply's scratch (see the header) ---

struct Compiled {
	uint64        json_hash = 0;
	CompileResult result;
};

struct Scratch {
	std::map<std::string, std::string> drafts; // name -> canonical JSON, as read
	std::map<std::string, std::string> broken; // name -> why its rows make no document
	std::map<std::string, Compiled>    compiled;
	bool                               refs_checked = false; // compiled went through CheckReferences
};

thread_local Scratch t_scratch;
// The drafts as the last read gave them (canonical JSON by name), kept past the write that empties the scratch: the
// history of the version (content-registry.md 11, slice R6) is written after it, in the same transaction.
thread_local std::map<std::string, std::string> t_history;

// timing of the last validate, for #content status (written on the worker, read on the main loop)
std::atomic<uint64> g_last_quests{0};
std::atomic<uint64> g_last_ms{0};
std::atomic<bool>   g_timed{false};

// The drafts for these expected quests: the scratch's when each one is there with its hash, otherwise read again
// (still in the caller's snapshot or transaction). A quest whose JSON is not the expected one fails: the drafts
// changed after the apply read them (hs_content_publish keeps every tool out; only a hand edit can do that).
bool DraftsFor(PublishStore& store, const ExpectedMap& expected, std::string& error)
{
	const auto have_all = [&]() {
		for (const auto& [name, e] : expected) {
			const auto it = t_scratch.drafts.find(name);
			if (it == t_scratch.drafts.end() || c::Hash(it->second) != e.json_hash) {
				if (!t_scratch.broken.count(name)) {
					return false;
				}
			}
		}
		return true;
	};
	if (have_all()) {
		return true;
	}
	t_scratch = {};
	if (!store.ReadDrafts(t_scratch.drafts, t_scratch.broken, error)) {
		return false;
	}
	if (!have_all()) {
		error = "the quest drafts changed during the apply; apply again";
		return false;
	}
	return true;
}

// Compiles every expected live quest not compiled yet at its hash. Broken ones are left out.
void CompileExpected(const ExpectedMap& expected)
{
	for (const auto& [name, e] : expected) {
		const auto d = t_scratch.drafts.find(name);
		if (d == t_scratch.drafts.end() || c::Hash(d->second) != e.json_hash) {
			continue;
		}
		const auto have = t_scratch.compiled.find(name);
		if (have != t_scratch.compiled.end() && have->second.json_hash == e.json_hash) {
			continue;
		}
		t_scratch.compiled[name] = Compiled{e.json_hash, Compile(d->second)};
		t_scratch.refs_checked   = false;
	}
}

bool Contains(const std::vector<c::RowKey>& keys, const std::string& name)
{
	return std::any_of(keys.begin(), keys.end(), [&](const c::RowKey& k) {
		return k.first == c::kDomainQuests && k.second == name;
	});
}

// --- the hooks ---

bool ReadHook(Database& db, c::Rows& rows, std::string& error)
{
	auto store = MakeStore(db);
	t_scratch  = {};
	if (!store->ReadDrafts(t_scratch.drafts, t_scratch.broken, error)) {
		t_scratch = {};
		return false;
	}
	for (const auto& [name, json] : t_scratch.drafts) {
		rows.push_back(c::HashedRow(c::kDomainQuests, name, c::Hash(json)));
	}
	t_history = t_scratch.drafts;
	for (const auto& [name, why] : t_scratch.broken) {
		rows.push_back(BrokenRow(name, why));
	}
	return true;
}

bool DriftHook(Database& db, const c::Rows& source, bool& differs, std::string& error)
{
	auto         store    = MakeStore(db);
	auto         expected = ExpectedOf(source);
	PublishedMap published;
	if (!store->ReadPublished(published, true, error)) {
		return false;
	}
	// the compiled bodies' hashes, where the drafts are the ones the read gave (a drift check never fails on
	// content: a quest that does not compile has no body to compare, and validate refuses it)
	if (DraftsFor(*store, expected, error)) {
		CompileExpected(expected);
		for (auto& [name, e] : expected) {
			const auto it = t_scratch.compiled.find(name);
			if (it != t_scratch.compiled.end() && it->second.json_hash == e.json_hash && it->second.result.ok()) {
				const auto& r = it->second.result;
				e.body_hash   = r.hash;
				e.has_say     = r.has_say;
				e.has_trade   = r.has_trade;
				e.hooks       = r.HooksText();
			}
		}
	}
	else {
		error.clear();
	}
	differs = FindDrift(expected, published).Count() > 0;
	return true;
}

void ValidateHook(c::ApplyContext& ctx)
{
	const auto  started  = std::chrono::steady_clock::now();
	auto        store    = MakeStore(ctx.db);
	const auto  expected = ExpectedOf(ctx.next);
	std::string error;
	if (!DraftsFor(*store, expected, error)) {
		ctx.errors.push_back(fmt::format("quest data: {}", error));
		return;
	}
	if (t_scratch.refs_checked) {
		t_scratch.compiled.clear(); // checked once already (a validate without a read before it): compile again
	}
	CompileExpected(expected);

	// one batch of reference lookups for every quest: an item this apply deletes is missing for all of them
	std::vector<std::string>   names;
	std::vector<CompileResult> results;
	for (const auto& [name, e] : expected) {
		if (const auto b = t_scratch.broken.find(name); b != t_scratch.broken.end()) {
			ctx.errors.push_back(fmt::format("quest {}: the draft rows make no document: {}", name, b->second));
			continue;
		}
		names.push_back(name);
		results.push_back(std::move(t_scratch.compiled.at(name).result));
	}
	const bool refs_ok = CheckReferences(results, store->Refs(), error);
	for (size_t i = 0; i < names.size(); ++i) {
		t_scratch.compiled.at(names[i]).result = std::move(results[i]);
	}
	t_scratch.refs_checked = refs_ok;
	if (!refs_ok) {
		ctx.errors.push_back(fmt::format("quest data: the references could not be checked: {}", error));
		return;
	}

	const auto& keys = ctx.changes.keys;
	for (const auto& name : names) {
		auto&       r       = t_scratch.compiled.at(name).result;
		const bool  changed = ctx.changes.fresh || Contains(keys, name);
		if (r.ok() && r.HooksText().size() > kMaxHooksText) {
			r.errors.push_back(fmt::format(
				"quest {}: its hook names take {} bytes, more than the {} hs_quest_published.hooks holds",
				name,
				r.HooksText().size(),
				kMaxHooksText
			));
		}
		for (const auto& e : r.errors) {
			ctx.errors.push_back(e);
		}
		if (changed) { // an unchanged quest's warnings were reported when it was applied
			for (const auto& w : r.warnings) {
				ctx.warnings.push_back(w);
			}
		}
	}

	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	g_last_quests = expected.size();
	g_last_ms     = static_cast<uint64>(ms.count());
	g_timed       = true;
}

bool WriteHook(c::ApplyContext& ctx, std::string& error)
{
	auto       store    = MakeStore(ctx.db);
	const auto expected = ExpectedOf(ctx.next);
	if (!DraftsFor(*store, expected, error)) {
		return false;
	}
	CompileExpected(expected); // only when the scratch went stale: the validated results are kept

	PublishedMap published;
	if (!store->ReadPublished(published, true, error)) {
		return false;
	}
	std::map<std::string, std::pair<uint64, CompileResult>> compiled;
	for (auto& [name, x] : t_scratch.compiled) {
		if (expected.count(name)) {
			compiled.emplace(name, std::make_pair(x.json_hash, std::move(x.result)));
		}
	}
	t_scratch = {}; // the bodies moved out; nothing of this apply is left behind

	PublishPlan plan;
	if (!PlanPublished(ctx.next, ctx.changes, published, compiled, plan, error)) {
		return false;
	}
	if (!store->WritePublished(plan.rows, error)) {
		return false;
	}
	if (plan.repaired) {
		LogInfo(
			"Quest data: [{}] rows of {} repaired at version [{}] (drift)", plan.repaired, kPublishedTable, ctx.version
		);
	}
	return true;
}

// History (quest-data.md 5.5): a quest's row is its canonical JSON, whose Hash is the journal's hash. From what the
// read gave, else read again (the caller checks the hash either way).
bool HistoryHook(
	Database& db, const std::vector<std::string>& keys, std::map<std::string, std::string>& out, std::string& error)
{
	std::unique_ptr<PublishStore> store;
	for (const auto& name : keys) {
		if (const auto it = t_history.find(name); it != t_history.end()) {
			out[name] = it->second;
			continue;
		}
		if (!store) {
			store = MakeStore(db);
		}
		std::string json;
		bool        found = false;
		if (!store->GetDraft(name, json, found, error)) {
			return false;
		}
		if (found) {
			out[name] = std::move(json);
		}
	}
	return true;
}

// Undo and rollback (quest-data.md 5.5): the draft back as it was (WriteDraft rewrites its rows with new internal
// ids), or removed when the quest did not exist at the target. The history row must be this quest's document: a
// row naming another quest would write that one and leave this key as it is.
bool RestoreHook(Database& db, const std::string& key, const std::string* row_data, std::string& error)
{
	auto store = MakeStore(db);
	if (!row_data) {
		return store->DeleteDraft(key, error);
	}
	Quest q;
	if (!Parse(*row_data, q, error)) {
		error = fmt::format("its history is not a quest document: {}", error);
		return false;
	}
	if (q.name != key) {
		error = fmt::format("its history names quest {}", q.name);
		return false;
	}
	return store->WriteDraft(*row_data, error);
}

// Selective apply keeps this quest at its applied JSON: validate and write compile that, not the table's draft.
void KeepHook(const std::string& key, const std::string& row_data)
{
	t_scratch.drafts[key] = row_data;
	t_scratch.broken.erase(key);
	t_scratch.compiled.erase(key);
	t_history[key] = row_data;
}

bool MovedHook(Database& db, uint32 since, bool& moved, std::string& error)
{
	return MakeStore(db)->WrittenSince(since, moved, error);
}

// On world's main loop: no bodies (megabytes once every quest is converted), so the drift shown is design 5.4's
// (missing, tombstoned, another JSON, stale); bodies are checked by each apply's drift, on the worker. The drift is
// against the journal's domain-22 rows, read here (no payloads), not the served state it is given: after a refused
// boot the feed serves the last version without the quests the boot withheld, and their live published rows would
// show as "not deleted" although the next apply, which plans from the journal, deletes nothing.
void StatusHook(Database& db, const c::State&, std::string& out)
{
	auto         store = MakeStore(db);
	PublishedMap published;
	ExpectedMap  expected;
	std::string  error;
	if (!store->ReadPublished(published, false, error) || !store->ReadJournal(expected, error)) {
		out += fmt::format(" Quest data: {}.", error);
		return;
	}
	size_t live = 0;
	for (const auto& [name, p] : published) {
		live += p.deleted ? 0 : 1;
	}
	out += fmt::format(" Quest data: {} published.", live);
	const auto drift = FindDrift(expected, published, false);
	if (drift.Count()) {
		out += fmt::format(
			" Quest data drift: {} rows of {} differ from the journal ({}); the next #content apply repairs them.",
			drift.Count(),
			kPublishedTable,
			drift.Text()
		);
	}
	if (g_timed) {
		out += fmt::format(
			" The last apply compiled and checked {} quests in {:.1f} s.", g_last_quests.load(), g_last_ms.load() / 1000.0
		);
	}
}

std::string Names(const std::vector<std::string>& names, size_t shown)
{
	std::string out;
	for (size_t i = 0; i < names.size() && i < shown; ++i) {
		out += (i ? ", " : "") + names[i];
	}
	if (names.size() > shown) {
		out += fmt::format(", ... {} more", names.size() - shown);
	}
	return out;
}

} // namespace

std::unique_ptr<PublishStore> MakeSqlPublishStore(Database& db)
{
	return std::make_unique<SqlPublishStore>(db);
}

void SetPublishStoreFactory(PublishStoreFactory factory)
{
	Factory() = std::move(factory);
	t_scratch = {};
	t_history.clear();
}

bool EnsurePublishedTable(Database& db, std::string& error)
{
	// the statement is in the engine DDL registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4)
	if (std::string why; !hs::db::EnsureEngineDdl(db, kPublishedTable, &why)) {
		error = fmt::format("{} could not be made: {}", kPublishedTable, why);
		return false;
	}
	return true;
}

bool EnsureQuestDataTables(Database& db, std::string& error)
{
	return EnsureTables(db, error) && EnsurePublishedTable(db, error);
}

bool RegisterQuestDataDomain(std::string* error)
{
	c::DomainHandler h{c::kDomainQuests};
	h.read     = ReadHook;
	h.drift    = DriftHook;
	h.validate = ValidateHook;
	h.write    = WriteHook;
	h.moved    = MovedHook;
	h.status   = StatusHook;
	h.history  = HistoryHook;
	h.restore  = RestoreHook;
	h.keep     = KeepHook;
	return c::RegisterDomainHandler(h, error);
}

c::Row BrokenRow(const std::string& name, const std::string& why)
{
	// a canonical JSON document starts with '{': this text never is one
	return c::HashedRow(c::kDomainQuests, name, c::Hash(std::string("\x01" "broken\n", 8) + why));
}

ExpectedMap ExpectedOf(const c::State& state)
{
	ExpectedMap out;
	for (auto it = state.rows.lower_bound({c::kDomainQuests, std::string()});
		 it != state.rows.end() && it->first.first == c::kDomainQuests;
		 ++it) {
		if (!it->second.deleted) {
			out[it->first.second].json_hash = it->second.hash;
		}
	}
	return out;
}

ExpectedMap ExpectedOf(const c::Rows& source)
{
	ExpectedMap out;
	for (const auto& row : source) {
		if (row.domain == c::kDomainQuests) {
			out[row.key].json_hash = c::RowHash(row);
		}
	}
	return out;
}

std::string Drift::Text(size_t shown) const
{
	std::string out;
	const auto  part = [&](const std::vector<std::string>& v, const char* what) {
		if (v.empty()) {
			return;
		}
		out += fmt::format("{}{} {} ({})", out.empty() ? "" : ", ", v.size(), what, Names(v, shown));
	};
	part(missing, "missing");
	part(differ, "differing");
	part(stale, "not deleted");
	return out;
}

Drift FindDrift(const ExpectedMap& expected, const PublishedMap& published, bool check_bodies)
{
	Drift d;
	for (const auto& [name, e] : expected) {
		const auto it = published.find(name);
		if (it == published.end() || it->second.deleted) {
			d.missing.push_back(name);
			continue;
		}
		const auto& p = it->second;
		const bool compiled_differs = e.body_hash && (p.hash != e.body_hash || p.has_say != e.has_say ||
			p.has_trade != e.has_trade || p.hooks != e.hooks);
		if (p.json_hash != e.json_hash || (check_bodies && c::Hash(p.body) != p.hash) || compiled_differs) {
			d.differ.push_back(name);
		}
	}
	for (const auto& [name, p] : published) {
		if (!p.deleted && !expected.count(name)) {
			d.stale.push_back(name);
		}
	}
	return d;
}

bool PlanPublished(
	const c::State&                                                next,
	const c::Changes&                                              changes,
	const PublishedMap&                                            published,
	const std::map<std::string, std::pair<uint64, CompileResult>>& compiled,
	PublishPlan&                                                   plan,
	std::string&                                                   error
)
{
	plan = {};
	std::set<std::string> changed;
	for (const auto& [domain, key] : changes.keys) {
		if (domain == c::kDomainQuests) {
			changed.insert(key);
		}
	}

	std::set<std::string> live;
	for (auto it = next.rows.lower_bound({c::kDomainQuests, std::string()});
		 it != next.rows.end() && it->first.first == c::kDomainQuests;
		 ++it) {
		const auto& name = it->first.second;
		const auto& s    = it->second;
		const auto  pub  = published.find(name);
		if (s.deleted) {
			// a quest deleted now, or a published row still live: a tombstone at this version
			if (changed.count(name) || (pub != published.end() && !pub->second.deleted)) {
				Published t;
				t.version   = next.version;
				t.json_hash = s.hash;
				t.hash      = c::Hash("");
				t.deleted   = true;
				plan.rows.emplace_back(name, std::move(t));
				++plan.tombstones;
				plan.repaired += changed.count(name) ? 0 : 1;
			}
			continue;
		}
		live.insert(name);

		const auto cr = compiled.find(name);
		if (cr == compiled.end() || cr->second.first != s.hash) {
			error = fmt::format("quest {}: no compiled body of the planned JSON", name);
			return false;
		}
		const auto& r = cr->second.second;
		if (!r.ok() || r.body.empty()) {
			error = fmt::format("quest {}: it did not compile", name);
			return false;
		}

		bool write = changes.fresh || changed.count(name) || pub == published.end();
		if (!write) {
			const auto& p = pub->second;
			write         = p.deleted || p.json_hash != s.hash || p.hash != r.hash || c::Hash(p.body) != p.hash ||
				p.has_say != r.has_say || p.has_trade != r.has_trade || p.hooks != r.HooksText();
			plan.repaired += write ? 1 : 0;
		}
		if (!write) {
			continue;
		}
		Published p;
		p.version   = next.version;
		p.json_hash = s.hash;
		p.hash      = r.hash;
		p.has_say   = r.has_say;
		p.has_trade = r.has_trade;
		p.hooks     = r.HooksText();
		p.body      = r.body;
		plan.rows.emplace_back(name, std::move(p));
		++plan.upserts;
	}

	// a live published row the plan does not hold at all (a fresh set, a table restored from elsewhere)
	for (const auto& [name, p] : published) {
		if (p.deleted || live.count(name) || next.rows.count({c::kDomainQuests, name})) {
			continue;
		}
		Published t;
		t.version = next.version;
		t.hash    = c::Hash("");
		t.deleted = true;
		plan.rows.emplace_back(name, std::move(t));
		++plan.tombstones;
		++plan.repaired;
	}
	return true;
}

std::string ApplySummary(const c::Changes& changes)
{
	if (!(changes.domains & c::DomainBit(c::kDomainQuests))) {
		return {};
	}
	size_t n = 0;
	for (const auto& [domain, key] : changes.keys) {
		n += domain == c::kDomainQuests ? 1 : 0;
	}
	if (n == 0) {
		return fmt::format("; quest data: {} repaired, no quest changed", kPublishedTable);
	}
	return fmt::format("; {} quest{} changed", n, n == 1 ? "" : "s");
}

} // namespace hs::quests::data
