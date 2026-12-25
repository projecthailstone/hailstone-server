#pragma once

#include "common/tasks.h"
#include "common/reward_selection.h"

#include <tuple>

namespace Tasks {

// Progress is keyed by activity index. A journal refresh may replace display
// text but cannot reinterpret a saved counter, change the unlock sequence or
// switch a task between active slots. Compare the effective zone predicates.
inline bool CanRefreshActive(const TaskInformation* current, const TaskInformation* next)
{
	const auto rules = [](const TaskInformation& t) {
		return std::tie(t.type, t.activity_count, t.duration, t.duration_code, t.completion_emote,
		                t.reward_id_list, t.cash_reward, t.experience_reward, t.faction_reward, t.faction_amount,
		                t.reward_method, t.has_reward_selection, t.reward_points, t.reward_point_type,
		                t.min_level, t.max_level, t.level_spread, t.min_players, t.max_players, t.repeatable,
		                t.replay_timer_group, t.replay_timer_seconds, t.request_timer_group, t.request_timer_seconds);
	};
	if (!current || !next || current->activity_count < 0 || current->activity_count > MAXACTIVITIESPERTASK ||
	    rules(*current) != rules(*next)) {
		return false;
	}
	const auto objective = [](const ActivityInformation& a) {
		return std::tie(a.req_activity_id, a.step, a.activity_type, a.goal_method, a.goal_count,
		                a.optional, a.npc_match_list, a.item_id_list, a.skill_list, a.spell_list,
		                a.dz_switch_id, a.min_x, a.min_y, a.min_z, a.max_x, a.max_y, a.max_z,
		                a.zone_ids, a.zone_version);
	};
	for (int i = 0; i < current->activity_count; ++i) {
		if (objective(current->activity_information[i]) != objective(next->activity_information[i])) {
			return false;
		}
	}
	return true;
}

// A set title may inherit an edited task title. Option identities, order
// and grants must stay aligned with the outstanding client offer.
inline bool SameRewards(const EQ::RewardSelection::Set* current, const EQ::RewardSelection::Set* next)
{
	if (!current || !next) {
		return current == next;
	}
	if (current->reward_set_id != next->reward_set_id || current->options.size() != next->options.size()) {
		return false;
	}
	for (std::size_t i = 0; i < current->options.size(); ++i) {
		const auto& a = current->options[i];
		const auto& b = next->options[i];
		if (std::tie(a.option_id, a.wire_option_id, a.sequence, a.common_to_all, a.flags) !=
		    std::tie(b.option_id, b.wire_option_id, b.sequence, b.common_to_all, b.flags) ||
		    a.rewards.size() != b.rewards.size()) {
			return false;
		}
		for (std::size_t j = 0; j < a.rewards.size(); ++j) {
			const auto& x = a.rewards[j];
			const auto& y = b.rewards[j];
			if (std::tie(x.entry_id, x.type, x.data_id, x.amount) != std::tie(y.entry_id, y.type, y.data_id, y.amount)) {
				return false;
			}
		}
	}
	return true;
}

} // namespace Tasks
