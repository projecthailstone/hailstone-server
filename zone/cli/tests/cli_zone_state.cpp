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
#include "zone/zone_cli.h"
#include "zone/zone_globals.h"
#include "zone/zone_state.h"
#include "common/cli/eqemu_command_handler.h"

void RunTest(const std::string &test_name, bool expected, bool actual);
void RunTest(const std::string &test_name, int expected, int actual);
void SetupZone(std::string zone_short_name, uint32 instance_id = 0);

void ZoneCLI::TestZoneState(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	if (cmd[{"-h", "--help"}]) {
		return;
	}

	// Exercise the real cold codec in memory. Leave operator snapshots alone.
	SetupZone("soldungb");
	zone->Process();
	zone->SetVariable("cold_test", "saved");
	hs::zone_state::ZoneLevelState before;
	hs::zone_state::ZoneAccess::Gather(before);
	RunTest("zone has NPCs", true, !before.npcs.empty());
	// No tick advances between the reference passes and the continuous-copy gather.
	namespace zs = hs::zone_state;
	zs::NpcCombatState separate, together;
	zs::ZoneAccess::GatherNpcCombat(separate);
	zs::ZoneLevelState combined;
	zs::ZoneAccess::Gather(combined, &together);
	RunTest("combined gather preserves zone records", true, combined == before);
	RunTest("combined gather preserves NPC combat", true, together == separate);
	if (!before.npcs.empty()) {
		const auto &[uid, npc] = *before.npcs.begin();
		std::bitset<65536> quiet;
		quiet.set(npc.entity_id);
		zs::ZoneAccess::Gather(combined, &together, &quiet);
		auto expected = before;
		expected.npcs.erase(uid);
		expected.proximities.erase(uid);
		separate.buffs.erase(uid);
		separate.hate.erase(uid);
		separate.ai.erase(uid);
		RunTest("quiet NPC omitted from zone and proximity", true, combined == expected);
		RunTest("quiet NPC omitted from combat with spell pins preserved", true, together == separate);
	}
	std::string error;
	auto bytes = zs::TakeCold(error);
	RunTest("cold HSZS capture " + error, true, !bytes.empty());
	if (bytes.empty()) {
		return;
	}
	zone->SetVariable("cold_test", "changed");
	std::vector<std::string> lines;
	// This test does not reboot the zone. Exercise the real previous-owner
	// check by reissuing the captured records at the preceding epoch.
	zs::Blob captured;
	const bool parsed = zs::ParseBlob(bytes, captured, error);
	RunTest("parse cold capture " + error, true, parsed);
	if (captured.header.epoch) {
		RunTest("reject current owner cold state", false, zs::LoadCold(bytes, lines));
		RunTest("refused state leaves zone unchanged", true, zone->GetVariable("cold_test") == "changed");
		lines.clear();
		zs::RecordMap records;
		RunTest("cold state digest", true, records.LoadFull(captured) == zs::RecordMap::Result::Ok);
		--captured.header.epoch;
		bytes = records.ToFull(captured.header, true);
		RunTest("previous owner cold state", true, !bytes.empty());
	}
	const bool loaded = zs::LoadCold(bytes, lines);
	RunTest("cold HSZS restore" + (!loaded && !lines.empty() ? " " + lines.back() : std::string{}), true, loaded);
	RunTest("cold zone variables", true, zone->GetVariable("cold_test") == "saved");
	hs::zone_state::ZoneLevelState after;
	hs::zone_state::ZoneAccess::Gather(after);
	RunTest("cold NPCs including HP, position, loot and variables", true, before.npcs == after.npcs);
	RunTest("cold door count", static_cast<int>(before.doors.size()), static_cast<int>(after.doors.size()));
	RunTest("cold spawn count", static_cast<int>(before.spawns.size()), static_cast<int>(after.spawns.size()));
	RunTest("reject truncated cold state", false, hs::zone_state::LoadCold(bytes.substr(0, bytes.size() / 2), lines));
}
