#pragma once

#include "common/achievement_content.h"
#include "zone/reward_selection.h"

class AchievementManager : public AchievementContent
{
public:
	static AchievementManager &Instance();

	bool Load();
	bool Reload();

private:
	AchievementManager() = default;

	bool LoadSnapshot();
	bool ReplaceFromDatabase(bool is_reload);
	void Swap(AchievementManager &other);
};
