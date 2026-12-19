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
#include "common/hs_content_hold.h"

#include "common/database.h"
#include "common/strings.h"

#include "fmt/format.h"

namespace hs::content_hold {

const char* const kMigrationCheck = "SHOW TABLES LIKE 'hs_content_holds'";

const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_content_holds` (
  `name` varchar(32) NOT NULL COMMENT 'deploy: a deploy whose releases have different content layouts',
  `reason` varchar(255) NOT NULL DEFAULT '',
  `deploy_id` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'hs_deploys.id (player database)',
  `since` datetime(3) NOT NULL,
  PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

namespace {

constexpr const char* kLockName = "hs_content_publish"; // hs::content::kPublishLock
constexpr uint32_t    kNoSuchTable = 1146;               // ER_NO_SUCH_TABLE

// GET_LOCK on this connection: 1 taken, 0 busy, -1 failed
int Lock(Database& db, int seconds, std::string& error)
{
	auto r = db.QueryDatabase(fmt::format("SELECT GET_LOCK('{}', {})", kLockName, seconds), false);
	if (!r.Success() || r.RowCount() != 1) {
		error = fmt::format("the publish lock could not be asked for: {}", r.ErrorMessage());
		return -1;
	}
	auto row = r.begin();
	if (!row[0]) {
		error = "the publish lock could not be taken (GET_LOCK returned NULL)";
		return -1;
	}
	return Strings::ToInt(row[0]) == 1 ? 1 : 0;
}

void Unlock(Database& db)
{
	db.QueryDatabase(fmt::format("SELECT RELEASE_LOCK('{}')", kLockName), false);
}

} // namespace

std::string HeldMessage(const Hold& hold)
{
	std::string out = hold.name == kDeployHold && hold.deploy_id
		? fmt::format("content publishes are held by deploy {}", hold.deploy_id)
		: fmt::format("content publishes are held ({})", hold.name);
	if (!hold.reason.empty()) {
		out += fmt::format(" ({})", hold.reason);
	}
	return out;
}

std::string HeldMessage(const std::vector<Hold>& holds)
{
	if (holds.empty()) {
		return "";
	}
	auto out = HeldMessage(holds.front());
	if (holds.size() > 1) {
		out += fmt::format(", and {} more hold(s)", holds.size() - 1);
	}
	return out;
}

bool Read(Database& db, std::vector<Hold>& out, std::string& error)
{
	out.clear();
	auto r = db.QueryDatabase(
		std::string("SELECT `name`, `reason`, `deploy_id`, `since` FROM `hs_content_holds` ORDER BY `since`"), false);
	if (!r.Success()) {
		if (r.ErrorNumber() == kNoSuchTable) {
			return true; // migration 38 not applied: nothing can hold publishes
		}
		error = fmt::format("hs_content_holds could not be read: {}", r.ErrorMessage());
		return false;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		Hold h;
		h.name      = row[0] ? row[0] : "";
		h.reason    = row[1] ? row[1] : "";
		h.deploy_id = row[2] ? Strings::ToUnsignedBigInt(row[2]) : 0;
		h.since     = row[3] ? row[3] : "";
		out.push_back(std::move(h));
	}
	return true;
}

std::string InsertSql(uint64_t deploy_id, const std::string& escaped_reason)
{
	return fmt::format(
		"INSERT INTO `hs_content_holds` (`name`, `reason`, `deploy_id`, `since`) VALUES ('{}', '{}', {}, NOW(3))",
		kDeployHold, escaped_reason, deploy_id);
}

std::string DeleteSql(uint64_t deploy_id)
{
	return fmt::format("DELETE FROM `hs_content_holds` WHERE `name` = '{}' AND `deploy_id` = {}", kDeployHold, deploy_id);
}

TakeResult Take(Database& db, uint64_t deploy_id, const std::string& reason, std::string& error, int lock_seconds)
{
	const int got = Lock(db, lock_seconds, error);
	if (got < 0) {
		return TakeResult::Failed;
	}
	if (got == 0) {
		error = "content is being published (lock hs_content_publish is held)";
		return TakeResult::Busy;
	}
	struct Release {
		Database& db;
		~Release() { Unlock(db); }
	} release{db};

	std::vector<Hold> holds;
	if (!Read(db, holds, error)) {
		return TakeResult::Failed;
	}
	for (const auto& h : holds) {
		if (h.name != kDeployHold) {
			continue;
		}
		if (h.deploy_id == deploy_id) {
			return TakeResult::Taken; // a resumed deploy: its hold is in place
		}
		error = fmt::format("{}: one deploy at a time", HeldMessage(h));
		return TakeResult::HeldByOther;
	}
	auto r = db.QueryDatabase(InsertSql(deploy_id, db.Escape(reason.substr(0, 255))), false);
	if (!r.Success()) {
		error = fmt::format("the hold could not be written: {}", r.ErrorMessage());
		return TakeResult::Failed;
	}
	return TakeResult::Taken;
}

bool Release(Database& db, uint64_t deploy_id, std::string& error, int lock_seconds)
{
	const int got = Lock(db, lock_seconds, error);
	if (got != 1) {
		if (got == 0) {
			error = "content is being published (lock hs_content_publish is held)";
		}
		return false;
	}
	auto r = db.QueryDatabase(DeleteSql(deploy_id), false);
	Unlock(db);
	if (!r.Success()) {
		if (r.ErrorNumber() == kNoSuchTable) {
			return true;
		}
		error = fmt::format("the hold could not be deleted: {}", r.ErrorMessage());
		return false;
	}
	return true;
}

} // namespace hs::content_hold
