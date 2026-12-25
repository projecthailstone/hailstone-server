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
#include "zone/host_shared.h"

#include "common/database/script_store.h"
#include "common/eqemu_logsys.h"
#include "common/events/player_event_logs.h"
#include "common/hs_shared_reload.h"
#include "common/server_reload_types.h"
#include "common/strings.h"
#include "common/patches/patches.h"
#include "common/profanity_manager.h"
#include "zone/zone_db.h"
#include "zone/zone_thread.h"

#include <atomic>
#include "fmt/format.h"

namespace hs::host_shared {

namespace {

// one per host-shared object: the host's part of its reload (process-wide by design, class L)
SharedReload          g_quest_store;
SharedReload          g_log_settings;
std::atomic<uint64_t> g_loaded_logs{0};
SharedReload          g_profanity;
std::atomic<bool>     g_profanity_ok{true};
std::atomic<uint64_t> g_opcodes_refused{0};

uint64_t LatestGlobalLogs()
{
	auto rows = hs::zone_db::Host().QueryDatabase(fmt::format(
		"SELECT MAX(generation) FROM hs_reload_generations WHERE kind={} AND zone=''",
		static_cast<int>(ServerReload::Type::Logs)));
	if (!rows.Success() || rows.RowCount() != 1 || !rows.begin()[0]) return 0;
	return Strings::ToUnsignedBigInt(rows.begin()[0]);
}

} // namespace

void QuestStore()
{
	// on the host's content connection, never a zone's: the snapshot keeps the connection and every zone thread reads
	// bodies through it (zone-hosts.md H5-3c)
	g_quest_store.Request([] { hs::quests::ScriptStore::Instance().Load(hs::zone_db::HostContent()); });
}

void LogSettings()
{
	g_log_settings.Request([] {
		// Read the generation first. A later reload may race the settings reads
		// and must remain eligible for the next boot.
		const auto generation = LatestGlobalLogs();
		EQEmuLogSys::Instance()->LoadLogDatabaseSettings();
		PlayerEventLogs::Instance()->ReloadSettings();
		g_loaded_logs.store(generation);
	});
}

void CatchUpLogSettings()
{
	const auto latest = LatestGlobalLogs();
	if (latest && latest != g_loaded_logs.load()) {
		LogInfo("Refreshing host log settings at zone boot for global generation [{}]", latest);
		LogSettings();
	}
}

bool ProfanityList()
{
	g_profanity.Request([] { g_profanity_ok = EQ::ProfanityManager::LoadProfanityList(&hs::zone_db::Host()); });
	return g_profanity_ok.load();
}

bool Opcodes(std::string *why)
{
	// the check and the rewrite under one lock that a starting zone thread's Mark() also takes: no zone thread can
	// start between them and read a half-rewritten table (H5-3d review)
	int live = 0;
	if (!hs::zone_thread::RunAsSoleZoneThread([] { ReloadAllPatches(); }, &live)) {
		g_opcodes_refused.fetch_add(1, std::memory_order_relaxed);
		const auto reason = fmt::format(
			"the opcode tables are read by every zone thread of this host ([{}] running) and cannot be rewritten "
			"while they run (zone-hosts.md 3.4); restart the host to load new opcodes",
			live
		);
		LogWarning("Reload of opcodes refused: {}", reason);
		if (why) {
			*why = reason;
		}
		return false;
	}
	return true;
}

Counts GetCounts()
{
	Counts c;
	c.quest_runs      = g_quest_store.Runs();
	c.quest_coalesced = g_quest_store.Coalesced();
	c.logs_runs       = g_log_settings.Runs();
	c.profanity_runs  = g_profanity.Runs();
	c.opcodes_refused = g_opcodes_refused.load(std::memory_order_relaxed);
	return c;
}

} // namespace hs::host_shared
