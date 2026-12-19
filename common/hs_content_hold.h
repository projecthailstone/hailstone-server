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

// The content publish hold (docs/server/hot-patch-ops.md 4.5 point 6 and 13.2, slice D5-6b): while a deploy runs
// two releases whose content layouts differ, no new registry version may be made, so that no content version exists
// for only one of the two layouts. The hold is a row of hs_content_holds in the content database (custom migration
// 38), not a held lock: a GET_LOCK held for the whole deploy would be lost silently by any hs-control restart or
// reconnect. The deploy takes the publish lock (GET_LOCK('hs_content_publish', 10)) only to write or delete the row,
// so no publish is half done when the hold starts; every writer that makes a registry version reads the table under
// that lock (common/content_apply.cpp, RunApply) and refuses while a row exists.

#include <cstdint>
#include <string>
#include <vector>

class Database;

namespace hs::content_hold {

// Custom migration 38 (common/database/database_update_manifest_custom.h), content schema.
extern const char* const kMigrationCheck;
extern const char* const kCreateSql;

// The row a deploy holds publishes with (the primary key `name`).
constexpr const char* kDeployHold = "deploy";
// How long the deploy waits for a publish that is running when it takes or drops the hold (4.5).
constexpr int kLockSeconds = 10;

struct Hold {
	std::string name;
	std::string reason;
	uint64_t    deploy_id = 0;
	std::string since; // the DB's NOW(3) when it was taken
};

// What a held writer answers: "content publishes are held by deploy 12 (...)".
std::string HeldMessage(const Hold& hold);
// The holds' message ("" when there is none): the first hold's, and how many more.
std::string HeldMessage(const std::vector<Hold>& holds);

// Reads every row. A database without the table (migration 38 not applied: a server without step 5's deploys) has no
// hold: true with `out` empty. False with `error` on any other failure.
bool Read(Database& db, std::vector<Hold>& out, std::string& error);

enum class TakeResult { Taken, Busy, HeldByOther, Failed };
// Under GET_LOCK('hs_content_publish', lock_seconds): inserts (or keeps) the row `deploy` for `deploy_id`, then
// releases the lock. Busy: a publish held the lock all that time (try again). HeldByOther: the row names another
// deploy (`error` says which). Taking it twice for the same deploy is Taken (a resumed deploy).
TakeResult Take(Database& db, uint64_t deploy_id, const std::string& reason, std::string& error,
                int lock_seconds = kLockSeconds);
// Under the same lock: deletes the row `deploy` when it names `deploy_id` (another deploy's row stays). True also when
// there was none; false with `error` when the lock could not be taken or the delete failed.
bool Release(Database& db, uint64_t deploy_id, std::string& error, int lock_seconds = kLockSeconds);

// The statements, for the unit tests (an `escape` for the strings).
std::string InsertSql(uint64_t deploy_id, const std::string& escaped_reason);
std::string DeleteSql(uint64_t deploy_id);

} // namespace hs::content_hold
