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
#include "zone/aa_build.h"

#include "common/content_registry.h"

#include <algorithm>

namespace AA {

namespace {

Rank* Find(RankMap& ranks, int id)
{
	const auto it = ranks.find(id);
	return it == ranks.end() ? nullptr : it->second.get();
}

bool Refuse(AbilityMap& abilities, RankMap& ranks, std::string* error, const char* why)
{
	abilities.clear();
	ranks.clear();
	if (error) {
		*error = why;
	}
	return false;
}

} // namespace

bool BuildAlternateAdvancement(const hs::content::AaData& rows, AbilityMap& abilities, RankMap& ranks, std::string* error)
{
	abilities.clear();
	ranks.clear();

	for (const auto& e : rows.abilities) {
		if (e.enabled != 1) {
			continue; // the old query: `enabled` = 1
		}
		auto a                = std::make_unique<Ability>();
		a->id                 = e.id;
		a->name               = e.name;
		a->category           = e.category;
		a->classes            = e.classes << 1; // EQ client has classes left shifted by one bit
		a->races              = e.races;
		a->deities            = e.deities;
		a->drakkin_heritage   = e.drakkin_heritage;
		a->status             = e.status;
		a->type               = e.type;
		a->charges            = e.charges;
		a->grant_only         = static_cast<int8>(e.grant_only) != 0;
		a->reset_on_death     = static_cast<int8>(e.reset_on_death) != 0;
		a->auto_grant_enabled = static_cast<int8>(e.auto_grant_enabled) != 0;
		a->first_rank_id      = e.first_rank_id;
		a->first              = nullptr;
		abilities[a->id]      = std::move(a);
	}
	if (abilities.empty()) {
		return Refuse(abilities, ranks, error, "no enabled Alternate Advancement abilities");
	}

	for (const auto& e : rows.ranks) {
		auto r              = std::make_unique<Rank>();
		r->id               = e.id;
		r->upper_hotkey_sid = e.upper_hotkey_sid;
		r->lower_hotkey_sid = e.lower_hotkey_sid;
		r->title_sid        = e.title_sid;
		r->desc_sid         = e.desc_sid;
		r->cost             = e.cost;
		r->level_req        = e.level_req;
		r->spell            = e.spell;
		r->spell_type       = e.spell_type;
		r->recast_time      = e.recast_time;
		r->next_id          = e.next_id;
		r->expansion        = e.expansion;
		r->base_ability     = nullptr;
		r->total_cost       = 0;
		r->prev_id          = -1;
		r->next             = nullptr;
		r->prev             = nullptr;
		r->current_value    = 0;
		ranks[r->id]        = std::move(r);
	}
	if (ranks.empty()) {
		return Refuse(abilities, ranks, error, "no Alternate Advancement ability ranks");
	}

	if (rows.effects.empty()) {
		return Refuse(abilities, ranks, error, "no Alternate Advancement ability rank effects");
	}
	for (const auto& e : rows.effects) {
		RankEffect f;
		f.slot        = e.slot;
		f.effect_id   = e.effect_id;
		f.base_value  = e.base1;
		f.limit_value = e.base2;
		if (f.slot < 1) {
			continue;
		}
		if (auto* r = Find(ranks, static_cast<int>(e.rank_id))) {
			r->effects.push_back(f);
		}
	}

	if (rows.prereqs.empty()) {
		return Refuse(abilities, ranks, error, "no Alternate Advancement ability rank prerequisites");
	}
	for (const auto& e : rows.prereqs) {
		if (e.aa_id <= 0 || e.points <= 0) {
			continue;
		}
		if (auto* r = Find(ranks, static_cast<int>(e.rank_id))) {
			r->prereqs[e.aa_id] = e.points;
		}
	}

	LinkAlternateAdvancement(abilities, ranks);
	return true;
}

void LinkAlternateAdvancement(AbilityMap& abilities, RankMap& ranks)
{
	for (const auto& ability : abilities) {
		ability.second->first = Find(ranks, ability.second->first_rank_id);

		// process these ranks
		Rank* current = ability.second->first;
		int   i       = 1;
		int   prev_id = -1;
		// a chain that loops would never end here: the apply refuses one that changed (content_aa.h CheckAa), and this
		// stops at the number of ranks for one that came that way
		while (current && static_cast<size_t>(i) <= ranks.size()) {
			current->prev_id       = prev_id;
			current->prev          = Find(ranks, current->prev_id);
			current->next          = Find(ranks, current->next_id);
			current->base_ability  = ability.second.get();
			current->current_value = i;

			if (current->prev) {
				current->total_cost = current->cost + current->prev->total_cost;

				// prerequisites: those of the rank before that this one lacks, and the highest of the two it shares
				for (auto& prev_prereq : current->prev->prereqs) {
					auto iter = current->prereqs.find(prev_prereq.first);
					if (iter == current->prereqs.end()) {
						current->prereqs[prev_prereq.first] = prev_prereq.second;
					}
					else {
						current->prereqs[iter->first] = std::max(iter->second, prev_prereq.second);
					}
				}
			}
			else {
				current->prev_id    = -1;
				current->total_cost = current->cost;
			}

			if (!current->next) {
				current->next_id = -1;
			}

			i++;
			prev_id = current->id;
			current = current->next;
		}
	}
}

} // namespace AA
