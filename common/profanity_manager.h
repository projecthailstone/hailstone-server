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

#include "fmt/format.h"
#include <list>
#include <memory>
#include <string>

class DBcore;

namespace EQ
{
	// The profanity list is host-shared (zone-hosts.md 3.10, slice H5-3d): one list per process, read by every zone
	// thread of a host for every chat message. It is an immutable snapshot (hs::Snapshot): a reader takes the
	// current list and keeps it while it redacts; a load or an edit builds a new list and publishes it, one writer at
	// a time (a mutex). A reload asked by world is applied once per host (hs::host_shared::ProfanityList).
	class ProfanityManager {
	public:
		using List = std::list<std::string>;

		static bool LoadProfanityList(DBcore *db);
		static bool UpdateProfanityList(DBcore *db);
		static bool DeleteProfanityList(DBcore *db);

		static bool AddProfanity(DBcore *db, std::string profanity);
		static bool RemoveProfanity(DBcore *db, std::string profanity);
		
		static void RedactMessage(char *message);
		static void RedactMessage(std::string &message);

		static bool ContainsCensoredLanguage(const std::string &message);

		// the current list, kept alive for as long as the caller holds it
		static std::shared_ptr<const List> GetProfanityList();

		// replaces the list without a database (tests)
		static void SetProfanityListForTest(List list);

		static bool IsCensorshipActive();

		static const char REDACTION_CHARACTER = '*';
		static const int REDACTION_LENGTH_MIN = 3;

	private:
		static bool load_database_entries(DBcore *db);
		static bool clear_database_entries(DBcore *db);
		static bool check_for_existing_entry(const List &list, const std::string& profanity);
		
	};

} /*EQEmu*/
