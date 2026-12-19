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
#include "common/hs_named_lock.h"

#include "common/dbcore.h"

#include "fmt/format.h"

#include <cstdlib>
#include <cstring>

namespace hs::db {

const char* LockResultName(LockResult r)
{
	switch (r) {
		case LockResult::Taken:
			return "taken";
		case LockResult::HeldElsewhere:
			return "held elsewhere";
		case LockResult::Lost:
			return "lost";
		case LockResult::Free:
			return "free";
		case LockResult::Error:
			return "error";
	}
	return "?";
}

LockResult InterpretGetLock(const char* value)
{
	if (!value) {
		return LockResult::Error;
	}
	if (std::strcmp(value, "1") == 0) {
		return LockResult::Taken;
	}
	if (std::strcmp(value, "0") == 0) {
		return LockResult::HeldElsewhere;
	}
	return LockResult::Error;
}

LockOwner InterpretLockOwner(const char* holder, const char* me)
{
	if (!me || !*me) {
		return LockOwner::Unknown;
	}
	if (!holder) {
		return LockOwner::Free;
	}
	return std::strcmp(holder, me) == 0 ? LockOwner::Ours : LockOwner::Other;
}

bool ValidLockName(const std::string& name)
{
	if (name.empty() || name.size() > 64) {
		return false;
	}
	for (char c : name) {
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
		if (!ok) {
			return false;
		}
	}
	return true;
}

bool DBcoreLockConnection::QueryRow(const std::string& sql, std::vector<std::optional<std::string>>& row)
{
	row.clear();
	auto result = m_db.QueryDatabase(sql);
	if (!result.Success() || result.RowCount() != 1) {
		return false;
	}
	auto r = result.begin();
	for (uint32 i = 0; i < result.ColumnCount(); ++i) {
		if (r[i]) {
			row.emplace_back(std::string(r[i]));
		}
		else {
			row.emplace_back(std::nullopt);
		}
	}
	return true;
}

NamedLock::NamedLock(DBcore& db, std::string name, bool retake_when_free)
	: m_own(std::in_place, db)
	, m_conn(*m_own)
	, m_name(std::move(name))
	, m_retake_when_free(retake_when_free)
	, m_valid_name(ValidLockName(m_name))
{
}

NamedLock::NamedLock(LockConnection& conn, std::string name, bool retake_when_free)
	: m_conn(conn)
	, m_name(std::move(name))
	, m_retake_when_free(retake_when_free)
	, m_valid_name(ValidLockName(m_name))
{
}

namespace {

const char* Col(const std::vector<std::optional<std::string>>& row, size_t i)
{
	return i < row.size() && row[i] ? row[i]->c_str() : nullptr;
}

} // namespace

LockResult NamedLock::Take()
{
	if (!m_valid_name) {
		return LockResult::Error;
	}
	std::vector<std::optional<std::string>> row;
	if (!m_conn.QueryRow(fmt::format("SELECT GET_LOCK('{}', 0), CONNECTION_ID()", m_name), row)) {
		return LockResult::Error;
	}
	const auto r = InterpretGetLock(Col(row, 0));
	if (r == LockResult::Taken) {
		const char* id = Col(row, 1);
		m_held         = true;
		m_had          = true;
		m_conn_id      = id ? std::strtoull(id, nullptr, 10) : 0;
	}
	else if (r == LockResult::HeldElsewhere) {
		m_held = false;
	}
	return r;
}

LockResult NamedLock::Check(Conflict *conflict)
{
	if (conflict) {
		*conflict = {};
	}
	if (!m_valid_name) {
		return LockResult::Error;
	}
	std::vector<std::optional<std::string>> row;
	if (!m_conn.QueryRow(fmt::format("SELECT IS_USED_LOCK('{}'), CONNECTION_ID()", m_name), row)) {
		return LockResult::Error;
	}
	switch (InterpretLockOwner(Col(row, 0), Col(row, 1))) {
		case LockOwner::Ours:
			m_held = true;
			m_had  = true;
			return LockResult::Taken;
		case LockOwner::Free:
			if (m_retake_when_free) {
				// Take() sets Held() on a definite answer only: a failed GET_LOCK is Error and changes nothing.
				return Take();
			}
			m_held = false;
			// Lost only when this lock had it: a lock it never took (or released) that is free is just free.
			return m_had ? LockResult::Lost : LockResult::Free;
		case LockOwner::Other:
			if (conflict) {
				// InterpretLockOwner only returns Other when both columns are present.
				conflict->holder = std::strtoull(Col(row, 0), nullptr, 10);
				conflict->observer = std::strtoull(Col(row, 1), nullptr, 10);
			}
			m_held = false;
			return LockResult::HeldElsewhere;
		case LockOwner::Unknown:
			break;
	}
	return LockResult::Error;
}

bool NamedLock::Release()
{
	m_held = false;
	m_had  = false;
	if (!m_valid_name) {
		return false;
	}
	std::vector<std::optional<std::string>> row;
	if (!m_conn.QueryRow(fmt::format("SELECT RELEASE_LOCK('{}')", m_name), row)) {
		return false;
	}
	const char* v = Col(row, 0);
	return v && std::strcmp(v, "1") == 0;
}

} // namespace hs::db
