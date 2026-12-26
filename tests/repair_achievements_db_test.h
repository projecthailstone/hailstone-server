// Included by definitions_db_test.cpp after its helpers (Check, the WorkerContext ctx, fixture database).
// Database fixture checks for hs-control/api/repair_achievements.cpp.
#pragma once

#include "hs-control/api/repair.h"

inline void TestRepairAchievements(hs::control::WorkerContext& ctx)
{
	using TestJson = hs::control::api::json;
	const auto sql = [&](const char* statement) {
		return ctx.db.QueryDatabase(statement).Success();
	};
	const auto csql = [&](const char* statement) {
		return ctx.Content().QueryDatabase(statement).Success();
	};

	Check(csql("CREATE TABLE IF NOT EXISTS achievements("
	           "id INT UNSIGNED NOT NULL PRIMARY KEY,"
	           "name VARCHAR(128) NOT NULL DEFAULT '',"
	           "version INT UNSIGNED NOT NULL DEFAULT 0,"
	           "enabled TINYINT UNSIGNED NOT NULL DEFAULT 1) ENGINE=InnoDB"),
		"repair achievements content table");
	Check(csql("CREATE TABLE IF NOT EXISTS achievement_components("
	           "achievement_id INT UNSIGNED NOT NULL,"
	           "component_type TINYINT UNSIGNED NOT NULL,"
	           "sequence INT UNSIGNED NOT NULL DEFAULT 0,"
	           "component_id INT UNSIGNED NOT NULL,"
	           "name VARCHAR(128) NOT NULL DEFAULT '',"
	           "description VARCHAR(255) NOT NULL DEFAULT '',"
	           "PRIMARY KEY (achievement_id, component_type, component_id)) ENGINE=InnoDB"),
		"repair achievement_components content table");
	Check(sql("CREATE TABLE IF NOT EXISTS character_achievements("
	          "character_id INT UNSIGNED NOT NULL,"
	          "achievement_id INT UNSIGNED NOT NULL,"
	          "version INT UNSIGNED NOT NULL DEFAULT 0,"
	          "completed_at INT UNSIGNED NOT NULL DEFAULT 0,"
	          "PRIMARY KEY (character_id, achievement_id)) ENGINE=InnoDB"),
		"repair character_achievements table");
	Check(sql("CREATE TABLE IF NOT EXISTS character_achievement_rewards("
	          "character_id INT UNSIGNED NOT NULL,"
	          "achievement_id INT UNSIGNED NOT NULL,"
	          "reward_id BIGINT UNSIGNED NOT NULL,"
	          "status TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "attempt_count INT UNSIGNED NOT NULL DEFAULT 0,"
	          "granted_at INT UNSIGNED NOT NULL DEFAULT 0,"
	          "last_attempt_at INT UNSIGNED NOT NULL DEFAULT 0,"
	          "last_error VARCHAR(255) NOT NULL DEFAULT '',"
	          "PRIMARY KEY (character_id, achievement_id, reward_id)) ENGINE=InnoDB"),
		"repair character_achievement_rewards table");
	Check(sql("CREATE TABLE IF NOT EXISTS character_achievement_reward_selections("
	          "character_id INT UNSIGNED NOT NULL,"
	          "achievement_id INT UNSIGNED NOT NULL,"
	          "reward_set_id INT UNSIGNED NOT NULL,"
	          "selected_option_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "status TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "attempt_count INT UNSIGNED NOT NULL DEFAULT 0,"
	          "claimed_at INT UNSIGNED NOT NULL DEFAULT 0,"
	          "last_attempt_at INT UNSIGNED NOT NULL DEFAULT 0,"
	          "last_error VARCHAR(255) NOT NULL DEFAULT '',"
	          "PRIMARY KEY (character_id, achievement_id, reward_set_id)) ENGINE=InnoDB"),
		"repair character_achievement_reward_selections table");
	Check(sql("CREATE TABLE IF NOT EXISTS character_achievement_pending_updates("
	          "update_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY,"
	          "character_id INT UNSIGNED NOT NULL,"
	          "source_target_type TINYINT UNSIGNED NOT NULL,"
	          "source_target_id BIGINT UNSIGNED NOT NULL,"
	          "operation TINYINT UNSIGNED NOT NULL,"
	          "achievement_id INT UNSIGNED NOT NULL,"
	          "component_type TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "component_id INT UNSIGNED NOT NULL DEFAULT 0,"
	          "requested_value INT UNSIGNED NOT NULL DEFAULT 0,"
	          "version INT UNSIGNED NOT NULL DEFAULT 0,"
	          "status TINYINT UNSIGNED NOT NULL DEFAULT 0,"
	          "attempt_count INT UNSIGNED NOT NULL DEFAULT 0,"
	          "created_at INT UNSIGNED NOT NULL,"
	          "last_attempt_at INT UNSIGNED NOT NULL DEFAULT 0,"
	          "last_error VARCHAR(255) NOT NULL DEFAULT '') ENGINE=InnoDB"),
		"repair character_achievement_pending_updates table");

	Check(csql("INSERT INTO achievements(id,name,version,enabled) VALUES"
	           "(8101,'Active One',3,1),"
	           "(8102,'Disabled One',2,0),"
	           "(8103,'Completed One',1,1),"
	           "(8104,'Selection One',1,1),"
	           "(8105,'Selection Zero',1,1)"),
		"seed achievement definitions");
	Check(csql("INSERT INTO achievement_components(achievement_id,component_type,sequence,component_id,name,description) VALUES"
	           "(8101,1,0,10,'Step A',''),"
	           "(8101,2,1,20,'Opt B','')"),
		"seed achievement components");
	Check(sql("DELETE FROM hs_character_online WHERE character_id=1"), "clear lease before achievements test");

	const auto entry = [](const char* action, const char* target) {
		hs::audit::Entry e;
		e.action = action;
		e.target_type = target;
		e.admin_id = 1;
		e.admin_name = "fixture";
		e.role = "admin";
		e.request_id = "repair-achievements";
		e.message = "fixture reason";
		return e;
	};
	const auto one = [&](const std::string& query) {
		auto result = ctx.db.QueryDatabase(query);
		Check(result.Success() && result.RowCount() == 1 && result.begin()[0], "repair achievements query");
		return std::string(result.begin()[0]);
	};
	const auto queuedRows = [&] { return one("SELECT COUNT(*) FROM character_achievement_pending_updates WHERE character_id=1"); };
	const auto auditRows = [&](const char* action, const char* result) {
		return one(fmt::format("SELECT COUNT(*) FROM hs_audit_log WHERE action='{}' AND result='{}'", action, result));
	};

	const auto callGrant = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairAchievementsGrant(
			ctx, input, entry("repair.achievements.grant", "character_achievement_pending_updates"), 15, online);
	};
	const auto refuseGrant = [&](const TestJson& input, int status, const char* label,
	                             bool online = false, const char* audit_result = "denied") {
		const auto before = queuedRows();
		const auto audits = auditRows("repair.achievements.grant", audit_result);
		const auto res = callGrant(input, online);
		Check(res.status == status, label);
		Check(queuedRows() == before, (std::string(label) + " writes nothing").c_str());
		Check(auditRows("repair.achievements.grant", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return res;
	};

	const auto callReward = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairAchievementsReward(
			ctx, input, entry("repair.achievements.reward", "character_achievement_rewards"), 15, online);
	};
	const auto refuseReward = [&](const TestJson& input, int status, const char* label,
	                              bool online = false, const char* audit_result = "denied") {
		const auto audits = auditRows("repair.achievements.reward", audit_result);
		const auto res = callReward(input, online);
		Check(res.status == status, label);
		Check(auditRows("repair.achievements.reward", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return res;
	};

	const auto callSelection = [&](const TestJson& input, bool online = false) {
		return hs::control::api::RepairAchievementsSelection(
			ctx, input, entry("repair.achievements.selection", "character_achievement_reward_selections"), 15, online);
	};
	const auto refuseSelection = [&](const TestJson& input, int status, const char* label,
	                                 bool online = false, const char* audit_result = "denied") {
		const auto audits = auditRows("repair.achievements.selection", audit_result);
		const auto res = callSelection(input, online);
		Check(res.status == status, label);
		Check(auditRows("repair.achievements.selection", audit_result) == std::to_string(std::stoll(audits) + 1), label);
		return res;
	};

	// --- GET repair/achievements ---
	Check(hs::control::api::RepairAchievementsRead(ctx, 0).status == 400, "read achievements refuses character 0");
	Check(hs::control::api::RepairAchievementsRead(ctx, 2).status == 404, "read achievements refuses deleted character");
	Check(hs::control::api::RepairAchievementsRead(ctx, 999999).status == 404, "read achievements refuses missing character");
	{
		const auto res = hs::control::api::RepairAchievementsRead(ctx, 1);
		Check(res.status == 200, "read empty achievements");
		const auto body = TestJson::parse(res.body);
		Check(body.at("character") == 1 && body.at("rewards").empty() && body.at("selections").empty() &&
		      body.at("queued").empty() && body.at("completed").empty(), "empty achievement lists");
	}

	// Seed completed achievement (8103) and one with missing definition (8999).
	Check(sql("INSERT INTO character_achievements(character_id,achievement_id,version,completed_at) VALUES"
	          "(1,8103,1,1700000100),(1,8999,1,1700000200)"),
		"seed completed achievements");

	// --- POST repair/achievements/grant ---
	// Refusals.
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"reason", "ok"}, {"extra", 1}},
		400, "grant refuses unknown field");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"reason", "   "}},
		400, "grant refuses blank reason");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"reason", "bad\nreason"}},
		400, "grant refuses control char in reason");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"component_type", 1}, {"reason", "partial"}},
		400, "grant refuses only component_type");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"component_type", 1}, {"component_id", 10}, {"reason", "partial"}},
		400, "grant refuses missing amount");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"amount", 5}, {"reason", "partial"}},
		400, "grant refuses only amount");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"component_type", 3}, {"component_id", 10}, {"amount", 1}, {"reason", "bad type"}},
		400, "grant refuses component_type 3");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"component_type", 1}, {"component_id", 10}, {"amount", 0}, {"reason", "zero"}},
		400, "grant refuses amount 0");
	refuseGrant({{"character", 1}, {"achievement_id", 8999}, {"reason", "missing"}},
		404, "grant refuses missing achievement");
	refuseGrant({{"character", 1}, {"achievement_id", 8102}, {"reason", "disabled"}},
		409, "grant refuses disabled achievement");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"component_type", 1}, {"component_id", 999}, {"amount", 1}, {"reason", "bad comp"}},
		404, "grant refuses missing component");
	refuseGrant({{"character", 2}, {"achievement_id", 8101}, {"reason", "deleted"}},
		404, "grant refuses deleted character");
	refuseGrant({{"character", 1}, {"achievement_id", 8103}, {"reason", "done"}},
		409, "grant refuses already completed achievement");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"reason", "online"}},
		409, "grant refuses world-online character", true);

	// Live online lease refusal.
	Check(sql("REPLACE INTO hs_holders(holder_id,kind,epoch,machine,pid,build,started_at,heartbeat_at) "
	          "VALUES('repair-ach-zone',2,1,'fixture',1,'fixture',NOW(3),NOW(3))"), "seed achievements lease holder");
	Check(sql("INSERT INTO hs_character_online(character_id,account_id,state,holder_id,holder_epoch,lease_token,"
	          "zone_id,instance_id,session_id,acquired_at,updated_at) "
	          "VALUES(1,1,1,'repair-ach-zone',1,1,1,0,1,NOW(3),NOW(3))"), "seed live lease for achievements");
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"reason", "lease"}},
		409, "grant refuses character with live online lease");
	Check(sql("DELETE FROM hs_character_online WHERE character_id=1"), "clear achievements lease");

	// Successful Complete grant (no component fields).
	{
		const auto res = callGrant({{"character", 1}, {"achievement_id", 8101}, {"reason", "grant complete"}});
		Check(res.status == 200, "grant complete achievement");
		const auto body = TestJson::parse(res.body);
		const uint64_t uid = body.at("update_id").get<uint64_t>();
		Check(uid > 0 && body.at("operation") == 1, "grant complete response");
		auto row = ctx.db.QueryDatabase(fmt::format(
			"SELECT source_target_type,source_target_id,operation,achievement_id,component_type,"
			"component_id,requested_value,`version`,status,attempt_count,created_at>0,last_attempt_at,last_error "
			"FROM character_achievement_pending_updates WHERE update_id={}", uid));
		Check(row.Success() && row.RowCount() == 1 &&
		      std::string(row.begin()[0]) == "0" && std::string(row.begin()[1]) == "1" &&
		      std::string(row.begin()[2]) == "1" && std::string(row.begin()[3]) == "8101" &&
		      std::string(row.begin()[4]) == "0" && std::string(row.begin()[5]) == "0" &&
		      std::string(row.begin()[6]) == "0" && std::string(row.begin()[7]) == "3" &&
		      std::string(row.begin()[8]) == "0" && std::string(row.begin()[9]) == "0" &&
		      std::string(row.begin()[10]) == "1" && std::string(row.begin()[11]) == "0" &&
		      std::string(row.begin()[12]).empty(),
			"complete pending update row matches Persist()");
	}
	// Duplicate Complete grant while status 0 exists -> 409.
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"reason", "dup complete"}},
		409, "grant refuses duplicate pending complete");

	// Successful Advance grant (with component_type, component_id, amount).
	{
		const auto res = callGrant({{"character", 1}, {"achievement_id", 8101}, {"component_type", 1},
			{"component_id", 10}, {"amount", 5}, {"reason", "grant advance"}});
		Check(res.status == 200, "grant advance component");
		const auto body = TestJson::parse(res.body);
		const uint64_t uid = body.at("update_id").get<uint64_t>();
		Check(uid > 0 && body.at("operation") == 0, "grant advance response");
		auto row = ctx.db.QueryDatabase(fmt::format(
			"SELECT source_target_type,source_target_id,operation,achievement_id,component_type,"
			"component_id,requested_value,`version`,status "
			"FROM character_achievement_pending_updates WHERE update_id={}", uid));
		Check(row.Success() && row.RowCount() == 1 &&
		      std::string(row.begin()[0]) == "0" && std::string(row.begin()[1]) == "1" &&
		      std::string(row.begin()[2]) == "0" && std::string(row.begin()[3]) == "8101" &&
		      std::string(row.begin()[4]) == "1" && std::string(row.begin()[5]) == "10" &&
		      std::string(row.begin()[6]) == "5" && std::string(row.begin()[7]) == "3" &&
		      std::string(row.begin()[8]) == "0",
			"advance pending update row matches Persist()");
	}
	// Duplicate Advance grant while status 0 exists -> 409.
	refuseGrant({{"character", 1}, {"achievement_id", 8101}, {"component_type", 1},
		{"component_id", 10}, {"amount", 5}, {"reason", "dup advance"}},
		409, "grant refuses duplicate pending advance");

	// --- POST repair/achievements/reward & selection reopening ---
	Check(sql("INSERT INTO character_achievement_rewards"
	          "(character_id,achievement_id,reward_id,status,attempt_count,granted_at,last_attempt_at,last_error) VALUES"
	          "(1,8104,1001,0,1,0,1700000300,'ambiguous'),"
	          "(1,8104,1002,0,1,0,1700000301,'ambiguous'),"
	          "(1,8104,1003,1,1,1700000302,1700000302,''),"
	          "(1,8104,1004,2,1,0,1700000303,'failed'),"
	          "(1,8105,2001,0,1,0,1700000304,'interrupted')"),
		"seed reward rows");
	Check(sql("INSERT INTO character_achievement_reward_selections"
	          "(character_id,achievement_id,reward_set_id,selected_option_id,status,attempt_count,claimed_at,last_attempt_at,last_error) VALUES"
	          "(1,8104,50,7,3,1,0,1700000300,'ambiguous'),"
	          "(1,8105,51,8,0,1,0,1700000304,'in flight'),"
	          "(1,8103,52,9,1,1,1700000100,1700000100,'')"),
		"seed selection rows");

	// Verify GET filters status <> 1 and resolves names (empty string for missing definition 8999).
	{
		const auto res = hs::control::api::RepairAchievementsRead(ctx, 1);
		Check(res.status == 200, "read populated achievements");
		const auto body = TestJson::parse(res.body);
		Check(body.at("rewards").size() == 4, "read excludes status-1 reward");
		Check(body.at("selections").size() == 2, "read excludes status-1 selection");
		Check(body.at("queued").size() == 2 && body.at("queued")[0].at("name") == "Active One",
			"read returns queued updates with names");
		Check(body.at("completed").size() == 2, "read returns completed achievements");
		bool saw_named = false, saw_missing = false;
		for (const auto& c : body.at("completed")) {
			if (c.at("achievement_id") == 8103 && c.at("name") == "Completed One") saw_named = true;
			if (c.at("achievement_id") == 8999 && c.at("name") == "") saw_missing = true;
		}
		Check(saw_named && saw_missing, "read resolves existing and missing achievement names");
	}

	// Reward refusals.
	refuseReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1001}, {"outcome", "resend"}, {"reason", "ok"}, {"extra", 1}},
		400, "reward refuses unknown field");
	refuseReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1001}, {"outcome", "other"}, {"reason", "ok"}},
		400, "reward refuses invalid outcome");
	refuseReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1001}, {"outcome", "resend"}, {"reason", "  "}},
		400, "reward refuses blank reason");
	refuseReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 9999}, {"outcome", "resend"}, {"reason", "missing"}},
		404, "reward refuses missing row");
	{
		const auto r2 = refuseReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1004}, {"outcome", "resend"}, {"reason", "status 2"}},
			409, "reward refuses status 2");
		Check(r2.body.find("The game retries this reward at the next login.") != std::string::npos,
			"status 2 refusal message");
		const auto r1 = refuseReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1003}, {"outcome", "delivered"}, {"reason", "status 1"}},
			409, "reward refuses status 1");
		Check(r1.body.find("Already delivered.") != std::string::npos, "status 1 refusal message");
	}
	refuseReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1001}, {"outcome", "resend"}, {"reason", "online"}},
		409, "reward refuses world-online character", true);
	Check(one("SELECT status FROM character_achievement_rewards WHERE character_id=1 AND achievement_id=8104 AND reward_id=1001") == "0",
		"online reward refusal wrote nothing");

	// Selection refusal while status-0 rewards remain, plus online refusal.
	{
		const auto rs = refuseSelection({{"character", 1}, {"achievement_id", 8104}, {"reward_set_id", 50}, {"reason", "early"}},
			409, "selection refuses while status-0 reward remains");
		Check(rs.body.find("Settle the unconfirmed rewards first.") != std::string::npos,
			"selection unconfirmed rewards message");
	}
	refuseSelection({{"character", 1}, {"achievement_id", 8104}, {"reward_set_id", 50}, {"reason", "online"}},
		409, "selection refuses world-online character", true);
	Check(one("SELECT status FROM character_achievement_reward_selections WHERE character_id=1 AND achievement_id=8104 AND reward_set_id=50") == "3",
		"online selection refusal wrote nothing");

	// Settle first status-0 reward on 8104 as resend: sets status 2, last_error 'released by staff';
	// selection 50 stays status 3 because reward 1002 is still status 0.
	{
		const auto res = callReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1001},
			{"outcome", "resend"}, {"reason", "resend 1001"}});
		Check(res.status == 200, "reward resend succeeds");
		Check(one("SELECT status FROM character_achievement_rewards WHERE character_id=1 AND achievement_id=8104 AND reward_id=1001") == "2" &&
		      one("SELECT last_error FROM character_achievement_rewards WHERE character_id=1 AND achievement_id=8104 AND reward_id=1001") == "released by staff",
			"reward resend updates status and last_error");
		Check(one("SELECT status FROM character_achievement_reward_selections WHERE character_id=1 AND achievement_id=8104 AND reward_set_id=50") == "3",
			"selection stays status 3 while another status-0 reward remains");
	}

	// Settle second (last) status-0 reward on 8104 as delivered: sets status 1, granted_at > 0, last_error '';
	// selection 50 is automatically reopened to status 2 in the same transaction.
	{
		const auto res = callReward({{"character", 1}, {"achievement_id", 8104}, {"reward_id", 1002},
			{"outcome", "delivered"}, {"reason", "delivered 1002"}});
		Check(res.status == 200, "reward delivered succeeds");
		Check(one("SELECT status FROM character_achievement_rewards WHERE character_id=1 AND achievement_id=8104 AND reward_id=1002") == "1" &&
		      one("SELECT granted_at>0 FROM character_achievement_rewards WHERE character_id=1 AND achievement_id=8104 AND reward_id=1002") == "1" &&
		      one("SELECT last_error FROM character_achievement_rewards WHERE character_id=1 AND achievement_id=8104 AND reward_id=1002") == "",
			"reward delivered updates status, granted_at and last_error");
		Check(one("SELECT status FROM character_achievement_reward_selections WHERE character_id=1 AND achievement_id=8104 AND reward_set_id=50") == "2",
			"status-3 selection reopened to status 2 when last status-0 reward settled");
	}

	// Settle status-0 reward on 8105: reopens status-0 selection with selected_option_id <> 0 to status 2.
	{
		const auto res = callReward({{"character", 1}, {"achievement_id", 8105}, {"reward_id", 2001},
			{"outcome", "resend"}, {"reason", "release 2001"}});
		Check(res.status == 200, "reward resend on 8105 succeeds");
		Check(one("SELECT status FROM character_achievement_reward_selections WHERE character_id=1 AND achievement_id=8105 AND reward_set_id=51") == "2",
			"status-0 selection with selected_option_id <> 0 reopened to status 2");
	}

	// --- POST repair/achievements/selection ---
	// Put selection 50 back to status 3 (with no status-0 rewards remaining on 8104) to test direct reopen.
	Check(sql("UPDATE character_achievement_reward_selections SET status=3 WHERE character_id=1 AND achievement_id=8104 AND reward_set_id=50"),
		"reset selection 50 to status 3");
	refuseSelection({{"character", 1}, {"achievement_id", 8104}, {"reward_set_id", 50}, {"reason", "ok"}, {"extra", 1}},
		400, "selection refuses unknown field");
	refuseSelection({{"character", 1}, {"achievement_id", 8104}, {"reward_set_id", 50}, {"reason", "  "}},
		400, "selection refuses blank reason");
	refuseSelection({{"character", 1}, {"achievement_id", 8104}, {"reward_set_id", 999}, {"reason", "missing"}},
		404, "selection refuses missing row");
	refuseSelection({{"character", 1}, {"achievement_id", 8103}, {"reward_set_id", 52}, {"reason", "delivered"}},
		409, "selection refuses status 1");
	refuseSelection({{"character", 1}, {"achievement_id", 8105}, {"reward_set_id", 51}, {"reason", "retryable"}},
		409, "selection refuses status 2");

	// Live lease refusal for selection and reward.
	Check(sql("INSERT INTO hs_character_online(character_id,account_id,state,holder_id,holder_epoch,lease_token,"
	          "zone_id,instance_id,session_id,acquired_at,updated_at) "
	          "VALUES(1,1,1,'repair-ach-zone',1,1,1,0,1,NOW(3),NOW(3))"), "seed live lease for selection");
	refuseSelection({{"character", 1}, {"achievement_id", 8104}, {"reward_set_id", 50}, {"reason", "lease"}},
		409, "selection refuses character with live online lease");
	Check(sql("DELETE FROM hs_character_online WHERE character_id=1"), "clear selection lease");
	Check(sql("DELETE FROM hs_holders WHERE holder_id='repair-ach-zone'"), "clear achievements lease holder");

	// Successful selection reopen.
	{
		const auto res = callSelection({{"character", 1}, {"achievement_id", 8104}, {"reward_set_id", 50}, {"reason", "reopen 50"}});
		Check(res.status == 200, "selection reopen succeeds");
		Check(one("SELECT status FROM character_achievement_reward_selections WHERE character_id=1 AND achievement_id=8104 AND reward_set_id=50") == "2",
			"selection status updated to 2");
	}

	// Clean up everything this test added, leaving the fixture as it was found.
	Check(sql("DROP TABLE character_achievement_pending_updates"), "drop pending updates table");
	Check(sql("DROP TABLE character_achievement_reward_selections"), "drop reward selections table");
	Check(sql("DROP TABLE character_achievement_rewards"), "drop rewards table");
	Check(sql("DROP TABLE character_achievements"), "drop character achievements table");
	Check(csql("DROP TABLE achievement_components"), "drop achievement components table");
	Check(csql("DROP TABLE achievements"), "drop achievements table");
}
