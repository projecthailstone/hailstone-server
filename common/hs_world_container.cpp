#include "common/hs_world_container.h"

#include "common/item_instance.h"

#include <fmt/format.h>
#include <fmt/ranges.h>

namespace hs::world_container {

const char *const kMigrationCheck = "SHOW COLUMNS FROM `object_contents` LIKE 'hs_last_user'";

const char *const kMigrationSql = R"(
ALTER TABLE `object_contents` ADD COLUMN IF NOT EXISTS `hs_last_user` int unsigned NOT NULL DEFAULT 0
  COMMENT 'the character that last used the world container (0: unknown); docs/server/zone-state.md 16.13',
  ALGORITHM=INSTANT;
)";

std::string StampSql(uint32 zone_id, uint32 parent_id, uint32 character_id)
{
	return fmt::format(
		"UPDATE `object_contents` SET `hs_last_user` = {} WHERE `parentid` = {} AND `zoneid` = {}",
		character_id, parent_id, zone_id);
}

std::string LastUserSql(uint32 parent_id)
{
	return fmt::format("SELECT MAX(`hs_last_user`) FROM `object_contents` WHERE `parentid` = {}", parent_id);
}

std::string LastUsersSql(const std::vector<uint32> &parent_ids)
{
	if (parent_ids.empty()) {
		return {};
	}
	return fmt::format("SELECT `parentid`, MAX(`hs_last_user`) FROM `object_contents` WHERE `parentid` IN ({}) "
		"GROUP BY `parentid`", fmt::join(parent_ids, ", "));
}

bool ReturnItems(EQ::ItemInstance &container, const std::function<bool(EQ::ItemInstance *)> &give)
{
	bool changed = false;
	for (uint8 i = EQ::invbag::SLOT_BEGIN; i <= EQ::invbag::SLOT_END; i++) {
		EQ::ItemInstance *inst = container.PopItem(i);
		if (!inst) {
			continue;
		}
		const int16 charges = inst->GetCharges();
		if (give(inst)) {
			changed = true;
		} else {
			// refused: back into its slot (PutItem copies), with what is left of a stack
			container.PutItem(i, *inst);
			changed = changed || inst->GetCharges() != charges;
		}
		delete inst; // the inventory took a copy (InventoryProfile::PutItem and PushCursor clone)
	}
	return changed;
}

} // namespace hs::world_container
