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

// A MariaDB named lock (GET_LOCK) held on one connection for a process's life (docs/server/world-ha.md 3.3,
// slice W5-1a; moved here from hs-control's InstanceLock).
//
// GET_LOCK belongs to the DB session. DBcore reconnects a dropped connection on its own, and the new session does not
// hold the lock. What a holder may do when it then finds the lock free depends on what the lock guards:
//
//   retake_when_free = true   hs-control's instance lock: take it again and carry on (nothing else ran meanwhile
//                             unless another copy holds it now, and that is reported).
//   retake_when_free = false  world's leader lock: a free lock means the session was lost, so another world may have
//                             led in between. Check() reports Lost and never takes it again.
//
// Give the lock its own connection (a Database used for nothing else): a query on another thread's connection could
// reconnect it and drop the lock unseen.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class DBcore;

namespace hs::db {

constexpr const char* kControlInstanceLock = "hs_control_instance"; // hs-control (management.md, "One instance")
constexpr const char* kWorldLeaderLock     = "hs_world_leader";     // the active world (world-ha.md 2.4, W5-1b)

enum class LockResult {
	Taken,         // this connection holds it
	HeldElsewhere, // another connection holds it
	Lost,          // we held it, and it is free now (our session ended); only when retake_when_free is false.
	               // Sticky: Check() keeps answering Lost while it stays free, until Take() succeeds again
	Error,         // the query failed (database down or slow); try again later
	Free,          // Check() only, retake_when_free false: nobody holds it and we did not hold it (never taken,
	               // or released); Take() decides. A standby's answer, never a reason to fence
};

const char* LockResultName(LockResult r);

// GET_LOCK's answer: "1" taken, "0" held elsewhere (timeout 0), NULL or anything else an error.
LockResult InterpretGetLock(const char* value);

// IS_USED_LOCK's holder against our CONNECTION_ID(): equal means ours, NULL means free, another id means another
// connection. Unknown when CONNECTION_ID() is missing.
enum class LockOwner { Ours, Free, Other, Unknown };
LockOwner InterpretLockOwner(const char* holder, const char* me);

// A lock name is put into SQL as a literal: letters, digits and '_' only, 1-64 characters.
bool ValidLockName(const std::string& name);

// The one query the lock runs at a time, with each column as text (nullopt for NULL). False when the query failed or
// did not return exactly one row.
class LockConnection {
public:
	virtual ~LockConnection() = default;
	virtual bool QueryRow(const std::string& sql, std::vector<std::optional<std::string>>& row) = 0;
};

// LockConnection over a DBcore (a Database).
class DBcoreLockConnection : public LockConnection {
public:
	explicit DBcoreLockConnection(DBcore& db) : m_db(db) {}
	bool QueryRow(const std::string& sql, std::vector<std::optional<std::string>>& row) override;

private:
	DBcore& m_db;
};

class NamedLock {
public:
	NamedLock(DBcore& db, std::string name, bool retake_when_free);
	NamedLock(LockConnection& conn, std::string name, bool retake_when_free);
	NamedLock(const NamedLock&)            = delete;
	NamedLock& operator=(const NamedLock&) = delete;

	// SELECT GET_LOCK(name, 0), CONNECTION_ID(). Taken records the connection id (hs_holders.lock_conn_id).
	LockResult Take();

	// SELECT IS_USED_LOCK(name), CONNECTION_ID(): Taken while ours. Free: with retake_when_free, Take() again
	// (its answer); without, Lost if this lock had taken it since its last Release() (Held() turns false), else Free.
	// Another holder: HeldElsewhere (Held() turns false). A failed query (the retake's GET_LOCK included) is Error and
	// changes nothing: the caller decides how long it may last (world: its fence deadline).
	// Optional diagnostic from the same SELECT that observed another owner.
	// A failed query or a later GET_LOCK race leaves both fields zero.
	struct Conflict {
		uint64_t holder = 0;
		uint64_t observer = 0;
	};
	LockResult Check(Conflict *conflict = nullptr);

	// SELECT RELEASE_LOCK(name): the planned hand-over (world-ha.md 3.6). Held() turns false whatever the answer, and
	// a later free lock is Free, not Lost.
	bool Release();

	bool Held() const { return m_held; }
	uint64_t ConnectionId() const { return m_conn_id; } // the session that took it; 0 before
	const std::string& Name() const { return m_name; }
	bool RetakeWhenFree() const { return m_retake_when_free; }

private:
	std::optional<DBcoreLockConnection> m_own;
	LockConnection& m_conn;
	std::string     m_name;
	bool            m_retake_when_free;
	bool            m_valid_name;
	bool            m_held    = false;
	bool            m_had     = false; // taken since the last Release(): a free lock is then Lost, else Free
	uint64_t        m_conn_id = 0;
};

} // namespace hs::db
