// Included by definitions_db_test.cpp after its helpers (Check, Fixture's tables). Database fixture checks for
// hs-control/api/repair_petitions.cpp.
#pragma once

#include "hs-control/api/repair.h"

inline void TestRepairPetitions(hs::control::WorkerContext& ctx)
{
	using TestJson = hs::control::api::json;
	const auto sql = [&](const char* statement) {
		return ctx.db.QueryDatabase(statement).Success();
	};
	Check(sql("CREATE TABLE IF NOT EXISTS petitions("
	          "dib INT UNSIGNED PRIMARY KEY,petid INT UNSIGNED,charname VARCHAR(64),senttime BIGINT,"
	          "zone VARCHAR(64),urgency INT,ischeckedout TINYINT,checkouts INT,petitiontext TEXT,gmtext TEXT) ENGINE=InnoDB"),
		"repair petitions table");
	Check(sql("CREATE TABLE IF NOT EXISTS mail("
	          "msgid INT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,charid INT UNSIGNED NOT NULL DEFAULT 0,"
	          "`timestamp` INT NOT NULL DEFAULT 0,`from` VARCHAR(64) NOT NULL DEFAULT '',"
	          "subject VARCHAR(255) NOT NULL DEFAULT '',body TEXT NOT NULL,"
	          "`to` VARCHAR(255) NOT NULL DEFAULT '',status TINYINT NOT NULL DEFAULT 0) ENGINE=InnoDB"),
		"repair petitions mail table");
	Check(sql("DELETE FROM petitions WHERE dib IN (9001,9002,9003,9004)") &&
	      sql("INSERT INTO petitions(dib,petid,charname,senttime,zone,urgency,ischeckedout,checkouts,petitiontext,gmtext) VALUES"
	          "(9001,101,'Fixture',1700000100,'qeynos2',1,0,0,'Stuck in wall ''help''',''),"
	          "(9002,102,'Fixture',1700000200,'freportw',0,0,1,'Checked out count positive',''),"
	          "(9003,103,'Fixture',1700000300,'gfaydark',0,1,0,'Checked out flag set',''),"
	          "(9004,101,'Other',1700000100,'qeynos2',0,0,0,'Other character same petid','')"),
		"seed repair petitions");

	const auto entry = [](const char* action) {
		hs::audit::Entry e;
		e.action = action;
		e.target_type = "petitions";
		e.admin_id = 1;
		e.admin_name = "fixture";
		e.role = "admin";
		e.request_id = "repair-petitions";
		e.message = "fixture reason";
		return e;
	};
	const auto list = [&](const TestJson& input) {
		return hs::control::api::RepairPetitionsList(ctx, input);
	};
	const auto answer = [&](const TestJson& input, const std::string& short_name = "fixture") {
		return hs::control::api::RepairPetitionsAnswer(ctx, input, entry("repair.petitions.answer"), short_name);
	};
	const auto close = [&](const TestJson& input) {
		return hs::control::api::RepairPetitionsClose(ctx, input, entry("repair.petitions.close"));
	};
	const auto one = [&](const std::string& query) {
		auto result = ctx.db.QueryDatabase(query);
		Check(result.Success() && result.RowCount() == 1 && result.begin()[0], "repair petitions count query");
		return std::string(result.begin()[0]);
	};
	const auto petitionRows = [&] { return one("SELECT COUNT(*) FROM petitions WHERE dib IN (9001,9002,9003,9004)"); };
	const auto mailRows = [&] { return one("SELECT COUNT(*) FROM mail WHERE charid=1"); };
	const auto auditRows = [&](const char* action, const char* result) {
		return one(fmt::format("SELECT COUNT(*) FROM hs_audit_log WHERE action='{}' AND result='{}'", action, result));
	};
	const auto refuseAnswer = [&](const TestJson& input, int status, const char* label, const char* audit_result = "denied") {
		const auto mails = mailRows();
		const auto petitions = petitionRows();
		const auto audits = auditRows("repair.petitions.answer", audit_result);
		const auto response = answer(input);
		Check(response.status == status, label);
		Check(mailRows() == mails && petitionRows() == petitions, (std::string(label) + " writes nothing").c_str());
		Check(auditRows("repair.petitions.answer", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return response;
	};
	const auto refuseClose = [&](const TestJson& input, int status, const char* label, const char* audit_result = "denied") {
		const auto petitions = petitionRows();
		const auto audits = auditRows("repair.petitions.close", audit_result);
		const auto response = close(input);
		Check(response.status == status, label);
		Check(petitionRows() == petitions, (std::string(label) + " writes nothing").c_str());
		Check(auditRows("repair.petitions.close", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return response;
	};

	// List open petitions for character 1.
	{
		const auto response = list({{"character", "1"}});
		Check(response.status == 200, "list character petitions");
		const auto rows = TestJson::parse(response.body).at("rows");
		Check(rows.size() == 3 && rows.at(0).at("dib") == "9003" && rows.at(1).at("dib") == "9002" &&
		      rows.at(2).at("dib") == "9001" && rows.at(2).at("petid") == "101" &&
		      rows.at(2).at("text") == "Stuck in wall 'help'" && rows.at(2).at("zone") == "qeynos2" &&
		      rows.at(2).at("senttime") == "1700000100" && rows.at(2).at("checkouts") == "0",
			"listed petitions match character and order");
	}
	Check(list({{"character", "0"}}).status == 400, "list refuses character 0");
	Check(list({{"character", "abc"}}).status == 400, "list refuses non-numeric character");
	Check(list({{"character", "1"}, {"extra", "1"}}).status == 400, "list refuses extra field");
	Check(list({{"character", "2"}}).status == 404, "list refuses deleted character");
	Check(list({{"character", "999999"}}).status == 404, "list refuses missing character");

	// Answer a petition by mail; petition remains open.
	const auto baseAnswer = [] {
		return TestJson{{"character", 1}, {"petid", 101}, {"senttime", 1700000100},
			{"message", "Line one\nLine two 'quoted'"}, {"reason", "answered player"}};
	};
	{
		const auto petitions_before = petitionRows();
		const auto response = answer(baseAnswer());
		Check(response.status == 200, "answer petition sends mail");
		const auto body = TestJson::parse(response.body);
		Check(body.at("mail_id").get<uint64_t>() > 0 && petitionRows() == petitions_before,
			"answer leaves petition open");
		auto row = ctx.db.QueryDatabase(fmt::format(
			"SELECT charid,`from`,subject,body,`to`,status,`timestamp`>0 FROM mail WHERE msgid={}",
			body.at("mail_id").get<uint64_t>()));
		Check(row.Success() && row.RowCount() == 1 && std::string(row.begin()[0]) == "1" &&
		      std::string(row.begin()[1]) == "Support" && std::string(row.begin()[2]) == "Re: your petition" &&
		      std::string(row.begin()[3]) == "Line one\nLine two 'quoted'" &&
		      std::string(row.begin()[4]) == "SOE.EQ.fixture.Fixture" &&
		      std::string(row.begin()[5]) == "1" && std::string(row.begin()[6]) == "1",
			"answer mail row matches UCS format");
		auto audit = ctx.db.QueryDatabase(
			"SELECT target_key,message,`after` FROM hs_audit_log WHERE action='repair.petitions.answer' AND result='ok' "
			"ORDER BY id DESC LIMIT 1");
		Check(audit.Success() && audit.RowCount() == 1 && std::string(audit.begin()[0]) == "101/1700000100" &&
		      std::string(audit.begin()[1]) == "answered player" && audit.begin()[2] &&
		      std::string(audit.begin()[2]).find("Line one") == std::string::npos,
			"answer audit omits mail body");
	}
	{
		const auto response = answer(baseAnswer(), "");
		Check(response.status == 200, "answer petition without world short name");
		const auto mail_id = TestJson::parse(response.body).at("mail_id").get<uint64_t>();
		Check(one(fmt::format("SELECT `to` FROM mail WHERE msgid={}", mail_id)) == "Fixture",
			"answer mail falls back to character name");
	}

	// Answer refusals write nothing.
	{
		auto input = baseAnswer();
		input["extra"] = 1;
		refuseAnswer(input, 400, "answer refuses unknown field");
		input = baseAnswer();
		input["reason"] = "   ";
		refuseAnswer(input, 400, "answer refuses blank reason");
		input = baseAnswer();
		input["reason"] = "bad\nreason";
		refuseAnswer(input, 400, "answer refuses control in reason");
		input = baseAnswer();
		input["message"] = "";
		refuseAnswer(input, 400, "answer refuses empty message");
		input = baseAnswer();
		input["message"] = std::string(1025, 'a');
		refuseAnswer(input, 400, "answer refuses long message");
		input = baseAnswer();
		input["message"] = std::string("bad\x01msg", 7);
		refuseAnswer(input, 400, "answer refuses control in message");
		input = baseAnswer();
		input["character"] = 2;
		refuseAnswer(input, 404, "answer refuses deleted character");
		input = baseAnswer();
		input["senttime"] = 1700000101;
		refuseAnswer(input, 404, "answer refuses mismatched senttime");
	}

	// Close refusals write nothing.
	const auto baseClose = [] {
		return TestJson{{"character", 1}, {"petid", 101}, {"senttime", 1700000100}, {"reason", "resolved"}};
	};
	{
		auto input = baseClose();
		input["extra"] = 1;
		refuseClose(input, 400, "close refuses unknown field");
		input = baseClose();
		input["reason"] = "  ";
		refuseClose(input, 400, "close refuses blank reason");
		input = baseClose();
		input["senttime"] = 1700000199;
		refuseClose(input, 404, "close refuses mismatched senttime");
		input = baseClose();
		input["character"] = 2;
		refuseClose(input, 404, "close refuses deleted character");
		input = baseClose();
		input["petid"] = 102;
		input["senttime"] = 1700000200;
		refuseClose(input, 409, "close refuses petition with checkouts > 0");
		input = baseClose();
		input["petid"] = 103;
		input["senttime"] = 1700000300;
		refuseClose(input, 409, "close refuses petition with ischeckedout = 1");
	}

	// Close succeeds for unchecked-out petition, leaves other character's same petid/senttime intact, audits text in before.
	{
		const auto response = close(baseClose());
		Check(response.status == 200, "close unchecked-out petition");
		Check(one("SELECT COUNT(*) FROM petitions WHERE dib=9001") == "0", "closed petition deleted");
		Check(one("SELECT COUNT(*) FROM petitions WHERE dib=9004") == "1", "other character same petid untouched");
		auto audit = ctx.db.QueryDatabase(
			"SELECT target_key,message,`before` FROM hs_audit_log WHERE action='repair.petitions.close' AND result='ok' "
			"ORDER BY id DESC LIMIT 1");
		Check(audit.Success() && audit.RowCount() == 1 && std::string(audit.begin()[0]) == "101/1700000100" &&
		      std::string(audit.begin()[1]) == "resolved" && audit.begin()[2] &&
		      TestJson::parse(audit.begin()[2]).at("text") == "Stuck in wall 'help'",
			"close audit records petition text in before");
		refuseClose(baseClose(), 404, "closing already closed petition returns 404");
	}

	// Clean up everything this test added, leaving the fixture as it was found.
	Check(sql("DELETE FROM petitions WHERE dib IN (9001,9002,9003,9004)"), "clean repair petitions");
	Check(sql("DELETE FROM mail WHERE charid=1"), "clean repair petitions mail");
	Check(sql("DROP TABLE mail"), "drop repair petitions mail table");
}
