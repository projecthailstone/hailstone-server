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
#include "common/strings.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/npc.h"
#include "zone/quest_data.h"

#include <map>
#include <set>

#include "zone/zone_globals.h"

namespace {

// character id -> the quest data names that GM traces
std::map<uint32, std::set<std::string>>& Tracers()
{
	thread_local static std::map<uint32, std::set<std::string>> tracers; // per zone thread (H5-3b)
	return tracers;
}

void UpdateSink()
{
	auto& q = hs::quests::data::ZoneQuests::Instance();
	if (Tracers().empty()) {
		q.SetTrace(nullptr);
		return;
	}
	q.SetTrace([](const std::string& name, const std::string& event, const std::string& text) {
		for (auto it = Tracers().begin(); it != Tracers().end();) {
			auto gm = entity_list.GetClientByCharID(it->first);
			if (!gm) {
				it = Tracers().erase(it); // the GM left the zone
				continue;
			}
			if (it->second.count(name)) {
				gm->Message(Chat::Yellow, fmt::format("[quest data {} {}] {}", name, event, text).c_str());
			}
			++it;
		}
	});
}

} // namespace

// #questdata [trace on|off] (docs/server/quest-data.md 4.4): the quest data the targeted NPC's script uses, its
// published version and rules, and whether the script's say and trade are the data's. `trace on` tells this GM which
// rule fired, or why none did, for that NPC's quest data until `trace off` or the GM leaves the zone.
void command_questdata(Client *c, const Seperator *sep)
{
	auto&       q   = hs::quests::data::ZoneQuests::Instance();
	const auto  sub = Strings::ToLower(sep->arg[1]);
	const auto  arg = Strings::ToLower(sep->arg[2]);

	if (sub == "trace" && arg == "off") {
		Tracers().erase(c->CharacterID());
		UpdateSink();
		c->Message(Chat::White, "Quest data trace off.");
		return;
	}
	if (!sub.empty() && !(sub == "trace" && arg == "on")) {
		c->Message(Chat::White, "Usage: #questdata [trace on|off] - target an NPC: the quest data its script uses");
		return;
	}

	c->Message(
		Chat::White,
		fmt::format(
			"Quest data in this zone: {} quests loaded, current at content version {}.",
			q.LoadedCount(),
			q.Seen()
		).c_str()
	);
	auto target = c->GetTarget();
	if (!target || !target->IsNPC()) {
		c->Message(Chat::White, "Target an NPC to see the quest data its script uses.");
		return;
	}
	const auto npc     = target->CastToNPC();
	const auto package = fmt::format("npc_{}", npc->GetNPCTypeID());
	const auto names   = q.NamesOf(package);
	if (names.empty()) {
		c->Message(
			Chat::White,
			fmt::format("{} (NPC type {}): its script uses no quest data, or is not loaded.", npc->GetCleanName(), npc->GetNPCTypeID()).c_str()
		);
		return;
	}
	for (const auto& name : names) {
		for (const auto& line : q.Describe(name, package)) {
			c->Message(Chat::White, line.c_str());
		}
	}
	if (sub == "trace") {
		Tracers()[c->CharacterID()].insert(names.begin(), names.end());
		UpdateSink();
		c->Message(Chat::White, fmt::format("Quest data trace on for {}; #questdata trace off ends it.", Strings::Join(names, ", ")).c_str());
	}
}
