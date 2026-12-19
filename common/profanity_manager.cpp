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
#include "profanity_manager.h"

#include "common/dbcore.h"
#include "common/eqemu_logsys.h"
#include "common/hs_snapshot.h"
#include "common/strings.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>

// host-shared (zone-hosts.md 3.10, H5-3d): readers take the current list, writers publish a new one
static hs::Snapshot<EQ::ProfanityManager::List> profanity_list{std::make_shared<const EQ::ProfanityManager::List>()};
// one writer at a time: a load or an edit reads the current list, changes a copy and publishes it
static std::mutex profanity_write_mutex;
// set by an edit made here; the first refresh world sends back for it is skipped (the list here is already new)
static std::atomic<bool> update_originator_flag{false};

bool EQ::ProfanityManager::LoadProfanityList(DBcore *db) {
	if (update_originator_flag.exchange(false)) {
		return true;
	}

	if (!load_database_entries(db)) {
		return false;
	}

	return true;
}

bool EQ::ProfanityManager::UpdateProfanityList(DBcore *db) {
	if (!load_database_entries(db)) {
		return false;
	}

	update_originator_flag = true;

	return true;
}

bool EQ::ProfanityManager::DeleteProfanityList(DBcore *db) {
	if (!clear_database_entries(db))
		return false;

	update_originator_flag = true;

	return true;
}

bool EQ::ProfanityManager::AddProfanity(DBcore *db, std::string profanity) {
	if (!db || profanity.empty()) {
		return false;
	}

	std::string entry = Strings::ToLower(profanity);

	std::lock_guard<std::mutex> lock(profanity_write_mutex);
	auto current = profanity_list.Get();
	if (check_for_existing_entry(*current, entry)) {
		return true;
	}

	if (entry.length() < REDACTION_LENGTH_MIN) {
		return false;
	}

	List next = *current;
	next.push_back(entry);
	profanity_list.Publish(std::move(next));

	// the lowercased entry, as the list holds it, escaped: a GM's word reaches SQL (H5-3d review)
	auto query = fmt::format(
		"REPLACE INTO `profanity_list` (`word`) VALUES ('{}')",
		Strings::Escape(entry)
	);
	auto results = db->QueryDatabase(query);

	if (!results.Success()) {
		return false;
	}

	update_originator_flag = true;

	return true;
}

bool EQ::ProfanityManager::RemoveProfanity(DBcore *db, std::string profanity) {
	if (!db || profanity.empty()) {
		return false;
	}

	std::string entry = Strings::ToLower(profanity);

	std::lock_guard<std::mutex> lock(profanity_write_mutex);
	auto current = profanity_list.Get();
	if (!check_for_existing_entry(*current, entry)) {
		return true;
	}

	List next = *current;
	next.remove(entry);
	profanity_list.Publish(std::move(next));

	auto query = fmt::format(
		"DELETE FROM `profanity_list` WHERE `word` = '{}'",
		Strings::Escape(entry)
	);
	auto results = db->QueryDatabase(query);

	if (!results.Success()) {
		return false;
	}

	update_originator_flag = true;

	return true;
}

void EQ::ProfanityManager::RedactMessage(char *message) {
	if (!message) {
		return;
	}

	std::string test_message = Strings::ToLower(message);
	// hard-coded max length based on channel message buffer size (4096 bytes)..
	// ..will need to change or remove if other sources are used for redaction
	if (test_message.length() < REDACTION_LENGTH_MIN || test_message.length() >= 4096) {
		return;
	}

	const auto list = profanity_list.Get();
	for (const auto &iter : *list) { // consider adding textlink checks if it becomes an issue
		size_t pos = 0;
		size_t start_pos = 0;

		while (pos != std::string::npos) {
			pos = test_message.find(iter, start_pos);
			if (pos == std::string::npos) {
				continue;
			}

			if (
				(pos + iter.length()) == test_message.length() ||
				!isalpha(test_message.at(pos + iter.length()))
			) {
				if (pos == 0 || !isalpha(test_message.at(pos - 1))) {
					memset((message + pos), REDACTION_CHARACTER, iter.length());
				}
			}

			start_pos = (pos + iter.length());
		}
	}
}

void EQ::ProfanityManager::RedactMessage(std::string &message) {
	if (message.length() < REDACTION_LENGTH_MIN || message.length() >= 4096) {
		return;
	}

	std::string test_message = Strings::ToLower(message);

	const auto list = profanity_list.Get();
	for (const auto &iter : *list) {
		size_t pos = 0;
		size_t start_pos = 0;

		while (pos != std::string::npos) {
			pos = test_message.find(iter, start_pos);
			if (pos == std::string::npos) {
				continue;
			}

			if (
				(pos + iter.length()) == test_message.length() ||
				!isalpha(test_message.at(pos + iter.length()))
			) {
				if (pos == 0 || !isalpha(test_message.at(pos - 1))) {
					message.replace(pos, iter.length(), iter.length(), REDACTION_CHARACTER);
				}
			}

			start_pos = (pos + iter.length());
		}
	}
}


bool EQ::ProfanityManager::ContainsCensoredLanguage(const std::string &message) {
	if (message.length() < REDACTION_LENGTH_MIN || message.length() >= 4096) {
		return false;
	}

	std::string test_message = Strings::ToLower(message);

	const auto list = profanity_list.Get();
	for (const auto &iter : *list) {
		if (test_message.find(iter) != std::string::npos) {
			return true;
		}
	}

	return false;
}

std::shared_ptr<const EQ::ProfanityManager::List> EQ::ProfanityManager::GetProfanityList() {
	return profanity_list.Get();
}

void EQ::ProfanityManager::SetProfanityListForTest(List list) {
	std::lock_guard<std::mutex> lock(profanity_write_mutex);
	profanity_list.Publish(std::move(list));
}

bool EQ::ProfanityManager::IsCensorshipActive() {
	return !profanity_list.Get()->empty();
}

bool EQ::ProfanityManager::load_database_entries(DBcore *db) {
	if (!db) {
		return false;
	}

	// the read and the publish under the writer mutex: an edit on another zone thread of the host (AddProfanity,
	// RemoveProfanity) then lands either before the read, which sees it, or after the publish, on top of the loaded
	// list; never between them, where this load would publish a list without it (H5-3d review)
	std::lock_guard<std::mutex> lock(profanity_write_mutex);

	std::string query = "SELECT `word` FROM `profanity_list`";
	auto results = db->QueryDatabase(query);
	if (!results.Success()) {
		// as before, a failed read leaves the list empty
		profanity_list.Publish(List{});
		return false;
	}

	List next;
	for (auto row : results) {
		std::string entry = Strings::ToLower(row[0]);
		if (entry.length() >= REDACTION_LENGTH_MIN) {
			if (!check_for_existing_entry(next, entry)) {
				next.push_back(entry);
			}
		}
	}

	const auto count = next.size();
	profanity_list.Publish(std::move(next));

	LogInfo("Loaded [{}] profanity entries", Strings::Commify(count));

	return true;
}

bool EQ::ProfanityManager::clear_database_entries(DBcore *db) {
	if (!db) {
		return false;
	}

	// the publish and the delete under the writer mutex, as an edit's (an edit between them would be in the
	// database's list and not in the published one, or the reverse)
	std::lock_guard<std::mutex> lock(profanity_write_mutex);
	profanity_list.Publish(List{});

	std::string query = "DELETE FROM `profanity_list`";
	auto results = db->QueryDatabase(query);

	if (!results.Success()) {
		return false;
	}

	return true;
}

bool EQ::ProfanityManager::check_for_existing_entry(const List &list, const std::string& profanity) {
	if (profanity.empty()) {
		return false;
	}

	for (const auto &iter : list) {
		if (!iter.compare(profanity)) {
			return true;
		}
	}

	return false;
}
