// Included by definitions_db_test.cpp after its helpers (Check, the WorkerContext ctx, fixture database). Database fixture checks for
// hs-control/api/repair_items.cpp.
#pragma once

#include "hs-control/api/repair.h"

inline void TestRepairItems(hs::control::WorkerContext& ctx)
{
	using TestJson = hs::control::api::json;
	const auto sql = [&](const char* statement) {
		return ctx.db.QueryDatabase(statement).Success();
	};
	Check(sql("CREATE TABLE IF NOT EXISTS keyring("
	          "id INT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,"
	          "char_id INT NOT NULL DEFAULT 0,"
	          "item_id INT NOT NULL DEFAULT 0) ENGINE=InnoDB"), "repair keyring table");
	Check(sql("CREATE TABLE IF NOT EXISTS inventory("
	          "character_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "slot_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "item_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "charges SMALLINT UNSIGNED NOT NULL DEFAULT 0,"
	          "color INT UNSIGNED NOT NULL DEFAULT 0,"
	          "augment_one INT UNSIGNED NOT NULL DEFAULT 0,"
	          "augment_two INT UNSIGNED NOT NULL DEFAULT 0,"
	          "augment_three INT UNSIGNED NOT NULL DEFAULT 0,"
	          "augment_four INT UNSIGNED NOT NULL DEFAULT 0,"
	          "augment_five INT UNSIGNED NOT NULL DEFAULT 0,"
	          "augment_six INT UNSIGNED NOT NULL DEFAULT 0,"
	          "instnodrop TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "custom_data TEXT NULL,"
	          "ornament_icon INT UNSIGNED NOT NULL DEFAULT 0,"
	          "ornament_idfile INT UNSIGNED NOT NULL DEFAULT 0,"
	          "ornament_hero_model INT NOT NULL DEFAULT 0,"
	          "guid BIGINT UNSIGNED NOT NULL DEFAULT 0,"
	          "PRIMARY KEY (character_id, slot_id)) ENGINE=InnoDB"), "repair inventory table");
	Check(sql("CREATE TABLE IF NOT EXISTS hs_content_feed("
	          "domain TINYINT UNSIGNED NOT NULL,row_key VARCHAR(64) NOT NULL,"
	          "version INT UNSIGNED NOT NULL DEFAULT 0,hash BIGINT UNSIGNED NOT NULL DEFAULT 0,"
	          "deleted TINYINT UNSIGNED NOT NULL DEFAULT 0,resend TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "PRIMARY KEY (domain,row_key)) ENGINE=InnoDB"), "repair items content feed table");
	Check(sql("ALTER TABLE items "
	          "ADD COLUMN IF NOT EXISTS stackable INT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS stacksize INT NOT NULL DEFAULT 1,"
	          "ADD COLUMN IF NOT EXISTS maxcharges INT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS loregroup INT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS color INT UNSIGNED NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS itemclass INT NOT NULL DEFAULT 0"), "repair items columns");
	Check(sql("DELETE FROM items WHERE id BETWEEN 920001 AND 920010"), "clear repair test items");
	Check(sql("INSERT INTO items(id,Name,stackable,stacksize,maxcharges,loregroup,color,itemclass) VALUES"
	          "(920001,'Repair Plain Key',0,1,0,0,4278190335,0),"
	          "(920002,'Repair Stackable',1,20,0,0,100,0),"
	          "(920003,'Repair Charged',0,1,5,0,200,0),"
	          "(920004,'Repair Unlimited',0,1,-1,0,300,0),"
	          "(920005,'Repair Lore Self',0,1,0,-1,0,0),"
	          "(920006,'Repair Lore Group A',0,1,0,42,0,0),"
	          "(920007,'Repair Lore Group B',0,1,0,42,0,0),"
	          "(920008,'Repair Bag',0,1,0,0,999,1)"), "seed repair test items");
	Check(sql("DELETE FROM hs_content_feed WHERE domain=16 AND row_key='920009'") &&
	      sql("INSERT INTO hs_content_feed(domain,row_key,version,hash,deleted,resend) VALUES(16,'920009',1,1,1,0)"),
		"seed retired repair item");
	Check(sql("DELETE FROM hs_character_online WHERE character_id=1"), "clear lease before repair items test");

	const auto entry = [](const char* action, const char* target) {
		hs::audit::Entry e;
		e.action = action;
		e.target_type = target;
		e.admin_id = 1;
		e.admin_name = "fixture";
		e.role = "admin";
		e.request_id = "repair-items";
		e.message = "fixture reason";
		return e;
	};
	const auto one = [&](const std::string& query) {
		auto result = ctx.db.QueryDatabase(query);
		Check(result.Success() && result.RowCount() == 1 && result.begin()[0], "repair items count query");
		return std::string(result.begin()[0]);
	};
	const auto keyRows = [&] { return one("SELECT COUNT(*) FROM keyring WHERE char_id=1"); };
	const auto invRows = [&] { return one("SELECT COUNT(*) FROM inventory WHERE character_id=1"); };
	const auto auditRows = [&](const char* action, const char* result) {
		return one(fmt::format("SELECT COUNT(*) FROM hs_audit_log WHERE action='{}' AND result='{}'", action, result));
	};

	// --- Keyring read and write ---
	{
		auto res = hs::control::api::RepairKeysRead(ctx, 1);
		Check(res.status == 200 && TestJson::parse(res.body).at("keys").empty(), "read empty keyring");
		Check(hs::control::api::RepairKeysRead(ctx, 2).status == 404, "read keyring for deleted character");
		Check(hs::control::api::RepairKeysRead(ctx, 999999).status == 404, "read keyring for missing character");
		Check(hs::control::api::RepairKeysRead(ctx, 0).status == 400, "read keyring for character 0");
	}
	const auto callKeys = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairKeys(ctx, input, entry("repair.keys", "keyring"), 15, online);
	};
	const auto refuseKeys = [&](const TestJson& input, int status, const char* expected_action,
	                            const char* label, bool online = false, const char* audit_result = "denied") {
		const auto before = keyRows();
		const auto audits = auditRows(expected_action, audit_result);
		const auto res = callKeys(input, online);
		Check(res.status == status, label);
		Check(keyRows() == before, (std::string(label) + " writes no key").c_str());
		Check(auditRows(expected_action, audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return res;
	};

	// Add key success + read back with item name.
	{
		const auto res = callKeys({{"character", 1}, {"action", "add"}, {"item_id", 920001}, {"reason", "fixture reason"}});
		Check(res.status == 200, "add keyring entry");
		auto list = hs::control::api::RepairKeysRead(ctx, 1);
		Check(list.status == 200, "read keyring after add");
		const auto body = TestJson::parse(list.body);
		Check(body.at("keys").size() == 1 && body.at("keys")[0].at("item_id") == 920001 &&
		      body.at("keys")[0].at("name") == "Repair Plain Key", "keyring lists item id and name");
	}
	// Keyring refusals.
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920001}, {"reason", "dup"}},
		409, "repair.keys.add", "refuse duplicate keyring entry");
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920099}, {"reason", "missing"}},
		404, "repair.keys.add", "refuse unknown keyring item");
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920009}, {"reason", "retired"}},
		400, "repair.keys.add", "refuse retired keyring item");
	refuseKeys({{"character", 1}, {"action", "remove"}, {"item_id", 920002}, {"reason", "absent"}},
		404, "repair.keys.remove", "refuse removing missing keyring entry");
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920002}, {"reason", "online"}},
		409, "repair.keys.add", "refuse keyring add when world says online", true);
	refuseKeys({{"character", 2}, {"action", "add"}, {"item_id", 920002}, {"reason", "deleted"}},
		404, "repair.keys.add", "refuse keyring add for deleted character");
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920002}, {"reason", "extra"}, {"bogus", 1}},
		400, "repair.keys", "refuse unknown keyring field");
	refuseKeys({{"character", 1}, {"action", "other"}, {"item_id", 920002}, {"reason", "bad action"}},
		400, "repair.keys", "refuse invalid keyring action");
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920002}, {"reason", "bad\nreason"}},
		400, "repair.keys", "refuse keyring reason with control character");

	// Remove key success.
	{
		const auto res = callKeys({{"character", 1}, {"action", "remove"}, {"item_id", 920001}, {"reason", "cleanup"}});
		Check(res.status == 200 && keyRows() == "0", "remove keyring entry");
	}

	// --- Add inventory item ---
	const auto callAdd = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairItemAdd(ctx, input, entry("repair.item.add", "inventory"), 15, online);
	};
	const auto refuseAdd = [&](const TestJson& input, int status, const char* label,
	                           bool online = false, const char* audit_result = "denied") {
		const auto before = invRows();
		const auto audits = auditRows("repair.item.add", audit_result);
		const auto res = callAdd(input, online);
		Check(res.status == status, label);
		Check(invRows() == before, (std::string(label) + " writes no inventory row").c_str());
		Check(auditRows("repair.item.add", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return res;
	};

	// Plain common item lands in slot 23 with item color and no serial number.
	{
		const auto res = callAdd({{"character", 1}, {"item_id", 920001}, {"charges", 1}, {"reason", "add plain"}});
		Check(res.status == 200, "add plain item");
		const auto body = TestJson::parse(res.body);
		Check(body.at("slot") == 23, "plain item placed in slot 23");
		auto row = ctx.db.QueryDatabase(
			"SELECT item_id,charges,color,guid FROM inventory WHERE character_id=1 AND slot_id=23");
		Check(row.Success() && row.RowCount() == 1 && std::string(row.begin()[0]) == "920001" &&
		      std::string(row.begin()[1]) == "1" && std::string(row.begin()[2]) == "4278190335" &&
		      std::string(row.begin()[3]) == "0", "plain item row values");
	}
	// Stackable item lands in slot 24.
	{
		const auto res = callAdd({{"character", 1}, {"item_id", 920002}, {"charges", 15}, {"reason", "add stack"}});
		Check(res.status == 200, "add stackable item");
		const auto body = TestJson::parse(res.body);
		Check(body.at("slot") == 24, "stackable item placed in slot 24");
	}
	// Unlimited-charges item (-1) stored as 32767 (int16 max), matching SharedDatabase::UpdateInventorySlot.
	{
		const auto res = callAdd({{"character", 1}, {"item_id", 920004}, {"charges", -1}, {"reason", "add unlimited"}});
		Check(res.status == 200, "add unlimited-charge item");
		const auto body = TestJson::parse(res.body);
		Check(body.at("slot") == 25, "unlimited item placed in slot 25");
		Check(one("SELECT charges FROM inventory WHERE character_id=1 AND slot_id=25") == "32767",
			"unlimited charges stored as 32767");
	}
	// Non-common item (bag, itemclass 1) stores color 0.
	{
		const auto res = callAdd({{"character", 1}, {"item_id", 920008}, {"charges", 1}, {"reason", "add bag"}});
		Check(res.status == 200, "add bag item");
		const auto body = TestJson::parse(res.body);
		Check(body.at("slot") == 26, "bag placed in slot 26");
		Check(one("SELECT color FROM inventory WHERE character_id=1 AND slot_id=26") == "0",
			"non-common item stores color 0");
	}
	// Lore checks: self lore (-1) and shared lore group (42).
	{
		Check(callAdd({{"character", 1}, {"item_id", 920005}, {"charges", 1}, {"reason", "add lore"}}).status == 200,
			"add lore item first time");
		refuseAdd({{"character", 1}, {"item_id", 920005}, {"charges", 1}, {"reason", "dup lore"}},
			409, "refuse duplicate self-lore item");
		Check(callAdd({{"character", 1}, {"item_id", 920006}, {"charges", 1}, {"reason", "add lore group A"}}).status == 200,
			"add lore group A");
		refuseAdd({{"character", 1}, {"item_id", 920007}, {"charges", 1}, {"reason", "conflict lore group B"}},
			409, "refuse conflicting lore group item");
	}
	// Add refusals: unknown, retired, bad charges, bad fields, online, live lease.
	refuseAdd({{"character", 1}, {"item_id", 920099}, {"charges", 1}, {"reason", "unknown"}},
		404, "refuse adding unknown item");
	refuseAdd({{"character", 1}, {"item_id", 920009}, {"charges", 1}, {"reason", "retired"}},
		400, "refuse adding retired item");
	refuseAdd({{"character", 1}, {"item_id", 920002}, {"charges", 21}, {"reason", "over stack"}},
		400, "refuse stackable over stacksize");
	refuseAdd({{"character", 1}, {"item_id", 920002}, {"charges", 0}, {"reason", "zero stack"}},
		400, "refuse stackable with 0 charges");
	refuseAdd({{"character", 1}, {"item_id", 920003}, {"charges", 6}, {"reason", "over charges"}},
		400, "refuse charged item over maxcharges");
	refuseAdd({{"character", 1}, {"item_id", 920004}, {"charges", 1}, {"reason", "unlimited wrong"}},
		400, "refuse unlimited item without -1");
	refuseAdd({{"character", 1}, {"item_id", 920001}, {"charges", 2}, {"reason", "plain wrong"}},
		400, "refuse plain item with 2 charges");
	refuseAdd({{"character", 1}, {"item_id", 920001}, {"charges", 1}, {"reason", "extra"}, {"bogus", 1}},
		400, "refuse unknown add field");
	refuseAdd({{"character", 1}, {"item_id", 920001}, {"charges", 1}, {"reason", "world online"}},
		409, "refuse add when world says online", true);
	refuseAdd({{"character", 2}, {"item_id", 920001}, {"charges", 1}, {"reason", "deleted"}},
		404, "refuse add for deleted character");

	// Live lease refusal for both add and keys.
	Check(sql("REPLACE INTO hs_holders(holder_id,kind,epoch,machine,pid,build,started_at,heartbeat_at) "
	          "VALUES('repair-items-zone',2,1,'fixture',1,'fixture',NOW(3),NOW(3))"), "seed repair items holder");
	Check(sql("INSERT INTO hs_character_online(character_id,account_id,state,holder_id,holder_epoch,lease_token,"
	          "zone_id,instance_id,session_id,acquired_at,updated_at) "
	          "VALUES(1,1,1,'repair-items-zone',1,1,1,0,1,NOW(3),NOW(3))"), "seed live lease for repair items");
	refuseAdd({{"character", 1}, {"item_id", 920001}, {"charges", 1}, {"reason", "lease live"}},
		409, "refuse add when online lease is live");
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920001}, {"reason", "lease live"}},
		409, "repair.keys.add", "refuse key add when online lease is live");
	Check(sql("DELETE FROM hs_character_online WHERE character_id=1"), "clear live lease");
	Check(sql("DELETE FROM hs_holders WHERE holder_id='repair-items-zone'"), "clear repair items holder");

	// Fill remaining general slots (29..32) and verify 409 when full (never uses equipment/bank/cursor).
	for (int i = 0; i < 4; ++i) {
		Check(callAdd({{"character", 1}, {"item_id", 920001}, {"charges", 1}, {"reason", "fill"}}).status == 200,
			"fill general slot");
	}
	refuseAdd({{"character", 1}, {"item_id", 920001}, {"charges", 1}, {"reason", "full"}},
		409, "refuse add when all general slots 23..32 are occupied");

	// --- Remove inventory item ---
	const auto callRemove = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairItemRemove(ctx, input, entry("repair.item.remove", "inventory"), 15, online);
	};
	const auto refuseRemove = [&](const TestJson& input, int status, const char* label,
	                              bool online = false, const char* audit_result = "denied") {
		const auto before = invRows();
		const auto audits = auditRows("repair.item.remove", audit_result);
		const auto res = callRemove(input, online);
		Check(res.status == status, label);
		Check(invRows() == before, (std::string(label) + " writes no inventory change").c_str());
		Check(auditRows("repair.item.remove", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return res;
	};

	// Mismatched item and empty slot are 409 with "Refresh".
	{
		const auto r1 = refuseRemove({{"character", 1}, {"slot", 23}, {"expected_item_id", 920002}, {"reason", "mismatch"}},
			409, "refuse remove when slot holds a different item");
		Check(r1.body.find("Refresh") != std::string::npos, "mismatch refusal asks to refresh");
		const auto r2 = refuseRemove({{"character", 1}, {"slot", 0}, {"expected_item_id", 920001}, {"reason", "empty"}},
			409, "refuse remove on empty slot");
		Check(r2.body.find("Refresh") != std::string::npos, "empty slot refusal asks to refresh");
	}
	// Bag in slot 26 has children in 4010 + (26 - 23)*200 = 4610..4809: refuse removal while non-empty.
	Check(sql("INSERT INTO inventory(character_id,slot_id,item_id,charges,color,augment_one,augment_two,"
	          "augment_three,augment_four,augment_five,augment_six,instnodrop,custom_data,ornament_icon,"
	          "ornament_idfile,ornament_hero_model,guid) "
	          "VALUES(1,4610,920001,1,0,0,0,0,0,0,0,0,'inside-bag',0,0,0,500)"), "seed item inside bag at slot 26");
	refuseRemove({{"character", 1}, {"slot", 26}, {"expected_item_id", 920008}, {"reason", "bag full"}},
		409, "refuse removing a bag that still has contents");
	// Remove the child item first, check full row in audit `before`, then remove the now-empty bag.
	{
		const auto res = callRemove({{"character", 1}, {"slot", 4610}, {"expected_item_id", 920001}, {"reason", "empty bag"}});
		Check(res.status == 200, "remove item inside bag");
		auto audit = ctx.db.QueryDatabase(
			"SELECT `before` FROM hs_audit_log WHERE action='repair.item.remove' AND result='ok' "
			"AND target_key='1' ORDER BY id DESC LIMIT 1");
		Check(audit.Success() && audit.RowCount() == 1 && audit.begin()[0], "remove audit has before");
		const auto before = TestJson::parse(audit.begin()[0]);
		Check(before.at("character_id") == 1 && before.at("slot_id") == 4610 &&
		      before.at("item_id") == 920001 && before.at("custom_data") == "inside-bag" &&
		      before.at("guid") == 500, "remove audit before holds full inventory row");
	}
	Check(callRemove({{"character", 1}, {"slot", 26}, {"expected_item_id", 920008}, {"reason", "now empty"}}).status == 200,
		"remove empty bag");

	// Remove refusals: online, bad fields, deleted character.
	refuseRemove({{"character", 1}, {"slot", 23}, {"expected_item_id", 920001}, {"reason", "online"}},
		409, "refuse remove when world says online", true);
	refuseRemove({{"character", 1}, {"slot", 23}, {"expected_item_id", 920001}, {"reason", "extra"}, {"bogus", 1}},
		400, "refuse unknown remove field");
	refuseRemove({{"character", 2}, {"slot", 23}, {"expected_item_id", 920001}, {"reason", "deleted"}},
		404, "refuse remove for deleted character");

	// Content unreadable -> 503 and writes nothing.
	Check(sql("RENAME TABLE items TO repair_items_hidden"), "hide items table");
	refuseAdd({{"character", 1}, {"item_id", 920001}, {"charges", 1}, {"reason", "unreadable"}},
		503, "refuse add when content is unreadable", false, "failed");
	refuseKeys({{"character", 1}, {"action", "add"}, {"item_id", 920001}, {"reason", "unreadable"}},
		503, "repair.keys.add", "refuse key add when content is unreadable", false, "failed");
	Check(sql("RENAME TABLE repair_items_hidden TO items"), "restore items table");

	// Clean up everything this test added, leaving the fixture as it was found.
	Check(sql("DELETE FROM keyring WHERE char_id=1"), "clean repair keyring");
	Check(sql("DELETE FROM inventory WHERE character_id=1"), "clean repair inventory");
	Check(sql("DROP TABLE keyring"), "drop repair keyring table");
	Check(sql("DROP TABLE inventory"), "drop repair inventory table");
	Check(sql("DROP TABLE hs_content_feed"), "drop repair items content feed table");
	Check(sql("DELETE FROM items WHERE id BETWEEN 920001 AND 920010"), "clean repair test items");
	Check(sql("ALTER TABLE items DROP COLUMN stackable, DROP COLUMN stacksize, DROP COLUMN maxcharges, "
	          "DROP COLUMN loregroup, DROP COLUMN color, DROP COLUMN itemclass"),
		"restore fixture items columns");
}
