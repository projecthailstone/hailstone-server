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

// World's side of the character leases (docs/server/world-ha.md 4.1-4.3, 5.6-5.8; slice W5-4b): the pure parts
// and the SQL, tested in tests/world_clears_test.h; world/world_warm.cpp and world/client.cpp run them.
//
//   Boot         warm or cold (4.1): cold unless hailstorm.json cluster.warm_boot is true; then cold only on
//                --cold-start, a cold-start request from hs-control (hs_counters 'cold_start', at most 10 minutes
//                old), or an empty cluster (no lease row and no zone holder heartbeat in 5 minutes)
//   Clears       the precise clears (4.3): what belongs to characters who are not online (4.2) goes, in one
//                transaction, once, at the end of the resync wait and not before the grace period
//   Bazaar       a zone link's loss deletes the bazaar rows only of characters with no lease row at all (4.3)
//   Housekeeping every minute: leases of holders dead for 5 minutes, expired transit rows, and those characters'
//                guild online flag and bazaar rows (5.8)
//   Enter world  a character whose lease is live is held at character select while world drops the old session,
//                and refused when it stays live (5.4, owner answer 2026-12-14)
//   Delete       refused while the character's lease is live (5.6)
//   Intents      world's character writes at OP_EnterWorld ("go home", tutorial, arena, instance safe return, login
//                flags) go to the zone as the HsCluster op client.intent and are written after the lease (5.6)

#include "common/hs_cluster.h"
#include "common/hs_lease.h"
#include "common/json/json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class DBcore;

namespace hs::warm {

// ---- the boot decision (4.1) -------------------------------------------------------------------------------------

inline constexpr const char* kColdStartCounter  = "cold_start"; // an hs_counters row: 1 while a request is pending
inline constexpr uint32_t    kColdRequestMaxAgeS = 600;          // an older request is dropped, not honoured
inline constexpr uint32_t    kEmptyClusterS      = 300;          // no zone holder heartbeat this long: empty
inline constexpr const char* kColdStartArg       = "--cold-start";

struct BootFacts {
	bool                    warm_boot_flag = false; // hailstorm.json cluster.warm_boot
	bool                    cold_arg       = false; // world was started with --cold-start
	bool                    cold_requested = false; // a fresh hs_counters 'cold_start' request was taken
	std::optional<uint64_t> lease_rows;             // rows in hs_character_online (nothing: the read failed)
	std::optional<uint64_t> recent_zone_holders;    // zone holder rows that heartbeated in kEmptyClusterS
	bool                    leases_off     = false; // Hailstorm:LeaseMode is 0: no zone takes leases
};

struct BootDecision {
	bool        warm = false;
	std::string reason;
	// warm, but no zone holder heartbeated in kEmptyClusterS (a full outage leaves its lease rows behind): no running
	// zone holds the temp merchant lists, so World:ClearTempMerchantlist clears them at boot as a cold start would
	bool        clear_merchant_temp = false;
};

// Liveness of single leases is not used: after a DB outage every heartbeat looks old while every host still runs.
// A read that failed counts as "not empty": a warm boot whose zones are gone costs nothing (the clears run later).
// With LeaseMode 0 a boot is cold: "no lease" would mean "offline" for characters that are in game.
BootDecision DecideBoot(const BootFacts& facts);

// The request hs-control writes (POST cluster/cold-start).
std::string ColdRequestSetSql();
// Takes a fresh request: 1 row affected means take it (the value is back to 0).
std::string ColdRequestTakeSql(uint32_t max_age_s = kColdRequestMaxAgeS);
// Drops a stale one (logged by the caller when a row is affected).
std::string ColdRequestDropSql();
std::string LeaseRowsSql();
std::string RecentZoneHoldersSql(uint32_t within_s = kEmptyClusterS);

// Strips --cold-start from argv (world's CLI takes any other argument as a command). Returns whether it was there.
bool TakeColdStartArg(int& argc, char** argv);

// ---- grace, the clears' schedule and the DB watch (4.2, 5.8) ------------------------------------------------------

// The precise clears run once: when the resync wait is over and the grace period (holder_dead_s after the leader's
// first DB contact) has passed. A failed run is tried again after retry_ms.
class ClearsSchedule {
public:
	static constexpr uint64_t kRetryMs = 5000;

	void Start(uint64_t now_ms, uint32_t holder_dead_s);
	bool Started() const { return m_started; }
	uint64_t GraceEnd() const { return m_grace_end; }
	bool GraceOver(uint64_t now_ms) const { return m_started && now_ms >= m_grace_end; }
	// True when the clears should run now.
	bool Due(uint64_t now_ms, bool wait_over) const;
	void Failed(uint64_t now_ms) { m_next_try = now_ms + kRetryMs; }
	void Done() { m_done = true; }
	bool IsDone() const { return m_done; }

private:
	bool     m_started   = false;
	bool     m_done      = false;
	uint64_t m_grace_end = 0;
	uint64_t m_next_try  = 0;
};

// World's view of its own DB link for housekeeping: dead-holder leases are deleted only when every DB check of the
// last quiet_ms succeeded, so after an outage the hosts have heartbeated again before anything looks dead.
class DbWatch {
public:
	void Record(bool ok, uint64_t now_ms);
	// True when checks have succeeded since `quiet_ms` ago (and at least one ran).
	bool Quiet(uint64_t now_ms, uint64_t quiet_ms) const;

private:
	bool     m_seen      = false;
	uint64_t m_first_ok  = 0; // the first success after the last failure
	bool     m_last_ok   = false;
};

// ---- the online set and the precise clears (4.2, 4.3) ------------------------------------------------------------

inline constexpr const char* kOnlineTable = "hs_online_now"; // a temporary table of the clears' transaction

// The characters zones reported in zone.resync since this world leads, and `also` (world's own client list: the
// characters it shows in a zone or zoning), ascending and distinct.
std::vector<uint32_t> ReportedCharIds(const std::vector<hs::cluster::ZoneResync>& resyncs,
	const std::vector<uint32_t>& also = {});
// `ids` without those in `keep` (order kept): housekeeping's clean-up leaves the rows of characters world shows in a
// zone, whether or not they hold a lease (LeaseMode 0 or 1 lets a character in without one).
std::vector<uint32_t> Without(const std::vector<uint32_t>& ids, const std::vector<uint32_t>& keep);

// The statements of the clears, in order, for one strict transaction: the online set into a temporary table (held
// leases of live holders, transit rows not expired, the reported characters), then the deletes of groups, raids,
// guild online flags, trader and buyer rows that belong to nobody online, then the table dropped. Each statement
// names the temporary table at most once (MariaDB cannot reopen a temporary table in one statement).
std::vector<std::string> PreciseClearsSql(uint32_t holder_dead_s, const std::vector<uint32_t>& reported);
// The labels of PreciseClearsSql's statements, for the log line of rows each removed ("" for the set-up ones).
std::vector<std::string> PreciseClearsLabels(size_t reported);

// ---- the bazaar on link loss (4.3) -------------------------------------------------------------------------------

// The trader and buyer rows of that zone and instance whose character has no lease row at all, in any state.
std::vector<std::string> BazaarLinkLossSql(uint32_t zone_id, uint32_t instance_id);

// ---- housekeeping (5.8) ------------------------------------------------------------------------------------------

inline constexpr uint32_t kHousekeepingMs  = 60000;
inline constexpr uint32_t kHolderGoneS     = 300; // a held lease whose holder is dead this long goes
inline constexpr uint32_t kHousekeepingMax = 1000; // rows per pass

struct ExpiredLease {
	uint32_t    character_id = 0;
	uint64_t    lease_token  = 0;
	uint8_t     state        = hs::lease::kStateHeld;
	std::string holder_id;
	uint64_t    holder_epoch = 0;
};

// A plain read of the rows to expire: transit rows past transit_until, and (when `dead_holders`) held rows whose
// holder row is gone, has not heartbeated for gone_s, or has had another epoch for gone_s.
std::string HousekeepingSelectSql(bool dead_holders, uint32_t gone_s = kHolderGoneS, uint32_t limit = kHousekeepingMax);
// The delete of one of them, only while it is still the same lease (token, state, holder).
std::string HousekeepingDeleteSql(const ExpiredLease& lease, std::string_view escaped_holder_id);
// For the characters whose lease went (and that have no new one): guild online flag off, trader and buyer rows.
std::vector<std::string> HousekeepingCleanupSql(const std::vector<uint32_t>& character_ids);

// ---- enter world and delete (5.4, 5.6; owner answer 2026-12-14) -------------------------------------------------

// What world found for the character: nothing (no row), the row, or an error.
struct LeaseRead {
	bool                               error = false;
	std::optional<hs::lease::Existing> row;
	bool Live() const { return row && row->live; }
};
// One character's row with its holder's liveness (a plain read; `locking`: FOR UPDATE on the lease row only).
LeaseRead ReadLease(DBcore& db, uint32_t character_id, uint32_t holder_dead_s, bool locking = false);

enum class Enter : uint8_t {
	Proceed,       // no live lease (or the mode is off, or the DB gave no answer: the zone's acquire still guards)
	Wait,          // a live lease: drop the old session and look again
	Refuse,        // still live at the deadline, LeaseMode 2
	ProceedShadow, // still live at the deadline, LeaseMode 1: logged, let through
};
const char* EnterName(Enter e);

// The enter-world check: `first` is the first look (the old session is dropped then), `now_ms` and `deadline_ms`
// the wait's clock.
Enter DecideEnter(hs::lease::Mode mode, const LeaseRead& read, uint64_t now_ms, uint64_t deadline_ms);

// How often world looks again while it holds an OP_EnterWorld.
inline constexpr uint64_t kEnterPollMs = 250;
// The line the refused player's log gets; the client is sent OP_ZoneUnavail (a stock RoF2 popup at character
// select).
inline constexpr const char* kRefusalText = "This character is still logged in elsewhere. Try again in a few seconds.";

enum class Delete : uint8_t { Allow, Refuse, AllowShadow, Error };
const char* DeleteName(Delete d);
Delete DecideDelete(hs::lease::Mode mode, const LeaseRead& read);

// ---- intents (5.6) -----------------------------------------------------------------------------------------------

namespace op {
inline constexpr const char* kClientIntent = "client.intent"; // world -> zone host, before ServerOP_ZoneIncClient
} // namespace op

struct Intent {
	enum class Kind : uint8_t {
		Bind,  // the bind point `slot` (go home: 4; an instance with no safe return: 0)
		Zone,  // zone_id at the zone's safe point (x, y, z = -1): the tutorial, or arena for a zone that is gone
		Place, // an exact place (an instance's safe return)
		Login, // a login from character select: out of any group, login flags (lfp 0, lfg 0, ingame 1)
	};
	Kind     kind        = Kind::Login;
	uint8_t  slot        = 0;
	uint32_t zone_id     = 0;
	uint32_t instance_id = 0;
	float    x = 0, y = 0, z = 0, heading = 0;
};
const char* IntentName(Intent::Kind k);

struct ClientIntents {
	uint32_t            character_id = 0;
	uint64_t            session_id   = 0; // the login's hailstone_session; the zone applies them for that session only
	std::string         name;             // the character's name (the group row is keyed by it too)
	std::vector<Intent> intents;
};

nlohmann::json IntentsJson(const ClientIntents& c);
bool ParseIntents(const nlohmann::json& body, ClientIntents& out, std::string& error);

// The statements of one intent (run by the zone right after the lease, before the load).
std::vector<std::string> IntentSql(const Intent& intent, uint32_t character_id, std::string_view escaped_name);

// Read-only: where a bind point is (world routes the client there; the zone writes the move).
std::string BindReadSql(uint32_t character_id, uint8_t slot);

// The intents a zone keeps until the character's zone-in (by character id; one entry per character, the newest
// wins). Entries older than max_age_ms are dropped at the next Put.
class IntentBook {
public:
	static constexpr uint64_t kMaxAgeMs = 10 * 60 * 1000;

	void Put(const ClientIntents& c, uint64_t now_ms);
	// The character's intents for that session (removed); nothing when there are none or they were for another one.
	std::optional<ClientIntents> Take(uint32_t character_id, uint64_t session_id);
	size_t Size() const { return m_entries.size(); }

private:
	struct Entry {
		ClientIntents intents;
		uint64_t      at = 0;
	};
	std::vector<Entry> m_entries;
};

} // namespace hs::warm
