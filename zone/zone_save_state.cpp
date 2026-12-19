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
#include "zone/zone.h"
#include "zone/zone_state.h"
#include "zone/zone_owner.h"
#include "common/rulesys.h"
#include "common/eqemu_logsys.h"

#include <filesystem>
#include <fstream>

namespace {
namespace zs = hs::zone_state;
namespace fs = std::filesystem;

std::string ColdName(uint32 id, uint32 instance)
{
	return fmt::format("cold-{}-{}.hszs", id, instance);
}
}

void Zone::SaveZoneState()
{
	std::string why;
	const auto name = ColdName(GetZoneID(), GetInstanceID());
	const auto bytes = zs::TakeCold(why);
	if (bytes.empty() || !zs::WriteStateFile(name, bytes, why)) {
		LogError("Cold HSZS save [{}] failed: {}", name, why);
		return;
	}
	LogInfo("Cold HSZS saved [{}], [{}] bytes", name, bytes.size());
}

void Zone::RestoreColdState()
{
	const auto name = ColdName(GetZoneID(), GetInstanceID());
	const auto path = zs::StateFilePath(name);
	std::error_code ec;
	if (!fs::is_regular_file(fs::symlink_status(path, ec))) {
		return;
	}
	// Claim before reading. A crash after accepting players must never
	// offer yesterday's loot to the next boot. Only a normal owner comes here.
	const auto claimed = path + ".loading";
	fs::rename(path, claimed, ec);
	if (ec) {
		LogError("Cannot claim cold state [{}]: {}", name, ec.message());
		return;
	}
	const auto days = RuleI(Zone, StateSaveClearDays);
	const auto time = fs::last_write_time(claimed, ec);
	if (!RuleB(Zone, StateSavingOnShutdown) || ec ||
	    (days > 0 && fs::file_time_type::clock::now() - time > std::chrono::days(days))) {
		fs::remove(claimed, ec);
		return;
	}
	std::string bytes, why;
	std::vector<std::string> notes;
	if (!zs::ReadStateFile(name + ".loading", bytes, why) || !zs::LoadCold(bytes, notes)) {
		LogWarning("Cold HSZS [{}] refused: {}", name, notes.empty() ? why : notes.back());
		fs::rename(claimed, path + ".refused", ec);
		return;
	}
	LogInfo("Cold HSZS restored [{}], [{}] bytes", name, bytes.size());
	fs::remove(claimed, ec);
}

void Zone::ClearZoneState(uint32 id, uint32 instance)
{
	std::error_code ec;
	fs::remove(zs::StateFilePath(ColdName(id, instance)), ec);
	if (ec) {
		LogWarning("Cannot clear cold state [{}@{}]: {}", id, instance, ec.message());
	}
}
