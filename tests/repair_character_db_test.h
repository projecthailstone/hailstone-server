// Included by definitions_db_test.cpp after its helpers (Check, Fixture's tables). Database fixture checks for
// hs-control/api/repair_character.cpp.
#pragma once

#include "hs-control/api/repair.h"

inline void TestRepairCharacter(hs::control::WorkerContext& ctx)
{
	using TestJson = hs::control::api::json;
	const auto sql = [&](const char* statement) {
		return ctx.db.QueryDatabase(statement).Success();
	};
	Check(sql("ALTER TABLE character_data "
	          "ADD COLUMN IF NOT EXISTS account_id INT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS level INT UNSIGNED NOT NULL DEFAULT 1,"
	          "ADD COLUMN IF NOT EXISTS zone_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS zone_instance INT UNSIGNED NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS x FLOAT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS y FLOAT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS z FLOAT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS heading FLOAT NOT NULL DEFAULT 0"),
		"repair character columns");
	Check(sql("ALTER TABLE zone "
	          "ADD COLUMN IF NOT EXISTS id INT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS version TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS short_name VARCHAR(32) NOT NULL DEFAULT '',"
	          "ADD COLUMN IF NOT EXISTS safe_x FLOAT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS safe_y FLOAT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS safe_z FLOAT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS safe_heading FLOAT NOT NULL DEFAULT 0"),
		"repair zone columns");
	Check(sql("DELETE FROM zone WHERE zoneidnumber IN (9101,9102)") &&
	      sql("INSERT INTO zone(id,zoneidnumber,version,short_name,safe_x,safe_y,safe_z,safe_heading) VALUES"
	          "(91010,9101,0,'repairhome',10.5,-20.25,3.5,128.0),"
	          "(91020,9102,1,'repairalt',99.0,99.0,99.0,0.0)"),
		"seed repair zones");
	Check(sql("DELETE FROM character_data WHERE id IN (9101,9102,9103,9104,9105)") &&
	      sql("INSERT INTO character_data(id,name,deleted_at,account_id,level,zone_id,zone_instance,x,y,z,heading) VALUES"
	          "(9101,'RepairHero',NULL,42,60,9101,7,1.0,2.0,3.0,45.0),"
	          "(9102,'FallenHero-deleted-1700000000',NOW(),42,55,9101,0,0,0,0,0),"
	          "(9103,'TakenName-deleted-1700000001',NOW(),42,50,9101,0,0,0,0,0),"
	          "(9104,'TakenName',NULL,43,10,9101,0,0,0,0,0),"
	          "(9105,'Bad1-deleted-1700000002',NOW(),42,12,9101,0,0,0,0,0)"),
		"seed repair characters");
	Check(sql("DELETE FROM hs_holders WHERE holder_id='repair-char-zone'") &&
	      sql("INSERT INTO hs_holders(holder_id,kind,epoch,machine,pid,build,started_at,heartbeat_at) "
	          "VALUES('repair-char-zone',2,1,'fixture',1,'fixture',NOW(3),NOW(3))"),
		"seed repair character holder");

	const auto entry = [](const char* action) {
		hs::audit::Entry e;
		e.action = action;
		e.target_type = "character_data";
		e.admin_id = 1;
		e.admin_name = "fixture";
		e.role = "admin";
		e.request_id = "repair-character";
		e.message = "fixture reason";
		return e;
	};
	const auto move = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairCharacterMove(ctx, input, entry("repair.character.move"), 15, online);
	};
	const auto restore = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairCharacterRestore(ctx, input, entry("repair.character.restore"), 15, online);
	};
	const auto one = [&](const std::string& query) {
		auto result = ctx.db.QueryDatabase(query);
		Check(result.Success() && result.RowCount() == 1 && result.begin()[0], "repair char scalar query");
		return std::string(result.begin()[0]);
	};
	const auto auditRows = [&](const char* action, const char* result) {
		return one(fmt::format("SELECT COUNT(*) FROM hs_audit_log WHERE action='{}' AND result='{}'", action, result));
	};
	const auto snapshot = [&](int id) {
		return one(fmt::format(
			"SELECT CONCAT(name,'|',IFNULL(deleted_at,'NULL'),'|',zone_id,'|',zone_instance,'|',x,'|',y,'|',z,'|',heading) "
			"FROM character_data WHERE id={}", id));
	};
	const auto setLease = [&](int char_id, bool live) {
		Check(ctx.db.QueryDatabase(fmt::format("DELETE FROM hs_character_online WHERE character_id={}", char_id)).Success(),
			"clear repair char lease");
		if (char_id <= 0) return;
		Check(ctx.db.QueryDatabase(fmt::format(
			"INSERT INTO hs_character_online(character_id,account_id,state,holder_id,holder_epoch,lease_token,"
			"zone_id,instance_id,session_id,acquired_at,updated_at) "
			"VALUES({},42,1,'repair-char-zone',1,1,9101,0,1,NOW(3),NOW(3))", char_id)).Success(),
			"insert repair char lease");
		Check(ctx.db.QueryDatabase(fmt::format(
			"UPDATE hs_holders SET heartbeat_at={} WHERE holder_id='repair-char-zone'",
			live ? "NOW(3)" : "NOW(3)-INTERVAL 60 SECOND")).Success(),
			"set repair char holder heartbeat");
	};
	const auto clearLease = [&](int char_id) {
		Check(ctx.db.QueryDatabase(fmt::format("DELETE FROM hs_character_online WHERE character_id={}", char_id)).Success(),
			"clear repair char lease");
	};
	const auto refuseMove = [&](const TestJson& input, int target_id, int status, const char* label,
		bool online = false, const char* audit_result = "denied") {
		const auto before = target_id > 0 ? snapshot(target_id) : std::string();
		const auto audits = auditRows("repair.character.move", audit_result);
		const auto response = move(input, online);
		Check(response.status == status, label);
		if (target_id > 0) Check(snapshot(target_id) == before, (std::string(label) + " writes nothing").c_str());
		Check(auditRows("repair.character.move", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return response;
	};
	const auto refuseRestore = [&](const TestJson& input, int target_id, int status, const char* label,
		bool online = false, const char* audit_result = "denied") {
		const auto before = target_id > 0 ? snapshot(target_id) : std::string();
		const auto audits = auditRows("repair.character.restore", audit_result);
		const auto response = restore(input, online);
		Check(response.status == status, label);
		if (target_id > 0) Check(snapshot(target_id) == before, (std::string(label) + " writes nothing").c_str());
		Check(auditRows("repair.character.restore", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return response;
	};

	// GET repair/character
	{
		const auto r = hs::control::api::RepairCharacterGet(ctx, 9101);
		Check(r.status == 200, "get active character");
		const auto body = TestJson::parse(r.body);
		Check(body.at("id") == 9101 && body.at("name") == "RepairHero" && body.at("account_id") == 42 &&
		      body.at("level") == 60 && body.at("zone_id") == 9101 && body.at("zone_short_name") == "repairhome" &&
		      body.at("deleted") == false && body.at("original_name") == "RepairHero",
			"active character fields");
	}
	{
		const auto r = hs::control::api::RepairCharacterGet(ctx, 9102);
		Check(r.status == 200, "get deleted character");
		const auto body = TestJson::parse(r.body);
		Check(body.at("id") == 9102 && body.at("name") == "FallenHero-deleted-1700000000" &&
		      body.at("deleted") == true && body.at("original_name") == "FallenHero",
			"deleted character strips suffix");
	}
	Check(hs::control::api::RepairCharacterGet(ctx, 999999).status == 404, "get missing character is 404");
	Check(hs::control::api::RepairCharacterGet(ctx, 0).status == 400, "get character 0 is 400");

	// POST repair/character/move refusals write nothing
	const auto baseMove = [] {
		return TestJson{{"character", 9101}, {"zone", "repairhome"}, {"reason", "unstuck"}};
	};
	{
		auto input = baseMove();
		input["bogus"] = 1;
		refuseMove(input, 9101, 400, "refuse unknown move field");
		input = baseMove();
		input["reason"] = "   ";
		refuseMove(input, 9101, 400, "refuse blank move reason");
		input = baseMove();
		input["reason"] = "bad\nreason";
		refuseMove(input, 9101, 400, "refuse move reason with control");
		input = baseMove();
		input["character"] = 0;
		refuseMove(input, 0, 400, "refuse move character 0");
		input = baseMove();
		input["zone"] = "bad zone!";
		refuseMove(input, 9101, 400, "refuse invalid zone short name");
		input = baseMove();
		input["zone"] = "nosuchzone";
		refuseMove(input, 9101, 404, "refuse unknown zone");
		input = baseMove();
		input["zone"] = "repairalt";
		refuseMove(input, 9101, 404, "refuse zone without version 0");
		input = baseMove();
		input["character"] = 999999;
		refuseMove(input, 0, 404, "refuse move missing character");
		input = baseMove();
		input["character"] = 9102;
		refuseMove(input, 9102, 409, "refuse move deleted character");
	}
	// Online refusals for move
	{
		const auto r = refuseMove(baseMove(), 9101, 409, "refuse move when world says online", true);
		Check(TestJson::parse(r.body).at("error").at("message") ==
		      "The character is online. Log them out before moving the character.", "online move message");
		setLease(9101, true);
		refuseMove(baseMove(), 9101, 409, "refuse move when online lease is live", false);
		setLease(9101, false); // stale lease allows move
	}
	// Move success (with stale lease)
	{
		const auto r = move(baseMove());
		Check(r.status == 200, "move offline character to version 0 safe point");
		const auto body = TestJson::parse(r.body);
		Check(body.at("character") == 9101 && body.at("zone_id") == 9101 && body.at("zone") == "repairhome" &&
		      body.at("zone_instance") == 0, "move response fields");
		auto row = ctx.db.QueryDatabase(
			"SELECT zone_id,zone_instance,ROUND(x,2),ROUND(y,2),ROUND(z,2),ROUND(heading,2) "
			"FROM character_data WHERE id=9101");
		Check(row.Success() && row.RowCount() == 1 && std::string(row.begin()[0]) == "9101" &&
		      std::string(row.begin()[1]) == "0" && std::string(row.begin()[2]) == "10.50" &&
		      std::string(row.begin()[3]) == "-20.25" && std::string(row.begin()[4]) == "3.50" &&
		      std::string(row.begin()[5]) == "128.00", "move wrote safe point and cleared instance");
		auto audit = ctx.db.QueryDatabase(
			"SELECT `before`,`after`,message FROM hs_audit_log WHERE action='repair.character.move' "
			"AND result='ok' AND target_key='9101' ORDER BY id DESC LIMIT 1");
		Check(audit.Success() && audit.RowCount() == 1 && audit.begin()[0] && audit.begin()[1] &&
		      TestJson::parse(audit.begin()[0]).at("zone_instance") == 7 &&
		      TestJson::parse(audit.begin()[1]).at("zone_instance") == 0 &&
		      TestJson::parse(audit.begin()[1]).at("zone") == "repairhome" &&
		      std::string(audit.begin()[2]).find("unstuck") != std::string::npos,
			"move audit records before and after position");
	}
	clearLease(9101);

	// Unreadable content or lease table is 503 and writes nothing
	Check(sql("RENAME TABLE zone TO repair_zone_saved"), "hide zone table");
	refuseMove(baseMove(), 9101, 503, "refuse move when zone table is unreadable", false, "failed");
	Check(sql("RENAME TABLE repair_zone_saved TO zone"), "restore zone table");
	Check(sql("RENAME TABLE hs_character_online TO repair_online_saved"), "hide lease table");
	refuseMove(baseMove(), 9101, 503, "refuse move when lease table is unreadable", false, "failed");
	Check(sql("RENAME TABLE repair_online_saved TO hs_character_online"), "restore lease table");

	// POST repair/character/restore refusals write nothing
	const auto baseRestore = [](int id) {
		return TestJson{{"character", id}, {"reason", "player request"}};
	};
	{
		auto input = baseRestore(9102);
		input["bogus"] = 1;
		refuseRestore(input, 9102, 400, "refuse unknown restore field");
		input = baseRestore(9102);
		input["reason"] = "";
		refuseRestore(input, 9102, 400, "refuse empty restore reason");
		refuseRestore(baseRestore(999999), 0, 404, "refuse restore missing character");
		refuseRestore(baseRestore(9101), 9101, 409, "refuse restore non-deleted character");
		refuseRestore(baseRestore(9102), 9102, 409, "refuse restore when world says online", true);
		setLease(9102, true);
		refuseRestore(baseRestore(9102), 9102, 409, "refuse restore when lease is live", false);
		clearLease(9102);
		input = baseRestore(9102);
		input["name"] = "Abc";
		refuseRestore(input, 9102, 400, "refuse short restore name");
		input = baseRestore(9102);
		input["name"] = "Abcdefghijklmnop";
		refuseRestore(input, 9102, 400, "refuse long restore name");
		input = baseRestore(9102);
		input["name"] = "Hero99";
		refuseRestore(input, 9102, 400, "refuse non-letter restore name");
		refuseRestore(baseRestore(9105), 9105, 400, "refuse invalid stripped original name");
		// Name taken by another character (case-insensitive)
		refuseRestore(baseRestore(9103), 9103, 409, "refuse restore when original name is taken");
		input = baseRestore(9102);
		input["name"] = "takenname";
		refuseRestore(input, 9102, 409, "refuse restore when explicit name collides case-insensitively");
	}
	// Restore success with missing bot_data table (treats missing bot_data as no bots)
	{
		const auto r = restore(baseRestore(9102));
		Check(r.status == 200, "restore deleted character without bot_data table");
		const auto body = TestJson::parse(r.body);
		Check(body.at("character") == 9102 && body.at("name") == "FallenHero" &&
		      body.at("message").get<std::string>().find("bots") != std::string::npos,
			"restore response strips suffix and notes bots");
		Check(one("SELECT name FROM character_data WHERE id=9102") == "FallenHero" &&
		      one("SELECT deleted_at IS NULL FROM character_data WHERE id=9102") == "1",
			"restore cleared deleted_at and restored name");
		auto audit = ctx.db.QueryDatabase(
			"SELECT `before`,`after`,message FROM hs_audit_log WHERE action='repair.character.restore' "
			"AND result='ok' AND target_key='9102' ORDER BY id DESC LIMIT 1");
		Check(audit.Success() && audit.RowCount() == 1 && audit.begin()[0] && audit.begin()[1] &&
		      TestJson::parse(audit.begin()[0]).at("deleted") == true &&
		      TestJson::parse(audit.begin()[1]).at("name") == "FallenHero" &&
		      TestJson::parse(audit.begin()[1]).at("deleted") == false,
			"restore audit records before and after");
	}
	// Create bot_data and verify bot name collision is refused, then restore with explicit name succeeds
	Check(sql("CREATE TABLE IF NOT EXISTS bot_data("
	          "bot_id INT UNSIGNED NOT NULL PRIMARY KEY,owner_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "name VARCHAR(64) NOT NULL DEFAULT '') ENGINE=InnoDB") &&
	      sql("INSERT INTO bot_data(bot_id,owner_id,name) VALUES(1,9101,'BotHero')"),
		"seed bot_data table");
	{
		auto input = baseRestore(9103);
		input["name"] = "bothero";
		refuseRestore(input, 9103, 409, "refuse restore when name is held by a bot");
		input["name"] = "FreshName";
		const auto r = restore(input);
		Check(r.status == 200, "restore deleted character with explicit name");
		const auto body = TestJson::parse(r.body);
		Check(body.at("name") == "FreshName" &&
		      one("SELECT name FROM character_data WHERE id=9103") == "FreshName" &&
		      one("SELECT deleted_at IS NULL FROM character_data WHERE id=9103") == "1",
			"explicit restore name saved");
	}

	// Clean up everything this test added, leaving the fixture as it was found.
	Check(sql("DROP TABLE IF EXISTS bot_data"), "drop repair bot_data table");
	Check(sql("DELETE FROM hs_character_online WHERE character_id IN (9101,9102,9103,9104,9105)"),
		"clean repair char leases");
	Check(sql("DELETE FROM hs_holders WHERE holder_id='repair-char-zone'"), "clean repair char holder");
	Check(sql("DELETE FROM character_data WHERE id IN (9101,9102,9103,9104,9105)"), "clean repair characters");
	Check(sql("DELETE FROM zone WHERE zoneidnumber IN (9101,9102)"), "clean repair zones");
	Check(sql("ALTER TABLE character_data DROP COLUMN account_id, DROP COLUMN level, DROP COLUMN zone_id, "
	          "DROP COLUMN zone_instance, DROP COLUMN x, DROP COLUMN y, DROP COLUMN z, DROP COLUMN heading"),
		"restore fixture character_data columns");
	Check(sql("ALTER TABLE zone DROP COLUMN id, DROP COLUMN version, DROP COLUMN short_name, "
	          "DROP COLUMN safe_x, DROP COLUMN safe_y, DROP COLUMN safe_z, DROP COLUMN safe_heading"),
		"restore fixture zone columns");
}
