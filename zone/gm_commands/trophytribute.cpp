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
#include "zone/client.h"
#include "zone/trophy_tribute.h"

// #trophytribute: a character's personal trophy benefits (zone/trophy_tribute.cpp). Tiers are 0-based, as on the wire.
void command_trophytribute(Client *c, const Seperator *sep)
{
	Client *t = c;
	if (c->GetTarget() && c->GetTarget()->IsClient()) {
		t = c->GetTarget()->CastToClient();
	}

	const std::string sub = Strings::ToLower(sep->arg[1]);
	if (!TrophyTribute::Enabled()) {
		c->Message(Chat::White, "Trophy tribute is off (rule TrophyTribute:TrophyTributeEnabled).");
		return;
	}

	if (sub == "grant" && sep->IsNumber(2)) {
		const uint32 id   = Strings::ToUnsignedInt(sep->arg[2]);
		const uint32 tier = sep->IsNumber(3) ? Strings::ToUnsignedInt(sep->arg[3]) : 0;
		c->Message(
			Chat::White,
			t->GrantTrophyTribute(id, tier)
				? fmt::format("Gave {} trophy benefit {} up to tier {}.", c->GetTargetDescription(t), id, tier).c_str()
				: "No such personal trophy benefit or tier (trophy_tribute_benefits, tribute_levels), or no free slot."
		);
		return;
	}
	if (sub == "remove" && sep->IsNumber(2)) {
		const uint32 id = Strings::ToUnsignedInt(sep->arg[2]);
		c->Message(Chat::White, t->RemoveTrophyTribute(id) ? "Removed." : "That benefit is not in a slot.");
		return;
	}
	if (sub == "reset") {
		t->ResetTrophyTribute();
		c->Message(Chat::White, fmt::format("Cleared {} trophy benefits.", c->GetTargetDescription(t, TargetDescriptionType::LCSelf)).c_str());
		return;
	}
	if (sub == "list") {
		c->Message(Chat::White, fmt::format("Personal trophy tribute: {}", t->IsTrophyTributeActive() ? "active" : "inactive").c_str());
		const auto &slots = t->GetTrophyTributeSlots();
		for (size_t i = 0; i < slots.size(); ++i) {
			if (slots[i].tribute_id != TrophyTribute::kNone) {
				c->Message(
					Chat::White,
					fmt::format("Slot {}: benefit {} tier {} (up to {})", i, slots[i].tribute_id, slots[i].tier, slots[i].max_tier).c_str()
				);
			}
		}
		if (t->IsInAGuild()) {
			if (auto g = TrophyTribute::GetGuildState(t->GuildID())) {
				c->Message(
					Chat::White,
					fmt::format(
						"Guild trophy tribute: {}, favor {}, {} ms left, benefits {}/{} {}/{} {}/{} {}/{}; member {}",
						g->enabled ? "on" : "off", g->favor, g->TimeLeft(),
						g->ids[0], g->tiers[0], g->ids[1], g->tiers[1], g->ids[2], g->tiers[2], g->ids[3], g->tiers[3],
						t->GetGuildTrophyTributeOptIn() ? "opted in" : "opted out"
					).c_str()
				);
			}
		}
		return;
	}

	c->Message(Chat::White, "Usage: #trophytribute grant [tribute id] [max tier, 0-based]");
	c->Message(Chat::White, "Usage: #trophytribute remove [tribute id]");
	c->Message(Chat::White, "Usage: #trophytribute reset - clears every personal trophy benefit");
	c->Message(Chat::White, "Usage: #trophytribute list");
}
