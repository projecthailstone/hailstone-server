#include "zone/achievement_manager.h"

#include "common/eqemu_logsys.h"
#include "common/rulesys.h"
#include "zone/zonedb.h"

#include <utility>

AchievementManager &AchievementManager::Instance()
{
	thread_local static AchievementManager instance; // per zone thread (H5-3b)
	return instance;
}

bool AchievementManager::Load()
{
	return ReplaceFromDatabase(false);
}

bool AchievementManager::Reload()
{
	return ReplaceFromDatabase(true);
}

bool AchievementManager::ReplaceFromDatabase(bool is_reload)
{
	AchievementManager staged;
	if (!staged.LoadSnapshot()) {
		if (is_reload && m_loaded) {
			LogError(
				"Achievement reload failed; the currently loaded achievement content "
				"remains active"
			);
		}
		return false;
	}

	Swap(staged);
	LogInfo(
		"{} [{}] achievement categories, [{}] definitions, and [{}] evaluation criteria",
		is_reload ? "Reloaded" : "Loaded",
		m_categories.size(),
		m_definitions.size(),
		m_criteria.size()
	);
	return true;
}

void AchievementManager::Swap(AchievementManager &other)
{
	using std::swap;

	// The indexes point into m_criteria. vector::swap preserves those addresses,
	// so the owning vectors and indexes must be swapped together.
	swap(m_loaded, other.m_loaded);
	swap(m_categories, other.m_categories);
	swap(m_definitions, other.m_definitions);
	swap(m_criteria, other.m_criteria);
	swap(m_definition_packet, other.m_definition_packet);
	swap(m_definition_indices, other.m_definition_indices);
	swap(m_criteria_by_event, other.m_criteria_by_event);
	swap(m_npc_name_kill_criteria, other.m_npc_name_kill_criteria);
	swap(m_criteria_by_achievement, other.m_criteria_by_achievement);
	swap(m_rewards, other.m_rewards);
	swap(m_reward_sets, other.m_reward_sets);
	swap(m_cast_requirements, other.m_cast_requirements);
	swap(m_required_classes, other.m_required_classes);
	swap(m_reset_on_version_change, other.m_reset_on_version_change);
	swap(m_error, other.m_error);
}

bool AchievementManager::LoadSnapshot()
{
	using namespace EQ::Achievements;

	Clear();
	if (!RuleB(Achievements, EnableAchievements)) {
		try {
			// Connected clients need an empty packet to clear the previous snapshot.
			auto definitions = SerializeDefinitions({}, {});
			m_definition_packet = CompressDefinitions(definitions);
		}
		catch (const std::exception &error) {
			LogError(
				"Failed to build disabled achievement definition packet: {}",
				error.what()
			);
			return false;
		}
		LogInfo("Achievement system is disabled");
		m_loaded = true;
		return true;
	}

	return LoadContent(content_db);
}
