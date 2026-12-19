#pragma once

// The apply split (common/content_apply.h, docs/server/content-registry.md 8.1, slice R3a): RunApply off the
// main thread, Feed::Adopt on it, the journal written inside a caller's transaction, Plan's force_bump, the adopt
// and publish kinds, the audit sink, and the Applier with its publish lock. The store is in memory (no database in
// unit tests); it keeps the journal as the tables do (hashes, no payloads) and models one transaction.

#include "common/content_apply.h"
#include "common/content_domains.h"
#include "common/content_feed.h"
#include "common/database.h"
#include "common/eqemu_logsys.h"
#include "cppunit/cpptest.h"
#include "fmt/format.h"

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <thread>
#include <vector>

class ContentApplyTest : public Test::Suite {
public:
	ContentApplyTest()
	{
		TEST_ADD(ContentApplyTest::ApplySplitTest);
		TEST_ADD(ContentApplyTest::BootRestoreTest);
		TEST_ADD(ContentApplyTest::JournalBodyTest);
		TEST_ADD(ContentApplyTest::ForceBumpTest);
		TEST_ADD(ContentApplyTest::AdoptTest);
		TEST_ADD(ContentApplyTest::PublishKindTest);
		TEST_ADD(ContentApplyTest::AuditSinkTest);
		TEST_ADD(ContentApplyTest::CheckKindTest);
		TEST_ADD(ContentApplyTest::ApplierLockTest);
		TEST_ADD(ContentApplyTest::ApplierThreadTest);
		TEST_ADD(ContentApplyTest::JournalAheadTest);
		TEST_ADD(ContentApplyTest::SessionLostTest);
		TEST_ADD(ContentApplyTest::WorkerThreadTest);
		TEST_ADD(ContentApplyTest::TestHoldTest);
		TEST_ADD(ContentApplyTest::DeployHoldTest);
	}

private:
	using Rows  = hs::content::Rows;
	using State = hs::content::State;
	using Kind  = hs::content::ApplyKind;

	static constexpr uint64 kSet = 0x1122334455667788ull;

	static std::string SpellLine(int id, const std::string& name)
	{
		std::string line = std::to_string(id) + "^" + name;
		for (int i = 2; i < hs::content::kSpellLineFields; ++i) {
			line += "^0";
		}
		return line;
	}

	static Rows Source()
	{
		Rows rows;
		rows.push_back(hs::content::StringRow(6, 40, "Burns the target."));
		rows.push_back(hs::content::SpellRow(40, SpellLine(40, "Burn")));
		rows.push_back(hs::content::SpellRow(41, SpellLine(41, "Chill")));
		rows.push_back(hs::content::BaseDataRow(1, 1, "1^1^25^0^15^2^5^0.083^0^0.075"));
		rows.push_back(hs::content::ZoneRow(2, "qeynos2", "North Qeynos", 0));
		return rows;
	}

	// A content database in memory. Reads in a transaction see its writes; a rollback drops them.
	class MemoryStore : public hs::content::ApplyStore {
	public:
		struct Tables {
			State journal; // as hs_content_meta and hs_content_feed hold it: no payloads
			Rows  source;
		};
		Tables committed;
		Tables staged;
		bool   in_txn  = false;
		bool   reading = false;

		int ensures = 0, begin_reads = 0, end_reads = 0, begins = 0, commits = 0, rollbacks = 0;
		int locks = 0, unlocks = 0, bodies = 0, marks = 0;
		int lock_answer = 1;         // what Lock returns
		bool fail_body  = false;     // WriteJournalBody fails
		bool session_lost = false;   // the connection was opened again mid-read (SameSession)
		bool read_in_snapshot = true; // every read happened between BeginRead and EndRead (or in a transaction)
		std::vector<hs::content::RowKey> marked;
		std::function<void()>            on_read; // called at ReadSource (to hold a job on the worker)

		Tables& View() { return in_txn ? staged : committed; }

		Database& Db() override { return m_db; }
		bool EnsureTables(std::string&) override
		{
			if (in_txn || reading) {
				read_in_snapshot = false; // DDL would commit the open transaction
			}
			++ensures;
			return true;
		}
		bool BeginRead(std::string&) override
		{
			++begin_reads;
			reading = true;
			return true;
		}
		void EndRead() override
		{
			++end_reads;
			reading = false;
		}
		bool ReadJournal(State& journal, std::string&) override
		{
			read_in_snapshot &= reading || in_txn;
			journal = View().journal;
			return true;
		}
		bool ReadSource(Rows& rows, std::string&) override
		{
			read_in_snapshot &= reading || in_txn;
			if (on_read) {
				on_read();
			}
			rows = View().source;
			return true;
		}
		bool Begin(std::string&) override
		{
			++begins;
			staged = committed;
			in_txn = true;
			return true;
		}
		bool Commit(std::string&) override
		{
			++commits;
			committed = staged;
			in_txn    = false;
			return true;
		}
		void Rollback() override
		{
			++rollbacks;
			in_txn = false;
		}
		bool WriteJournalBody(
			const State& next, const hs::content::Changes& changes, std::string& error, hs::content::ApplyContext* ctx
		) override
		{
			++bodies;
			if (fail_body) {
				error = "hs_content_feed could not be written: the test said so";
				return false;
			}
			auto& j = View().journal;
			if (changes.fresh) {
				j.rows.clear();
			}
			for (const auto& key : changes.keys) {
				const auto it = next.rows.find(key);
				if (it == next.rows.end()) {
					continue;
				}
				hs::content::Stored s;
				s.version     = it->second.version;
				s.hash        = it->second.hash;
				s.deleted     = it->second.deleted;
				j.rows[key]   = s;
			}
			j.set_id  = next.set_id;
			j.version = next.version;
			if (ctx && !hs::content::WriteHandlers(*ctx, error)) {
				return false;
			}
			return true;
		}
		bool MarkResend(const std::vector<hs::content::RowKey>& keys, std::string&) override
		{
			++marks;
			for (const auto& key : keys) {
				if (hs::content::ServerOnly(key.first)) {
					continue;
				}
				auto it = View().journal.rows.find(key);
				if (it != View().journal.rows.end()) {
					it->second.resend = true;
					marked.push_back(key);
				}
			}
			return true;
		}
		int Lock(uint32, std::string&) override
		{
			++locks;
			return lock_answer;
		}
		void Unlock() override { ++unlocks; }
		std::string hold; // what ReadHold answers (a deploy's publish hold, slice D5-6b)
		int         hold_reads = 0;
		bool ReadHold(std::string& held_by, std::string&) override
		{
			++hold_reads;
			held_by = hold;
			return true;
		}
		bool SameSession(std::string& error) override
		{
			if (session_lost) {
				error = "the connection was opened again";
				return false;
			}
			return true;
		}

	private:
		Database m_db; // never connected: nothing here uses it
	};

	static hs::content::ApplyInput Input(Kind kind, uint32 served_version = 0, bool loaded = true)
	{
		hs::content::ApplyInput in;
		in.kind           = kind;
		in.who            = "Tester";
		in.note           = "a note";
		in.feed_loaded    = loaded;
		in.served_set     = served_version ? kSet : 0;
		in.served_version = served_version;
		in.new_set_id     = kSet;
		return in;
	}

	// The journal after the first apply of Source(), and the store holding it.
	void Seed(MemoryStore& store)
	{
		store.committed.source = Source();
		auto out               = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(out.ok);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(1));
	}

	void ApplySplitTest()
	{
		MemoryStore store;
		store.committed.source = Source();

		// RunApply with no Feed involved gives what Plan gives, and the transfer a Feed would build from it
		auto out = hs::content::RunApply(store, Input(Kind::Apply, 0, false));
		TEST_ASSERT(out.ok);
		TEST_ASSERT(out.changed);
		TEST_ASSERT(!out.busy);

		State                planned;
		hs::content::Changes changes;
		std::string          error;
		TEST_ASSERT(hs::content::Plan({}, Source(), kSet, planned, changes, error));
		TEST_ASSERT_EQUALS(out.next.set_id, planned.set_id);
		TEST_ASSERT_EQUALS(out.next.version, planned.version);
		TEST_ASSERT_EQUALS(out.next.rows.size(), planned.rows.size());
		for (const auto& [key, row] : planned.rows) {
			const auto& got = out.next.rows.at(key);
			TEST_ASSERT_EQUALS(got.version, row.version);
			TEST_ASSERT_EQUALS(got.hash, row.hash);
			TEST_ASSERT_EQUALS(got.payload, row.payload);
		}
		TEST_ASSERT_EQUALS(out.changes.added, changes.added);
		TEST_ASSERT_EQUALS(out.changes.keys.size(), changes.keys.size());

		hs::content::Feed reference;
		reference.SetState(planned);
		const auto ref_full = reference.GetTransfer(0, 1);
		TEST_ASSERT(ref_full != nullptr);
		TEST_ASSERT(out.full != nullptr);
		TEST_ASSERT_EQUALS(out.full->from, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(out.full->to, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(out.full->raw_size, ref_full->raw_size);
		TEST_ASSERT(out.full->data == ref_full->data);

		// one snapshot, one transaction, the tables made first and outside both
		TEST_ASSERT_EQUALS(store.ensures, 1);
		TEST_ASSERT_EQUALS(store.begin_reads, 1);
		TEST_ASSERT_EQUALS(store.end_reads, 1);
		TEST_ASSERT_EQUALS(store.begins, 1);
		TEST_ASSERT_EQUALS(store.commits, 1);
		TEST_ASSERT(store.read_in_snapshot);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(store.committed.journal.rows.size(), static_cast<size_t>(5));
		TEST_ASSERT_EQUALS(store.locks, 0); // RunApply takes no lock: the Applier does

		// the main thread takes it: the state, and the transfer built on the worker (not built again)
		hs::content::Feed feed;
		const auto        full = out.full;
		auto              result = feed.Adopt(std::move(out));
		TEST_ASSERT(result.ok);
		TEST_ASSERT(result.changed);
		TEST_ASSERT(feed.Loaded());
		TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(feed.SetId(), kSet);
		TEST_ASSERT_EQUALS(feed.KeptTransfers(), static_cast<size_t>(1));
		TEST_ASSERT(feed.FindTransfer(0, 1) == full);
		TEST_ASSERT(result.message.find("Content applied: version 1") == 0);

		// an edit: version 2, and the same answer to a client as the reference feed's
		store.committed.source[1].payload = SpellLine(40, "Scorch");
		auto out2 = hs::content::RunApply(store, Input(Kind::Apply, 1));
		TEST_ASSERT(out2.ok);
		TEST_ASSERT_EQUALS(out2.next.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(out2.changes.changed, static_cast<size_t>(1));
		result = feed.Adopt(std::move(out2));
		TEST_ASSERT(result.changed);
		TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(store.committed.journal.rows.at({2, "40"}).version, static_cast<uint32>(2));

		// nothing edited: unchanged, no journal transaction
		const int begins = store.begins;
		auto      out3   = hs::content::RunApply(store, Input(Kind::Apply, 2));
		TEST_ASSERT(out3.ok);
		TEST_ASSERT(!out3.changed);
		TEST_ASSERT_EQUALS(store.begins, begins);
		result = feed.Adopt(std::move(out3));
		TEST_ASSERT(result.ok);
		TEST_ASSERT(!result.changed);
		TEST_ASSERT(result.message.find("Content unchanged: version 2") == 0);

		// import-apply is refused (slice R8: content:import writes the tables, the admin applies); undo and rollback (R6) need a store that keeps history: this one does
		// not. Nothing is written either way.
		{
			auto r = hs::content::RunApply(store, Input(Kind::ImportApply, 2));
			TEST_ASSERT(!r.ok);
			TEST_ASSERT(r.error.find("content:import, then #content apply") != std::string::npos);
		}
		for (const auto kind : {Kind::Undo, Kind::Rollback}) {
			auto r = hs::content::RunApply(store, Input(kind, 2));
			TEST_ASSERT(!r.ok);
			TEST_ASSERT(r.error.find("keeps no content history") != std::string::npos);
		}
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));
	}

	void BootRestoreTest()
	{
		MemoryStore store;
		Seed(store);

		// spell 40 edited since, and a spell beyond the client's limit: the source does not validate
		store.committed.source[1].payload = SpellLine(40, "Scorch");
		store.committed.source.push_back(hs::content::SpellRow(50000, SpellLine(50000, "x")));

		// at boot (the feed serves nothing yet) the fail path restores the journal's version, marks the edit
		auto out = hs::content::RunApply(store, Input(Kind::Boot, 0, false));
		TEST_ASSERT(!out.ok);
		TEST_ASSERT(out.restored.has_value());
		TEST_ASSERT_EQUALS(out.restored->version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(out.restored->rows.count({2, "40"}), static_cast<size_t>(0));
		TEST_ASSERT_EQUALS(store.marked.size(), static_cast<size_t>(1));
		TEST_ASSERT(store.committed.journal.rows.at({2, "40"}).resend);
		TEST_ASSERT_EQUALS(store.end_reads, store.begin_reads); // the marks are written after the snapshot

		hs::content::Feed feed;
		auto              result = feed.Adopt(std::move(out));
		TEST_ASSERT(!result.ok);
		TEST_ASSERT(feed.Active());
		TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(1));
		TEST_ASSERT(result.message.find("Serving version 1 as last applied (4 of 5 rows)") != std::string::npos);
		TEST_ASSERT_EQUALS(feed.KeptTransfers(), static_cast<size_t>(1));

		// a feed that serves already keeps what it serves
		auto again = hs::content::RunApply(store, Input(Kind::Apply, 1, true));
		TEST_ASSERT(!again.ok);
		TEST_ASSERT(!again.restored.has_value());
		result = feed.Adopt(std::move(again));
		TEST_ASSERT(result.message.find("Still at version 1") != std::string::npos);
	}

	void JournalBodyTest()
	{
		State                planned;
		hs::content::Changes changes;
		std::string          error;
		TEST_ASSERT(hs::content::Plan({}, Source(), kSet, planned, changes, error));

		const auto escape = [](const std::string& s) { return s; };
		auto       sql    = hs::content::JournalSql(planned, changes, escape);
		// no transaction statement: the caller owns the transaction
		for (const auto& s : sql) {
			for (const char* word : {"START", "BEGIN", "COMMIT", "ROLLBACK", "SET autocommit"}) {
				TEST_ASSERT(s.find(word) != 0);
			}
		}
		// a fresh set drops the old rows first; hs_content_meta last
		TEST_ASSERT_EQUALS(sql.front(), std::string("DELETE FROM hs_content_feed"));
		TEST_ASSERT(sql.back().find("INSERT INTO hs_content_meta") == 0);
		TEST_ASSERT(sql.back().find(fmt::format("VALUES (1, {}, 1)", kSet)) != std::string::npos);
		TEST_ASSERT_EQUALS(sql.size(), static_cast<size_t>(3));

		// a later version: no DELETE; rows in batches of 1,000
		Rows many = Source();
		for (int i = 0; i < 1500; ++i) {
			many.push_back(hs::content::StringRow(7, i, "x"));
		}
		State                next;
		hs::content::Changes more;
		TEST_ASSERT(hs::content::Plan(planned, many, kSet, next, more, error));
		sql = hs::content::JournalSql(next, more, escape);
		TEST_ASSERT_EQUALS(sql.size(), static_cast<size_t>(3));
		TEST_ASSERT(sql[0].find("INSERT INTO hs_content_feed") == 0);
		TEST_ASSERT(sql[1].find("INSERT INTO hs_content_feed") == 0);

		// the body in a caller's transaction: a rollback leaves no journal row
		MemoryStore store;
		std::string why;
		TEST_ASSERT(store.Begin(why));
		TEST_ASSERT(store.WriteJournalBody(planned, changes, why, nullptr));
		TEST_ASSERT_EQUALS(store.staged.journal.rows.size(), static_cast<size_t>(5));
		store.Rollback();
		TEST_ASSERT(store.committed.journal.rows.empty());
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(0));

		// a body that fails inside RunApply rolls the apply back: nothing committed, nothing served
		MemoryStore failing;
		failing.committed.source = Source();
		failing.fail_body        = true;
		auto out                 = hs::content::RunApply(failing, Input(Kind::Apply));
		TEST_ASSERT(!out.ok);
		TEST_ASSERT_EQUALS(failing.rollbacks, 1);
		TEST_ASSERT_EQUALS(failing.commits, 0);
		TEST_ASSERT(failing.committed.journal.rows.empty());
		TEST_ASSERT(out.full == nullptr);
	}

	void ForceBumpTest()
	{
		State                v1;
		hs::content::Changes changes;
		std::string          error;
		TEST_ASSERT(hs::content::Plan({}, Source(), kSet, v1, changes, error));

		// no differences, no bump: the same version
		State same;
		TEST_ASSERT(hs::content::Plan(v1, Source(), 99, same, changes, error));
		TEST_ASSERT_EQUALS(same.version, static_cast<uint32>(1));

		// no differences, bumped: version + 1, no changed rows, every row keeps its version
		State bumped;
		TEST_ASSERT(hs::content::Plan(v1, Source(), 99, bumped, changes, error, true));
		TEST_ASSERT_EQUALS(bumped.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(bumped.set_id, kSet);
		TEST_ASSERT(changes.keys.empty());
		TEST_ASSERT_EQUALS(changes.domains, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(changes.added + changes.changed + changes.removed, static_cast<size_t>(0));
		for (const auto& [key, row] : bumped.rows) {
			TEST_ASSERT_EQUALS(row.version, static_cast<uint32>(1));
		}
		// a client at 1 gets an empty delta to 2
		hs::content::Feed feed;
		feed.SetState(bumped);
		TEST_ASSERT_EQUALS(feed.DeltaBase(1), static_cast<uint32>(1));

		// with a change it is the ordinary next version
		auto edited       = Source();
		edited[1].payload = SpellLine(40, "Scorch");
		State v2;
		TEST_ASSERT(hs::content::Plan(v1, edited, 99, v2, changes, error, true));
		TEST_ASSERT_EQUALS(v2.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(changes.keys.size(), static_cast<size_t>(1));

		// RunApply with force_bump journals the new version with no rows
		MemoryStore store;
		Seed(store);
		auto in       = Input(Kind::Apply, 1);
		in.force_bump = true;
		auto out      = hs::content::RunApply(store, in);
		TEST_ASSERT(out.ok);
		TEST_ASSERT(out.changed);
		TEST_ASSERT_EQUALS(out.next.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));
		for (const auto& [key, row] : store.committed.journal.rows) {
			TEST_ASSERT_EQUALS(row.version, static_cast<uint32>(1));
		}
	}

	void AdoptTest()
	{
		// world serves version 1; another process journals 2 and 3
		MemoryStore store;
		Seed(store);
		hs::content::Feed feed;
		{
			auto out = hs::content::RunApply(store, Input(Kind::Adopt, 0, false));
			TEST_ASSERT(out.ok);
			TEST_ASSERT(out.changed);
			TEST_ASSERT(out.changes.fresh);
			TEST_ASSERT_EQUALS(out.changes.added, static_cast<size_t>(5));
			feed.Adopt(std::move(out));
			TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(1));
		}

		store.committed.source[1].payload = SpellLine(40, "Scorch"); // version 2
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Apply, 1)).ok);
		store.committed.source.erase(store.committed.source.begin() + 2); // version 3: spell 41 deleted
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Apply, 2)).ok);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(3));

		// one version ahead (world at 2): only what 3 changed
		{
			const int begins = store.begins;
			auto      out    = hs::content::RunApply(store, Input(Kind::Adopt, 2));
			TEST_ASSERT(out.ok);
			TEST_ASSERT(out.changed);
			TEST_ASSERT_EQUALS(out.next.version, static_cast<uint32>(3));
			TEST_ASSERT_EQUALS(out.changes.keys.size(), static_cast<size_t>(1));
			TEST_ASSERT_EQUALS(out.changes.removed, static_cast<size_t>(1));
			TEST_ASSERT_EQUALS(out.changes.domains, hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_SPELLS));
			TEST_ASSERT_EQUALS(store.begins, begins); // never Plan, never a journal write
			TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(3));
		}

		// two versions ahead (world at 1): what 2 and 3 changed; the feed takes it
		{
			auto out = hs::content::RunApply(store, Input(Kind::Adopt, 1));
			TEST_ASSERT(out.ok);
			TEST_ASSERT_EQUALS(out.changes.keys.size(), static_cast<size_t>(2));
			TEST_ASSERT_EQUALS(out.changes.changed, static_cast<size_t>(1));
			TEST_ASSERT_EQUALS(out.changes.removed, static_cast<size_t>(1));
			TEST_ASSERT_EQUALS(out.withheld, static_cast<size_t>(0));
			TEST_ASSERT(out.next.rows.at({2, "41"}).deleted);
			TEST_ASSERT_EQUALS(out.next.rows.at({2, "40"}).payload, SpellLine(40, "Scorch"));
			auto result = feed.Adopt(std::move(out));
			TEST_ASSERT(result.ok);
			TEST_ASSERT(result.changed);
			TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(3));
			TEST_ASSERT(result.message.find("Content adopted: version 3") == 0);
		}

		// the journal is not ahead: nothing to do, the feed untouched
		{
			const int marks = store.marks;
			auto      out   = hs::content::RunApply(store, Input(Kind::Adopt, 3));
			TEST_ASSERT(out.ok);
			TEST_ASSERT(!out.changed);
			TEST_ASSERT_EQUALS(store.marks, marks);
			const auto kept   = feed.KeptTransfers();
			auto       result = feed.Adopt(std::move(out));
			TEST_ASSERT(result.ok);
			TEST_ASSERT(!result.changed);
			TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(3));
			TEST_ASSERT_EQUALS(feed.KeptTransfers(), kept);
		}

		// an adopt that was queued behind the apply that made the version: served already, nothing moves
		{
			auto out = hs::content::RunApply(store, Input(Kind::Adopt, 2));
			TEST_ASSERT(out.changed);
			auto result = feed.Adopt(std::move(out));
			TEST_ASSERT(!result.changed);
			TEST_ASSERT(result.message.find("already served") != std::string::npos);
		}

		// a row edited after the journal (a direct edit after a publish) is withheld and marked resend
		{
			store.committed.source[0].payload = "Burns the target badly.";
			// the publish of version 4 elsewhere: zone 2 renamed, journaled with the string as it was
			State                v4;
			hs::content::Changes c4;
			std::string          error;
			auto                 published = store.committed.source;
			published[0].payload           = "Burns the target.";
			published.back()               = hs::content::ZoneRow(2, "qeynos2", "Qeynos North", 0);
			TEST_ASSERT(hs::content::Plan(store.committed.journal, published, kSet, v4, c4, error));
			TEST_ASSERT(store.Begin(error));
			TEST_ASSERT(store.WriteJournalBody(v4, c4, error, nullptr));
			TEST_ASSERT(store.Commit(error));
			store.committed.source.back() = hs::content::ZoneRow(2, "qeynos2", "Qeynos North", 0);

			auto out = hs::content::RunApply(store, Input(Kind::Adopt, 3));
			TEST_ASSERT(out.ok);
			TEST_ASSERT(out.changed);
			TEST_ASSERT(!hs::content::WroteAuditedVersion(out)); // an adopt writes no version and no row
			TEST_ASSERT_EQUALS(out.next.version, static_cast<uint32>(4));
			TEST_ASSERT_EQUALS(out.withheld, static_cast<size_t>(1));
			TEST_ASSERT_EQUALS(out.next.rows.count({1, "6:40"}), static_cast<size_t>(0));
			TEST_ASSERT(store.committed.journal.rows.at({1, "6:40"}).resend);
			TEST_ASSERT(out.message.find("needs an apply") != std::string::npos);
			TEST_ASSERT(feed.Adopt(std::move(out)).changed);
			TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(4));

			// the next apply versions the withheld row
			auto next = hs::content::RunApply(store, Input(Kind::Apply, 4));
			TEST_ASSERT(next.ok);
			TEST_ASSERT_EQUALS(next.next.version, static_cast<uint32>(5));
			TEST_ASSERT_EQUALS(next.next.rows.at({1, "6:40"}).version, static_cast<uint32>(5));
		}
	}

	void PublishKindTest()
	{
		MemoryStore store;
		Seed(store);
		const int ensures = store.ensures, begin_reads = store.begin_reads;

		// hs-control's transaction: it writes the change set's rows, then runs the publish in it
		std::string error;
		TEST_ASSERT(store.Begin(error));
		store.staged.source[1].payload = SpellLine(40, "Scorch");

		auto sink_calls = std::make_shared<int>(0);
		hs::content::SetAuditSink([sink_calls](Database&, const hs::content::AppliedVersion&, std::string&) {
			++*sink_calls;
			return true;
		});
		auto out = hs::content::RunApply(store, Input(Kind::Publish, 1));
		hs::content::SetAuditSink({});

		TEST_ASSERT(out.ok);
		TEST_ASSERT(out.changed);
		// its reads saw the uncommitted edit
		TEST_ASSERT_EQUALS(out.next.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(out.changes.changed, static_cast<size_t>(1));
		TEST_ASSERT(store.read_in_snapshot);
		// no DDL, no snapshot of its own, no begin or commit: still the caller's transaction
		TEST_ASSERT_EQUALS(store.ensures, ensures);
		TEST_ASSERT_EQUALS(store.begin_reads, begin_reads);
		TEST_ASSERT(store.in_txn);
		TEST_ASSERT_EQUALS(store.commits, 1); // the seed's
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(store.staged.journal.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(*sink_calls, 0); // hs-control writes its own audit rows
		TEST_ASSERT(out.full == nullptr);   // hs-control serves nothing
		TEST_ASSERT_EQUALS(store.locks, 0); // it holds the lock itself

		// nothing commits until the caller does
		TEST_ASSERT(store.Commit(error));
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));

		// every publish is one version, even with no differences
		TEST_ASSERT(store.Begin(error));
		auto same = hs::content::RunApply(store, Input(Kind::Publish, 2));
		TEST_ASSERT(same.ok);
		TEST_ASSERT(same.changed);
		TEST_ASSERT_EQUALS(same.next.version, static_cast<uint32>(3));
		TEST_ASSERT(same.changes.keys.empty());
		// a caller that rolls back leaves nothing
		store.Rollback();
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));

		// a refused publish writes nothing and never rolls back the caller's transaction itself
		TEST_ASSERT(store.Begin(error));
		store.staged.source.push_back(hs::content::SpellRow(50000, SpellLine(50000, "x")));
		const int rollbacks = store.rollbacks;
		auto      refused   = hs::content::RunApply(store, Input(Kind::Publish, 2));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT(!refused.restored.has_value());
		TEST_ASSERT_EQUALS(store.rollbacks, rollbacks);
		TEST_ASSERT(store.in_txn);
		store.Rollback();
	}

	void AuditSinkTest()
	{
		MemoryStore store;
		Seed(store);
		store.committed.source[1].payload = SpellLine(40, "Scorch");

		// a sink that refuses fails the apply: no journal row, rolled back
		hs::content::SetAuditSink([](Database&, const hs::content::AppliedVersion&, std::string& error) {
			error = "the audit log is full";
			return false;
		});
		auto refused = hs::content::RunApply(store, Input(Kind::Apply, 1));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT(refused.error.find("the audit log is full") != std::string::npos);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(store.committed.journal.rows.at({2, "40"}).version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(store.rollbacks, 1);

		// a sink that takes it sees the version, inside the transaction, after the journal rows
		hs::content::AppliedVersion seen;
		bool                        in_txn = false;
		uint32                      journaled = 0;
		hs::content::SetAuditSink([&](Database&, const hs::content::AppliedVersion& v, std::string&) {
			seen      = v;
			in_txn    = store.in_txn;
			journaled = store.staged.journal.version;
			return true;
		});
		auto out = hs::content::RunApply(store, Input(Kind::Apply, 1));
		TEST_ASSERT(out.ok);
		TEST_ASSERT(in_txn);
		TEST_ASSERT_EQUALS(journaled, static_cast<uint32>(2));
		TEST_ASSERT(seen.kind == Kind::Apply);
		TEST_ASSERT_EQUALS(seen.who, std::string("Tester"));
		TEST_ASSERT_EQUALS(seen.note, std::string("a note"));
		TEST_ASSERT_EQUALS(seen.set_id, kSet);
		TEST_ASSERT_EQUALS(seen.version, static_cast<uint32>(2));
		TEST_ASSERT_EQUALS(seen.from_version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(seen.changed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(seen.keys.size(), static_cast<size_t>(1));
		TEST_ASSERT(out.audit.version == 2);

		// not for a check, an adopt, or an apply that changed nothing
		int calls = 0;
		hs::content::SetAuditSink([&](Database&, const hs::content::AppliedVersion&, std::string&) {
			++calls;
			return true;
		});
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Check, 2)).ok);
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Adopt, 1)).ok);
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Apply, 2)).ok);
		TEST_ASSERT_EQUALS(calls, 0);
		// boot is audited
		store.committed.source[1].payload = SpellLine(40, "Blaze");
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Boot, 2)).ok);
		TEST_ASSERT_EQUALS(calls, 1);
		hs::content::SetAuditSink({});
		TEST_ASSERT(!hs::content::GetAuditSink());
	}

	void CheckKindTest()
	{
		MemoryStore store;
		Seed(store);
		store.committed.source[1].payload = SpellLine(40, "Scorch");
		const int begins = store.begins;

		auto out = hs::content::RunApply(store, Input(Kind::Check, 1));
		TEST_ASSERT(out.ok);
		TEST_ASSERT(out.changed);
		TEST_ASSERT_EQUALS(out.changes.changed, static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(store.begins, begins);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(1));
		TEST_ASSERT(out.full == nullptr);
		TEST_ASSERT(out.message.find("would make version 2") != std::string::npos);

		hs::content::Feed feed;
		auto              result = feed.Adopt(std::move(out));
		TEST_ASSERT(result.ok);
		TEST_ASSERT(!result.changed);
		TEST_ASSERT(!feed.Loaded());

		// a check that fails never restores or marks, even before the feed serves
		store.committed.source.push_back(hs::content::SpellRow(50000, SpellLine(50000, "x")));
		auto bad = hs::content::RunApply(store, Input(Kind::Check, 0, false));
		TEST_ASSERT(!bad.ok);
		TEST_ASSERT(!bad.restored.has_value());
		TEST_ASSERT_EQUALS(store.marks, 0);
		TEST_ASSERT_EQUALS(bad.problems.size(), static_cast<size_t>(1));
	}

	void ApplierLockTest()
	{
		auto  owned = std::make_unique<MemoryStore>();
		auto& store = *owned;
		store.committed.source = Source();
		hs::content::Applier applier(std::move(owned));

		// the lock is held by a publish: answered at once, nothing read
		store.lock_answer = 0;
		hs::content::ApplyOutput got;
		bool                     called = false;
		applier.Post(Input(Kind::Apply), [&](hs::content::ApplyOutput&& out) {
			got    = std::move(out);
			called = true;
		});
		TEST_ASSERT(!called); // only through Poll
		TEST_ASSERT_EQUALS(applier.Poll(), static_cast<size_t>(1));
		TEST_ASSERT(called);
		TEST_ASSERT(got.busy);
		TEST_ASSERT(!got.ok);
		TEST_ASSERT(got.message.find("being published") != std::string::npos);
		TEST_ASSERT_EQUALS(store.begin_reads, 0);
		TEST_ASSERT_EQUALS(store.unlocks, 0);
		{
			hs::content::Feed feed;
			auto              result = feed.Adopt(std::move(got));
			TEST_ASSERT(result.busy);
			TEST_ASSERT(result.message.find("Content not applied: content is being published") == 0);
			TEST_ASSERT(!feed.Loaded());
		}

		// an adopt takes no lock
		applier.Post(Input(Kind::Adopt), {});
		applier.Poll();
		TEST_ASSERT_EQUALS(store.locks, 1);

		// the lock free: applied, and the lock given back
		store.lock_answer = 1;
		auto out          = applier.RunNow(Input(Kind::Boot, 0, false));
		TEST_ASSERT(out.ok);
		TEST_ASSERT_EQUALS(store.locks, 2);
		TEST_ASSERT_EQUALS(store.unlocks, 1);
		TEST_ASSERT(applier.Idle());
		TEST_ASSERT(!applier.Applying());

		// a lock error is not "busy"
		store.lock_answer = -1;
		auto err          = applier.RunNow(Input(Kind::Apply, 1));
		TEST_ASSERT(!err.ok);
		TEST_ASSERT(!err.busy);
	}

	void ApplierThreadTest()
	{
		auto  owned = std::make_unique<MemoryStore>();
		auto& store = *owned;
		store.committed.source = Source();

		std::promise<void> entered;
		std::promise<void> release;
		auto               release_future = release.get_future().share();
		std::atomic<int>   reads{0};
		store.on_read = [&] {
			if (reads++ == 0) {
				entered.set_value();
				release_future.wait();
			}
		};

		hs::content::Applier applier(std::move(owned));
		applier.Start();

		const auto main_thread = std::this_thread::get_id();
		std::vector<hs::content::ApplyOutput> results;
		std::vector<std::thread::id>          threads;
		const auto collect = [&](hs::content::ApplyOutput&& out) {
			threads.push_back(std::this_thread::get_id());
			results.push_back(std::move(out));
		};

		applier.Post(Input(Kind::Apply, 0, false), collect);
		entered.get_future().wait(); // the first is running on the worker
		TEST_ASSERT(applier.Applying());

		// a second apply while one runs: answered at once; an adopt waits its turn
		applier.Post(Input(Kind::Apply, 0, false), collect);
		applier.Post(Input(Kind::Adopt, 0, false), collect);
		TEST_ASSERT_EQUALS(applier.Poll(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(results.size(), static_cast<size_t>(1));
		TEST_ASSERT(results[0].busy);
		TEST_ASSERT(results[0].message.find("an apply is running") != std::string::npos);

		release.set_value();
		for (int i = 0; i < 500 && !applier.Idle(); ++i) {
			applier.Poll();
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		applier.Poll();
		TEST_ASSERT(applier.Idle());
		TEST_ASSERT_EQUALS(results.size(), static_cast<size_t>(3));
		TEST_ASSERT(results[1].ok);
		TEST_ASSERT(results[1].kind == Kind::Apply);
		TEST_ASSERT_EQUALS(results[1].next.version, static_cast<uint32>(1));
		TEST_ASSERT(results[2].kind == Kind::Adopt);
		TEST_ASSERT(results[2].changed); // it ran after the apply journaled version 1
		for (const auto& id : threads) {
			TEST_ASSERT(id == main_thread); // results are handed back on the thread that polls
		}
		TEST_ASSERT_EQUALS(store.locks, 1);
		TEST_ASSERT_EQUALS(store.unlocks, 1);
		applier.Stop();
	}
	// The journal ahead of what world serves (a publish world never adopted): an apply serves the journal's version
	// and names every row from the served version up, not only what it journaled itself.
	void JournalAheadTest()
	{
		MemoryStore store;
		Seed(store);
		hs::content::Feed feed;
		TEST_ASSERT(feed.Adopt(hs::content::RunApply(store, Input(Kind::Adopt, 0, false))).ok);
		TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(1));

		// hs-control publishes version 2 (spell 40 renamed, zone 2 renamed); world never hears of it
		std::string error;
		TEST_ASSERT(store.Begin(error));
		store.staged.source[1].payload = SpellLine(40, "Scorch");
		store.staged.source.back()     = hs::content::ZoneRow(2, "qeynos2", "Qeynos North", 0);
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Publish, 1)).ok);
		TEST_ASSERT(store.Commit(error));
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));

		// a GM's apply: the source matches the journal, so nothing is journaled, but world moves from 1 to 2
		{
			const int begins = store.begins;
			auto      out    = hs::content::RunApply(store, Input(Kind::Apply, 1));
			TEST_ASSERT(out.ok);
			TEST_ASSERT(!out.changed);
			TEST_ASSERT(!hs::content::WroteAuditedVersion(out)); // no row: hs-control's content.apply writes its own
			TEST_ASSERT_EQUALS(out.journal_version, static_cast<uint32>(2));
			TEST_ASSERT_EQUALS(out.journal_set, kSet);
			TEST_ASSERT_EQUALS(store.begins, begins);

			auto result = feed.Adopt(std::move(out));
			TEST_ASSERT(result.ok);
			TEST_ASSERT(result.changed);
			TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(2));
			TEST_ASSERT_EQUALS(result.changes.keys.size(), static_cast<size_t>(2));
			TEST_ASSERT(result.changes.domains & hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_SPELLS));
			TEST_ASSERT(result.changes.domains & hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_ZONES));
			TEST_ASSERT_EQUALS(result.changes.SpellIds().size(), static_cast<size_t>(1));
			TEST_ASSERT(result.message.find("Content unchanged since the journal's version 2") == 0);
			TEST_ASSERT(result.message.find("(set ") != std::string::npos);
		}

		// again with an apply that moves too: served 2, publish 3 (spell 41), then an edit (string 40) applied as 4
		TEST_ASSERT(store.Begin(error));
		store.staged.source[2].payload = SpellLine(41, "Frost");
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Publish, 2)).ok);
		TEST_ASSERT(store.Commit(error));
		store.committed.source[0].payload = "Burns the target badly.";
		{
			auto out = hs::content::RunApply(store, Input(Kind::Apply, 2));
			TEST_ASSERT(out.ok);
			TEST_ASSERT(out.changed);
			TEST_ASSERT(hs::content::WroteAuditedVersion(out)); // version 4 was written with its row
			TEST_ASSERT_EQUALS(out.next.version, static_cast<uint32>(4));
			TEST_ASSERT_EQUALS(out.changes.keys.size(), static_cast<size_t>(1)); // what 4 journaled
			TEST_ASSERT_EQUALS(out.audit.from_version, static_cast<uint32>(3));

			auto result = feed.Adopt(std::move(out));
			TEST_ASSERT(result.changed);
			TEST_ASSERT_EQUALS(feed.Version(), static_cast<uint32>(4));
			TEST_ASSERT_EQUALS(result.changes.keys.size(), static_cast<size_t>(2)); // 3's spell and 4's string
			TEST_ASSERT(result.changes.domains & hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_SPELLS));
			TEST_ASSERT(result.message.find("Content applied: version 4") == 0);
		}

		// served equal to the journal: the worker's changes are used as they are
		store.committed.source[1].payload = SpellLine(40, "Blaze");
		{
			auto out = hs::content::RunApply(store, Input(Kind::Apply, 4));
			TEST_ASSERT_EQUALS(out.changes.keys.size(), static_cast<size_t>(1));
			auto result = feed.Adopt(std::move(out));
			TEST_ASSERT(result.changed);
			TEST_ASSERT_EQUALS(result.changes.keys.size(), static_cast<size_t>(1));
		}
	}

	// A connection lost and opened again during the read: the read is not one moment and a lock kind lost its lock;
	// nothing is journaled, restored or marked.
	void SessionLostTest()
	{
		MemoryStore store;
		Seed(store);
		store.committed.source[1].payload = SpellLine(40, "Scorch");
		store.session_lost = true;

		const int begins = store.begins, marks = store.marks;
		auto      out    = hs::content::RunApply(store, Input(Kind::Apply, 1));
		TEST_ASSERT(!out.ok);
		TEST_ASSERT(out.error.find("opened again") != std::string::npos);
		TEST_ASSERT_EQUALS(store.begins, begins);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(1));
		TEST_ASSERT_EQUALS(store.end_reads, store.begin_reads);

		// at boot: no Restore from a read that is not one moment, no marks
		auto boot = hs::content::RunApply(store, Input(Kind::Boot, 0, false));
		TEST_ASSERT(!boot.ok);
		TEST_ASSERT(!boot.restored.has_value());
		TEST_ASSERT_EQUALS(store.marks, marks);

		// an adopt neither
		auto adopt = hs::content::RunApply(store, Input(Kind::Adopt, 0, false));
		TEST_ASSERT(!adopt.ok);
		TEST_ASSERT_EQUALS(store.marks, marks);

		// a publish runs in hs-control's transaction, on its own session: not asked
		std::string error;
		TEST_ASSERT(store.Begin(error));
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Publish, 1)).ok);
		store.Rollback();

		store.session_lost = false;
		TEST_ASSERT(hs::content::RunApply(store, Input(Kind::Apply, 1)).ok);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));
	}

	// The apply worker logs to the console and file only (EQEmuLogSys::MarkWorkerThread), and the handler registry
	// is frozen once the worker may read it.
	void WorkerThreadTest()
	{
		TEST_ASSERT(!EQEmuLogSys::OnWorkerThread());

		auto  owned = std::make_unique<MemoryStore>();
		auto& store = *owned;
		store.committed.source = Source();
		std::atomic<int> marked{-1};
		store.on_read = [&] { marked = EQEmuLogSys::OnWorkerThread() ? 1 : 0; };

		hs::content::Applier applier(std::move(owned));
		applier.Start();
		applier.Post(Input(Kind::Apply, 0, false), {});
		for (int i = 0; i < 500 && !applier.Idle(); ++i) {
			applier.Poll();
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		applier.Stop();
		TEST_ASSERT_EQUALS(marked.load(), 1);
		TEST_ASSERT(!EQEmuLogSys::OnWorkerThread()); // thread-local: the main thread is not marked

		namespace c = hs::content;
		c::DomainHandler kits;
		kits.domain = c::kDomainKits;
		std::string error;
		c::FreezeDomainHandlers();
		TEST_ASSERT(c::DomainHandlersFrozen());
		TEST_ASSERT(!c::RegisterDomainHandler(kits, &error));
		TEST_ASSERT(error.find("at startup") != std::string::npos);
		TEST_ASSERT(c::FindDomainHandler(c::kDomainKits) == nullptr);
		c::FreezeDomainHandlers(false);
		TEST_ASSERT(c::RegisterDomainHandler(kits, &error));
		c::FreezeDomainHandlers();
		c::UnregisterDomainHandler(c::kDomainKits); // refused while frozen
		TEST_ASSERT(c::FindDomainHandler(c::kDomainKits) != nullptr);
		c::FreezeDomainHandlers(false);
		c::UnregisterDomainHandler(c::kDomainKits);
		TEST_ASSERT(c::FindDomainHandler(c::kDomainKits) == nullptr);
	}
	// The test hold (Applier::SetTestHold, hailstorm.json testing.content_apply_hold_ms): off by default; when set,
	// a job on the worker waits with the publish lock held before it reads, Applying() stays true meanwhile, the
	// boot (RunNow) never waits, the value is capped, and Stop cuts a hold short.
	void TestHoldTest()
	{
		using namespace std::chrono;
		using Clock = steady_clock;

		{
			hs::content::Applier applier(std::make_unique<MemoryStore>());
			TEST_ASSERT(applier.TestHold().count() == 0);
			applier.SetTestHold(milliseconds{-5});
			TEST_ASSERT(applier.TestHold().count() == 0);
			applier.SetTestHold(hours{1});
			TEST_ASSERT(applier.TestHold() == hs::content::Applier::kMaxTestHold);
		}

		auto  owned = std::make_unique<MemoryStore>();
		auto& store = *owned;
		store.committed.source = Source();
		std::atomic<int> locks_at_read{-1};
		Clock::time_point read_at{}; // written on the worker, read after its result came back through Poll
		store.on_read = [&] {
			read_at       = Clock::now();
			locks_at_read = store.locks - store.unlocks;
		};

		hs::content::Applier applier(std::move(owned));
		applier.SetTestHold(milliseconds{300});

		// the boot runs on the caller, never held
		auto start = Clock::now();
		TEST_ASSERT(applier.RunNow(Input(Kind::Boot, 0, false)).ok);
		TEST_ASSERT(Clock::now() - start < milliseconds{250});

		// a job on the worker: held with the lock taken, before the read; applying all along
		applier.Start();
		store.committed.source[1].payload = SpellLine(40, "Scorch");
		std::atomic<bool> done{false};
		hs::content::ApplyOutput got;
		start = Clock::now();
		applier.Post(Input(Kind::Apply, 1), [&](hs::content::ApplyOutput&& out) {
			got  = std::move(out);
			done = true;
		});
		std::this_thread::sleep_for(milliseconds{100});
		applier.Poll();
		TEST_ASSERT(!done);
		TEST_ASSERT(applier.Applying());
		// a second apply meanwhile is refused at once, as with any running apply
		bool refused = false;
		applier.Post(Input(Kind::Apply, 1), [&](hs::content::ApplyOutput&& out) { refused = out.busy; });
		for (int i = 0; i < 500 && !done; ++i) {
			applier.Poll();
			std::this_thread::sleep_for(milliseconds{10});
		}
		TEST_ASSERT(refused);
		TEST_ASSERT(done);
		TEST_ASSERT(got.ok);
		TEST_ASSERT(got.changed);
		TEST_ASSERT(read_at - start >= milliseconds{300});
		TEST_ASSERT_EQUALS(locks_at_read.load(), 1); // the lock was held through the hold and the read
		TEST_ASSERT(!applier.Applying());

		// Stop during a hold ends it at once
		applier.SetTestHold(hs::content::Applier::kMaxTestHold);
		applier.Post(Input(Kind::Apply, 2), {});
		std::this_thread::sleep_for(milliseconds{50});
		start = Clock::now();
		applier.Stop();
		TEST_ASSERT(Clock::now() - start < seconds{5});
		TEST_ASSERT_EQUALS(store.locks, store.unlocks);
	}
	// A deploy's publish hold (slice D5-6b, hot-patch-ops.md 4.5): an apply that makes a registry version is refused
	// with the hold's message and leaves nothing changed; one that changes only other domains goes on
	void DeployHoldTest()
	{
		MemoryStore store;
		store.hold = "content publishes are held by deploy 4 (deploy aaa -> bbb)";
		// the first apply of a set makes a registry version: refused
		store.committed.source = Source();
		auto refused = hs::content::RunApply(store, Input(Kind::Apply));
		TEST_ASSERT(!refused.ok);
		TEST_ASSERT_EQUALS(refused.held_by, store.hold);
		TEST_ASSERT(refused.error.find("deploy 4") != std::string::npos);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(0));
		TEST_ASSERT_EQUALS(store.commits, 0);

		store.hold.clear();
		Seed(store);
		store.hold = "content publishes are held by deploy 4";
		// a zone row only: no registry version, not held
		store.committed.source.push_back(hs::content::ZoneRow(3, "qeynos", "South Qeynos", 0));
		auto zones = hs::content::RunApply(store, Input(Kind::Apply, 1));
		TEST_ASSERT(zones.ok);
		TEST_ASSERT(zones.held_by.empty());
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));
		// a spell: held
		const int reads = store.hold_reads;
		store.committed.source.push_back(hs::content::SpellRow(42, SpellLine(42, "Freeze")));
		auto spells = hs::content::RunApply(store, Input(Kind::Apply, 2));
		TEST_ASSERT(!spells.ok);
		TEST_ASSERT_EQUALS(spells.held_by, store.hold);
		TEST_ASSERT(store.hold_reads > reads);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(2));
		// a check is never held (it writes nothing)
		auto check = hs::content::RunApply(store, Input(Kind::Check, 2));
		TEST_ASSERT(check.held_by.empty());
		// the hold gone: it goes through
		store.hold.clear();
		auto after = hs::content::RunApply(store, Input(Kind::Apply, 2));
		TEST_ASSERT(after.ok);
		TEST_ASSERT_EQUALS(store.committed.journal.version, static_cast<uint32>(3));
	}
};
