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
#pragma once

// The quest data editor contract (docs/server/quest-data.md section 9, slice Q9).
//
// One quest is one document, its canonical JSON (quest_data_store.h), and its base_hash is the SHA-256 of those
// bytes (lower-case hex): the optimistic lock of every editor, the same rule as management.md's change set rows.
//
// Two writers of drafts outside a publish use this file:
//   - world quest-data:put FILE --base=HASH|new and quest-data:delete NAME --base=HASH (Edit below): under the
//     publish lock (GET_LOCK('hs_content_publish', 10)), in one strict transaction that reads the draft FOR UPDATE,
//     refuses a stale base, writes the draft and its hs_audit_log row (quest_data.put / quest_data.delete, with the
//     canonical JSON before and after), then commits: both or neither;
//   - quests:import (common/database/script_store.cpp): one quest_data.import audit row per quest it adds, changes
//     or removes, in the import's transaction (ImportAuditEntry).
// And hs-control's change sets hold quests as rows of the hs_quest document descriptor (RegisterQuestTable): its
// hooks read the draft FOR UPDATE, canonicalize a request's document, and write or remove the draft inside the
// publish transaction, whose RunApply then compiles and journals it (domain 22) with every other row of the change
// set. Change sets follow the review rule (content_changes.h Decide): a content developer submits, an admin or
// owner approves and publishes.
//
// Drafts are not live: #content apply or an hs-control publish makes them so.

#include "common/content_changes.h"
#include "common/hs_audit.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class DBcore;

namespace hs::quests::data {

constexpr const char* kQuestTable = "hs_quest"; // the document descriptor's table name (and the audit target type)

// SHA-256 of a canonical document, 64 lower-case hex digits.
std::string BaseHash(std::string_view canonical);

// What an editor reads for a quest whose draft rows make no document (a "broken" draft: an older build or a hand
// edit; quest_data_store.h GetDraft with `broken`): {"broken":"<why>","name":"<name>"}. It is no quest document, so a
// put never leaves it unchanged; its BaseHash is the base that replaces (quest-data:put, a change set update) or
// removes (quest-data:delete, a change set delete) the broken draft. quest-data:get prints that hash with the reason;
// hs-control's read hook returns this document, so a change set row sees the same hash.
std::string BrokenDocument(const std::string& name, const std::string& why);

// What a put or delete is based on: a new quest (none of that name may exist) or the base_hash of the draft as read.
struct Base {
	bool        is_new = false;
	std::string hash; // 64 lower-case hex digits when !is_new
};
// "new", or 64 hex digits (any case). False with `error` otherwise.
bool ParseBase(std::string_view text, Base& out, std::string& error);

enum class EditKind { Put, Delete };

struct EditRequest {
	EditKind    kind = EditKind::Put;
	std::string document;            // Put: a quest document (any layout: it is canonicalized)
	std::string name;                // Delete: the quest
	Base        base;
	std::string by;                  // updated_by and the audit's admin_name (cut to 64)
	std::string source = "cli-local"; // the audit's source
};

enum class EditStatus {
	Written,   // the draft was written (or removed) with its audit row
	Unchanged, // a put of the document the draft already holds: nothing written, no audit row
	Conflict,  // the base does not match the draft now: nothing written
	Invalid,   // the document is not a valid quest document, or the name is not a quest name
	Failed,    // a database error, the lock, or the audit row: nothing written
};
const char* EditStatusName(EditStatus s); // "written", "unchanged", "conflict", "invalid", "failed"

struct EditResult {
	EditStatus                 status = EditStatus::Failed;
	std::string                name;
	std::optional<std::string> before;     // the draft's canonical JSON as read (none: no such quest)
	std::optional<std::string> after;      // what it holds after (none: removed, or a delete refused)
	std::string                after_hash; // BaseHash(*after): the next edit's base ("" when none)
	bool                       created = false;
	std::string                message;    // one line: why, or what was done
};

// The pure decision of an edit, from the request and the draft as read (FOR UPDATE): the canonical document, the
// base check (a stale hash, "new" for a quest that exists, a delete or update of a quest that does not), and
// whether anything is to be written. `result.status` is Written when it is to be written.
EditResult PlanEdit(const EditRequest& req, const std::optional<std::string>& current);

// The audit row of a written edit: action quest_data.put or quest_data.delete, target hs_quest:<name>, before and
// after the canonical JSON (absent: null).
hs::audit::Entry AuditEntryOf(const EditRequest& req, const EditResult& result);

// The audit row of one quest an import adds, changes or removes (action quest_data.import, source cli-local, target
// hs_quest {"name":"<name>"} as a change set's row; ScriptStore::DraftAudit builds its rows with this).
hs::audit::Entry ImportAuditEntry(
	const std::string& name, const std::optional<std::string>& before, const std::optional<std::string>& after,
	const std::string& by, const std::string& message
);

// What an edit does to the database: the SQL one runs on one connection (MakeSqlEditStore); the unit tests use one
// in memory (SetEditStoreFactory). Every draft call runs in the transaction Begin started; the document hooks use
// only the draft calls, inside hs-control's publish transaction.
class EditStore {
public:
	virtual ~EditStore() = default;
	// GET_LOCK('hs_content_publish', 10). False with `error` ("content is being published ...") when not taken.
	virtual bool Lock(std::string& error) = 0;
	virtual void Unlock() = 0;
	// A strict transaction; and that this session still holds the lock (a reconnect would have lost it).
	virtual bool Begin(std::string& error) = 0;
	virtual bool Commit(std::string& error) = 0;
	virtual void Rollback() = 0;
	// One draft's canonical JSON (found false, the call true, when there is none); for_update locks its hs_quest row.
	// A broken draft is found, and reads as BrokenDocument (the call true).
	virtual bool GetDraft(const std::string& name, bool for_update, std::string& json, bool& found, std::string& error) = 0;
	virtual bool WriteDraft(const std::string& canonical, const std::string& by, std::string& error) = 0;
	virtual bool DeleteDraft(const std::string& name, bool& existed, std::string& error) = 0;
	virtual bool WriteAudit(const hs::audit::Entry& entry, std::string& error) = 0;
};
using EditStoreFactory = std::function<std::unique_ptr<EditStore>(DBcore&)>;

std::unique_ptr<EditStore> MakeSqlEditStore(DBcore& db);
// Tests only: the store Edit(DBcore&) and the hs_quest hooks use from now on; an empty function puts the SQL one back.
void SetEditStoreFactory(EditStoreFactory factory);

// One put or delete, all or nothing: lock, transaction, read FOR UPDATE, PlanEdit, write the draft and its audit
// row, commit. Anything but Written and Unchanged leaves the drafts and the audit log as they were. hs_audit_log and
// the draft tables must exist (their CREATE TABLE would commit the transaction): the caller makes them first.
EditResult Edit(EditStore& store, const EditRequest& req);
EditResult Edit(DBcore& db, const EditRequest& req);

// ---- hs-control's document descriptor ----

// The hs_quest descriptor (section "quests", key "name", journaled as domain 22): its hooks read and write drafts
// through the edit store on the publish's connection; a request's document must be a valid quest document named as
// its key. Drafts written by a publish have updated_by "hs-control" (the audit rows name the admin).
hs::content::changes::TableInfo QuestTable();
// Registers it (hs-control's start, before any worker). Registering twice is an error.
bool RegisterQuestTable(std::string& error);

} // namespace hs::quests::data
