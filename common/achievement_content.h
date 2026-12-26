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
// The achievement definitions as a zone loads them, with every check the loader makes. The zone builds its live
// copy from this (zone/achievement_manager.h) and HS Control runs it over a change set before publishing, so a
// publish cannot leave content that a starting zone would refuse.
#pragma once

#include "common/achievements.h"
#include "common/reward_selection_catalog.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Database;

struct AchievementCriterion {
	uint64_t                            criterion_id = 0;
	uint32_t                            achievement_id = 0;
	uint8_t                             component_type = 0;
	uint32_t                            component_id = 0;
	EQ::Achievements::EventType         event_type = EQ::Achievements::EventType::Manual;
	uint32_t                            target_id = 0;
	uint32_t                            target_id2 = 0;
	EQ::Achievements::ProgressMode      progress_mode = EQ::Achievements::ProgressMode::Increment;
	EQ::Achievements::CriterionBehavior behavior = EQ::Achievements::CriterionBehavior::Required;
	int64_t                             target_value = 0;
	uint32_t                            required_count = 1;
};

struct AchievementCastRequirement {
	uint32_t achievement_id = 0;
	bool     requires_completed = true;
};

class AchievementContent
{
public:
	// Reads and checks the definitions in db (the content database). On failure the data is empty and Error()
	// names the first problem. Ignores the rule that switches achievements off.
	bool LoadContent(Database &db);
	const std::string &Error() const { return m_error; }

	bool IsLoaded() const { return m_loaded; }
	const std::vector<EQ::Achievements::Category> &Categories() const { return m_categories; }
	const std::vector<EQ::Achievements::Definition> &Definitions() const { return m_definitions; }
	const SerializeBuffer &DefinitionPacket() const { return m_definition_packet; }

	const EQ::Achievements::Definition *FindDefinition(uint32_t achievement_id) const;
	std::optional<size_t> FindDefinitionIndex(uint32_t achievement_id) const;
	std::optional<size_t> FindComponentIndex(
		uint32_t achievement_id,
		uint8_t component_type,
		uint32_t component_id
	) const;

	const std::vector<const AchievementCriterion *> &Criteria(EQ::Achievements::EventType event_type) const;
	const std::vector<const AchievementCriterion *> &NpcNameKillCriteria(
		uint32_t name_identity
	) const;
	const std::vector<const AchievementCriterion *> &CriteriaForAchievement(uint32_t achievement_id) const;
	// Rows not assigned to a selectable reward set are granted automatically.
	const std::vector<EQ::RewardSelection::Reward> &Rewards(uint32_t achievement_id) const;
	const EQ::RewardSelection::Set *RewardSet(uint32_t achievement_id) const;
	const std::vector<AchievementCastRequirement> &CastRequirements(uint32_t restriction_id) const;
	std::optional<uint8_t> RequiredClass(uint32_t achievement_id) const;
	bool ResetOnVersionChange(uint32_t achievement_id) const;

protected:
	void Clear();
	void ClearData();

	bool m_loaded = false;
	std::vector<EQ::Achievements::Category> m_categories;
	std::vector<EQ::Achievements::Definition> m_definitions;
	std::vector<AchievementCriterion> m_criteria;
	SerializeBuffer m_definition_packet;

	std::unordered_map<uint32_t, size_t> m_definition_indices;
	std::unordered_map<uint8_t, std::vector<const AchievementCriterion *>> m_criteria_by_event;
	std::unordered_map<uint32_t, std::vector<const AchievementCriterion *>>
		m_npc_name_kill_criteria;
	std::unordered_map<uint32_t, std::vector<const AchievementCriterion *>> m_criteria_by_achievement;
	std::unordered_map<uint32_t, std::vector<RewardSelectionReward>> m_rewards;
	std::unordered_map<uint32_t, RewardSelectionSet> m_reward_sets;
	std::unordered_map<uint32_t, std::vector<AchievementCastRequirement>> m_cast_requirements;
	std::unordered_map<uint32_t, uint8_t> m_required_classes;
	std::unordered_map<uint32_t, bool> m_reset_on_version_change;
	std::string m_error;
};
