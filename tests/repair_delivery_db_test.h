// Included by definitions_db_test.cpp after its helpers (Check, the WorkerContext ctx, fixture database). Database fixture checks for
// hs-control/api/repair_delivery.cpp.
#pragma once

#include "hs-control/api/repair.h"

inline void TestRepairDelivery(hs::control::WorkerContext& ctx)
{
	using TestJson = hs::control::api::json;
	const auto sql = [&](const char* statement) {
		return ctx.db.QueryDatabase(statement).Success();
	};
	Check(sql("CREATE TABLE IF NOT EXISTS character_parcels("
	          "id INT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,char_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "item_id INT UNSIGNED NOT NULL DEFAULT 0,aug_slot_1 INT UNSIGNED NOT NULL DEFAULT 0,"
	          "aug_slot_2 INT UNSIGNED NOT NULL DEFAULT 0,aug_slot_3 INT UNSIGNED NOT NULL DEFAULT 0,"
	          "aug_slot_4 INT UNSIGNED NOT NULL DEFAULT 0,aug_slot_5 INT UNSIGNED NOT NULL DEFAULT 0,"
	          "aug_slot_6 INT UNSIGNED NOT NULL DEFAULT 0,slot_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "quantity INT UNSIGNED NOT NULL DEFAULT 0,evolve_amount INT UNSIGNED NOT NULL DEFAULT 0,"
	          "from_name VARCHAR(64) NULL DEFAULT NULL,note VARCHAR(1024) NULL DEFAULT NULL,"
	          "sent_date DATETIME NULL DEFAULT NULL,"
	          "UNIQUE KEY data_constraint (slot_id,char_id)) ENGINE=InnoDB"), "repair parcel table");
	Check(sql("CREATE TABLE IF NOT EXISTS mail("
	          "msgid INT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,charid INT UNSIGNED NOT NULL DEFAULT 0,"
	          "`timestamp` INT NOT NULL DEFAULT 0,`from` VARCHAR(64) NOT NULL DEFAULT '',"
	          "subject VARCHAR(255) NOT NULL DEFAULT '',body TEXT NOT NULL,"
	          "`to` VARCHAR(255) NOT NULL DEFAULT '',status TINYINT NOT NULL DEFAULT 0) ENGINE=InnoDB"),
		"repair mail table");
	Check(sql("CREATE TABLE IF NOT EXISTS hs_content_feed("
	          "domain TINYINT UNSIGNED NOT NULL,row_key VARCHAR(64) NOT NULL,"
	          "version INT UNSIGNED NOT NULL DEFAULT 0,hash BIGINT UNSIGNED NOT NULL DEFAULT 0,"
	          "deleted TINYINT UNSIGNED NOT NULL DEFAULT 0,resend TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "PRIMARY KEY (domain,row_key)) ENGINE=InnoDB"), "repair content feed table");
	Check(sql("ALTER TABLE items ADD COLUMN IF NOT EXISTS stackable INT NOT NULL DEFAULT 0,"
	          "ADD COLUMN IF NOT EXISTS stacksize INT NOT NULL DEFAULT 1,"
	          "ADD COLUMN IF NOT EXISTS maxcharges INT NOT NULL DEFAULT -1"), "repair item columns");
	Check(sql("DELETE FROM items WHERE id IN (910001,910002,910003,99990) AND "
	          "id<>3"), "clear repair items");
	Check(sql("INSERT INTO items(id,Name,stackable,stacksize,maxcharges) VALUES"
	          "(910001,'Repair Stackable',1,5,-1),(910002,'Repair Charged',0,1,3),"
	          "(910003,'Repair Plain',0,1,0),(99990,'Parcel Money',0,1,-1)"), "seed repair items");
	Check(sql("DELETE FROM hs_content_feed WHERE domain=16 AND row_key='910004'") &&
	      sql("INSERT INTO hs_content_feed(domain,row_key,version,hash,deleted,resend) VALUES(16,'910004',1,1,1,0)"),
		"seed retired item tombstone");
	Check(sql("DELETE FROM rule_values WHERE rule_name='Parcel:ParcelMaxItems'"), "clear parcel limit rule");

	const auto entry = [](const char* action, const char* target) {
		hs::audit::Entry e;
		e.action = action;
		e.target_type = target;
		e.admin_id = 1;
		e.admin_name = "fixture";
		e.role = "admin";
		e.request_id = "repair-delivery";
		e.message = "fixture reason";
		return e;
	};
	const auto parcel = [&](const TestJson& input) {
		return hs::control::api::RepairParcel(ctx, input, entry("repair.parcel.send", "character_parcels"));
	};
	const auto mail = [&](const TestJson& input, const std::string& short_name = "fixture") {
		return hs::control::api::RepairMail(ctx, input, entry("repair.mail.send", "mail"), short_name);
	};
	const auto one = [&](const std::string& query) {
		auto result = ctx.db.QueryDatabase(query);
		Check(result.Success() && result.RowCount() == 1 && result.begin()[0], "repair count query");
		return std::string(result.begin()[0]);
	};
	const auto parcelRows = [&] { return one("SELECT COUNT(*) FROM character_parcels WHERE char_id=1"); };
	const auto mailRows = [&] { return one("SELECT COUNT(*) FROM mail WHERE charid=1"); };
	const auto auditRows = [&](const char* action, const char* result) {
		return one(fmt::format("SELECT COUNT(*) FROM hs_audit_log WHERE action='{}' AND result='{}'", action, result));
	};
	const auto refuseParcel = [&](const TestJson& input, int status, const char* label, const char* audit_result = "denied") {
		const auto parcels = parcelRows();
		const auto audits = auditRows("repair.parcel.send", audit_result);
		const auto response = parcel(input);
		Check(response.status == status, label);
		Check(parcelRows() == parcels, (std::string(label) + " writes no parcel").c_str());
		Check(auditRows("repair.parcel.send", audit_result) == std::to_string(std::stoll(audits) + 1),
			label);
		return response;
	};
	const auto refuseMail = [&](const TestJson& input, int status, const char* label, const char* audit_result = "denied") {
		const auto mails = mailRows();
		const auto audits = auditRows("repair.mail.send", audit_result);
		const auto response = mail(input);
		Check(response.status == status, label);
		Check(mailRows() == mails, (std::string(label) + " writes no mail").c_str());
		Check(auditRows("repair.mail.send", audit_result) == std::to_string(std::stoll(audits) + 1),
			label);
		return response;
	};
	const auto baseParcel = [] {
		return TestJson{{"character", 1}, {"item_id", 910001}, {"quantity", 3},
			{"from", "Support"}, {"note", "replacement"}, {"reason", "fixture reason"}};
	};
	const auto baseMail = [] {
		return TestJson{{"character", 1}, {"from", "Support Team"}, {"subject", "Replacement"},
			{"body", "First line\nSecond line 'quoted'"}, {"reason", "fixture reason"}};
	};

	// Successes first, in slot order: stackable, plain, charged, copper money, platinum money.
	{
		auto response = parcel(baseParcel());
		Check(response.status == 200, "send stackable parcel");
		const auto body = TestJson::parse(response.body);
		Check(body.at("slot_id") == 1 && body.at("item_id") == 910001 && body.at("quantity") == 3 &&
		      body.at("parcel_id").get<uint64_t>() > 0, "stackable parcel answer");
		const auto row = ctx.db.QueryDatabase(
			"SELECT id,item_id,quantity,from_name,note,aug_slot_1,evolve_amount,sent_date IS NOT NULL "
			"FROM character_parcels WHERE char_id=1 AND slot_id=1");
		Check(row.Success() && row.RowCount() == 1 && std::string(row.begin()[1]) == "910001" &&
		      std::string(row.begin()[2]) == "3" && std::string(row.begin()[3]) == "Support" &&
		      std::string(row.begin()[4]) == "replacement" && std::string(row.begin()[5]) == "0" &&
		      std::string(row.begin()[6]) == "0" && std::string(row.begin()[7]) == "1", "stackable parcel row");
		const auto audit = ctx.db.QueryDatabase(
			"SELECT message,`after` FROM hs_audit_log WHERE action='repair.parcel.send' AND result='ok' "
			"AND target_key='1' ORDER BY id DESC LIMIT 1");
		Check(audit.Success() && audit.RowCount() == 1 &&
		      std::string(audit.begin()[0]).find("item 910001 quantity 3") != std::string::npos &&
		      std::string(audit.begin()[0]).find("fixture reason") != std::string::npos &&
		      audit.begin()[1] && TestJson::parse(audit.begin()[1]).at("slot_id") == 1,
			"parcel audit holds ids and reason");
	}
	{
		auto input = baseParcel();
		input["item_id"] = 910003;
		input["quantity"] = 1;
		const auto body = TestJson::parse(parcel(input).body);
		Check(body.at("slot_id") == 2, "send plain parcel");
	}
	{
		auto input = baseParcel();
		input["item_id"] = 910002;
		input["quantity"] = 2;
		const auto body = TestJson::parse(parcel(input).body);
		Check(body.at("slot_id") == 3 && body.at("quantity") == 2, "send charged parcel");
	}
	{
		auto input = baseParcel();
		input["item_id"] = 99990;
		input["quantity"] = 1500;
		const auto body = TestJson::parse(parcel(input).body);
		Check(body.at("slot_id") == 4 && body.at("quantity") == 1500, "send copper money parcel");
	}
	{
		TestJson input{{"character", 1}, {"platinum", 2}, {"from", "Support"},
			{"note", "money"}, {"reason", "fixture reason"}};
		const auto body = TestJson::parse(parcel(input).body);
		Check(body.at("slot_id") == 5 && body.at("item_id") == 99990 && body.at("quantity") == 2000,
			"send platinum money parcel");
		Check(one("SELECT quantity FROM character_parcels WHERE char_id=1 AND slot_id=5") == "2000",
			"platinum stored as copper");
	}
	// The next free slot is the smallest unused one, as in the zone.
	Check(sql("DELETE FROM character_parcels WHERE char_id=1 AND slot_id=2"), "free parcel slot 2");
	{
		auto input = baseParcel();
		input["item_id"] = 910003;
		input["quantity"] = 1;
		const auto body = TestJson::parse(parcel(input).body);
		Check(body.at("slot_id") == 2, "reuse the smallest free parcel slot");
	}

	// Parcel refusals write nothing.
	{
		auto input = baseParcel();
		input["bogus"] = 1;
		refuseParcel(input, 400, "refuse unknown parcel field");
	}
	{
		auto input = baseParcel();
		input["reason"] = "   ";
		refuseParcel(input, 400, "refuse blank parcel reason");
		input = baseParcel();
		input["reason"] = "bad\nreason";
		refuseParcel(input, 400, "refuse parcel reason with a control");
	}
	{
		auto input = baseParcel();
		input["character"] = 999999;
		refuseParcel(input, 404, "refuse parcel to a missing character");
		input = baseParcel();
		input["character"] = 2;
		refuseParcel(input, 404, "refuse parcel to a deleted character");
		input = baseParcel();
		input["character"] = 0;
		refuseParcel(input, 400, "refuse parcel to character 0");
		input = baseParcel();
		input["character"] = "1";
		refuseParcel(input, 400, "refuse parcel with a text character");
	}
	{
		auto input = baseParcel();
		input["item_id"] = 910099;
		refuseParcel(input, 404, "refuse an unknown parcel item");
		input = baseParcel();
		input["item_id"] = 910004;
		const auto response = refuseParcel(input, 400, "refuse a retired parcel item");
		Check(response.body.find("retired") != std::string::npos, "retired parcel message");
	}
	{
		auto input = baseParcel();
		input["quantity"] = 6;
		refuseParcel(input, 400, "refuse a stack over the stack size");
		input = baseParcel();
		input["quantity"] = 0;
		refuseParcel(input, 400, "refuse a zero parcel quantity");
		input = baseParcel();
		input["quantity"] = "3";
		refuseParcel(input, 400, "refuse a text parcel quantity");
		input = baseParcel();
		input["item_id"] = 910002;
		input["quantity"] = 4;
		refuseParcel(input, 400, "refuse charges over the item maximum");
		input = baseParcel();
		input["item_id"] = 910003;
		input["quantity"] = 2;
		refuseParcel(input, 400, "refuse quantity 2 for a plain item");
		input = baseParcel();
		input["item_id"] = 99990;
		input["quantity"] = 0;
		refuseParcel(input, 400, "refuse zero copper");
		input = baseParcel();
		input["item_id"] = 99990;
		input["quantity"] = static_cast<int64_t>(INT32_MAX) + 1;
		refuseParcel(input, 400, "refuse copper over the maximum");
	}
	{
		TestJson input{{"character", 1}, {"platinum", 0}, {"from", "Support"},
			{"note", ""}, {"reason", "fixture reason"}};
		refuseParcel(input, 400, "refuse zero platinum");
		input["platinum"] = INT32_MAX / 1000 + 1;
		refuseParcel(input, 400, "refuse platinum over the copper maximum");
		input["platinum"] = 1;
		input["item_id"] = 910001;
		refuseParcel(input, 400, "refuse platinum beside item fields");
	}
	{
		auto input = baseParcel();
		input["from"] = "";
		refuseParcel(input, 400, "refuse an empty parcel sender");
		input = baseParcel();
		input["from"] = std::string(65, 'x');
		refuseParcel(input, 400, "refuse a long parcel sender");
		input = baseParcel();
		input["note"] = std::string(1025, 'x');
		refuseParcel(input, 400, "refuse a long parcel note");
	}
	// The Parcel:ParcelMaxItems rule is read from rule_values; five slots are taken above.
	Check(sql("INSERT INTO rule_values(ruleset_id,rule_name,rule_value,notes) "
	          "VALUES(1,'Parcel:ParcelMaxItems','5','fixture')"), "set parcel limit rule");
	refuseParcel(baseParcel(), 409, "refuse a parcel to a full mailbox");
	Check(sql("UPDATE rule_values SET rule_value='abc' WHERE rule_name='Parcel:ParcelMaxItems'"), "break parcel limit rule");
	refuseParcel(baseParcel(), 503, "refuse a parcel when the limit rule is unreadable", "failed");
	Check(sql("DELETE FROM rule_values WHERE rule_name='Parcel:ParcelMaxItems'"), "clear parcel limit rule");
	// A racing insert that takes the chosen slot is a 409 "try again", and rolls back.
	Check(sql("DROP TRIGGER IF EXISTS repair_delivery_duplicate") &&
	      sql("CREATE TRIGGER repair_delivery_duplicate BEFORE INSERT ON character_parcels FOR EACH ROW "
	          "SIGNAL SQLSTATE '23000' SET MESSAGE_TEXT='Duplicate entry for key data_constraint'"),
		"seed duplicate parcel slot");
	{
		const auto response = refuseParcel(baseParcel(), 409, "refuse a duplicate parcel slot");
		Check(response.body.find("Try again") != std::string::npos, "duplicate parcel slot message");
	}
	Check(sql("DROP TRIGGER IF EXISTS repair_delivery_duplicate"), "drop duplicate parcel trigger");

	// Mail successes: newlines in the body, the UCS "to" format, status 1.
	{
		auto response = mail(baseMail());
		Check(response.status == 200, "send mail");
		const auto body = TestJson::parse(response.body);
		Check(body.at("character") == 1 && body.at("mail_id").get<uint64_t>() > 0 &&
		      body.at("to") == "SOE.EQ.fixture.Fixture", "mail answer");
		Check(body.at("message").get<std::string>().find("next open their mailbox") != std::string::npos,
			"mail answer notes the next mailbox opening");
		auto row = ctx.db.QueryDatabase(fmt::format(
			"SELECT `from`,subject,body,`to`,status,`timestamp`>0 FROM mail WHERE msgid={}",
			body.at("mail_id").get<uint64_t>()));
		Check(row.Success() && row.RowCount() == 1 && std::string(row.begin()[0]) == "Support Team" &&
		      std::string(row.begin()[1]) == "Replacement" &&
		      std::string(row.begin()[2]) == "First line\nSecond line 'quoted'" &&
		      std::string(row.begin()[3]) == "SOE.EQ.fixture.Fixture" &&
		      std::string(row.begin()[4]) == "1" && std::string(row.begin()[5]) == "1", "mail row as UCS writes it");
		const auto audit = ctx.db.QueryDatabase(
			"SELECT message,`after` FROM hs_audit_log WHERE action='repair.mail.send' AND result='ok' "
			"AND target_key='1' ORDER BY id DESC LIMIT 1");
		Check(audit.Success() && audit.RowCount() == 1 &&
		      std::string(audit.begin()[0]).find("fixture reason") != std::string::npos &&
		      std::string(audit.begin()[0]).find("First line") == std::string::npos &&
		      audit.begin()[1] && std::string(audit.begin()[1]).find("First line") == std::string::npos,
			"mail audit holds ids and reason, never the body");
	}
	{
		auto input = baseMail();
		input["body"] = "one\r\ntwo";
		input["subject"] = "Plain name";
		const auto response = mail(input, "");
		Check(response.status == 200, "send mail without a world short name");
		const auto body = TestJson::parse(response.body);
		Check(body.at("to") == "Fixture", "mail to falls back to the character name");
	}
	// Mail refusals write nothing.
	{
		auto input = baseMail();
		input["bogus"] = 1;
		refuseMail(input, 400, "refuse an unknown mail field");
		input = baseMail();
		input["reason"] = "";
		refuseMail(input, 400, "refuse mail without a reason");
		input = baseMail();
		input["character"] = 2;
		refuseMail(input, 404, "refuse mail to a deleted character");
		input = baseMail();
		input["character"] = 999999;
		refuseMail(input, 404, "refuse mail to a missing character");
		input["character"] = "1";
		refuseMail(input, 400, "refuse mail with a text character");
	}
	{
		auto input = baseMail();
		input["from"] = "";
		refuseMail(input, 400, "refuse mail with an empty sender");
		input = baseMail();
		input["from"] = std::string(65, 'x');
		refuseMail(input, 400, "refuse mail with a long sender");
		input = baseMail();
		input["from"] = "Bad\nName";
		refuseMail(input, 400, "refuse a mail sender with a newline");
		input = baseMail();
		input["subject"] = "";
		refuseMail(input, 400, "refuse mail with an empty subject");
		input = baseMail();
		input["subject"] = std::string(101, 'x');
		refuseMail(input, 400, "refuse a long mail subject");
		input = baseMail();
		input["subject"] = "Bad\nSubject";
		refuseMail(input, 400, "refuse a mail subject with a newline");
		input = baseMail();
		input["body"] = "";
		refuseMail(input, 400, "refuse empty mail");
		input = baseMail();
		input["body"] = std::string(1025, 'x');
		refuseMail(input, 400, "refuse a long mail body");
		input = baseMail();
		input["body"] = std::string("bad\x01body", 8);
		refuseMail(input, 400, "refuse a mail body with a control");
	}

	// An online character (a live lease row) still receives parcels and mail: neither checks online state.
	Check(sql("DELETE FROM hs_character_online WHERE character_id=1") &&
	      sql("INSERT INTO hs_character_online(character_id,account_id,state,holder_id,holder_epoch,lease_token,"
	          "zone_id,instance_id,session_id,acquired_at,updated_at) "
	          "VALUES(1,1,1,'repair-delivery-zone',1,1,1,0,1,NOW(3),NOW(3))"), "seed a live lease");
	{
		auto input = baseParcel();
		input["item_id"] = 910003;
		input["quantity"] = 1;
		Check(parcel(input).status == 200, "parcel to an online character");
		Check(mail(baseMail()).status == 200, "mail to an online character");
	}
	Check(sql("DELETE FROM hs_character_online WHERE character_id=1"), "clear the live lease");

	// Content that cannot be read is a 503 refusal and writes nothing.
	Check(sql("RENAME TABLE items TO repair_items_saved"), "hide the items table");
	refuseParcel(baseParcel(), 503, "refuse a parcel when content is unreadable", "failed");
	Check(sql("RENAME TABLE repair_items_saved TO items"), "restore the items table");

	// Clean up everything this test added, leaving the fixture as it was found.
	Check(sql("DELETE FROM character_parcels WHERE char_id=1"), "clean repair parcels");
	Check(sql("DROP TABLE character_parcels"), "drop repair parcel table");
	Check(sql("DROP TABLE mail"), "drop repair mail table");
	Check(sql("DROP TABLE hs_content_feed"), "drop repair content feed table");
	Check(sql("DELETE FROM items WHERE id IN (910001,910002,910003,99990)"), "clean repair items");
	Check(sql("ALTER TABLE items DROP COLUMN stackable, DROP COLUMN stacksize, DROP COLUMN maxcharges"),
		"restore the fixture items columns");
}
