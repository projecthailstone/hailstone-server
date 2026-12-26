// Run only in the isolated disposable MariaDB fixture. No command-line or
// environment overrides for the endpoint, credentials or schema.
#include "common/achievement_content.h"
#include "common/mysql_stmt.h"
#include "hs-control/api/definitions.h"
#include "hs-control/api/support.h"
#include "hs-control/api/crashes.h"
#include "hs-control/api/chat.h"
#include "hs-control/api/storage.h"
#include "hs-control/api/currency.h"
#include "hs-control/api/quest_state.h"
#include "hs-control/api/webhooks.h"
#include "hs-control/api/client_files.h"
#include "hs-control/api/item_icons.h"
#include "hs-control/api/zone_map.h"
#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/content_feed.h"
#include "common/hs_currency.h"
#include "common/hs_named_lock.h"
#include "common/hs_zone_owner.h"
#include "common/eqemu_logsys.h"
#include "common/repositories/base_data_repository.h"
#include "common/repositories/db_str_repository.h"
#include "common/repositories/skill_caps_repository.h"
#include "common/repositories/spells_new_repository.h"
#include "hs-control/content.h"

#include "fmt/format.h"

#include "common/rulesys.h"
#include <atomic>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <algorithm>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

void TestFlagReferences(hs::control::WorkerContext& ctx, bool audit_failure);
void TestEventEtl(Database& db, const std::function<void(bool)>& toggle);
namespace {
using namespace hs::control;
using api::json;

int passed = 0;

void Check(bool ok, const char* label)
{
	if (!ok) throw std::runtime_error(label);
	++passed;
	std::cout << "PASS " << label << '\n';
}

void Fixture(WorkerContext& ctx, bool split)
{
	ctx.connected = ctx.db.Connect("127.0.0.1", "root", "", "fixture", 3306);
	Check(ctx.connected, "disposable MariaDB connection");
	auto existing = ctx.db.QueryDatabase(
		"SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA=DATABASE() LIMIT 1");
	Check(existing.Success() && !existing.RowCount(), "requires a fresh, empty fixture");
	if (split) {
		Check(ctx.db.QueryDatabase("CREATE DATABASE fixture_logs").Success(), "fresh separate logs database");
		Check(ctx.db.QueryDatabase("CREATE DATABASE fixture_runtime").Success(), "fresh separate runtime database");
		hs::db::Configure("fixture_runtime", "fixture_logs");
	}
	for (const auto* schema : {
		"titles(id INT UNSIGNED PRIMARY KEY AUTO_INCREMENT, skill_id TINYINT, min_skill_value INT, max_skill_value INT, "
		"min_aa_points INT, max_aa_points INT, `class` TINYINT, gender TINYINT, char_id INT, status INT, "
		"item_id INT, prefix VARCHAR(32), suffix VARCHAR(32), title_set INT)",
		"player_titlesets(id INT UNSIGNED PRIMARY KEY AUTO_INCREMENT, char_id INT, title_set INT)",
		"character_data(id INT PRIMARY KEY, name VARCHAR(64), deleted_at DATETIME NULL)",
		"items(id INT PRIMARY KEY, Name VARCHAR(64))",
		"content_flags(id INT PRIMARY KEY AUTO_INCREMENT, flag_name VARCHAR(64), enabled TINYINT, notes VARCHAR(255))",
		"variables(id INT PRIMARY KEY AUTO_INCREMENT, varname VARCHAR(64) UNIQUE, value TEXT, information VARCHAR(128), ts DATETIME)",
		"logsys_categories(log_category_id INT PRIMARY KEY,log_category_description VARCHAR(64),"
		"log_to_console SMALLINT,log_to_file SMALLINT,log_to_gmsay SMALLINT,log_to_discord SMALLINT,discord_webhook_id INT)",
		"items_evolving_details(id INT PRIMARY KEY, item_evo_id INT, item_evolve_level INT, item_id INT, "
		"type INT,sub_type VARCHAR(200),required_amount BIGINT)",
		"zone(zoneidnumber INT PRIMARY KEY)",
		"hs_admin_accounts(id INT UNSIGNED PRIMARY KEY, name VARCHAR(64), role VARCHAR(64), disabled TINYINT)",
		"petitions(dib INT UNSIGNED PRIMARY KEY, petid INT UNSIGNED, charname VARCHAR(64), senttime BIGINT,"
		"zone VARCHAR(64), urgency INT, ischeckedout TINYINT, checkouts INT, petitiontext TEXT, gmtext TEXT)",
		"db_str(id INT NOT NULL, type INT NOT NULL, value TEXT NOT NULL, PRIMARY KEY(id,type))",
		"rule_sets(ruleset_id INT PRIMARY KEY,name VARCHAR(64))",
		"rule_values(ruleset_id INT,rule_name VARCHAR(100),rule_value TEXT,notes TEXT,PRIMARY KEY(ruleset_id,rule_name))",
		"hs_content_holds(name VARCHAR(32) PRIMARY KEY,reason VARCHAR(255) NOT NULL DEFAULT '',deploy_id BIGINT UNSIGNED NOT NULL DEFAULT 0,since DATETIME(3) NOT NULL)",
		"player_event_log_settings(id BIGINT PRIMARY KEY,event_name VARCHAR(64),event_enabled TINYINT,retention_days INT,etl_enabled TINYINT,discord_webhook_id INT)",
		"player_event_logs(id BIGINT PRIMARY KEY,account_id BIGINT,character_id BIGINT,zone_id INT,instance_id INT,event_type_id INT,event_type_name VARCHAR(64),created_at DATETIME,event_data TEXT)",
		"fixture_refs(id INT PRIMARY KEY, content_flags VARCHAR(100), content_flags_disabled VARCHAR(100))",
		"hs_character_online(character_id INT UNSIGNED PRIMARY KEY, account_id INT UNSIGNED NOT NULL, "
		"state TINYINT UNSIGNED NOT NULL, holder_id VARCHAR(64) NOT NULL, holder_epoch BIGINT UNSIGNED NOT NULL, "
		"lease_token BIGINT UNSIGNED NOT NULL, zone_id INT UNSIGNED NOT NULL, instance_id INT UNSIGNED NOT NULL, "
		"session_id BIGINT UNSIGNED NOT NULL, unit_seq BIGINT UNSIGNED NOT NULL DEFAULT 0, "
		"save_seq BIGINT UNSIGNED NOT NULL DEFAULT 0, transit_until DATETIME(3) NULL, "
		"acquired_at DATETIME(3) NOT NULL, updated_at DATETIME(3) NOT NULL)",
		"hs_holders(holder_id VARCHAR(64) PRIMARY KEY, kind TINYINT UNSIGNED NOT NULL, "
		"epoch BIGINT UNSIGNED NOT NULL, role TINYINT UNSIGNED NOT NULL DEFAULT 0, "
		"lock_conn_id BIGINT UNSIGNED NOT NULL DEFAULT 0, main_conn_id BIGINT UNSIGNED NOT NULL DEFAULT 0, "
		"machine VARCHAR(64) NOT NULL, pid INT UNSIGNED NOT NULL, proc_start BIGINT UNSIGNED NOT NULL DEFAULT 0, "
		"build VARCHAR(64) NOT NULL, started_at DATETIME(3) NOT NULL, heartbeat_at DATETIME(3) NOT NULL)"
	}) {
		if (!ctx.db.QueryDatabase(std::string("CREATE TABLE ") + schema + " ENGINE=InnoDB").Success())
			throw std::runtime_error("fixture schema");
	}
	Check(ctx.db.QueryDatabase("CREATE TABLE player_event_speech(id BIGINT PRIMARY KEY AUTO_INCREMENT) "
	                           "ENGINE=InnoDB AUTO_INCREMENT=437").Success(), "nonempty ETL sequence");
	if (split) {
		Check(ctx.db.QueryDatabase("CREATE TABLE fixture.player_event_speech(id BIGINT PRIMARY KEY AUTO_INCREMENT) "
		                           "ENGINE=InnoDB AUTO_INCREMENT=28").Success(), "unrelated player-side table");
	}
	Check(ctx.db.GetNextTableId("player_event_speech") == 437, "ETL uses the Logs schema sequence");
	Check(ctx.db.GetNextTableId("player_event_speec_") == 0, "table name is not a wildcard pattern");
	Check(ctx.db.GetNextTableId("player_event_logs") == 0, "no fabricated ID for missing sequence");
	Check(hs::audit::EnsureTable(ctx.db), "audit schema");
	ctx.store = std::make_unique<auth::SqlAuthStore>(ctx.db);
	Check(ctx.db.QueryDatabase("INSERT INTO character_data VALUES(1,'Fixture',NULL),(2,'Deleted',NOW())").Success() &&
	      ctx.db.QueryDatabase("INSERT INTO items VALUES(3,'Fixture item')").Success(), "synthetic references");
}

http::Response Call(WorkerContext& ctx, bool titles, json input)
{
	hs::audit::Entry entry;
	const auto action = input.at("action").get<std::string>();
	entry.action = std::string(titles ? "titles." : "flags.") + action;
	entry.target_type = (action == "grant" || action == "revoke") ? "player_titlesets" : titles ? "titles" : "content_flags";
	entry.message = "fixture";
	input["reason"] = entry.message;
	return titles ? api::Titles(ctx, input, entry) : api::Flags(ctx, input, entry);
}

json Rows(WorkerContext& ctx, bool titles, json input)
{
	input["offset"] = 0;
	if (!input.contains("q")) input["q"] = "";
	auto response = Call(ctx, titles, input);
	if (response.status != 200) throw std::runtime_error("query failed");
	const auto page = json::parse(response.body);
	if (page.at("more") != false) throw std::runtime_error("unexpected pagination");
	return page.at("rows");
}

void TestTitles(WorkerContext& ctx)
{
	const auto save = [&](const json& before, const json& row) {
		return Call(ctx, true, {{"action","save"},{"before",before},{"row",row}}).status;
	};
	json title = {{"id","0"},{"skill_id","0"},{"min_skill_value","20"},{"max_skill_value","40"},
		{"min_aa_points","-1"},{"max_aa_points","-1"},{"class","1"},{"gender","-1"},{"char_id","1"},
		{"status","-1"},{"item_id","3"},{"prefix","Tester's"},{"suffix",""},{"title_set","9"}};
	for (const auto& [key, value] : json::object_t{{"char_id","2"},{"item_id","404"},{"max_skill_value","1"},
			{"skill_id","78"},{"prefix",std::string(32,'a')}}) {
		auto bad = title;
		bad[key] = value;
		Check(save(nullptr, bad) == 400, key.c_str());
	}
	Check(save(nullptr, title) == 200, "insert eligible title");
	title["id"] = "1";
	Check(Rows(ctx, true, {{"action","list"},{"q","Tester's"}}) == json::array({title}), "title round trip");
	auto browse = [&](json filters) {
		filters["action"] = "list";
		if (!filters.contains("q")) filters["q"] = "";
		if (!filters.contains("offset")) filters["offset"] = 0;
		return Call(ctx,true,filters);
	};
	const auto linked = json::parse(browse({{"category","linked"},{"class",1},{"skill_id",0},{"q","Fixture item"}}).body);
	Check(linked.at("total")==1 && linked.at("items").at("3")=="Fixture item" && !linked.contains("characters") &&
	      linked.at("sets").front()==json{{"id","9"},{"count","1"},{"sample","Tester's"}},
	      "title filters, item search, set labels and character redaction");
	Check(json::parse(browse({{"category","progression"}}).body).at("total")==0 &&
	      json::parse(browse({{"offset",50}}).body).at("total")==1 &&
	      browse({{"category","unknown"}}).status==400 && browse({{"class",17}}).status==400 &&
	      browse({{"skill_id",78}}).status==400, "linked title precedence, pagination and invalid filters");
	Check(ctx.db.QueryDatabase("UPDATE character_data SET name='Syntheticowner' WHERE id=1").Success(),
	      "prepare distinct title owner");
	Check(json::parse(browse({{"q","Syntheticowner"}}).body).at("total")==0 &&
	      json::parse(browse({{"q","Syntheticowner"},{"player_names",true}}).body).at("characters").at("1")=="Syntheticowner",
	      "character search requires player read access");
	Check(ctx.db.QueryDatabase("UPDATE character_data SET name='Fixture' WHERE id=1").Success(),"restore fixture name");
	auto updated = title;
	updated["suffix"] = "of Testing";
	Check(save(title, updated) == 200 && save(title, title) == 409, "title update and stale write refusal");
	auto assignment = [&](const char* action, int set, int character) {
		return Call(ctx, true, {{"action",action},{"set",set},{"char_id",character}}).status;
	};
	Check(assignment("grant", 10, 1) == 409 && assignment("grant", 9, 2) == 409,
	      "reject absent title set and deleted character");
	Check(ctx.db.QueryDatabase("INSERT INTO hs_holders (holder_id,kind,epoch,machine,pid,build,started_at,heartbeat_at) "
	                           "VALUES('title-zone',2,1,'fixture',1,'fixture',NOW(3),NOW(3))").Success(),
	      "online title fixture holder");
	const auto lease = [&](int state, bool live) {
		if (!ctx.db.QueryDatabase("DELETE FROM hs_character_online WHERE character_id=1").Success())
			throw std::runtime_error("clear title lease");
		if (!state) return;
		Check(ctx.db.QueryDatabase(fmt::format(
			"INSERT INTO hs_character_online (character_id,account_id,state,holder_id,holder_epoch,lease_token,"
			"zone_id,instance_id,session_id,acquired_at,updated_at) "
			"VALUES(1,1,{},'title-zone',1,1,1,0,1,NOW(3),NOW(3))", state)).Success(), "set title lease");
		Check(ctx.db.QueryDatabase(fmt::format("UPDATE hs_holders SET heartbeat_at={} WHERE holder_id='title-zone'",
		                                       live ? "NOW(3)" : "NOW(3)-INTERVAL 60 SECOND")).Success(),
		      "set title holder heartbeat");
	};
	const auto reason = [] {
		return json{{"action","grant"},{"set",9},{"char_id",1}};
	};
	lease(1, true);
	auto online_grant = Call(ctx, true, reason());
	Check(online_grant.status == 409 &&
	      json::parse(online_grant.body).at("error").at("message") == "The character is online. Log them out before changing title sets." &&
	      Rows(ctx, true, {{"action","grants"},{"set",9},{"q","Fixt"}}).empty(), "refuse online title grant");
	auto audit = ctx.db.QueryDatabase("SELECT COUNT(*) FROM hs_audit_log WHERE action='titles.grant' "
	                                  "AND target_type='player_titlesets' AND target_key='9/1' AND result='denied' "
	                                  "AND message='fixture'");
	Check(audit.Success() && audit.RowCount() == 1 && std::string(audit.begin()[0]) == "1",
	      "audit online title refusal");
	lease(1, false);
	Check(assignment("grant", 9, 1) == 200, "allow grant with a stale held lease");
	lease(1, true);
	auto online_revoke = Call(ctx, true, {{"action","revoke"},{"set",9},{"char_id",1}});
	Check(online_revoke.status == 409 &&
	      json::parse(online_revoke.body).at("error").at("message") == "The character is online. Log them out before changing title sets." &&
	      Rows(ctx, true, {{"action","grants"},{"set",9},{"q","Fixt"}}).size() == 1, "refuse online title revoke");
	lease(0, false);
	hs::audit::Entry world_entry;
	world_entry.action      = "titles.revoke";
	world_entry.target_type = "player_titlesets";
	world_entry.message     = "fixture";
	Check(api::Titles(ctx, {{"action","revoke"},{"set",9},{"char_id",1},{"reason","fixture"}}, world_entry, 15, true).status == 409,
	      "refuse a title revoke for a character world holds, with no lease");
	Check(assignment("grant", 9, 1) == 409, "grant once");
	auto grants = Rows(ctx, true, {{"action","grants"},{"set",9},{"q","Fixt"}});
	Check(grants.size() == 1 && grants[0]["title_set"] == "9" && grants[0]["char_id"] == "1", "list grants");
	json remove = {{"action","delete"},{"before",updated},{"row",updated}};
	Check(Call(ctx, true, remove).status == 409, "protect last assigned title");
	Check(assignment("revoke", 9, 1) == 200 && assignment("revoke", 9, 1) == 409, "revoke once");
	Check(ctx.db.QueryDatabase("RENAME TABLE hs_character_online TO hs_title_leases_saved").Success(),
	      "hide title lease table");
	auto unknown = Call(ctx, true, reason());
	Check(unknown.status == 503, "refuse title grant when online state is unknown");
	Check(ctx.db.QueryDatabase("RENAME TABLE hs_title_leases_saved TO hs_character_online").Success(),
	      "restore title lease table");
	Check(Call(ctx, true, remove).status == 200 && Rows(ctx, true, {{"action","list"}}).empty(), "delete unassigned title");
}

void TestFlags(WorkerContext& ctx)
{
	const auto save = [&](const json& before, const json& row) {
		return Call(ctx, false, {{"action","save"},{"before",before},{"row",row}}).status;
	};
	json flag = {{"id","0"},{"flag_name","winter"},{"enabled","0"},{"notes","Fixture's flag"}};
	auto bad = flag;
	bad["flag_name"] = "not,one";
	Check(save(nullptr, bad) == 400, "reject invalid flag");
	Check(save(nullptr, flag) == 200 && save(nullptr, flag) == 409, "insert flag and reject duplicate");
	flag["id"] = "1";
	Check(Rows(ctx, false, {{"action","list"},{"q","Fixture's"}}) == json::array({flag}), "flag round trip");
	const auto filtered = json::parse(Call(ctx,false,{{"action","list"},{"q",""},{"offset",0},{"enabled","1"}}).body);
	Check(filtered.at("total")==0 && filtered.at("rows").empty() && filtered.at("enabledCount")==0 &&
	      filtered.at("disabledCount")==1, "status filter preserves flag totals on an empty page");
	Check(Call(ctx,false,{{"action","list"},{"q",""},{"offset",0},{"enabled","2"}}).status==400,
	      "reject invalid enabled state");
	auto enabled = flag;
	enabled["enabled"] = "1";
	Check(save(flag, enabled) == 200 && save(flag, flag) == 409, "toggle and reject stale flag");
	Check(ctx.db.QueryDatabase("INSERT INTO fixture_refs VALUES(1,'winter_event, winter','winter'),(2,'winter_event','')").Success(),
	      "seed positive and negative references");
	const json usage = {{"action","usage"},{"id",1}};
	const auto refs = Rows(ctx, false, usage);
	Check(refs.size() == 2 && refs[0]["count"] == 1 && refs[1]["count"] == 1 &&
	      refs[0]["column"] == "content_flags" && refs[1]["column"] == "content_flags_disabled", "exact token usage counts");
	auto renamed = enabled;
	renamed["flag_name"] = "summer";
	const json remove = {{"action","delete"},{"before",enabled},{"row",enabled}};
	Check(save(enabled, renamed) == 409 && Call(ctx, false, remove).status == 409, "block referenced rename and delete");
	Check(ctx.db.QueryDatabase("UPDATE fixture_refs SET content_flags='winter_event',content_flags_disabled=''").Success() &&
	      Rows(ctx, false, usage).empty(), "unrelated flag does not block delete");
	Check(Call(ctx, false, remove).status == 200 && Call(ctx, false, usage).status == 409, "delete and reject expired selection");
}

void TestNpcSpellValidation()
{
	namespace cc = hs::content::changes;
	const auto valid = [](const char* table, const cc::RowValues& values) {
		std::vector<std::string> errors, warnings;
		const auto* t = cc::FindTable(table);
		if (!t || !t->check_row) return false;
		t->check_row(values, errors, warnings);
		return errors.empty();
	};
	Check(valid("npc_spells", {{"id","5"},{"parent_list","0"}}) &&
	      !valid("npc_spells", {{"id","5"},{"parent_list","05"}}), "reject numeric self-parent lists");
	const cc::RowValues row{{"id","1"},{"npc_spells_id","5"},{"spellid","9"},{"type","2"},
		{"minlevel","1"},{"maxlevel","255"},{"resist_adjust",std::nullopt},{"min_hp","10"},{"max_hp","0"}};
	Check(valid("npc_spells_entries", row), "NPC spell defaults allow NULL resist and unbounded maximum HP");
	for (const auto& [field, value] : cc::RowValues{{"id","0"},{"npc_spells_id","0"},{"spellid","1"},
	         {"type","3"},{"minlevel","256"},{"maxlevel","0"},{"resist_adjust","32768"},{"min_hp","101"},{"max_hp","9"}}) {
		auto bad = row;
		bad[field] = value;
		Check(!valid("npc_spells_entries", bad), ("reject invalid NPC spell " + field).c_str());
	}
}

void TestSpawnEntryValidation()
{
	namespace cc = hs::content::changes;
	const auto* entry = cc::FindTable("spawnentry");
	Check(entry && entry->check_row, "spawn weight validation registered");
	cc::RowValues row{{"chance","200"},{"condition_value_filter","1"},{"min_time","20"},{"max_time","3"}};
	const auto check = [&]() {
		std::vector<std::string> errors, warnings;
		entry->check_row(row, errors, warnings);
		return errors.empty();
	};
	Check(check(), "spawn weight above 100 and overnight hours");
	row["chance"] = "-1";
	Check(!check(), "refuse negative spawn weights");
	row["chance"] = "0";
	row["min_time"] = "0";
	Check(!check(), "refuse one-sided spawn hours");
	row["max_time"] = "0";
	Check(check(), "allow zero spawn weight and unrestricted hours");
	row["condition_value_filter"] = "65536";
	Check(!check(), "refuse spawn filters that narrow to zero");
}

void TestMotd(WorkerContext& ctx)
{
	const auto save = [&](int id, std::string before, std::string value) {
		hs::audit::Entry e;
		e.action = "motd.save";
		e.message = "fixture";
		return api::Motd(ctx, {{"id", id}, {"before", before}, {"value", value}}, e).status;
	};
	const auto read = [&] { return json::parse(api::Motd(ctx, nullptr, {}).body); };
	Check(read().at("id") == 0, "missing greeting");
	const std::string greeting = "Welcome\nTester's message";
	Check(save(0, "", greeting) == 200 && read().at("stored") == greeting, "create multiline MOTD");
	Check(save(0, "", "stale") == 409 && save(1, "", "stale") == 409, "MOTD compares identity and text");
	Check(save(1, greeting, std::string(513, 'x')) == 400 && save(1, greeting, std::string("x\0y",3)) == 400,
		"MOTD bounds and embedded NUL");
	Check(save(1, greeting, "") == 200 && read().at("stored") == "", "clear MOTD");
}

void TestRuleCatalog(WorkerContext& ctx)
{
	Check(ctx.db.QueryDatabase("INSERT INTO rule_sets VALUES(2,'private_label'),(3,'empty')").Success() &&
		ctx.db.QueryDatabase("INSERT INTO rule_values VALUES"
			"(2,'Character:MaxLevel','72','Custom description 10%_off'),"
			"(2,'Character:DragCorpseDistance','private_value','password=private_note'),"
			"(2,'Character:FirstUseHintsEnabled','1','safe note'),"
			"(2,'World:MOTD','Welcome traveler','private_string_note'),"
			"(7,'World:Rules',NULL,'nullable string fixture'),"
			"(2,'Other:Custom','private_other','private_custom_note'),"
			"(4,'character:maxlevel','72','private_wrong_case'),"
			"(5,'Character:MaxLevel','100x',REPEAT('x',1025)),"
			"(6,'Character:MaxLevel','65',NULL)").Success(), "stored rule catalog fixtures");
	auto get = [&](json input) {
		const auto response = api::RuleCatalog(ctx, input);
		Check(response.status == 200 && response.body.find("private_") == std::string::npos,
			"no custom rules, private labels, unsupported values or sensitive notes");
		return json::parse(response.body);
	};
	const auto all = get(json::object());
	Check(all.at("sets") == json::array({"1","2","3","4","5","6","7"}) && all.at("rows").size() == 13,
		"active, inactive, empty and orphaned ruleset IDs");
	auto rows = get({{"set","2"}}).at("rows");
	Check(rows.size() == 4 && rows[0].at("value").is_null() && rows[0].at("notesHidden") == true &&
		rows[1].at("type") == "bool" && rows[1].at("value") == "1" && rows[2].at("value") == "72" &&
		rows[3].at("name") == "World:MOTD" && rows[3].at("type") == "string" &&
		rows[3].at("value") == "Welcome traveler" && rows[3].at("notesHidden") == true,
		"safe typed string rule display, sensitive notes and invalid value suppression");
	const auto seven = get({{"set","7"}}).at("rows");
	const auto nullable_rule = std::find_if(seven.begin(), seven.end(), [](const json& row) {
		return row.at("name") == "World:Rules";
	});
	Check(nullable_rule != seven.end() && nullable_rule->at("value").is_null(),
		"nullable stored string value returns JSON null");
	Check(get({{"q","CuStOm DESCRIPTION 10%_"}}).at("rows") == json::array({rows[2]}) &&
		get({{"q","%"}}).at("rows").size() == 1 && get({{"q","private"}}).at("rows").empty(),
		"custom notes are searchable, without wildcards or hidden text");
	Check(get({{"set","3"}}).at("rows").empty() && get({{"set","5"}}).at("rows")[0].at("notesHidden") == true &&
		get({{"set","6"}}).at("rows")[0].at("notesHidden") == false, "empty, oversized and null notes");
	std::string insert = "INSERT INTO rule_values VALUES ";
	for (int id = 10; id <= 60; ++id) {
		if (id > 10) insert += ',';
		insert += fmt::format("({},'Character:MaxLevel','70','pagination fixture')", id);
	}
	Check(ctx.db.QueryDatabase(insert).Success(), "stored rule pagination fixtures");
	auto first = get({{"q","pagination fixture"}});
	auto last = get({{"q","pagination fixture"},{"offset","50"}});
	Check(first.at("rows").size() == 50 && first.at("more") == true && first.at("rows")[49].at("id") == "59" &&
		last.at("rows").size() == 1 && last.at("more") == false && last.at("rows")[0].at("id") == "60",
		"pagination orders by numeric ruleset and rule name");
}

void TestRuntime(WorkerContext& ctx)
{
	json runtime = {{"values", {{"Character:MaxLevel", "65"}}}, {"string_names", {"World:MOTD"}}};
	api::DescribeRules(runtime);
	Check(runtime.at("types").at("World:MOTD") == "string" && !runtime.at("values").contains("World:MOTD"),
		"World reports string rule names without returning free-form values");
	Check(ctx.db.QueryDatabase("INSERT INTO rule_sets VALUES(1,'default'),(7,'inactive')").Success() &&
	      ctx.db.QueryDatabase("INSERT INTO rule_values VALUES(7,'Character:MaxLevel','72','fixture')").Success(),
	      "active and inactive rule sets");
	hs::audit::Entry entry;
	entry.action = "rules.save";
	json rule = {{"id",1},{"name","Character:MaxLevel"},{"before",nullptr},{"value","65"},{"reason","fixture"}};
	auto save = [&] { return api::SaveRule(ctx, rule, "default", 1, entry).status; };
	Check(api::SaveRule(ctx, rule, "other", 1, entry).status == 409, "changed active set");
	Check(save() == 200 && save() == 409, "insert and stale rule");
	rule["before"] = "65";
	rule["value"] = "66";
	Check(save() == 200, "update rule");
	rule["before"] = nullptr;
	rule["name"] = "Character:FirstUseHintsEnabled";
	Check(save() == 400, "reject numeric bool");
	rule["value"] = "false";
	Check(save() == 200, "save bool");
	rule["name"] = "Character:DragCorpseDistance";
	rule["value"] = "nan";
	Check(save() == 400, "reject nonfinite real");
	rule["value"] = "12.5";
	Check(save() == 200, "save real");
	rule["name"] = "World:MOTD";
	rule["value"] = "Welcome|traveler";
	Check(save() == 200, "save a compiled string rule");
	auto greeting = ctx.db.QueryDatabase("SELECT rule_value FROM rule_values WHERE ruleset_id=1 AND rule_name='World:MOTD'");
	Check(greeting.Success() && greeting.RowCount() == 1 && greeting.begin()[0] &&
		std::string(greeting.begin()[0]) == "Welcome|traveler", "string rule persisted");
	rule["before"] = "Welcome|traveler";
	rule["value"] = "";
	Check(save() == 200, "clear a compiled string rule");
	rule["before"] = "";
	rule["value"] = std::string(65535, 'x');
	Check(save() == 200, "allow the database TEXT byte limit");
	rule["before"] = std::string(65535, 'x');
	rule["value"] = std::string(65536, 'x');
	Check(save() == 400, "reject text beyond the database TEXT bound");
	rule["value"] = std::string("line\0break", 10);
	Check(save() == 400, "reject embedded NUL in string rule");
	json inactive = {{"id",7},{"name","Character:MaxLevel"},{"before","72"},
	                 {"value","73"},{"reason","stored ruleset fixture"},{"confirm",true}};
	Check(api::SaveRule(ctx, inactive, "default", 1, entry).status == 200,
	      "edit an existing inactive ruleset value");
	auto inactive_value = ctx.db.QueryDatabase(
		"SELECT rule_value FROM rule_values WHERE ruleset_id=7 AND rule_name='Character:MaxLevel'");
	Check(inactive_value.Success() && inactive_value.RowCount() == 1 && inactive_value.begin()[0] &&
	      std::string(inactive_value.begin()[0]) == "73", "inactive value saved");
	inactive["before"] = "72";
	inactive["value"] = "74";
	Check(api::SaveRule(ctx, inactive, "default", 1, entry).status == 409,
	      "stale inactive ruleset edit rejected");
	inactive["before"] = "72";
	inactive["confirm"] = false;
	Check(api::SaveRule(ctx, inactive, "default", 1, entry).status == 400,
	      "inactive edit requires affirmative confirmation");
	inactive["confirm"] = true;
	inactive["before"] = nullptr;
	Check(api::SaveRule(ctx, inactive, "default", 1, entry).status == 409,
	      "inactive edit cannot insert a new override");
	inactive["before"] = "73";
	inactive["value"] = "75";
	auto active_value = ctx.db.QueryDatabase(
		"SELECT rule_value FROM rule_values WHERE ruleset_id=1 AND rule_name='Character:MaxLevel'");
	Check(active_value.Success() && active_value.RowCount() == 1 && active_value.begin()[0] &&
	      std::string(active_value.begin()[0]) == "66", "inactive edit leaves active value unchanged");
	Check(ctx.db.QueryDatabase("INSERT INTO rule_values VALUES(7,'World:MOTD','Inactive text','fixture')").Success(),
		"inactive string rule fixture");
	json inactive_string = {{"id",7},{"name","World:MOTD"},{"before","Inactive text"},
		{"value","Updated text"},{"reason","stored string fixture"},{"confirm",true}};
	Check(api::SaveRule(ctx, inactive_string, "default", 1, entry).status == 200,
		"edit an existing inactive string rule");
	auto saved_string = ctx.db.QueryDatabase("SELECT rule_value FROM rule_values WHERE ruleset_id=7 AND rule_name='World:MOTD'");
	Check(saved_string.Success() && saved_string.RowCount() == 1 && saved_string.begin()[0] &&
		std::string(saved_string.begin()[0]) == "Updated text", "inactive string value saved");
	Check(ctx.db.QueryDatabase("INSERT INTO player_event_log_settings VALUES(1,'Trade',1,10,0,77)").Success() &&
	      ctx.db.QueryDatabase("INSERT INTO player_event_logs VALUES(1,99,3,4,5,1,'Trade',FROM_UNIXTIME(1700000000),'omit')").Success(),
	      "event fixture");
	auto events = [&](json input) { return api::PlayerEvents(ctx, input, {}); };
	json search = {{"q","rad"},{"character_id","3"},{"from",1700000000},{"to",1700000000}};
	auto page = json::parse(events(search).body);
	Check(page.at("rows").size() == 1 && !page.at("rows").at(0).contains("account_id") &&
	      !page.at("rows").at(0).contains("event_data"), "inclusive event filters and redaction");
	search["zone_id"] = "2";
	Check(json::parse(events(search).body).at("rows").empty(), "event zone filter");
	search["to"] = 1;
	Check(events(search).status == 400, "reject reversed time range");
	auto read = [&] { return json::parse(events({{"action","settings"}}).body).at("rows").at(0); };
	const auto before = read();
	json change = {{"row",before},{"before",before},{"reason","fixture"}};
	change["row"]["retention_days"] = "3651";
	Check(events(change).status == 400, "reject invalid retention");
	change["row"]["retention_days"] = "30";
	Check(events(change).status == 200 && read() == change["row"] && events(change).status == 409,
	      "save and reject stale event change");
	change["before"] = read();
	change["row"]["etl_enabled"] = "1";
	Check(events(change).status == 400 && read() == change["before"], "reject detail routing for unsupported event ID");
	change["row"] = read();
	Check(ctx.db.QueryDatabase("ALTER TABLE player_event_log_settings ENGINE=MyISAM").Success(), "legacy event schema");
	change["before"] = read();
	change["row"]["retention_days"] = "60";
	Check(events(change).status == 503 && read() == change["before"], "reject nontransactional writes");
	Check(ctx.db.QueryDatabase("ALTER TABLE player_event_log_settings ENGINE=InnoDB").Success(),
	      "restore transactional event schema after legacy-engine check");
}

void TestCategories(WorkerContext& ctx)
{
	Check(ctx.db.QueryDatabase("CREATE TABLE discord_webhooks(id INT NOT NULL AUTO_INCREMENT PRIMARY KEY,webhook_name VARCHAR(100),"
	    "webhook_url VARCHAR(255),created_at DATETIME,deleted_at DATETIME) ENGINE=InnoDB").Success(),
	    "transactional webhook table for category routing");
	Check(ctx.db.QueryDatabase("INSERT INTO discord_webhooks(id,webhook_name,webhook_url,deleted_at) VALUES"
	    "(8,'General','https://discord.com/api/webhooks/8/SyntheticGeneralDestination',NULL),"
	    "(9,'Unconfigured','',NULL),"
	    "(10,'Removed','https://discord.com/api/webhooks/10/SyntheticRemovedDestination',NOW()),"
	    "(11,'Operations','https://discord.com/api/webhooks/11/SyntheticOperationsDestination',NULL)").Success(),
	    "synthetic configured, blank and deleted webhook destinations");
	Check(ctx.db.QueryDatabase("INSERT INTO logsys_categories VALUES(1,'Synthetic',3,0,0,1,8)").Success(), "log category fixture");
	auto read = [&] { return json::parse(api::LogSettings(ctx, nullptr, {}).body).at("rows").at(0); };
	const auto original = read();
	Check(original.size() == 7 && original.at("log_to_discord") == "1" && original.at("discord_webhook_id") == "8",
		"category display includes redacted Discord routing");
	Check(api::LogSettings(ctx, nullptr, {}).body.find("SyntheticGeneralDestination") == std::string::npos,
		"category settings never expose webhook destinations");
	json edit = {{"row",original},{"before",original},{"reason","fixture"}};
	auto save = [&] { return api::LogSettings(ctx, edit, {}).status; };
	edit["row"]["log_to_file"] = "3";
	Check(save() == 400, "prevent new legacy levels");
	edit["row"]["log_to_file"] = "2";
	Check(save() == 200 && read() == edit.at("row") && save() == 409, "category update preserves legacy level and rejects stale save");
	edit["before"] = read();
	edit["row"] = edit["before"];
	edit["row"]["discord_webhook_id"] = "9";
	Check(save() == 409 && read() == edit["before"], "reject unconfigured webhook assignment");
	edit["row"]["discord_webhook_id"] = "10";
	Check(save() == 409 && read() == edit["before"], "reject deleted webhook assignment");
	edit["row"]["discord_webhook_id"] = "300";
	Check(save() == 400 && read() == edit["before"], "reject webhook ID outside server range");
	edit["row"]["discord_webhook_id"] = "08";
	Check(save() == 400 && read() == edit["before"], "reject noncanonical webhook ID");
	edit["row"]["discord_webhook_id"] = "0";
	Check(save() == 400 && read() == edit["before"], "Discord logging needs an assigned destination");
	edit["row"]["discord_webhook_id"] = "11";
	edit["row"]["log_to_discord"] = "2";
	Check(save() == 200 && read() == edit.at("row"), "assign a configured webhook and Discord detail level");
	auto audit = ctx.db.QueryDatabase("SELECT `before`,`after` FROM hs_audit_log WHERE action='log_settings.save' "
		"AND target_key='1' ORDER BY id DESC LIMIT 1");
	Check(audit.Success() && audit.RowCount() == 1 && audit.begin()[0] && audit.begin()[1] &&
	      json::parse(audit.begin()[0]).at("discord_webhook_id") == "8" &&
	      json::parse(audit.begin()[1]).at("discord_webhook_id") == "11" &&
	      json::parse(audit.begin()[1]).at("log_to_discord") == "2" &&
	      std::string(audit.begin()[0]).find("SyntheticGeneralDestination") == std::string::npos &&
	      std::string(audit.begin()[1]).find("SyntheticOperationsDestination") == std::string::npos,
	      "Discord route audit records IDs and levels without URLs");
	Check(ctx.db.QueryDatabase("ALTER TABLE discord_webhooks ENGINE=MyISAM").Success(), "legacy nontransactional webhook table");
	auto nontransactional_before = read();
	edit["before"] = nontransactional_before;
	edit["row"] = nontransactional_before;
	edit["row"]["discord_webhook_id"] = "8";
	Check(save() == 503 && read() == nontransactional_before, "reject route write with nontransactional webhook table");
	Check(ctx.db.QueryDatabase("ALTER TABLE discord_webhooks ENGINE=InnoDB").Success(), "restore transactional webhook table");
	auto current = read();
	edit["before"] = current;
	edit["row"] = current;
	edit["row"]["discord_webhook_id"] = "8";
	edit["row"]["log_to_discord"] = "1";
	Check(save() == 200 && read().at("discord_webhook_id") == "8" && read().at("log_to_discord") == "1",
		"restore initial category webhook routing");
	auto delivery = ctx.db.QueryDatabase("SELECT 1 FROM logsys_categories WHERE log_to_discord=1 AND discord_webhook_id=8");
	Check(delivery.Success() && delivery.RowCount() == 1, "category route restoration verified");
	Check(ctx.db.QueryDatabase("DROP TABLE discord_webhooks").Success(), "remove category webhook fixture table");
}

void TestEvolution(WorkerContext& ctx)
{
	namespace cc = hs::content::changes;
	auto sql = [&](const std::string& command) {
		if (!ctx.db.QueryDatabase(command).Success()) throw std::runtime_error("evolution fixture");
	};
	sql("ALTER TABLE items ADD evoitem INT, ADD evoid INT, ADD evolvinglevel INT, ADD evomax INT");
	sql("INSERT INTO items VALUES(4,'Growing',1,5,1,2),(5,'Grown',1,5,2,2)");
	sql("INSERT INTO items_evolving_details VALUES(1,5,1,4,4,'1.2',100),(2,5,2,5,99,'1',0)");
	sql("INSERT INTO zone VALUES(1)");
	std::string error;
	Check(cc::LoadColumns(ctx.db, error), "load content columns");
	const auto page = content::Search(ctx.db, {.table="items_evolving_details", .q="Growing",
		.filters={{"item_evo_id","5"},{"type","4"}}});
	Check(page.ok() && page.body.at("items").size() == 1 && page.body.at("items").at(0).at("item_name") == "Growing"
	      && page.body.at("items").at(0).at("required_amount") == "100", "search stage by item, chain and type");
	cc::RowChange stage;
	stage.table = "items_evolving_details";
	stage.new_row = cc::CanonicalJson({{"item_evo_id","5"}});
	auto valid = [&] {
		const auto result = cc::CheckEvolutionChains(ctx.db, {stage});
		if (!result.ok) throw std::runtime_error("chain query failed");
		return result.errors.empty();
	};
	Check(!valid(), "reject unknown zone");
	sql("INSERT INTO zone VALUES(2)");
	Check(valid(), "complete evolution stages");
	sql("INSERT INTO items_evolving_details SELECT 3,5,2,5,99,'1',0");
	Check(!valid(), "reject duplicate item stage");
	sql("DELETE FROM items_evolving_details WHERE id=3");
	sql("UPDATE items SET evomax=3 WHERE id=4");
	Check(!valid(), "reject inconsistent maximum");
	sql("UPDATE items SET evomax=2 WHERE id=4");
	sql("DELETE FROM items_evolving_details WHERE id=1");
	Check(!valid(), "reject missing first stage");
	sql("ALTER TABLE zone ADD min_expansion INT DEFAULT 2");
	sql("INSERT INTO zone VALUES(3,-1),(4,0),(5,NULL)");
	sql("CREATE TABLE private_fixture(min_expansion INT)");
	auto stats = content::ExpansionStats(ctx.db);
	Check(stats.ok() && stats.body.at("rows").size() == 1 && stats.body.at("names").at(0) == "Classic" &&
	      stats.body.at("rows").at(0).at("counts") == json({{"0","1"},{"2","2"}}), "count known expansion rows only");
	sql("ALTER TABLE zone ADD long_name VARCHAR(64), ADD short_name VARCHAR(32)");
	sql("UPDATE zone SET long_name='First zone',short_name='first' WHERE zoneidnumber=1");
	const auto zones = content::EvolutionOptions(ctx.db, "zone");
	const auto races = content::EvolutionOptions(ctx.db, "race");
	Check(zones.ok() && zones.body.at("options").front().at("name") == "First zone" &&
	      races.ok() && races.body.at("options").front().at("name") == "Human" &&
	      content::EvolutionOptions(ctx.db, "invalid").status == 400, "named race and zone options");
	sql("DELETE FROM items_evolving_details");
	Check(!valid(), "reject orphan evolving items");
}

void TestStrings(WorkerContext& ctx)
{
	namespace cc = hs::content::changes;
	const auto* t = cc::FindTable("db_str");
	Check(t && t->loaded && t->live == cc::Live::Feed && t->editable, "string table enabled");
	Check(ctx.db.QueryDatabase("INSERT INTO db_str VALUES(100,1,'Name'),(100,6,'Description')").Success(),
	      "same ID across string types");
	Check(ctx.db.QueryDatabase("INSERT INTO db_str VALUES(1,0,'First'),(3,0,'Third'),(2,6,'Second')").Success() &&
	      content::NextStringId(ctx.db, "0").body.at("id") == "2" &&
	      content::NextStringId(ctx.db, "6").body.at("id") == "1" &&
	      content::NextStringId(ctx.db, "00").status == 400, "suggest first free positive ID within type");
	auto page = content::Search(ctx.db, {.table="db_str", .q="100", .filters={{"type","6"}}});
	Check(page.ok() && page.body.at("total")==1 && page.body.at("items").size() == 1 && page.body.at("items").front().at("label") == "Description",
	      "filter strings by type and ID");
	auto pair = content::Search(ctx.db, {.table="db_str", .filters={{"id","100"}}, .limit=1});
	auto beyond = content::Search(ctx.db, {.table="db_str", .filters={{"type","0"}}, .limit=1, .after=2});
	Check(pair.ok() && pair.body.at("total")==2 && pair.body.at("next")=="1" &&
	      beyond.ok() && beyond.body.at("total")==2 && beyond.body.at("items").empty() &&
	      beyond.body.at("next").is_null(), "string counts survive exact filters and empty pages");
	cc::RowChange selection;
	selection.table = "db_str";
	selection.key = cc::CanonicalJson({{"type","6"},{"id","100"}});
	Check(cc::JournalKeysOf({selection}).count({hs::content::kDomainStrings, "6:100"}) == 1, "canonical string journal order");
	cc::RowValues row{{"type","0"},{"id","100"},{"value","First\nSecond"}};
	Check(cc::CheckRow(*t, row).empty(), "multiline string and type zero");
	for (const auto& [key, value] : std::vector<std::pair<std::string,std::string>>{
		{"type","01"},{"id","-1"},{"id","2147483648"},{"value","   "},{"value","A^B"},{"value",std::string("a\0b",3)},
		{"value",std::string(59999,'a') + "\xc3\xa9"}}) {
		auto bad = row;
		bad[key] = value;
		Check(!cc::CheckRow(*t, bad).empty(), "reject invalid string row");
	}
	std::string reason;
	cc::RowValues key;
	Check(!cc::KeyValues(*t, {{"type","6"},{"id","0100"}}, key, reason) &&
	      !cc::KeyValues(*t, {{"type","-0"},{"id","100"}}, key, reason), "refuse aliased delete keys");
	Check(!cc::InstallColumns("db_str", t->info, {"id"}, reason), "reject an ambiguous single-column string key");
}

void TestSupport(WorkerContext& ctx)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.db.QueryDatabase(statement).Success()) throw std::runtime_error("support fixture");
	};
	hs::audit::Entry staff;
	staff.admin_id = 1;
	staff.admin_name = "fixture";
	auto other = staff;
	other.admin_id = 2;
	other.admin_name = "second";
	auto info = [&](json input) {
		auto response = api::Support(ctx, input, staff);
		if (response.status != 200) throw std::runtime_error("support lookup");
		return json::parse(response.body);
	};
	auto read = [&] { return info({{"dib","1"}}).at("rows").at(0); };
	auto edit = [&](const json& row, const char* action, bool second = false) {
		json data = {{"action",action},{"reason","internal note"},{"before",row}};
		if (data.at("action") == "category") data["category"] = "item";
		return api::Support(ctx, data, second ? other : staff).status;
	};
	Check(api::Support(ctx, json::object(), staff).status == 503, "support unavailable without migration");
	for (const auto& migration : DatabaseUpdate::CustomEntries()) {
		if (migration.version != 40) continue;
		Check(migration.phase == MigrationPhase::Expand && !migration.content_schema_update, "support expand phase");
		sql(migration.sql);
		sql(migration.sql);
	}
	sql("INSERT INTO petitions VALUES(1,17,'Synthetic',1700000000,'1',0,0,0,'private petition','private GM')");
	sql("INSERT INTO petitions VALUES(2,18,'X',1700000001,'116',0,0,0,'short','')");
	auto all = info(json::object()).at("rows");
	Check(all.size() == 2 && all.at(0).at("charname") == "X" && all.at(1).at("charname") == "Synthetic",
	      "distinct lengths in queue");
	sql("DELETE FROM petitions WHERE dib=2");
	auto queue = info({{"q","17"},{"state","unclaimed"}});
	Check(queue.at("rows").size() == 1 && queue.dump().find("private") == std::string::npos, "queue hides petition text");
	const auto initial = read();
	Check(initial.at("revision") == "0" && initial.at("petitiontext") == "private petition", "read petition");
	Check(edit(initial, "note") == 409, "claim required");
	Check(edit(initial, "claim") == 200 && edit(initial, "claim", true) == 409, "only one claim");
	Check(info({{"state","mine"}}).at("rows").size() == 1 && info({{"state","unclaimed"}}).at("rows").empty(),
	      "queue uses latest assignment");
	const auto claimed = read();
	Check(edit(claimed, "release", true) == 409 && edit(claimed, "note", true) == 409, "only owner may edit");
	Check(edit(claimed, "category") == 200 && read().at("category") == "item", "categorize claim");
	Check(edit(read(), "wait") == 200 && edit(read(), "wait") == 400, "reject duplicate wait");
	Check(edit(read(), "escalate") == 200 && info({{"state","escalated"}}).at("rows").size() == 1, "escalation filter");
	Check(edit(read(), "reopen") == 200 && edit(read(), "note") == 200, "reopen and note");
	auto history = info({{"dib","1"}}).at("history");
	Check(history.size() == 6 && history.front().at("action") == "note" && history.back().at("action") == "claim",
	      "newest support action first");
	const auto before = read();
	sql("UPDATE petitions SET ischeckedout=1,checkouts=1 WHERE dib=1");
	Check(edit(before, "release") == 409 && edit(read(), "release") == 409, "reject in-game checkout");
	sql("UPDATE petitions SET ischeckedout=0 WHERE dib=1");
	Check(edit(before, "release") == 409, "reject expired checkout count");
	sql("INSERT INTO petitions SELECT 2,petid,charname,senttime,zone,urgency,0,0,petitiontext,gmtext FROM petitions WHERE dib=1");
	Check(edit(read(), "release") == 409, "refuse ambiguous petition");
	sql("DELETE FROM petitions WHERE dib=2");
	Check(edit(read(), "release") == 200 && read().at("owner") == "", "release assignment");
	sql("UPDATE petitions SET senttime=senttime+1 WHERE dib=1");
	Check(info({{"dib","1"}}).at("history").empty() && read().at("revision") == "0", "no history leakage on reused ID");
	sql("INSERT INTO hs_admin_accounts VALUES(1,'fixture','owner',0),(2,'second','admin',0),"
	    "(3,'inactive','admin',1),(4,'reader','read_only',0)");
	Check(info({{"staff","1"}}).at("staff").size() == 2, "eligible staff only");
	auto assign = [&](const char* id) {
		return api::Support(ctx, {{"action","assign"},{"assignee",id},{"reason","staff handoff"},{"before",read()}}, staff).status;
	};
	Check(assign("3") == 409 && assign("4") == 409 && assign("2") == 200, "validate active assignee at save");
	Check(read().at("owner") == "second" && assign("1") == 409, "cannot reassign another staff member's case");
	Check(edit(read(), "takeover") == 200 && edit(read(), "release") == 200, "explicit takeover and release");
	auto safe = ctx.db.QueryDatabase("SELECT COUNT(*) FROM hs_audit_log WHERE action LIKE 'support.%' "
		"AND message='' AND target_type='petitions' AND target_key='1'");
	Check(safe.Success() && std::string(safe.begin()[0]) == "10", "audit omits staff notes");
}

void TestChat(WorkerContext& ctx)
{
	hs::audit::Entry actor;
	actor.admin_id = 1;
	actor.admin_name = "fixture";
	auto sql = [&](const std::string& s) {
		if (!ctx.db.QueryDatabase(s).Success()) throw std::runtime_error("chat fixture");
	};
	sql("CREATE TABLE chatchannels(id INT PRIMARY KEY AUTO_INCREMENT,name VARCHAR(64) UNIQUE,"
	    "owner VARCHAR(64),minstatus INT,password VARCHAR(64)) ENGINE=InnoDB");
	sql("CREATE TABLE chatchannel_reserved_names(id INT PRIMARY KEY AUTO_INCREMENT,name VARCHAR(64) UNIQUE) ENGINE=InnoDB");
	sql("CREATE TABLE saylink(id INT PRIMARY KEY AUTO_INCREMENT,phrase VARCHAR(64) COLLATE utf8mb4_bin,INDEX(phrase)) ENGINE=InnoDB");
	auto lookup = [&](const char* mode, std::string q = "", std::string offset = "", std::string filter = "") {
		auto response = api::Chat(ctx, {{"mode",mode},{"q",q},{"offset",offset},{"filter",filter}}, actor);
		if (response.status != 200) throw std::runtime_error("chat lookup " + std::string(mode) + " " + filter);
		return json::parse(response.body);
	};
	auto rows = [&](const char* mode, std::string q = "", std::string offset = "") {
		auto result = lookup(mode, q, offset);
		for (auto& row : result.at("rows")) row.erase("ownerId");
		return result;
	};
	{
		for (int i = 0; i < 51; ++i) sql("INSERT INTO saylink(phrase) VALUES('bulk')");
		for (const auto* filter : {"", "duplicates"}) {
			auto first = lookup("saylinks","bulk","",filter);
			Check(first.at("rows").size() == 50 && first.at("more") == true &&
			      first.at("total") == "51", "saylink total ignores page limit");
		}
		auto last = lookup("saylinks","bulk","50");
		auto past = lookup("saylinks","bulk","99");
		Check(last.at("rows").size() == 1 && last.at("total") == "51" &&
		      past.at("rows").empty() && past.at("total") == "51" && past.at("more") == false,
		      "saylink total ignores offset");
		Check(lookup("saylinks","nomatch").at("total") == "0", "saylink nonmatch total");

		sql("INSERT INTO chatchannel_reserved_names(name) VALUES('Alpha'),('Beta')");
		auto reserved = lookup("reserved","Alp");
		auto reservedPast = lookup("reserved","Alp","5");
		Check(reserved.at("rows").size() == 1 && reserved.at("total") == "1" &&
		      reservedPast.at("rows").empty() && reservedPast.at("total") == "1" &&
		      lookup("reserved","nomatch").at("total") == "0", "reserved filtered total");

		sql("TRUNCATE TABLE saylink");
		sql("TRUNCATE TABLE chatchannel_reserved_names");
	}
	Check(lookup("owners","Fixt").at("rows") == json::array({{{"id","1"},{"name","Fixture"}}}) &&
	      lookup("owners","Deleted").at("rows").empty(), "active chat owners only");
	Check(lookup("owners","Fixt") ==
	      json({{"rows",json::array({{{"id","1"},{"name","Fixture"}}})},{"more",false}}),
	      "owner response unchanged");
	{
		auto restore = [&](const char* query) {
			return std::shared_ptr<void>(nullptr, [&ctx, query](void*) { ctx.db.QueryDatabase(query); });
		};
		sql("ALTER TABLE character_data ADD COLUMN account_id INT DEFAULT 77");
		auto dropColumn = restore("ALTER TABLE character_data DROP COLUMN account_id");
		sql("CREATE TABLE account(id INT PRIMARY KEY,name VARCHAR(64)) ENGINE=InnoDB");
		auto dropAccount = restore("DROP TABLE account");
		sql("INSERT INTO account(id,name) VALUES(77,'Owner_%Account')");

		auto find = [&](const std::string& q, const std::string& offset = "") {
			auto response = api::ChatOwnerAccounts(ctx, {{"q", q}, {"offset", offset}});
			if (response.status != 200) throw std::runtime_error("owner-accounts " + q + " " + offset);
			return json::parse(response.body);
		};
		const json fixture = {{"id", "1"}, {"name", "Fixture"}, {"accountId", "77"},
		                      {"accountName", "Owner_%Account"}};
		for (const char* q : {"Fixt", "Owner", "_%A", "1", "77"}) {
			const auto found = find(q);
			Check(found.at("rows") == json::array({fixture}) && found.at("more") == false,
			      "owner account name and id search");
		}
		for (const char* q : {"F%e", "F_x", "'", "Deleted", "2", "zzz"}) {
			Check(find(q).at("rows").empty(), "owner account literal, deleted and no match");
		}
		Check(find("Fixt", "1").at("rows").empty(), "owner account offset");
		Check(api::ChatOwnerAccounts(ctx, {{"q", "Fixt"}}).status == 200, "owner account optional offset");
		Check(api::ChatOwnerAccounts(ctx, json::object()).status == 400 &&
		      api::ChatOwnerAccounts(ctx, {{"q", ""}}).status == 400 &&
		      api::ChatOwnerAccounts(ctx, {{"q", " "}}).status == 400 &&
		      api::ChatOwnerAccounts(ctx, {{"q", "Fixt"}, {"offset", "abc"}}).status == 400,
		      "owner account invalid input");

		sql("UPDATE character_data SET account_id=88 WHERE id=1");
		Check(find("Fixt").at("rows") == json::array({{{"id", "1"}, {"name", "Fixture"},
		      {"accountId", ""}, {"accountName", ""}}}), "owner account missing account");
		sql("UPDATE character_data SET account_id=77 WHERE id=1");

		auto deletePages = restore("DELETE FROM character_data WHERE id BETWEEN 101 AND 150");
		for (int id = 101; id <= 150; ++id) {
			sql("INSERT INTO character_data(id,name) VALUES(" + std::to_string(id) + ",'Page')");
		}
		const auto first = find("77");
		const auto second = find("77", "50");
		Check(first.at("rows").size() == 50 && first.at("rows")[0].at("id") == "1" &&
		      first.at("rows")[49].at("id") == "149" && first.at("more") == true &&
		      second.at("rows").size() == 1 && second.at("rows")[0].at("id") == "150" &&
		      second.at("more") == false, "owner account paging");
	}
	Check(!ctx.db.QueryDatabase("SELECT account_id FROM character_data").Success() &&
	      !ctx.db.QueryDatabase("SELECT id FROM account").Success(), "owner account schema restored");
	Check(api::Chat(ctx, {{"mode","owners"},{"q"," "}}, actor).status == 400 &&
	      api::Chat(ctx, {{"mode","saylinks"},{"filter","staff"}}, actor).status == 400 &&
	      api::Chat(ctx, {{"mode","owners"},{"before",nullptr}}, actor).status == 400, "reject invalid chat searches and owner writes");
	auto write = [&](const char* mode, json before, json after, std::string reason = "fixture") {
		return api::Chat(ctx, {{"mode",mode},{"before",before},{"after",after},{"reason",reason}}, actor).status;
	};
	json channel = {{"name","General"},{"minstatus","0"},{"owner","Fixture"}};
	Check(write("channels",nullptr,channel," ") == 400, "chat requires a reason");
	Check(write("channels",nullptr,channel) == 200, "channel creation");
	Check(lookup("channels","Fixture","","player").at("rows").at(0).at("ownerId") == "1" &&
	      lookup("channels","Fixture","","system").at("rows").empty(), "chat owner ID and combined search");
	Check(lookup("channels","Fixture","","player").at("total") == "1" &&
	      lookup("channels","","","system").at("total") == "0" &&
	      lookup("channels","","","missing").at("total") == "0" &&
	      lookup("channels","nomatch").at("total") == "0", "channel match and nonmatch totals");
	auto current = rows("channels","Fixture").at("rows").at(0);
	Check(current.size() == 5 && current.at("protected") == false, "channel projection");
	Check(write("reserved",nullptr,{{"name","GENERAL"}}) == 409, "case folded reservation conflict");
	channel["owner"] = "Deleted";
	Check(write("channels",current,channel) == 409, "deleted channel owner denied");
	channel["owner"] = "*System*";
	channel["minstatus"] = "251";
	Check(write("channels",current,channel) == 400, "channel minimum status range");
	channel["minstatus"] = "50";
	channel["password"] = "synthetic";
	Check(write("channels",current,channel) == 400, "reject password input");
	channel.erase("password");
	sql("UPDATE chatchannels SET owner='Concurrent'");
	Check(write("channels",current,channel) == 409, "stale UCS owner rejected");
	current = rows("channels").at("rows").at(0);
	sql("UPDATE chatchannels SET password='synthetic_marker'");
	Check(write("channels",current,nullptr) == 409, "UCS protection change invalidates selection");
	current = rows("channels").at("rows").at(0);
	Check(current.at("protected") == true && current.dump().find("synthetic_marker") == std::string::npos &&
	      write("channels",current,nullptr) == 409, "protected channel cannot be deleted");
	Check(lookup("channels","","","missing").at("rows").size() == 1, "unresolved channel owner");
	{
		auto missing = lookup("channels","","","missing");
		auto past = lookup("channels","","9","missing");
		Check(missing.at("total") == "1" && past.at("rows").empty() &&
		      past.at("total") == "1" && past.at("more") == false, "missing owner total with HAVING");
	}
	Check(write("channels",current,channel) == 200, "edit protected channel metadata");
	for (const auto* filter : {"staff","secured","system"})
		Check(lookup("channels","","",filter).at("rows").size() == 1, ("channel filter " + std::string(filter)).c_str());
	for (const auto* filter : {"missing","player","open"})
		Check(lookup("channels","","",filter).at("rows").empty(), ("channel exclusion " + std::string(filter)).c_str());
	for (const auto* filter : {"staff","secured","system"})
		Check(lookup("channels","","",filter).at("total") == "1", "matching filter total");
	for (const auto* filter : {"missing","player","open"})
		Check(lookup("channels","","",filter).at("total") == "0", "excluded filter total");
	auto preserved = ctx.db.QueryDatabase("SELECT id FROM chatchannels WHERE password='synthetic_marker' AND minstatus=50");
	Check(preserved.Success() && preserved.RowCount() == 1, "preserve channel password");
	auto confirm = [&](json before, json after, json choice) {
		return api::Chat(ctx, {{"mode","channels"},{"before",before},{"after",after},{"reason","fixture"},
		                       {"confirmSystemDelete",choice}}, actor).status;
	};
	current = rows("channels").at("rows").at(0);
	Check(confirm(current,nullptr,true) == 409, "confirmation cannot override protected system channel");
	sql("UPDATE chatchannels SET password=''");
	current = rows("channels").at("rows").at(0);
	Check(write("channels",current,nullptr) == 400 && confirm(current,nullptr,false) == 400 &&
	      confirm(current,nullptr,"true") == 400 && confirm(current,nullptr,1) == 400,
	      "system channel deletion requires explicit boolean confirmation");
	Check(confirm(current,channel,true) == 400, "confirmation only applies to deletion");
	sql("UPDATE chatchannels SET owner='Fixture'");
	Check(confirm(current,nullptr,true) == 409, "confirmed deletion cannot cross owner changes");
	current = rows("channels").at("rows").at(0);
	Check(confirm(current,nullptr,true) == 400 && write("channels",current,nullptr) == 200,
	      "player channel deletion needs no system confirmation");
	Check(write("channels",nullptr,channel) == 200 && confirm(rows("channels").at("rows").at(0),nullptr,true) == 200,
	      "remove explicitly confirmed system channel");
	Check(write("reserved",nullptr,{{"name","General"}}) == 200 && write("channels",nullptr,channel) == 409,
	      "reservation prevents channel creation");
	Check(write("reserved",rows("reserved").at("rows").at(0),{{"name","Guild"}}) == 200 &&
	      write("reserved",rows("reserved").at("rows").at(0),nullptr) == 200, "rename and remove reservation");
	json link = {{"phrase","Traveler's tale"}};
	Check(write("saylinks",nullptr,link) == 200 && write("saylinks",nullptr,link) == 409, "duplicate phrase rejected");
	auto original = rows("saylinks","'").at("rows").at(0);
	Check(write("saylinks",original,{{"phrase","Next"}}) == 200 && write("saylinks",original,nullptr) == 409,
	      "stale saylink deletion blocked");
	Check(write("saylinks",rows("saylinks").at("rows").at(0),nullptr) == 200, "remove phrase");
	sql("INSERT INTO saylink(phrase) SELECT CONCAT('Phrase ',seq) FROM seq_1_to_51");
	Check(rows("saylinks").at("more") == true && rows("saylinks","","50").at("rows").size() == 1, "chat pagination");
	sql("INSERT INTO saylink(phrase) VALUES('Phrase 1'),('phrase 2')");
	Check(lookup("saylinks","","","duplicates").at("rows").size() == 2, "duplicate saylink uses phrase collation");
	sql("INSERT INTO chatchannels(name,owner,minstatus,password) VALUES('Shared','Deleted',0,'')");
	sql("INSERT INTO chatchannel_reserved_names(name) VALUES('SHARED')");
	for (const auto* mode : {"channels","reserved"}) {
		Check(lookup(mode,"","","conflicts").at("rows").size() == 1 &&
		      lookup(mode,"","","duplicates").at("rows").empty(), ("chat namespace collision " + std::string(mode)).c_str());
	}
	Check(lookup("channels","","","missing").at("rows").at(0).at("ownerId") == "", "deleted chat owner unresolved");
	auto draft = [&](const char* mode, const char* name, const char* owner, const char* id) {
		return api::ChatValidate(ctx, {{"mode",mode},{"name",name},{"owner",owner},{"id",id}});
	};
	auto conflict = json::parse(draft("channels", "shared", "Deleted", "").body);
	Check(conflict.at("channels") == 1 && conflict.at("reserved") == 1 && conflict.at("ownerValid") == false,
	      "chat draft conflicts and deleted owner");
	auto selection = lookup("channels","Shared").at("rows").at(0).at("id").get<std::string>();
	auto edit = json::parse(draft("channels","SHARED","Fixture",selection.c_str()).body);
	Check(edit.at("channels") == 0 && edit.at("reserved") == 1 && edit.at("ownerValid") == true,
	      "chat draft excludes only selected channel");
	Check(json::parse(draft("saylinks","Phrase 1","","").body).at("saylinks") == 2 &&
	      json::parse(draft("reserved","shared","","").body).at("channels") == 1, "saylink and reservation drafts");
	Check(draft("channels","Shared","Fixture","01").status == 400 &&
	      draft("reserved","Shared","","12345").status == 404, "reject invalid or expired draft selections");
	auto summary = json::parse(api::Chat(ctx, {{"mode","summary"}}, actor).body);
	Check(summary.at("channels") == "1" && summary.at("secured") == "0" && summary.at("system") == "0" &&
	      summary.at("reserved") == "1" && summary.at("saylinks") == "53", "chat summary includes all stored rows");
	sql("DELETE FROM chatchannel_reserved_names WHERE name='SHARED'");
	sql("DELETE FROM chatchannels WHERE name='Shared'");
	auto history = [&](std::string cursor = "") {
		auto response = api::ChatHistory(ctx, "channels", "1", cursor);
		if (response.status != 200) throw std::runtime_error("chat history");
		return json::parse(response.body);
	};
	auto deleted = history();
	Check(deleted.at("rows").size() == 3 && deleted.at("rows").at(0).at("action") == "chat.channels.delete" &&
	      deleted.at("rows").at(0).size() == 6 && deleted.dump().find("General") == std::string::npos,
	      "deleted chat history excludes snapshots and unrelated targets");
	Check(api::ChatHistory(ctx, "owners", "1", "").status == 400 &&
	      api::ChatHistory(ctx, "channels", "0", "").status == 400 &&
	      api::ChatHistory(ctx, "channels", "1", "18446744073709551616").status == 400, "chat history bounds");
	{
		sql("CREATE TABLE hs_spire_chat_history("
		    "event_id BIGINT UNSIGNED PRIMARY KEY,"
		    "connection_id BIGINT UNSIGNED NOT NULL,"
		    "record_kind VARCHAR(10) BINARY,"
		    "record_id INT UNSIGNED,"
		    "event_name VARCHAR(40) BINARY,"
		    "user_id BIGINT UNSIGNED,"
		    "created_at DATETIME,"
		    "reason VARCHAR(255))");
		auto add = [&](int event, int connection, const std::string& kind, int record,
		               const std::string& name, const std::string& reason) {
			sql("INSERT INTO hs_spire_chat_history VALUES(" + std::to_string(event) + "," +
			    std::to_string(connection) + ",'" + kind + "'," + std::to_string(record) + ",'" + name +
			    "',9,'2025-01-01 00:00:00' + INTERVAL " + std::to_string(event) + " SECOND,'" + reason + "')");
		};
		for (int i = 1; i <= 26; ++i)
			add(i, 1, "channels", 1, "CHAT_CHANNEL_UPDATE", "event " + std::to_string(i));
		add(27, 1, "channels", 2, "CHAT_CHANNEL_UPDATE", "wrong id");
		add(28, 1, "reserved", 1, "CHAT_CHANNEL_UPDATE", "wrong kind");
		add(29, 1, "channels", 1, "OTHER_EVENT", "wrong event");
		add(30, 1, "Channels", 1, "CHAT_CHANNEL_UPDATE", "wrong kind case");
		add(31, 1, "channels", 1, "chat_channel_update", "wrong event case");

		auto spire = [&](std::string before = "") {
			auto response = api::SpireChatHistory(ctx, "channels", "1", before);
			if (response.status != 200) throw std::runtime_error("spire chat history");
			return json::parse(response.body);
		};

		auto page = spire();
		bool ordered = page.at("rows").size() == 25;
		for (int i = 0; ordered && i < 25; ++i) {
			const auto& row = page.at("rows").at(i);
			ordered = row.at("reason") == "event " + std::to_string(26 - i) &&
			          row.at("action") == "CHAT_CHANNEL_UPDATE" && row.at("actor") == "Spire user #9";
		}
		Check(ordered, "spire history first page is filtered and newest first");

		const auto& expected = deleted.at("rows").at(0);
		bool same_fields = !page.at("rows").empty() && page.at("rows").at(0).size() == expected.size();
		for (const auto& field : expected.items())
			same_fields = same_fields && page.at("rows").at(0).contains(field.key());
		Check(same_fields, "spire history fields match chat history");

		Check(page.at("next") == "2", "spire cursor boundary");
		auto older = spire("2");
		Check(older.at("rows").size() == 1 && older.at("rows").at(0).at("reason") == "event 1",
		      "spire history before cursor");
		Check(spire("1").at("rows").empty(), "spire history exhausted cursor");

		Check(api::SpireChatHistory(ctx, "owners", "1", "").status == 400 &&
		      api::SpireChatHistory(ctx, "channels", "0", "").status == 400 &&
		      api::SpireChatHistory(ctx, "channels", "1", "18446744073709551616").status == 400,
		      "spire chat history bounds");

		add(32, 2, "channels", 1, "CHAT_CHANNEL_UPDATE", "mixed connection");
		Check(api::SpireChatHistory(ctx, "channels", "1", "").status == 503 &&
		      api::SpireChatHistory(ctx, "channels", "1", "2").status == 503,
		      "spire history returns nothing for mixed connections");

		sql("DROP TABLE hs_spire_chat_history");
		Check(api::SpireChatHistory(ctx, "channels", "1", "").status == 503,
		      "spire chat history missing table");
	}
	for (int i = 0; i < 24; ++i) {
		auto entry = actor;
		entry.action = "chat.channels.update";
		entry.target_type = "chatchannels";
		entry.target_key = i == 0 ? "11" : "1";
		if (!ctx.store->WriteAudit(entry)) throw std::runtime_error("chat history seed");
	}
	auto latest = history();
	Check(latest.at("rows").size() == 25 && history(latest.at("next")).at("rows").size() == 1,
	      "exact chat history ID and exclusive cursor");
	auto audit = ctx.db.QueryDatabase(
		"SELECT DISTINCT action FROM hs_audit_log WHERE action LIKE 'chat.%' AND result='ok' AND message='fixture' "
		"AND CONCAT_WS(' ',`before`,`after`) NOT LIKE '%synthetic_marker%'");
	Check(audit.Success() && audit.RowCount() == 9, "all chat mutations audited without passwords");
	{
		const std::string secret = "synthetic_marker";
		auto seed = [&](int row_id, const std::string& name, const std::string& owner, const std::string& password) {
			sql("INSERT INTO chatchannels(id,name,owner,minstatus,password) VALUES(" +
			    std::to_string(row_id) + ",'" + name + "','" + owner + "',0,'" + password + "')");
			const auto found = rows("channels", name).at("rows");
			Check(found.size() == 1, "seeded channel is listed");
			Check(found.dump().find(secret) == std::string::npos, "listing does not leak password");
			return json(found.at(0));
		};
		auto del = [&](const json& before, const json& flags, int status) {
			json input = {{"mode","channels"},{"before",before},{"after",nullptr},{"reason","cleanup"}};
			input.update(flags);
			const auto response = api::Chat(ctx, input, actor);
			Check(response.status == status, "channel delete status");
			Check(response.body.find(secret) == std::string::npos, "delete response does not leak password");
		};
		auto exists = [&](int row_id) {
			auto result = ctx.db.QueryDatabase("SELECT id FROM chatchannels WHERE id=" + std::to_string(row_id));
			Check(result.Success(), "channel existence query");
			return result.RowCount() == 1;
		};
		const json none = json::object();
		const json prot = {{"confirmProtectedDelete",true}};
		const json sys = {{"confirmSystemDelete",true}};
		const json both = {{"confirmProtectedDelete",true},{"confirmSystemDelete",true}};

		const auto plain = seed(9001, "zz_plain9001", "fixture", "");
		del(plain, prot, 400);
		del(plain, {{"confirmProtectedDelete",false}}, 400);
		Check(exists(9001), "rejected plain delete keeps row");
		del(plain, none, 200);
		Check(!exists(9001), "plain delete removes row");

		const auto locked = seed(9002, "zz_locked9002", "fixture", secret);
		del(locked, none, 409);
		for (const json& bad : {json(false), json(nullptr), json(1), json("true")})
			del(locked, {{"confirmProtectedDelete",bad}}, 400);
		del(locked, both, 400);
		const json update = {{"mode","channels"},{"before",locked},{"after",locked},
		                     {"reason","cleanup"},{"confirmProtectedDelete",true}};
		Check(api::Chat(ctx, update, actor).status == 400, "protected flag rejected on update");
		Check(exists(9002), "rejected protected delete keeps row");
		del(locked, prot, 200);
		Check(!exists(9002), "confirmed protected delete removes row");

		const auto system = seed(9003, "zz_system9003", "*System*", secret);
		del(system, none, 409);
		del(system, sys, 409);
		del(system, prot, 400);
		del(system, {{"confirmProtectedDelete",false},{"confirmSystemDelete",true}}, 400);
		del(system, {{"confirmProtectedDelete",true},{"confirmSystemDelete",false}}, 400);
		Check(exists(9003), "partial confirmation keeps row");
		del(system, both, 200);
		Check(!exists(9003), "dual confirmation removes row");

		const auto stale = seed(9004, "zz_stale9004", "fixture", secret);
		sql("UPDATE chatchannels SET owner='changed' WHERE id=9004");
		del(stale, prot, 409);
		Check(exists(9004), "stale delete keeps row");

		const auto newly_locked = seed(9005, "zz_stale9005", "fixture", "");
		sql("UPDATE chatchannels SET password='" + secret + "' WHERE id=9005");
		del(newly_locked, none, 409);
		del(newly_locked, prot, 409);
		Check(exists(9005), "newly protected stale delete keeps row");
	}
	{
		const std::string marker = "ZzSynth";
		const std::string prot = "Regprotected", open = "Regopen";
		const std::string pw1 = marker + "-Create1!", pw2 = marker + "-Replace2!";
		const std::string pw64 = marker + std::string(64 - marker.size(), 'x');

		auto query = [&](const std::string& s, int columns) {
			auto result = ctx.db.QueryDatabase(s);
			if (!result.Success() || result.RowCount() != 1) throw std::runtime_error("chat regression query");
			auto row = result.begin();
			std::vector<std::string> values;
			for (int i = 0; i < columns; ++i) values.emplace_back(row[i] ? row[i] : "");
			return values;
		};
		auto snapshot = [&](const std::string& name) {
			json found = rows("channels", name).at("rows");
			for (const auto& row : found)
				if (row.at("name") == name) return json(row);
			throw std::runtime_error("chat regression snapshot");
		};
		auto stored = [&](const std::string& name, const std::string& minstatus, const std::string& password) {
			return query("SELECT name,owner,minstatus,password FROM chatchannels WHERE name='" + name + "'", 4) ==
			       std::vector<std::string>{name, "*System*", minstatus, password};
		};
		std::string since;
		auto auditCount = [&] { return query("SELECT COUNT(*) FROM hs_audit_log WHERE id>" + since, 1)[0]; };
		auto send = [&](const json& before, const std::string& name, const char* minstatus,
		                const json& credential = json::object()) {
			json request = {{"mode","channels"},{"before",before},
			                {"after",{{"name",name},{"owner","*System*"},{"minstatus",minstatus}}},
			                {"reason","fixture"}};
			request.update(credential);
			since = query("SELECT COALESCE(MAX(id),0) FROM hs_audit_log", 1)[0];
			auto response = api::Chat(ctx, request, actor);
			Check(response.body.find(marker) == std::string::npos, "chat response hides password");
			Check(query("SELECT COUNT(*) FROM hs_audit_log WHERE CONCAT_WS('|',target_key,`before`,`after`,message) "
			            "LIKE '%" + marker + "%'", 1)[0] == "0", "chat audit hides password");
			return response;
		};
		auto text = [](const json& value) {
			return value.is_string() ? value.get<std::string>() : value.dump();
		};
		// Returns target_key. beforeStatus == nullptr means create.
		auto audit = [&](const std::string& name, const char* beforeStatus, const char* afterStatus, bool credential) {
			Check(auditCount() == "1", "chat write has one audit row");
			auto row = query("SELECT action,target_key,`before`,`after`,message FROM hs_audit_log WHERE id>" + since, 5);
			Check(row[0] == (beforeStatus ? "chat.channels.update" : "chat.channels.create"), "chat audit action");
			Check(!row[1].empty() && !row[4].empty(), "chat audit target and message");
			json before = row[2].empty() ? json() : json::parse(row[2]);
			json after = json::parse(row[3]);
			if (beforeStatus)
				Check(before.at("name") == name && text(before.at("minstatus")) == beforeStatus, "chat audit before");
			else
				Check(before.is_null() || before.empty(), "chat create audit has no before");
			Check(after.at("name") == name && text(after.at("minstatus")) == afterStatus, "chat audit after");
			Check(after.contains("passwordAction") == credential, "chat audit passwordAction");
			return row[1];
		};

		// Create protected and unprotected.
		Check(send(nullptr, prot, "0", {{"passwordMode","replace"},{"newPassword",pw1}}).status == 200,
		      "create protected channel");
		Check(stored(prot, "0", pw1), "protected create stored exactly");
		const auto key = audit(prot, nullptr, "0", true);
		Check(snapshot(prot).at("protected") == true, "created channel is protected");

		Check(send(nullptr, open, "0").status == 200, "create unprotected channel");
		Check(stored(open, "0", ""), "unprotected create stored");
		audit(open, nullptr, "0", false);
		Check(snapshot(open).at("protected") == false, "created channel is unprotected");

		// Password-only replacement.
		Check(send(snapshot(prot), prot, "0", {{"passwordMode","replace"},{"newPassword",pw2}}).status == 200,
		      "password-only replacement");
		Check(stored(prot, "0", pw2), "replacement stored exactly");
		Check(audit(prot, "0", "0", true) == key, "replacement audit target");

		// 64 characters is accepted.
		Check(send(snapshot(prot), prot, "0", {{"passwordMode","replace"},{"newPassword",pw64}}).status == 200,
		      "64-character password accepted");
		Check(stored(prot, "0", pw64), "64-character password not truncated");
		audit(prot, "0", "0", true);

		// Metadata change with password fields omitted keeps the password.
		const json stale = snapshot(prot);
		Check(send(stale, prot, "1").status == 200, "metadata keep");
		Check(stored(prot, "1", pw64), "metadata change kept password");
		Check(audit(prot, "0", "1", false) == key, "metadata audit target");

		// Stale snapshot.
		Check(send(stale, prot, "2", {{"passwordMode","replace"},{"newPassword",pw1}}).status == 409,
		      "stale snapshot conflicts");
		Check(stored(prot, "1", pw64) && auditCount() == "0", "stale write changes nothing");

		// Invalid combinations.
		const std::vector<json> invalid = {
			{{"passwordMode","replace"}},
			{{"passwordMode","replace"},{"newPassword",""}},
			{{"passwordMode","replace"},{"newPassword",pw64 + "x"}},
			{{"passwordMode","replace"},{"newPassword",marker + " space"}},
			{{"newPassword",pw1}},
			{{"newPassword",pw64 + "x"}},
			{{"passwordMode","clear"},{"newPassword",pw1}},
			{{"passwordMode","rotate"},{"newPassword",pw1}}
		};
		for (const auto& credential : invalid) {
			const auto status = send(snapshot(prot), prot, "2", credential).status;
			Check(status >= 400 && status < 500 && status != 409, "invalid password request rejected");
			Check(stored(prot, "1", pw64) && auditCount() == "0", "invalid request changes nothing");
		}
		auto status = send(snapshot(open), open, "0", {{"passwordMode","clear"}}).status;
		Check(status == 409, "clear on unprotected rejected");
		Check(stored(open, "0", "") && auditCount() == "0", "unprotected clear changes nothing");
		status = send(nullptr, "Reginvalid", "0", {{"passwordMode","clear"}}).status;
		Check(status >= 400 && status < 500 && status != 409, "clear on create rejected");
		Check(query("SELECT COUNT(*) FROM chatchannels WHERE name='Reginvalid'", 1)[0] == "0" &&
		      auditCount() == "0", "invalid create changes nothing");

		// Forced write failure on a metadata change.
		const json current = snapshot(prot);
		sql("CREATE TRIGGER chat_regression_fail AFTER UPDATE ON chatchannels FOR EACH ROW BEGIN IF NEW.password <> OLD.password THEN "
		    "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='forced chat write failure'; END IF; END");
		status = send(current, prot, "2", {{"passwordMode","replace"},{"newPassword",pw2}}).status;
		sql("DROP TRIGGER chat_regression_fail");
		Check(status >= 400 && status != 409, "forced write failure reported");
		Check(stored(prot, "1", pw64) && auditCount() == "0", "failed write rolled back");

		// Clear.
		Check(send(snapshot(prot), prot, "1", {{"passwordMode","clear"}}).status == 200, "clear password");
		Check(stored(prot, "1", ""), "password cleared");
		Check(audit(prot, "1", "1", true) == key, "clear audit target");
		Check(snapshot(prot).at("protected") == false, "cleared channel is unprotected");

		sql("DELETE FROM chatchannels WHERE name IN ('Regprotected','Regopen')");
	}
	{
		const std::string mode = "channels";
		const std::string name = "Staleprobe";
		auto check = [](bool ok, const char* what) {
			if (!ok) throw std::runtime_error(std::string("chat stale: ") + what);
		};
		auto current = [&]() -> json {
			const json found = rows(mode.c_str(), name).at("rows");
			check(found.size() == 1, "seed row");
			return found.at(0);
		};
		auto edit = [](const json& row, const char* owner) {
			return json{{"name", row.at("name")}, {"owner", owner}, {"minstatus", row.at("minstatus")}};
		};
		auto submit = [&](const json& before, const json& after, const std::string& reason) {
			return api::Chat(ctx, {{"mode", mode}, {"before", before}, {"after", after}, {"reason", reason}}, actor);
		};
		auto no_details = [&](const auto& response) {
			check(response.status == 409, "expected 409");
			check(!json::parse(response.body).at("error").contains("details"), "unexpected details");
		};
		auto stored_reason = [&]() -> std::string {
		    auto result = ctx.db.QueryDatabase(
		        "SELECT message FROM hs_audit_log "
		        "WHERE action = 'chat.channels.update' "
		        "ORDER BY id DESC LIMIT 1");
		    if (!result.Success() || result.RowCount() != 1) return {};
		    const char* message = result.begin()[0];
		    return message ? message : "";
		};

		sql("INSERT INTO chatchannels(name,owner,minstatus,password) "
		    "VALUES('Staleprobe','Before',0,'Rawpw7f3')");
		const json old = current();
		sql("UPDATE chatchannels SET owner='Locked' WHERE name='Staleprobe'");
		const json locked = current();

		const auto stale = submit(old, edit(old, "Reflectme"), "stale update");
		check(stale.status == 409 && stale.error_code == "conflict", "stale status");
		const auto error = json::parse(stale.body).at("error");
		check(error.at("code") == "conflict", "stale code");
		check(error.at("details") == json{{"current", locked}}, "exact locked projection");
		check(stale.body.find("Rawpw7f3") == std::string::npos, "password leaked");
		check(stale.body.find("Reflectme") == std::string::npos, "payload reflected");

		no_details(submit(old, nullptr, "stale delete"));

		check(submit(locked, edit(locked, "*System*"), std::string(241, 'a')).status == 400, "241 accepted");
		check(current() == locked, "241 changed row");

		const std::string reason(240, 'b');
		check(submit(locked, edit(locked, "*System*"), reason).status == 200, "240 rejected");
		check(stored_reason() == reason, "audit reason");

		const json updated = current();
		sql("DELETE FROM chatchannels WHERE name='Staleprobe'");
		no_details(submit(updated, edit(updated, "Missing"), "missing update"));
		no_details(submit(updated, nullptr, "missing delete"));
	}
	{
		auto get = [&](const char* mode, json id, std::string q = "", std::string offset = "", std::string filter = "") {
			return api::Chat(ctx, {{"mode",mode},{"q",q},{"offset",offset},{"filter",filter},{"exactId",id}}, actor);
		};
		auto one = [&](const char* mode, const std::string& id) {
			auto response = get(mode, id);
			if (response.status != 200) return false;
			auto body = json::parse(response.body);
			return body.at("total") == "1" && body.at("rows").size() == 1 && body.at("rows").at(0).at("id") == id;
		};
		sql("INSERT INTO saylink(id,phrase) VALUES(900001,'exact'),(900002,'exact')");
		sql("INSERT INTO chatchannel_reserved_names(id,name) VALUES(900001,'ExactReserved')");
		Check(write("channels",nullptr,{{"name","ExactChan"},{"minstatus","0"},{"owner","Fixture"}}) == 200, "exact channel fixture");
		const auto channelId = lookup("channels","ExactChan").at("rows").at(0).at("id").get<std::string>();

		Check(one("saylinks","900002"), "exact saylink");
		Check(one("reserved","900001"), "exact reserved");
		Check(one("channels",channelId), "exact channel");
		Check(get("saylinks","900002","","0").status == 200, "exact allows zero offset");

		auto absent = get("saylinks","4294967295");
		Check(absent.status == 200 && json::parse(absent.body).at("rows").empty() &&
		      json::parse(absent.body).at("total") == "0", "exact absent ID");

		for (const char* bad : {"","0","01","+1","-1"," 1","1 ","1x","4294967296"})
			Check(get("saylinks",bad).status == 400, "exact invalid ID");
		Check(get("saylinks","900001","x").status == 400, "exact rejects q");
		Check(get("saylinks","900001","","1").status == 400, "exact rejects offset");
		Check(get("saylinks","900001","","","duplicates").status == 400, "exact rejects filter");
		Check(get("owners","1","Fixture").status == 400, "exact rejects owners");
		Check(get("summary","1").status == 400, "exact rejects summary");
		auto search = [&](const char* mode, const std::string& q) {
			return api::Chat(ctx, {{"mode",mode},{"q",q},{"offset",""},{"filter",""}}, actor);
		};
		auto has = [&](const char* mode, const std::string& q, const std::string& id) {
			auto response = search(mode, q);
			if (response.status != 200) return false;
			const auto body = json::parse(response.body);
			for (const auto& row : body.at("rows"))
				if (row.at("id") == id) return true;
			return false;
		};
		sql("INSERT INTO saylink(id,phrase) VALUES(900011,'zqa%b'),(900012,'zqaxb'),(900013,'zqit''s')");
		Check(has("saylinks","90000","900001") && has("saylinks","90000","900002"), "partial decimal ID");
		Check(has("saylinks","zq%b","900011") && has("saylinks","zq%b","900012"), "percent wildcard");
		Check(has("saylinks","zqa_b","900011") && has("saylinks","zqa_b","900012"), "underscore wildcard");
		Check(has("saylinks","zqit's","900013"), "apostrophe");
		Check(has("saylinks"," zqaxb ","900012"), "trimmed search");
		Check(has("channels","Exact_han",channelId), "channel name wildcard");
		Check(has("channels","Fix_ure",channelId), "channel owner wildcard");
		Check(has("reserved","Exact%ved","900001"), "reserved name wildcard");
		auto literalOwner = search("owners","Fix_ure");
		Check(literalOwner.status == 200 && json::parse(literalOwner.body).at("rows").empty(), "owners stay literal");
		Check(get("saylinks","900001","90000").status == 400, "exact rejects partial q");
		Check(get("saylinks","900001","%").status == 400, "exact rejects wildcard q");
		sql("DELETE FROM saylink WHERE id IN (900011,900012,900013)");
		sql("DELETE FROM chatchannel_reserved_names WHERE id=900001 AND name='ExactReserved'");
		sql("DELETE FROM saylink WHERE id IN (900001,900002) AND phrase='exact'");
		sql("DELETE FROM chatchannels WHERE name='ExactChan'");
	}
}

void TestStorage(WorkerContext& ctx)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.db.QueryDatabase(statement).Success()) throw std::runtime_error("storage fixture");
	};
	sql("INSERT INTO character_data VALUES(8,'Other',NULL),(9,'Empty',NULL)");
	sql("CREATE TABLE inventory(character_id INT,slot_id INT,item_id INT,charges INT,augment_one INT,augment_two INT,"
	    "augment_three INT,augment_four INT,augment_five INT,augment_six INT,custom_data TEXT)");
	sql("INSERT INTO inventory VALUES(1,22,3,7,1,2,3,4,NULL,6,'private'),(8,23,4,7,1,2,3,4,5,6,'other')");
	sql("CREATE TABLE inventory_snapshots(time_index INT,charid INT,slotid INT,itemid INT,charges INT,augslot1 INT,"
	    "augslot2 INT,augslot3 INT,augslot4 INT,augslot5 INT,augslot6 INT)");
	sql("INSERT INTO inventory_snapshots VALUES(77,1,22,999,3,1,0,0,0,0,0),(80,8,23,4,8,0,0,0,0,0,0)");
	sql("CREATE TABLE keyring(id INT PRIMARY KEY,char_id INT,item_id INT)");
	sql("INSERT INTO keyring SELECT seq,1,3 FROM seq_1_to_51");
	sql("CREATE TABLE character_parcels(id INT PRIMARY KEY,char_id INT,item_id INT,slot_id INT,quantity INT,sent_date DATETIME,"
	    "aug_slot_1 INT,aug_slot_2 INT,aug_slot_3 INT,aug_slot_4 INT,aug_slot_5 INT,aug_slot_6 INT,note TEXT)");
	sql("INSERT INTO character_parcels VALUES(8,1,3,1,5,FROM_UNIXTIME(1700000000),0,0,0,0,0,0,'private'),"
	    "(1,8,4,7,4,NOW(),1,1,0,0,0,0,'other')");
	sql("CREATE TABLE character_parcels_containers(parcels_id INT,slot_id INT,item_id INT,quantity INT,"
	    "aug_slot_1 INT,aug_slot_2 INT,aug_slot_3 INT,aug_slot_4 INT,aug_slot_5 INT,aug_slot_6 INT)");
	sql("INSERT INTO character_parcels_containers VALUES(1,1,4,2,1,1,1,1,1,1),(8,1,3,9,0,0,0,1,0,0)");
	sql("CREATE TABLE mail(msgid INT,charid INT,`timestamp` INT,status INT,subject TEXT,body TEXT)");
	sql("INSERT INTO mail VALUES(17,8,80,1,'other','other'),(19,1,99,4,'private','private')");
	auto get = [&](std::string mode, std::string character = "1", std::string offset = "") {
		return api::Storage(ctx, {{"mode",mode},{"character",character},{"offset",offset}});
	};
	auto page = [&](std::string mode, std::string offset = "") {
		auto response = get(mode, "Fixture", offset);
		if (response.status != 200) throw std::runtime_error("storage lookup " + mode);
		auto result = json::parse(response.body);
		Check(result.at("id") == "1" && result.at("name") == "Fixture" && result.at("rows").size() == (result.at("more") == true ? 50 : 1)
		      && response.body.find("private") == std::string::npos, "storage scoped to selected active character");
		return result.at("rows").at(0);
	};
	auto item = page("inventory");
	Check(item.at("name") == "Fixture item" && item.at("augments") == "1,2,3,4,0,6", "item name and augment positions");
	auto snapshot = page("snapshots");
	Check(snapshot.at("item") == "999" && snapshot.at("name") == "" && snapshot.at("time") == "77", "orphaned snapshot item visible");
	Check(page("keyring").at("id") == "1" && page("keyring","50").at("id") == "51", "ordered keyring pagination");
	Check(page("parcels").at("sent") == "1700000000" && page("contents").at("parcel") == "8", "parcel owner via parent");
	Check(page("mail") == json{{"id","19"},{"time","99"},{"status","4"}}, "mail metadata only");
	Check(json::parse(get("inventory","9").body).at("rows").empty(), "empty inventory preserves selection");
	Check(get("mail","2").status == 404 && get("mail","Missing").status == 404, "no deleted or missing characters");
	Check(get("mail","0").status == 400 && get("mail","1","-1").status == 400 && get("unknown").status == 400, "invalid storage lookup");
	// Exercise the shipped achievement schemas, including their composite keys.
	for (const auto& migration : DatabaseUpdate::CustomEntries()) {
		if (migration.version == 9 || migration.version == 10)
			Check(ctx.db.QueryDatabaseMulti(migration.sql).Success(), "apply achievement migration");
	}
	namespace cc = hs::content::changes;
	std::string error;
	Check(cc::LoadColumns(ctx.db, error), "load achievement columns");
	for (const char* name : {"achievements","achievement_categories","achievement_category_associations",
	     "achievement_components","achievement_criteria","achievement_associations","achievement_cast_requirements"}) {
		const auto* t = cc::FindTable(name);
		Check(t && t->loaded && t->editable && t->section == "achievements", "achievement definitions can be edited");
	}
	sql("INSERT INTO achievements(id,name,description) VALUES(21,'Wayfarer','Explore the world')");
	// the checks a publish runs, which are the ones a zone runs when it loads
	for (const auto& migration : DatabaseUpdate::CustomEntries()) {
		if (migration.sql.find("CREATE TABLE IF NOT EXISTS `reward_sets`") != std::string::npos ||
		    migration.sql.find("CREATE TABLE `reward_sets`") != std::string::npos)
			Check(ctx.db.QueryDatabaseMulti(migration.sql).Success(), "apply reward migration");
	}
	const auto loads = [&](const char* reason) {
		AchievementContent content;
		const bool ok = content.LoadContent(ctx.db);
		if (!reason) Check(ok && content.Definitions().size() == 1, ("achievement graph loads: " + content.Error()).c_str());
		else Check(!ok && content.Error().find(reason) != std::string::npos && content.Definitions().empty(),
		           (std::string("achievement graph refused: ") + reason + " / " + content.Error()).c_str());
	};
	loads("has no valid category association");
	sql("INSERT INTO achievement_categories(id,name,description) VALUES(1,'Travel','Places')");
	sql("INSERT INTO achievement_category_associations(category_id,achievement_id) VALUES(1,21)");
	loads(nullptr);
	sql("INSERT INTO achievement_criteria(id,achievement_id,component_type,component_id,required_count) VALUES(1,21,0,7,1)");
	loads("references missing component");
	sql("DELETE FROM achievement_criteria WHERE id=1");
	loads(nullptr);
	auto definitions = content::Search(ctx.db, {.table="achievements", .q="Wayfarer"});
	Check(definitions.ok() && definitions.body.at("items").at(0).at("label") == "Wayfarer", "achievement definition lookup");
	sql("INSERT INTO character_achievements VALUES(1,21,4,123),(8,22,5,124)");
	sql("INSERT INTO character_achievement_progress VALUES(1,21,2,1,8,9007199254740993,0,4,100),(8,21,2,1,8,10,0,4,99)");
	sql("INSERT INTO character_achievement_rewards VALUES(1,21,9007199254740994,1,2,0,123,'private'),(8,21,7,1,1,0,0,'other')");
	sql("INSERT INTO character_achievement_reward_selections VALUES(1,99,21,15,1,2,0,123,'private'),(8,21,7,8,1,1,0,0,'other')");
	sql("INSERT INTO character_achievement_pending_updates(character_id,source_target_type,source_target_id,operation,"
	    "achievement_id,requested_value,created_at,last_error) VALUES(1,1,55,1,21,42,99,'private'),(8,1,56,1,21,7,98,'other')");
	auto completed = page("completed");
	Check(completed.at("name") == "Wayfarer" && completed.at("completed") == "123", "selected character completion");
	Check(page("progress").at("count") == "9007199254740993", "exact progress count");
	Check(page("rewards").at("reward") == "9007199254740994", "exact reward identifier");
	auto choice = page("selections");
	Check(choice.at("name") == "" && choice.at("option") == "15", "selection survives missing definition");
	auto pending = page("pending");
	Check(pending.at("value") == "42" && !pending.contains("source_target_id"), "pending update remains scoped");
	sql("CREATE TABLE mercs(MercID INT PRIMARY KEY,OwnerCharacterID INT,Slot INT,Name VARCHAR(64),TemplateID INT,"
	    "IsSuspended INT,TimerRemaining INT,StanceID INT,HP INT,Mana INT,Endurance INT,Gender INT,MercSize FLOAT,"
	    "Face INT,LuclinHairStyle INT,LuclinHairColor INT,LuclinEyeColor INT,LuclinEyeColor2 INT,LuclinBeard INT,"
	    "LuclinBeardColor INT,DrakkinHeritage INT,DrakkinTattoo INT,DrakkinDetails INT,SuspendedTime INT)");
	sql("CREATE TABLE merc_buffs(MercBuffId INT PRIMARY KEY,MercId INT,SpellId INT,CasterLevel INT,TicsRemaining INT,"
	    "InitialDuration INT,Persistent INT,PoisonCounters INT,DiseaseCounters INT,CurseCounters INT,CorruptionCounters INT,"
	    "DurationFormula INT,HitCount INT,MeleeRune INT,MagicRune INT,dot_rune INT,caston_x INT,caston_y INT,caston_z INT,"
	    "ExtraDIChance INT,instrument_mod INT)");
	sql("CREATE TABLE spells_new(id INT PRIMARY KEY,name VARCHAR(64))");
	sql("INSERT INTO mercs VALUES(8,1,0,'Ally',13,0,120,3,444,10,80,1,5.5,0,1,2,3,4,5,6,7,8,9,0),"
	    "(1,8,0,'Other',42,1,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1700000000)");
	sql("INSERT INTO merc_buffs VALUES(5,8,23,70,-1,10,0,1,2,3,4,5,6,7,8,9,-10,11,12,13,14),"
	    "(6,1,25,90,4,10,0,0,0,0,0,0,0,0,0,0,0,0,0,0,10)");
	auto merc = page("mercs");
	Check(merc.at("id") == "8" && merc.at("hp") == "444" && merc.at("template") == "13", "mercenary belongs to character");
	auto model = page("merc-models");
	Check(model.at("size") == "5.5" && model.at("hairColor") == "2" && model.at("details") == "9", "mercenary appearance");
	auto buff = page("merc-buffs");
	Check(buff.at("spellName") == "" && buff.at("spell") == "23" && buff.at("ticks") == "-1", "retain missing mercenary spell");
	sql("INSERT INTO spells_new VALUES(23,'Shield')");
	buff = page("merc-buffs");
	Check(buff.at("merc") == "8" && buff.at("spellName") == "Shield" && buff.at("corruption") == "4", "saved buffs via mercenary owner");
	Check(buff.at("durationFormula") == "5" && buff.at("hitCount") == "6" && buff.at("meleeRune") == "7" &&
	      buff.at("magicRune") == "8" && buff.at("dotRune") == "9" && buff.at("castX") == "-10" &&
	      buff.at("castY") == "11" && buff.at("castZ") == "12" && buff.at("extraDiChance") == "13" &&
	      buff.at("instrumentMod") == "14", "mercenary saved buff details");
	auto directory = [&](std::string q, std::string state = "", std::string offset = "") {
		auto answer = api::Storage(ctx, {{"mode","merc-directory"},{"q",q},{"state",state},{"offset",offset}});
		Check(answer.status == 200, "mercenary directory lookup");
		return json::parse(answer.body);
	};
	auto roster = directory("ixt","active");
	Check(roster.at("total") == 1 && roster.at("rows")[0].at("ownerName") == "Fixture" &&
	      roster.at("rows")[0].at("buffs") == "1", "mercenary search by owner with persisted buff count");
	roster = directory("8","suspended");
	Check(roster.at("total") == 1 && roster.at("rows")[0].at("id") == "1" &&
	      roster.at("rows")[0].at("suspendedTime") == "1700000000" && directory("8").at("total") == 2,
	      "exact mercenary or owner ID intersected with suspension state");
	sql("INSERT INTO mercs(MercID,OwnerCharacterID,Name,IsSuspended) VALUES(10,2,'Lost%_',0),(11,999,'Lost',0)");
	roster = directory("%_");
	Check(roster.at("total") == 1 && roster.at("rows")[0].at("ownerState") == "deleted" &&
	      roster.at("rows")[0].at("ownerName") == "" && directory("Deleted").at("total") == 0 &&
	      directory("999").at("rows")[0].at("ownerState") == "missing", "literal search and orphan owner privacy");
	sql("INSERT INTO mercs(MercID,OwnerCharacterID,Name,IsSuspended) SELECT 100+seq,8,'Twin',0 FROM seq_1_to_31");
	roster = directory("Twin");
	auto last = directory("Twin","","30");
	Check(roster.at("more") == true && roster.at("rows").size() == 30 && roster.at("rows")[29].at("id") == "130" &&
	      last.at("total") == 31 && last.at("more") == false && last.at("rows")[0].at("id") == "131" &&
	      directory("Twin","","60").at("rows").empty(), "stable mercenary pagination with equal names and empty pages");
	Check(get("merc-directory").status == 400 && get("merc-directory","","-1").status == 400 &&
	      api::Storage(ctx, {{"mode","merc-directory"},{"q",std::string(81,'x')}}).status == 400 &&
	      api::Storage(ctx, {{"mode","merc-directory"},{"state","other"}}).status == 400, "reject invalid directory inputs");
	sql("INSERT INTO character_data VALUES(10,'Fixture',NULL)");
	Check(get("mail","Fixture").status == 409 && get("mail","1").status == 200, "ambiguous name requires character ID");
}

struct RefTables {
	Database& player;
	Database& content;
	std::vector<std::pair<Database*, std::string>> made;
	RefTables(Database& player, Database& content) : player(player), content(content) {
		auto make = [this](Database& db, const std::string& table, const std::string& columns) {
			if (db.QueryDatabase("CREATE TABLE " + table + " (bucket_name VARCHAR(100) NOT NULL, " + columns +
			                     ", bucket_comparison TINYINT UNSIGNED NOT NULL DEFAULT 0"
			                     ", bucket_value VARCHAR(100) NOT NULL DEFAULT '')").Success())
				made.emplace_back(&db, table);
		};
		make(this->player, "spell_buckets", "spell_id INT NOT NULL DEFAULT 0");
		make(this->content, "merchantlist",
		     "merchantid INT NOT NULL DEFAULT 0, slot INT NOT NULL DEFAULT 0, item INT NOT NULL DEFAULT 0");
		make(this->content, "bot_spells_entries",
		     "id INT NOT NULL AUTO_INCREMENT PRIMARY KEY, npc_spells_id INT NOT NULL DEFAULT 0, "
		     "spell_id INT NOT NULL DEFAULT 0");
	}
	bool Ready() const { return made.size() == 3; }
	~RefTables() { for (const auto& [db, table] : made) db->QueryDatabase("DROP TABLE " + table); }
};

void TestQuestState(WorkerContext& ctx)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.db.QueryDatabase(statement).Success()) throw std::runtime_error("quest state fixture");
	};
	sql("CREATE TABLE data_buckets(id BIGINT UNSIGNED PRIMARY KEY,`key` VARCHAR(128),`value` TEXT,expires INT UNSIGNED,"
	    "account_id BIGINT UNSIGNED,character_id BIGINT UNSIGNED,npc_id INT,bot_id INT,zone_id INT,instance_id INT)");
	sql("CREATE TABLE runtime_data_buckets LIKE data_buckets");
	sql("CREATE TABLE quest_globals(charid INT,npcid INT,zoneid INT,name VARCHAR(128),`value` TEXT,expdate INT)");
	sql("INSERT INTO data_buckets VALUES(1,'test%','private',0,0,9007199254740993,0,0,0,0),"
	    "(2,'test','private',1,123,0,0,0,0,0),(3,'test','private',UNIX_TIMESTAMP()+3600,0,0,0,6,0,0)");
	sql("INSERT INTO runtime_data_buckets VALUES(1,'test','private',0,0,0,0,0,8,3),(2,'test','private',1,0,0,87,0,0,0)");
	sql("INSERT INTO quest_globals VALUES(0,0,0,'shared','private',NULL),(-8,0,0,'shared','private',0),"
	    "(5,0,7,'shared','private',UNIX_TIMESTAMP()+3600)");
	auto query = [&](const char* mode, const char* scope = "", const char* state = "", const char* q = "", const char* offset = "") {
		return api::QuestState(ctx, {{"mode",mode},{"scope",scope},{"state",state},{"q",q},{"offset",offset}});
	};
	auto read = [&](const char* mode, const char* scope = "", const char* state = "", const char* q = "", const char* offset = "") {
		auto response = query(mode,scope,state,q,offset);
		if (response.status != 200 || response.body.find("private") != std::string::npos) throw std::runtime_error("quest metadata");
		return json::parse(response.body);
	};
	auto player = read("player","","","%");
	auto sum = player.at("summary");
	Check(sum.at("total") == "3" && sum.at("global") == "0" && sum.at("active") == "2" &&
	      sum.at("expired") == "1" && sum.at("expiring") == "1", "bucket summary ignores key filter");
	auto globalSum = read("globals","","","missing").at("summary");
	Check(globalSum.at("total") == "3" && globalSum.at("global") == "1" && globalSum.at("active") == "2" &&
	      globalSum.at("expired") == "1" && globalSum.at("expiring") == "1", "quest global summary and expiry");
	Check(player.at("rows").size() == 1 && player.at("rows").at(0).at("character") == "9007199254740993" &&
	      player.at("rows").at(0).at("bytes") == "7", "literal bucket filter and exact large character ID");
	Check(read("player","","active").at("rows").size() == 2 &&
	      read("player","account","expired").at("rows").at(0).at("account") == "123" &&
	      read("player","bot","expiring").at("rows").at(0).at("bot") == "6", "player bucket scope and expiry");
	auto zone = read("runtime","composite","permanent").at("rows").at(0);
	Check(zone.at("zone") == "8" && zone.at("instance") == "3" && zone.at("expires") == "" &&
	      read("runtime","npc","expired").at("rows").at(0).at("npc") == "87", "runtime bucket scope and expiry");
	auto expired = read("globals","character","expired").at("rows").at(0);
	Check(expired.at("character") == "-8" && expired.at("expires") == "0" &&
	      read("globals","global","permanent").at("rows").at(0).at("expires") == "" &&
	      read("globals","","active").at("rows").size() == 2, "quest global NULL and zero expiry differ");
	Check(query("unknown").status == 400 && query("globals","wrong").status == 400 &&
	      query("player","","stale").status == 400 && query("runtime","","","","-1").status == 400, "quest filters constrained");
	sql("INSERT INTO runtime_data_buckets SELECT seq+10,'many','private',0,0,0,seq,0,0,0 FROM seq_1_to_51");
	Check(read("runtime","npc","active","many").at("more") == true &&
	      read("runtime","npc","active","many","50").at("rows").at(0).at("id") == "61", "quest filters before pagination");
	{
		auto inspect = [&](const char* mode, const json& row, int status) {
			hs::audit::Entry entry;
			entry.admin_id = 1;
			entry.admin_name = "fixture";
			entry.role = "admin";
			entry.request_id = "quest-value";
			auto response = api::QuestValue(ctx, {{"mode",mode},{"row",row}}, entry);
			if (response.status != status) throw std::runtime_error("quest value expected " + std::to_string(status));
			return response;
		};
		auto row = [](const char* id, const char* key, const char* character, const char* npc,
		              const char* scope, const char* state, const char* expires, const char* bytes) {
			return json{{"id",id},{"key",key},{"account",""},{"character",character},{"npc",npc},{"bot",""},
				{"zone",""},{"instance",""},{"scope",scope},{"state",state},{"expires",expires},{"bytes",bytes}};
		};
		auto value = [&](const char* mode, const json& selected) {
			return json::parse(inspect(mode, selected, 200).body).at("value");
		};
		const auto player = row("1","test%","9007199254740993","","character","permanent","","7");
		const auto shared = row("","shared","","","global","permanent","","7");
		Check(value("player", player) == "private", "player value");
		Check(value("runtime", row("2","test","","87","npc","expired","1","7")) == "private", "runtime value");
		Check(value("globals", shared) == "private", "global value");
		Check(value("globals", row("","shared","-8","","character","expired","0","7")) == "private", "negative dimension");

		auto inspected = ctx.db.QueryDatabase("SELECT 1 FROM hs_audit_log WHERE action='quest_state.inspect'");
		Check(inspected.Success() && inspected.RowCount() == 4, "quest value reads audited");
		{
			auto history = api::BucketHistory(ctx, "player", "1", "");
			Check(history.status == 200, "player history status");
			const auto rows = json::parse(history.body).at("rows");
			Check(!rows.empty() && rows.at(0).at("action") == "quest_state.inspect", "player inspection in history");
			Check(history.body.find("private") == std::string::npos, "player history hides value");
		}
		auto leaked = ctx.db.QueryDatabase(
			"SELECT 1 FROM hs_audit_log WHERE action='quest_state.inspect' AND ("
			"INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'test') OR "
			"INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'shared') OR "
			"INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'private'))");
		Check(leaked.Success() && leaked.RowCount() == 0, "quest audit omits keys and values");
		auto bad = player;
		bad["bytes"] = "99";
		inspect("player", bad, 409);
		bad = player;
		bad["id"] = "999";
		inspect("player", bad, 409);
		bad["id"] = "01";
		inspect("player", bad, 400);
		bad = player;
		bad["key"] = nullptr;
		inspect("player", bad, 400);
		bad.erase("key");
		inspect("player", bad, 400);

		sql("INSERT INTO quest_globals VALUES(0,0,0,'shared','duplicate',NULL)");
		inspect("globals", shared, 409);
		sql("DELETE FROM quest_globals WHERE `value`='duplicate'");

		sql("INSERT INTO quest_globals VALUES(0,0,0,'sibling','private',NULL)");
		Check(value("globals", row("","sibling","","","global","permanent","","7")) == "private", "second global value");
		auto targets = ctx.db.QueryDatabase(
			"SELECT DISTINCT target_key FROM hs_audit_log WHERE action='quest_state.inspect' AND target_type='globals' "
			"AND target_key IN (CONCAT('0:0:0:',SHA2(CAST('shared' AS BINARY),256)),"
			"CONCAT('0:0:0:',SHA2(CAST('sibling' AS BINARY),256)))");
		Check(targets.Success() && targets.RowCount() == 2, "same-scope globals have distinct targets");
		auto plaintext = ctx.db.QueryDatabase(
			"SELECT 1 FROM hs_audit_log WHERE action='quest_state.inspect' AND ("
			"INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'sibling') OR "
			"INSTR(LOWER(CONCAT_WS('|',target_key,`before`,`after`,message)),LOWER(HEX('sibling'))))");
		Check(plaintext.Success() && plaintext.RowCount() == 0, "globals audit omits name and its hex");
		sql("DELETE FROM quest_globals WHERE name='sibling'");

		sql("INSERT INTO data_buckets VALUES(200,'big',REPEAT('X',16385),0,0,0,0,0,0,0)");
		inspect("player", row("200","big","","","global","permanent","","16385"), 413);
		sql("UPDATE data_buckets SET `value`=REPEAT('X',16384) WHERE id=200");
		Check(value("player", row("200","big","","","global","permanent","","16384")) == std::string(16384, 'X'), "size limit");

		sql("INSERT INTO data_buckets VALUES(201,'nul',X'6162006364',0,0,0,0,0,0,0)");
		Check(value("player", row("201","nul","","","global","permanent","","5")) == std::string("ab\0cd", 5), "embedded NUL");
		sql("INSERT INTO data_buckets VALUES(202,'null',NULL,0,0,0,0,0,0,0)");
		Check(value("player", row("202","null","","","global","permanent","","0")).is_null(), "null value");
	}
	{
		sql("INSERT INTO runtime_data_buckets VALUES"
		    "(1000000000001,'upd-global','global-v1',0,0,0,0,0,0,0),"
		    "(200,'upd-npc','npc-v1',0,0,0,42,0,0,0),"
		    "(201,'upd-zone','zone-v1',0,0,0,0,0,8,0),"
		    "(202,'upd-expiry','expiry-v1',UNIX_TIMESTAMP()+3600,0,0,0,0,0,0)");
		auto row = [&](const char* key) { return read("runtime","","active",key).at("rows").at(0); };
		auto update = [&](const json& source, const char* before, const char* after,
		                  const char* reason = "bucket update test", const char* mode = "runtime",
		                  const char* expires = nullptr) {
			hs::audit::Entry entry;
			entry.admin_id = 1;
			entry.admin_name = "fixture";
			json input = {{"mode",mode},{"row",source},{"before",before},{"after",after},{"reason",reason}};
			if (expires) input["expires"] = expires;
			auto response = api::UpdateBucket(ctx, input, entry);
			Check(response.body.find(before) == std::string::npos &&
			      response.body.find(after) == std::string::npos, "bucket update does not echo values");
			return response.status;
		};
		auto stored = [&](const char* id, const char* value) {
			auto result = ctx.db.QueryDatabase(std::string("SELECT 1 FROM runtime_data_buckets WHERE id=") +
			                                   id + " AND `value`='" + value + "'");
			return result.Success() && result.RowCount() == 1;
		};

		const auto original = row("upd-global");
		Check(update(original, "global-v1", "global-v2") == 200 &&
		      stored("1000000000001", "global-v2"), "global bucket update");
		Check(update(original, "global-v1", "global-v3") == 409, "stale cached row");
		Check(update(row("upd-global"), "global-v1", "global-v3") == 409, "same-size stale before");
		Check(update(row("upd-global"), "global-v2", "global-v3", "") == 400, "blank reason");
		Check(update(row("upd-global"), "global-v2", "global-v3", "bucket update test", "player") == 400,
		      "player mode rejected");
		Check(stored("1000000000001", "global-v2"), "rejected updates preserve global");

		Check(update(row("upd-npc"), "npc-v1", "npc-v2") == 200 &&
		      stored("200", "npc-v2"), "NPC-only bucket update");

		const int zone = update(row("upd-zone"), "zone-v1", "zone-v2");
		Check(zone == 409 && stored("201", "zone-v1"), "zone bucket rejected");

		const auto cached = row("upd-expiry");
		sql("UPDATE runtime_data_buckets SET expires=1 WHERE id=202");
		Check(update(cached, "expiry-v1", "expiry-v2") == 409 &&
		      stored("202", "expiry-v1"), "expired cached row");
		auto inspected = ctx.db.QueryDatabase("SELECT 1 FROM hs_audit_log WHERE action='quest_state.update'");
		Check(inspected.Success() && inspected.RowCount() == 2, "bucket updates audited");
		auto leaked = ctx.db.QueryDatabase(
			"SELECT 1 FROM hs_audit_log WHERE action='quest_state.update' AND ("
			"INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'test%') OR "
			"INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'global-v') OR "
			"INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'npc-v'))");
		Check(leaked.Success() && leaked.RowCount() == 0, "bucket update audit omits keys and values");
		auto holds = [&](const char* value, const char* expires) {
			auto r = ctx.db.QueryDatabase(std::string("SELECT 1 FROM runtime_data_buckets WHERE id=200"
				" AND `value`='") + value + "' AND expires=" + expires);
			return r.Success() && r.RowCount() == 1;
		};
		auto set = [&](const json& source, const char* expires) {
			return update(source, "npc-v2", "npc-v2", "expiry test", "runtime", expires);
		};
		const auto permanent = row("upd-npc");
		Check(set(permanent, "4294967295") == 200 && holds("npc-v2", "4294967295"), "expiry only");
		Check(set(permanent, "4294967295") == 409, "stale expiry metadata");
		Check(set(row("upd-npc"), "0") == 200 && holds("npc-v2", "0"), "back to permanent");

		const auto current = row("upd-npc");
		Check(set(current, "1") == 409, "past expiry");
		for (const char* bad : {"4294967296", "00", ""})
			Check(set(current, bad) == 400, "invalid expiry");
		Check(set(current, "0") == 400 && set(current, nullptr) == 400, "no-op");
		Check(holds("npc-v2", "0"), "rejections preserve row");

		Check(set(current, "4294967295") == 200, "set expiry again");
		Check(update(row("upd-npc"), "npc-v2", "npc-v3") == 200 &&
		      holds("npc-v3", "4294967295"), "value only preserves expiry");
		hs::audit::Entry who;
		who.admin_id = 1;
		who.admin_name = "fixture";
		const json good = {{"mode","runtime"},{"row",row("upd-npc")},{"before","npc-v3"},
		                   {"reason","delete test"},{"confirmDelete",true}};
		auto send = [&](const json& body) { return api::UpdateBucket(ctx, body, who).status; };
		json bad = good;
		bad.erase("confirmDelete");
		Check(send(bad) == 400, "delete needs confirm");
		for (const json& value : {json(false), json("true"), json(1)}) {
			bad = good;
			bad["confirmDelete"] = value;
			Check(send(bad) == 400, "confirm must be true");
		}
		for (const char* extra : {"after", "expires"}) {
			bad = good;
			bad[extra] = "0";
			Check(send(bad) == 400, "delete rejects update fields");
		}
		bad = good;
		bad["row"] = permanent;
		Check(send(bad) == 409, "stale delete");
		bad = good;
		bad["before"] = "npc-v2";
		Check(send(bad) == 409, "wrong before");
		Check(holds("npc-v3", "4294967295"), "delete rejections preserve row");

		Check(send(good) == 503, "missing reference tables block deletion");
		RefTables refs(ctx.db, ctx.Content());
		Check(refs.Ready(), "bucket reference tables");
		{
			auto content = [&](const char* q) {
				if (!ctx.Content().QueryDatabase(q).Success()) throw std::runtime_error(q);
			};
			content("RENAME TABLE bot_spells_entries TO saved_bot_spells_entries");
			content("CREATE TABLE bot_spells_entries (id INT)");
			Check(send(good) == 503, "malformed bot table blocks deletion");
			content("DROP TABLE bot_spells_entries");

			RuleManager::Instance()->SetRule("Bots:Enabled", "true");
			const auto bots_enabled_status = send(good);
			RuleManager::Instance()->SetRule("Bots:Enabled", "false");
			Check(bots_enabled_status == 503, "missing bot table blocks deletion when bots are enabled");

			const json inspect = {{"mode", good.at("mode")}, {"row", good.at("row")}};
			auto shown = api::QuestValue(ctx, inspect, who, true);
			Check(shown.status == 200, "inspect without bot table");
			Check(json::parse(shown.body).at("usage").at("bot_spells_entries").at("total") == "0",
			      "missing bot table usage is zero");

			sql("INSERT INTO spell_buckets (bucket_name) VALUES ('upd-npc')");
			auto blocked = api::UpdateBucket(ctx, good, who);
			Check(blocked.status == 409 && holds("npc-v3", "4294967295"), "referenced bucket retained");
			Check(json::parse(blocked.body).at("error").at("details").at("counts")
			          .at("bot_spells_entries") == 0, "missing bot table count is zero");
			sql("DELETE FROM spell_buckets WHERE bucket_name='upd-npc'");
			sql("INSERT INTO runtime_data_buckets VALUES (8800,'upd-nobot','nobot-v1',0,0,0,0,0,0,0)");
			json fresh = good;
			fresh["row"] = row("upd-nobot");
			fresh["before"] = "nobot-v1";
			Check(send(fresh) == 200, "unreferenced delete without bot table");
			Check(read("runtime","","active","upd-nobot").at("rows").empty(), "row 8800 deleted");
			content("RENAME TABLE saved_bot_spells_entries TO bot_spells_entries");
		}
		sql("INSERT INTO spell_buckets (bucket_name) VALUES ('upd-npc')");
		for (std::string table : {"merchantlist", "bot_spells_entries"})
			if (!ctx.Content().QueryDatabase("INSERT INTO " + table + " (bucket_name) VALUES ('upd-npc')").Success())
				throw std::runtime_error("quest content fixture");
		auto warning = api::UpdateBucket(ctx, good, who);
		Check(warning.status == 409 && holds("npc-v3", "4294967295"), "referenced bucket retained");
		auto counts = json::parse(warning.body).at("error").at("details").at("counts");
		Check(counts.at("merchantlist") == 1 && counts.at("spell_buckets") == 1 &&
		      counts.at("bot_spells_entries") == 1, "bucket delete lists reference counts");
		for (int i = 7; i >= 1; --i) {
			const auto n = std::to_string(i);
			sql("INSERT INTO spell_buckets (bucket_name,spell_id,bucket_value) VALUES ('upd-npc'," + n + ",'" + n + "')");
			Check(ctx.Content().QueryDatabase("INSERT INTO merchantlist (bucket_name,merchantid,slot,bucket_value) "
				"VALUES ('upd-npc',1," + n + ",'" + n + "')").Success(), "extra merchant");
			Check(ctx.Content().QueryDatabase("INSERT INTO bot_spells_entries (bucket_name,id,bucket_value) "
				"VALUES ('upd-npc'," + std::to_string(100 + i) + ",'" + n + "')").Success(), "extra bot spell");
		}
		const json inspect = {{"mode", good.at("mode")}, {"row", good.at("row")}};
		auto shown = api::QuestValue(ctx, inspect, who, true);
		Check(shown.status == 200, "inspect with usage");
		const auto usage = json::parse(shown.body).at("usage");
		for (const auto* table : {"merchantlist", "spell_buckets", "bot_spells_entries"}) {
			const auto& found = usage.at(table);
			Check(found.at("total") == "8" && found.at("samples").size() == 6, "usage total and cap");
			for (int i = 1; i <= 5; ++i)
				Check(found.at("samples").at(i).at("value") == std::to_string(i), "usage order");
		}
		auto hidden = api::QuestValue(ctx, inspect, who);
		Check(hidden.status == 200 && !json::parse(hidden.body).contains("usage"), "usage needs permission");
		bad = good;
		bad["allowReferencedKey"] = "true";
		Check(send(bad) == 400, "referenced delete needs boolean approval");
		bad["allowReferencedKey"] = true;
		Check(send(bad) == 200, "confirmed referenced bucket delete");
		auto left = ctx.db.QueryDatabase("SELECT 1 FROM runtime_data_buckets WHERE id=200");
		Check(left.Success() && left.RowCount() == 0, "deleted row gone");
		Check(send(good) == 409, "repeat delete");
		auto logged = ctx.db.QueryDatabase(
			"SELECT 1 FROM hs_audit_log WHERE action='quest_state.delete' AND target_type='runtime'"
			" AND target_key='200' AND message='delete test'"
			" AND INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'npc-v')=0"
			" AND INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'upd-npc')=0");
		Check(logged.Success() && logged.RowCount() == 1, "one delete audit without key or value");
		{
			auto history = api::BucketHistory(ctx, "runtime", "200", "");
			Check(history.status == 200, "runtime history status");
			const auto rows = json::parse(history.body).at("rows");
			Check(rows.size() >= 3 && rows.at(0).at("action") == "quest_state.delete" &&
				rows.at(0).at("reason") == "delete test", "newest delete with reason");
			Check(rows.size() >= 3 && rows.at(1).at("action") == "quest_state.inspect" &&
				rows.at(2).at("action") == "quest_state.inspect", "two preceding inspections");
			Check(history.body.find("npc-v") == std::string::npos &&
				history.body.find("upd-npc") == std::string::npos, "runtime history hides values");
		}
	}
	{
		auto existing = ctx.db.QueryDatabase("SHOW TABLES LIKE 'hs_spire_bucket_history'");
		const bool safe = existing.Success() && existing.RowCount() == 0;
		Check(safe, "history table must not already exist");
		if (!safe) return;

		const auto ok = 200;
		const auto invalid = 400;
		const auto unavailable = 503;
		const std::string max = "18446744073709551615";

		auto call = [&](const std::string& mode, const std::string& id, const std::string& before) {
			return api::SpireBucketHistory(ctx, mode, id, before);
		};
		auto page = [&](const std::string& id, const std::string& before) {
			const auto res = call("player", id, before);
			Check(res.status == ok, "history request succeeds");
			json body = json::parse(res.body, nullptr, false);
			const bool valid = body.is_object() && body.contains("rows") && body.contains("next");
			Check(valid, "history response has rows and next");
			return valid ? body : json{{"rows", json::array()}, {"next", ""}};
		};

		Check(call("player", "1", "").status == unavailable, "missing table is unavailable");

		// Not TEMPORARY: the history query opens the table twice.
		sql("CREATE TABLE hs_spire_bucket_history ("
		    "event_id BIGINT UNSIGNED PRIMARY KEY, connection_id BIGINT UNSIGNED,"
		    "record_id BIGINT UNSIGNED, user_id BIGINT UNSIGNED,"
		    "event_name VARCHAR(64), created_at DATETIME, reason TEXT)");

		Check(page("1", "")["rows"].empty(), "empty table is allowed");

		sql("INSERT INTO hs_spire_bucket_history VALUES "
		    "(18446744073709551615,7,18446744073709551615,18446744073709551615,"
		    "'DATA_BUCKET_CREATE','2025-01-01 00:00:00','test reason')");
		json body = page(max, "");
		Check(body["rows"].size() == 1 && body["rows"][0]["id"] == max &&
		      body["rows"][0]["actor"] == "Spire user #" + max &&
		      body["rows"][0]["reason"] == "test reason", "big ids and fields are preserved");

		Check(call("runtime", "1", "").status == invalid, "runtime is unsupported");
		Check(call("player", "0", "").status == invalid, "zero id is rejected");
		Check(call("player", "01", "").status == invalid, "noncanonical id is rejected");
		Check(call("player", "18446744073709551616", "").status == invalid, "overflow id is rejected");
		Check(call("player", "1", "01").status == invalid, "noncanonical cursor is rejected");

		sql("DELETE FROM hs_spire_bucket_history");
		sql("INSERT INTO hs_spire_bucket_history VALUES "
		    "(1,7,100,42,'BUCKET_CREATE','2025-01-01 00:00:00',''),"
		    "(2,7,100,42,'data_bucket_create','2025-01-01 00:00:00',''),"
		    "(3,7,100,42,'DATA_BUCKET_CREATE','2025-01-01 00:00:00',''),"
		    "(4,7,100,42,'DATA_BUCKET_UPDATE','2025-01-01 00:00:00',''),"
		    "(5,7,100,42,'DATA_BUCKET_DELETE','2025-01-01 00:00:00','')");
		body = page("100", "");
		Check(body["rows"].size() == 3 &&
		      body["rows"][0]["action"] == "DATA_BUCKET_DELETE" &&
		      body["rows"][1]["action"] == "DATA_BUCKET_UPDATE" &&
		      body["rows"][2]["action"] == "DATA_BUCKET_CREATE", "only exact actions, newest first");

		sql("DELETE FROM hs_spire_bucket_history");
		for (int i = 1; i <= 30; ++i) {
			sql(fmt::format("INSERT INTO hs_spire_bucket_history VALUES "
			                "({},7,100,42,'DATA_BUCKET_CREATE','2025-01-01 00:00:00','')", i));
		}
		body = page("100", "");
		Check(body["rows"].size() == 25 && body["next"] == "6", "first page and cursor");
		body = page("100", "6");
		Check(body["rows"].size() == 5 && body["rows"][0]["id"] == "5" &&
		      body["next"] == "", "final page");

		// A different record on another connection must still reject the archive.
		sql("INSERT INTO hs_spire_bucket_history VALUES "
		    "(31,8,200,43,'DATA_BUCKET_UPDATE','2025-01-02 00:00:00','')");
		Check(call("player", "100", "").status == unavailable, "mixed connections are rejected");

		sql("DROP TABLE hs_spire_bucket_history");
	}
	{
		sql("ALTER TABLE runtime_data_buckets "
		    "MODIFY id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
		    "MODIFY `key` VARCHAR(100) DEFAULT NULL,"
		    "MODIFY expires INT UNSIGNED DEFAULT 0,"
		    "MODIFY account_id BIGINT UNSIGNED DEFAULT 0,"
		    "MODIFY character_id BIGINT UNSIGNED NOT NULL DEFAULT 0,"
		    "MODIFY npc_id INT UNSIGNED NOT NULL DEFAULT 0,"
		    "MODIFY bot_id INT UNSIGNED NOT NULL DEFAULT 0,"
		    "MODIFY zone_id SMALLINT UNSIGNED NOT NULL DEFAULT 0,"
		    "MODIFY instance_id SMALLINT UNSIGNED NOT NULL DEFAULT 0,"
		    "ADD UNIQUE KEY `keys` (`key`,character_id,npc_id,bot_id,account_id,zone_id,instance_id),"
		    "AUTO_INCREMENT=1000000000000");

		auto make = [](const char* key, const char* value, const char* npc = "0", const char* expires = "0") {
			return json{{"key",key},{"value",value},{"npc",npc},{"expires",expires},{"reason","create test"}};
		};
		hs::audit::Entry entry;
		entry.admin_id = 1;
		entry.admin_name = "fixture";
		auto create = [&](const json& input) { return api::CreateBucket(ctx, input, entry); };
		auto count = [&](const std::string& statement) {
			auto result = ctx.db.QueryDatabase(statement);
			Check(result.Success(), "create verification query");
			return result.RowCount();
		};

		auto response = create(make("create-key", "create-v1"));
		Check(response.status == 200, "create global");
		const auto id = std::stoull(json::parse(response.body).at("id").get<std::string>());
		Check(id > 4294967295ULL, "create id above 32 bits");

		Check(create(make("create-key", "create-dup")).status == 409, "create duplicate");
		Check(count("SELECT 1 FROM runtime_data_buckets WHERE id=" + std::to_string(id) +
		            " AND `key`='create-key' AND `value`='create-v1' AND npc_id=0 AND expires=0") == 1,
		      "duplicate does not overwrite");

		response = create(make("create-key", "create-v2", "42", "4294967295"));
		Check(response.status == 200, "create npc with maximum expiry");
		const auto npcId = std::stoull(json::parse(response.body).at("id").get<std::string>());
		Check(count("SELECT 1 FROM runtime_data_buckets WHERE id=" + std::to_string(npcId) +
		            " AND `value`='create-v2' AND npc_id=42 AND expires=4294967295") == 1,
		      "npc row stored");

		for (const auto& [field, value] : std::vector<std::pair<std::string, std::string>>{
		         {"key","create.dot"}, {"extra","x"}, {"npc","042"}, {"expires","01"},
		         {"npc","4294967296"}, {"expires","4294967296"}, {"reason",""}, {"reason","   "}}) {
			json bad = make("create-bad", "create-bad-value");
			bad[field] = value;
			Check(create(bad).status == 400, "create invalid field");
		}
		Check(create(make("create-past", "create-past-value", "0", "1")).status == 409, "create past expiry");
		Check(count("SELECT 1 FROM runtime_data_buckets WHERE `key` IN "
		            "('create-bad','create.dot','create-past')") == 0, "rejected creates leave no row");

		Check(count("SELECT 1 FROM hs_audit_log WHERE action='quest_state.create'") == 2,
		      "two create audits");
		Check(count("SELECT 1 FROM hs_audit_log WHERE action='quest_state.create'"
		            " AND INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'create-')=0") == 2,
		      "create audits omit key and value");

		{
			const auto key = std::to_string(id);
			auto history = [&](const std::string& mode, const std::string& target, const std::string& before = "") {
				return api::BucketHistory(ctx, mode, target, before);
			};
			auto seeded = entry;
			seeded.target_type = "runtime";
			seeded.target_key = key;
			seeded.action = "quest_state.inspect";
			seeded.before = R"({"s":"SENTINEL_BEFORE"})";
			seeded.after = R"({"s":"SENTINEL_AFTER"})";
			for (int i = 0; i < 26; ++i)
				Check(ctx.store->WriteAudit(seeded), "seed history");
			Check(count("SELECT 1 FROM hs_audit_log WHERE action='quest_state.inspect' AND target_type='runtime' "
			            "AND target_key='" + key + "' AND INSTR(`before`,'SENTINEL_BEFORE')>0 "
			            "AND INSTR(`after`,'SENTINEL_AFTER')>0") == 26, "seeded snapshots");

			const auto first = history("runtime", key);
			Check(first.status == 200, "page 1 status");
			const auto p1 = json::parse(first.body);
			Check(p1.at("rows").size() == 25, "page 1 size");
			const auto next = p1.at("next").get<std::string>();
			Check(next == p1.at("rows").back().at("id").get<std::string>(), "page 1 cursor");

			const auto second = history("runtime", key, next);
			Check(second.status == 200, "page 2 status");
			const auto p2 = json::parse(second.body);
			Check(p2.at("rows").size() == 2, "page 2 size");
			Check(p2.at("next").get<std::string>().empty(), "last page");
			Check(p2.at("rows").back().at("action") == "quest_state.create", "create included");
			Check(first.body.find("SENTINEL_") == std::string::npos &&
			      second.body.find("SENTINEL_") == std::string::npos, "no seeded snapshots");

			uint64_t previous = UINT64_MAX;
			for (const auto* page : {&p1, &p2})
				for (const auto& row : page->at("rows")) {
					const auto current = std::stoull(row.at("id").get<std::string>());
					Check(current < previous, "descending ids");
					Check(!row.contains("before") && !row.contains("after"), "no snapshot fields");
					previous = current;
				}

			for (const auto& response : {history("player", key), history("runtime", "18446744073709551615")}) {
				Check(response.status == 200, "isolation status");
				Check(json::parse(response.body).at("rows").empty(), "wrong mode or id");
			}
			Check(history("channels", key).status == 400, "bad mode");
			for (const auto* bad : {"", "0", "01", "-1", "+1", "1x", "18446744073709551616"})
				Check(history("runtime", bad).status == 400, "bad id");
			for (const auto* bad : {"0", "01", "-1", "+1", "1x", "18446744073709551616"})
				Check(history("runtime", key, bad).status == 400, "bad cursor");
		}

		{
			std::barrier sync(2);
			std::atomic<bool> peer_up{false}, stop{false};
			int status[2]{}, again = 0;
			std::string id[2];

			auto input = [](int i, const char* value) {
				const auto n = std::to_string(i);
				return json{{"key","qsrace-key-" + n},{"value",std::string("qsrace-") + value + n},
				            {"npc",i % 2 ? "1" : "0"},{"expires","0"},{"reason","race round " + n}};
			};
			auto call = [](WorkerContext& c, const json& in) {
				hs::audit::Entry e;
				e.admin_id = 1;
				e.admin_name = "fixture";
				return api::CreateBucket(c, in, e);
			};
			auto attempt = [&](WorkerContext& c, int i, int who) {
				auto r = call(c, input(i, who ? "peer-" : "main-"));
				status[who] = r.status;
				if (r.status == 200) id[who] = json::parse(r.body).at("id").get<std::string>();
			};
			struct Drop {
				std::barrier<>& b;
				std::atomic<bool>* flag;
				~Drop() { if (flag) *flag = true; b.arrive_and_drop(); }
			};

			auto peer = std::async(std::launch::async, [&] {
				Drop drop{sync, nullptr};
				WorkerContext other;
				other.connected = other.db.Connect("127.0.0.1", "root", "", "fixture", 3306);
				if (!other.connected) return;
				other.store = std::make_unique<auth::SqlAuthStore>(other.db);
				peer_up = true;
				for (int i = 0; i < 8; ++i) {
					sync.arrive_and_wait(); // start
					if (stop) return;
					attempt(other, i, 1);
					sync.arrive_and_wait(); // both attempted
					if (status[1] != 200) again = call(other, input(i, "again-")).status;
					sync.arrive_and_wait(); // peer recheck done
				}
			});
			Drop release{sync, &stop}; // destroyed before peer's future

			for (int i = 0; i < 8; ++i) {
				status[0] = status[1] = again = 0;
				id[0].clear();
				id[1].clear();
				sync.arrive_and_wait();
				Check(peer_up, "race peer connection");
				attempt(ctx, i, 0);
				sync.arrive_and_wait();
				sync.arrive_and_wait();

				const int win = status[0] == 200 ? 0 : 1;
				const int lose = 1 - win;
				Check(status[win] == 200 && (status[lose] == 409 || status[lose] == 503),
				      "race has one winner and an allowed loser");
				if (lose == 0) again = call(ctx, input(i, "again-")).status;
				Check(again == 409, "race loser retry conflicts");

				const auto n = std::to_string(i);
				const auto row_id = std::to_string(std::stoull(id[win]));
				const std::string key = "qsrace-key-" + n;
				const std::string value = std::string("qsrace-") + (win ? "peer-" : "main-") + n;
				const std::string npc = i % 2 ? "1" : "0";
				const std::string audit = "SELECT 1 FROM hs_audit_log WHERE message='race round " + n + "'";

				Check(count("SELECT 1 FROM runtime_data_buckets WHERE `key`='" + key + "'") == 1,
				      "race leaves one row");
				Check(count("SELECT 1 FROM runtime_data_buckets WHERE id=" + row_id +
				            " AND BINARY `key`=BINARY '" + key + "' AND BINARY `value`=BINARY '" + value +
				            "' AND npc_id=" + npc) == 1, "race row matches winner");
				Check(count(audit) == 1, "race writes one audit");
				Check(count(audit + " AND action='quest_state.create' AND target_key='" + row_id + "'") == 1,
				      "race audit matches winner");
				Check(count(audit + " AND INSTR(CONCAT_WS('|',target_key,`before`,`after`,message),'qsrace-')=0") == 1,
				      "race audit omits key and value");
			}
			peer.get();
		}
	}
}

void TestWebhooks(WorkerContext& ctx)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.db.QueryDatabase(statement).Success()) throw std::runtime_error("webhook fixture");
	};
	Check(api::Webhooks(ctx).status == 503, "unavailable webhook schema");
	sql("CREATE TABLE discord_webhooks(id INT NOT NULL AUTO_INCREMENT PRIMARY KEY,webhook_name VARCHAR(100),"
	    "webhook_url VARCHAR(255),created_at DATETIME,deleted_at DATETIME) ENGINE=InnoDB");
	const std::string secret_url = "https://discord.com/api/webhooks/8/abcdefghijklmnop";
	sql("INSERT INTO discord_webhooks(id,webhook_name,webhook_url,deleted_at) VALUES(8,'General','" + secret_url + "',NULL)");
	sql("INSERT INTO logsys_categories VALUES(2,'disabled',0,0,0,0,8),(3,'unset',0,0,0,0,0)");
	auto response = api::Webhooks(ctx);
	Check(response.status == 200 && response.body.find(secret_url) == std::string::npos &&
	      response.body.find("abcdefghijklmnop") == std::string::npos && response.body.find("private_removed") == std::string::npos,
	      "redacted webhook projection");
	auto rows = json::parse(response.body).at("rows");
	Check(rows.size() == 2 && rows.at(0).at("id") == "8" && rows.at(0).at("categories") == json::array({"1","2"}) &&
	      rows.at(0).at("configured") == true && rows.at(0).at("name") == "General" &&
	      rows.at(0).at("fingerprint").get<std::string>().size() == 64,
	      "inventory includes disabled references and redacted management metadata");
	Check(rows.at(1).at("id") == "77" && rows.at(1).at("missing") == true && rows.at(1).at("events") == json::array({"1"}),
	      "orphaned player event route");
	Check(rows.at(1).at("fingerprint") == "", "orphan webhook reference has no fingerprint");
	const std::string synthetic_url = "https://discord.com/api/webhooks/7654321/SyntheticWebhookSecret";
	hs::audit::Entry actor;
	actor.admin_id = 1; actor.admin_name = "fixture"; actor.role = "admin";
	auto create_entry = actor; create_entry.action = "webhooks.create";
	auto created_response = api::CreateWebhook(ctx, {{"name", "Synthetic alerts"}, {"url", synthetic_url}}, create_entry);
	Check(created_response.status == 200 && created_response.body.find(synthetic_url) == std::string::npos &&
	      created_response.body.find("SyntheticWebhookSecret") == std::string::npos, "webhook create keeps URL write-only");
	auto created = json::parse(created_response.body).at("row");
	auto expected = [](const json& row) {
		return json{{"name", row.at("name")}, {"fingerprint", row.at("fingerprint")}, {"deleted", row.at("deleted")}};
	};
	const auto created_id = static_cast<uint32_t>(std::stoul(json::parse(created_response.body).at("id").get<std::string>()));
	Check(created_id > 0, "webhook create returned a valid ID");
	auto stored = ctx.db.QueryDatabase(fmt::format("SELECT webhook_url FROM discord_webhooks WHERE id={}", created_id));
	Check(stored.Success() && stored.RowCount() == 1 && stored.begin()[0] && stored.begin()[0] == synthetic_url,
	      "webhook create stores requested destination");
	Check(created.at("name") == "Synthetic alerts" && created.at("configured") == true &&
	      created.at("fingerprint").get<std::string>().size() == 64, "webhook create returns safe metadata");
	auto update_entry = actor; update_entry.action = "webhooks.update";
	auto renamed_response = api::UpdateWebhook(ctx, created_id,
		{{"expected", expected(created)}, {"name", "Renamed alerts"}}, update_entry);
	auto renamed = json::parse(renamed_response.body).at("row");
	stored = ctx.db.QueryDatabase(fmt::format("SELECT webhook_url FROM discord_webhooks WHERE id={}", created_id));
	Check(renamed_response.status == 200 && renamed.at("name") == "Renamed alerts" &&
	      renamed.at("fingerprint") == created.at("fingerprint") && stored.Success() && stored.begin()[0] &&
	      stored.begin()[0] == synthetic_url, "webhook rename preserves hidden URL");
	Check(api::UpdateWebhook(ctx, created_id, {{"expected", expected(renamed)}, {"name", "Renamed alerts"}}, update_entry).status == 409,
	      "unchanged webhook update is a conflict");
	Check(api::UpdateWebhook(ctx, created_id,
	      {{"expected", expected(renamed)}, {"name", "Renamed alerts"}, {"url", synthetic_url}}, update_entry).status == 409,
	      "same webhook destination update is a conflict");
	Check(api::UpdateWebhook(ctx, created_id,
	      {{"expected", expected(renamed)}, {"name", "Renamed alerts"}, {"webhook_url", ""}}, update_entry).status == 400,
	      "webhook update rejects unknown fields");
	Check(api::UpdateWebhook(ctx, created_id, {{"expected", expected(created)}, {"name", "Stale rename"}}, update_entry).status == 409,
	      "webhook stale update rejected");
	const std::string replacement_url = "https://discord.com/api/webhooks/7654321/SyntheticReplacementSecret";
	auto replaced_response = api::UpdateWebhook(ctx, created_id,
		{{"expected", expected(renamed)}, {"name", "Renamed alerts"}, {"url", replacement_url}}, update_entry);
	auto replaced = json::parse(replaced_response.body).at("row");
	Check(replaced_response.status == 200 && replaced_response.body.find(replacement_url) == std::string::npos &&
	      replaced_response.body.find("SyntheticReplacementSecret") == std::string::npos &&
	      replaced.at("fingerprint") != renamed.at("fingerprint"), "webhook replacement remains write-only");
	stored = ctx.db.QueryDatabase(fmt::format("SELECT webhook_url FROM discord_webhooks WHERE id={}", created_id));
	Check(stored.Success() && stored.RowCount() == 1 && stored.begin()[0] && stored.begin()[0] == replacement_url,
	      "webhook destination replacement persists");
	Check(api::CreateWebhook(ctx, {{"name", "Bad"}, {"url", "https://example.invalid/hook"}}, create_entry).status == 400 &&
	      api::CreateWebhook(ctx, {{"name", std::string("bad\xE0\x80\x80", 6)}, {"url", ""}}, create_entry).status == 400,
	      "webhook creation rejects invalid URL and overlong UTF-8");
	auto delete_entry = actor; delete_entry.action = "webhooks.delete";
	Check(ctx.db.QueryDatabase(fmt::format("UPDATE logsys_categories SET discord_webhook_id={} WHERE log_category_id=3", created_id)).Success(),
	      "webhook category reference fixture");
	Check(api::DeleteWebhook(ctx, created_id, {{"expected", expected(replaced)}}, delete_entry).status == 409,
	      "referenced webhook deletion rejected");
	Check(ctx.db.QueryDatabase("UPDATE logsys_categories SET discord_webhook_id=0 WHERE log_category_id=3").Success() &&
	      ctx.db.QueryDatabase(fmt::format("INSERT INTO player_event_log_settings VALUES(900,'Webhook fixture',0,0,0,{})", created_id)).Success(),
	      "webhook event reference fixture");
	Check(api::DeleteWebhook(ctx, created_id, {{"expected", expected(replaced)}}, delete_entry).status == 409,
	      "player-event-referenced webhook deletion rejected");
	Check(ctx.db.QueryDatabase("DELETE FROM player_event_log_settings WHERE id=900").Success(), "clear webhook event fixture");
	Check(api::UpdateWebhook(ctx, created_id, {{"expected", expected(replaced)}, {"name", "Renamed alerts"}, {"url", ""}}, update_entry).status == 200,
	      "webhook destination can be explicitly cleared");
	stored = ctx.db.QueryDatabase(fmt::format("SELECT webhook_url FROM discord_webhooks WHERE id={}", created_id));
	Check(stored.Success() && stored.RowCount() == 1 && stored.begin()[0] && std::string(stored.begin()[0]).empty(),
	      "explicit clear stores an empty URL");
	auto cleared = json::parse(api::Webhooks(ctx).body).at("rows");
	bool clear_found = false;
	for (const auto& row : cleared) if (row.at("id") == std::to_string(created_id))
		clear_found = row.at("configured") == false && row.at("fingerprint") == "";
	Check(clear_found, "cleared webhook URL has an empty safe fingerprint");
	json cleared_row;
	for (const auto& row : cleared) if (row.at("id") == std::to_string(created_id)) cleared_row = row;
	Check(api::UpdateWebhook(ctx, created_id, {{"expected", expected(cleared_row)}, {"name", "Renamed alerts"}, {"url", ""}}, update_entry).status == 409,
	      "clearing an already-empty destination is a conflict");
	Check(api::DeleteWebhook(ctx, created_id, {{"expected", expected(renamed)}}, delete_entry).status == 409,
	      "webhook deletion rejects stale configuration state");
	Check(api::DeleteWebhook(ctx, created_id, {{"expected", expected(cleared_row)}}, delete_entry).status == 200,
	      "unreferenced webhook deletion succeeds");
	auto create_audit = ctx.db.QueryDatabase(fmt::format(
		"SELECT COUNT(*) FROM hs_audit_log WHERE action='webhooks.create' AND target_key='{}' AND result='ok'", created_id));
	Check(create_audit.Success() && create_audit.begin()[0] && std::string(create_audit.begin()[0]) == "1",
	      "webhook mutation and one audit row commit atomically");
	auto leaked = ctx.db.QueryDatabase("SELECT COUNT(*) FROM hs_audit_log WHERE action LIKE 'webhooks.%' AND "
		"(COALESCE(`before`,'') LIKE '%SyntheticWebhookSecret%' OR COALESCE(`after`,'') LIKE '%SyntheticWebhookSecret%' "
		"OR COALESCE(message,'') LIKE '%SyntheticWebhookSecret%' OR COALESCE(`before`,'') LIKE '%SyntheticSoftDeletedSecret%' "
		"OR COALESCE(`after`,'') LIKE '%SyntheticSoftDeletedSecret%' OR COALESCE(message,'') LIKE '%SyntheticSoftDeletedSecret%')");
	if (!leaked.Success()) throw std::runtime_error("webhook audit redaction query");
	auto replacement_leak = ctx.db.QueryDatabase("SELECT COUNT(*) FROM hs_audit_log WHERE action LIKE 'webhooks.%' AND "
		"(COALESCE(`before`,'') LIKE '%SyntheticReplacementSecret%' OR COALESCE(`after`,'') LIKE '%SyntheticReplacementSecret%' "
		"OR COALESCE(message,'') LIKE '%SyntheticReplacementSecret%')");
	Check(leaked.begin()[0] && std::string(leaked.begin()[0]) == "0" && replacement_leak.Success() &&
	      replacement_leak.begin()[0] && std::string(replacement_leak.begin()[0]) == "0", "webhook audits never store URL tokens");
	// The webhook update/delete and its audit row share one strict transaction.
	// A rejected audit insert must roll back each mutation as well as a create.
	sql("INSERT INTO discord_webhooks(id,webhook_name,webhook_url,deleted_at) "
	    "VALUES(21,'Audit probe','https://discord.com/api/webhooks/21/SyntheticAuditSecret',NULL)");
	json audit_probe;
	const auto audit_inventory_response = api::Webhooks(ctx);
	Check(audit_inventory_response.status == 200, "webhook audit rollback inventory");
	const auto audit_rows = json::parse(audit_inventory_response.body).at("rows");
	for (const auto& row : audit_rows)
		if (row.at("id") == "21") audit_probe = row;
	Check(!audit_probe.is_null(), "webhook audit rollback fixture row");
	Check(ctx.db.QueryDatabase(std::string("CREATE TRIGGER ") + (hs::db::Split() ? "fixture_logs." : "") +
		"reject_webhook_audit BEFORE INSERT ON hs_audit_log FOR EACH ROW "
		"SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='synthetic webhook audit failure'").Success(),
		"simulate webhook audit failure");
	const auto audit_probe_retained = [&] {
		auto result = ctx.db.QueryDatabase("SELECT 1 FROM discord_webhooks WHERE id=21 AND webhook_name='Audit probe' AND "
			"webhook_url='https://discord.com/api/webhooks/21/SyntheticAuditSecret' AND deleted_at IS NULL");
		return result.Success() && result.RowCount() == 1;
	};
	const auto failed_rename = api::UpdateWebhook(ctx, 21,
		{{"expected", expected(audit_probe)}, {"name", "Audit failure rename"}}, update_entry);
	Check(failed_rename.status == 503 && audit_probe_retained(), "failed webhook audit rolls back update");
	const auto failed_delete = api::DeleteWebhook(ctx, 21, {{"expected", expected(audit_probe)}}, delete_entry);
	Check(failed_delete.status == 503 && audit_probe_retained(), "failed webhook audit rolls back delete");
	const auto failed_create = api::CreateWebhook(ctx,
		{{"name", "Audit failure create"}, {"url", synthetic_url}}, create_entry);
	auto failed_create_row = ctx.db.QueryDatabase(
		"SELECT 1 FROM discord_webhooks WHERE webhook_name='Audit failure create'");
	Check(failed_create.status == 503 && failed_create.body.find("SyntheticWebhookSecret") == std::string::npos &&
	      audit_probe_retained() && failed_create_row.Success() && failed_create_row.RowCount() == 0,
	      "failed webhook audit rolls back create without leaking URL");
	sql(std::string("DROP TRIGGER ") + (hs::db::Split() ? "fixture_logs." : "") + "reject_webhook_audit");
	const auto renamed_probe = api::UpdateWebhook(ctx, 21,
		{{"expected", expected(audit_probe)}, {"name", "Audit failure rename"}}, update_entry);
	Check(renamed_probe.status == 200, "webhook rename succeeds without audit trigger");
	const auto renamed_probe_row = json::parse(renamed_probe.body).at("row");
	Check(api::DeleteWebhook(ctx, 21, {{"expected", expected(renamed_probe_row)}}, delete_entry).status == 200,
		"webhook delete succeeds without audit trigger");
	const auto created_probe = api::CreateWebhook(ctx,
		{{"name", "Audit failure create"}, {"url", synthetic_url}}, create_entry);
	Check(created_probe.status == 200 && created_probe.body.find("SyntheticWebhookSecret") == std::string::npos,
		"webhook create succeeds without audit trigger");
	const auto created_probe_json = json::parse(created_probe.body);
	const auto created_probe_id = static_cast<uint32_t>(std::stoul(created_probe_json.at("id").get<std::string>()));
	Check(api::DeleteWebhook(ctx, created_probe_id,
		{{"expected", expected(created_probe_json.at("row"))}}, delete_entry).status == 200,
		"webhook audit failure control row removed");
	sql("INSERT INTO discord_webhooks(id,webhook_name,webhook_url,deleted_at) VALUES"
	    "(20,'soft removed','https://discord.com/api/webhooks/20/SyntheticSoftDeletedSecret',NOW()),"
	    "(299,'unused','   ',NULL),(300,'removed','private_removed',NOW())");
	auto range_response = api::Webhooks(ctx);
	Check(range_response.status == 200 && range_response.body.find("private_removed") == std::string::npos &&
	      range_response.body.find("SyntheticSoftDeletedSecret") == std::string::npos,
	      "deleted webhook destination remains redacted");
	auto range_rows = json::parse(range_response.body).at("rows");
	json in_range_blank, out_of_range_deleted, soft_deleted;
	for (const auto& row : range_rows) {
		if (row.at("id") == "299") in_range_blank = row;
		if (row.at("id") == "300") out_of_range_deleted = row;
		if (row.at("id") == "20") soft_deleted = row;
	}
	Check(range_rows.size() == 5 && in_range_blank.at("inRange") == true && in_range_blank.at("configured") == false &&
	      out_of_range_deleted.at("inRange") == false && out_of_range_deleted.at("deleted") == true &&
	      soft_deleted.at("inRange") == true && soft_deleted.at("deleted") == true,
	      "webhook range, blank and deletion flags");
	Check(api::UpdateWebhook(ctx, 20, {{"expected", expected(soft_deleted)}, {"name", "revived"}}, update_entry).status == 409,
	      "soft-deleted webhook update rejected");
	json wrong_soft_state = expected(soft_deleted); wrong_soft_state["deleted"] = false;
	Check(api::DeleteWebhook(ctx, 20, {{"expected", wrong_soft_state}}, delete_entry).status == 409 &&
	      api::DeleteWebhook(ctx, 20, {{"expected", expected(soft_deleted)}}, delete_entry).status == 200,
	      "soft-deleted webhook delete requires matching state and then succeeds");
	sql("INSERT INTO discord_webhooks(id) SELECT seq+1000 FROM seq_1_to_4096");
	Check(api::Webhooks(ctx).status == 503, "oversized webhook inventory never truncated");
}

void TestClientFiles(WorkerContext& ctx)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.db.QueryDatabase(statement).Success()) throw std::runtime_error("client file fixture");
	};
	auto compare = [&](const std::string& type, const std::vector<std::string>& lines, const char* label) {
		const auto response = api::ClientFile(ctx, type, {});
		const auto* disposition = response.FindHeader("Content-Disposition");
		const auto* mime = response.FindHeader("Content-Type");
		Check(disposition && disposition->starts_with("attachment; filename=") && mime && mime->starts_with("text/plain"),
		      "plain text attachment");
		Check(lines.size() >= 2 && response.status == 200 && response.body == Strings::Implode("\n", lines) &&
		      !response.body.empty() && response.body.back() != '\n', label);
	};

	Check(api::ClientFile(ctx, "unknown", {}).status == 400, "reject unknown client export");
	sql("CREATE TABLE skill_caps(id INT PRIMARY KEY,skill_id INT,class_id INT,level INT,cap INT,class_ INT)");
	Check(api::ClientFile(ctx, "skills", {}).status == 404, "empty client file has no download");
	sql("INSERT INTO skill_caps VALUES(1,9,2,1,15,2),(2,4,1,2,10,1),(3,4,1,1,5,1)");
	compare("skills", SkillCapsRepository::GetSkillCapFileLines(ctx.db), "skill export matches CLI ordering and columns");
	sql("INSERT INTO skill_caps SELECT seq+10,5,3,seq,20,3 FROM seq_1_to_1025");
	compare("skills", SkillCapsRepository::GetSkillCapFileLines(ctx.db), "skill export spans multiple composite key pages");
	sql("INSERT INTO skill_caps VALUES(2002,5,3,509,20,3)");
	Check(api::ClientFile(ctx, "skills", {}).status == 422, "reject duplicate key spanning two pages");
	sql("CREATE TABLE base_data(level INT,`class` INT,hp DOUBLE,mana DOUBLE,`end` DOUBLE,hp_regen DOUBLE,"
	    "end_regen DOUBLE,hp_fac DOUBLE,mana_fac DOUBLE,end_fac DOUBLE)");
	sql("INSERT INTO base_data VALUES(2,1,20,15,10,1,2,0.25,0.5,1),(1,2,10.5,8,5,1,1,0.125,1,1)");
	compare("basedata", BaseDataRepository::GetBaseDataFileLines(ctx.db), "base data export matches CLI numeric fields");
	compare("dbstring", DbStrRepository::GetDBStrFileLines(ctx.db), "string export matches CLI type ordering and suffix");

	// Expand the spell lookup used by the mercenary fixture. NULL and empty
	// spell columns must retain their exact positions in the client file.
	std::vector<std::string> additions;
	for (const auto& column : SpellsNewRepository::Columns()) {
		if (column == "id" || column == "name") continue;
		additions.push_back("ADD COLUMN " + column + " VARCHAR(4) NULL");
	}
	sql("ALTER TABLE spells_new " + Strings::Implode(",", additions));
	sql("INSERT INTO spells_new(id,name,player_1,`range`,mana) VALUES(7,'Storm','',100,8)");
	compare("spells", SpellsNewRepository::GetSpellFileLines(ctx.db), "spell export matches full CLI column layout");
	sql("UPDATE spells_new SET name=CONCAT('Shield',CHAR(0),'truncated') WHERE id=23");
	Check(api::ClientFile(ctx, "spells", {}).status == 422, "reject embedded NUL after a valid spell row");
	for (const auto code : {94, 0, 13, 10}) {
		sql("UPDATE db_str SET value=CONCAT('unsafe_fixture',CHAR(" + std::to_string(code) + "),'tail') WHERE id=100 AND type=6");
		const auto response = api::ClientFile(ctx, "dbstring", {});
		Check(response.status == 422 && response.body.find("unsafe_fixture") == std::string::npos,
		      "reject malformed field without returning content");
	}
	sql("DELETE FROM db_str");
	sql("INSERT INTO db_str SELECT seq,0,REPEAT('x',60000) FROM seq_1_to_1120");
	const auto oversized = api::ClientFile(ctx, "dbstring", {});
	Check(oversized.status == 413 && oversized.body.size() < 512, "oversized legacy file returns no partial download");
}

void TestIcons(WorkerContext& ctx, bool split)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.Content().QueryDatabase(statement).Success()) throw std::runtime_error("icon fixture");
	};
	auto search = [&](std::string q = "", std::string slot = "", std::string type = "", std::string icon = "", std::string offset = "") {
		return api::ItemIcons(ctx, {{"q",q},{"slot",slot},{"type",type},{"icon",icon},{"offset",offset}});
	};
	if (split) {
		sql("CREATE DATABASE fixture_content");
		ctx.content_own = true;
		auto inspect = [&](const char* mode) {
			return api::Storage(ctx, {{"mode",mode},{"character","1"},{"offset",""}});
		};
		Check(search().status == 503 && api::ClientFile(ctx, "skills", {}).status == 503 &&
		      inspect("inventory").status == 503 && inspect("mail").status == 200 && inspect("mercs").status == 200,
		      "no fallback to player copies while separate content unavailable");
		ctx.content_connected = ctx.content_db.Connect("127.0.0.1", "root", "", "fixture_content", 3306);
		Check(ctx.content_connected, "fresh separate content database");
		sql("CREATE TABLE items(id INT PRIMARY KEY,Name VARCHAR(64))");
		sql("INSERT INTO items VALUES(3,'Content item')");
		sql("CREATE TABLE achievements(id INT PRIMARY KEY,name VARCHAR(64))");
		sql("INSERT INTO achievements VALUES(21,'Content achievement')");
		sql("CREATE TABLE spells_new(id INT PRIMARY KEY,name VARCHAR(64))");
		sql("INSERT INTO spells_new VALUES(23,'Content spell')");
		sql("CREATE TABLE db_str(id INT,type INT,value TEXT)");
		sql("INSERT INTO db_str VALUES(21,6,'Separate')");
		auto first = [&](const char* mode) { return json::parse(inspect(mode).body).at("rows").at(0); };
		Check(first("inventory").at("name") == "Content item" && first("completed").at("name") == "Content achievement" &&
		      first("merc-buffs").at("spellName") == "Content spell", "player references use content labels");
		Check(api::ClientFile(ctx, "dbstring", {}).body == "21^6^Separate^0", "client export reads separate content");
	}
	sql("ALTER TABLE items ADD icon INT DEFAULT 0, ADD slots INT DEFAULT 0, ADD itemtype INT DEFAULT 0, ADD idfile VARCHAR(20)");
	sql("UPDATE items SET icon=42,slots=4194305,itemtype=7 WHERE id=3");
	sql("INSERT INTO items(id,Name,icon,slots,itemtype) SELECT seq+100,CONCAT('Test%_',seq),42,1,0 FROM seq_1_to_51");
	sql("UPDATE items SET idfile=CASE id WHEN 101 THEN 'IT001' WHEN 102 THEN 'IT1' WHEN 103 THEN 'IT0' "
	    "WHEN 104 THEN 'IT8x' WHEN 105 THEN 'XX82' ELSE 'IT13' END");
	auto index = [&](const std::string& q) { return api::ItemIcons(ctx, {{"index",true},{"q",q}}); };
	Check(json::parse(index("Test%_").body) == json{{"more",false},{"rows",json::array({
	      json{{"icon","42"},{"slots","1"},{"type","0"}}})}}, "gallery combines duplicate icon rows with literal search and type zero");
	Check(json::parse(index("3").body).at("rows").size() == 2 && index(std::string(81, 'x')).status == 400,
	      "gallery includes all slot combinations for matching names and IDs and bounds search");
	auto models = api::ItemIcons(ctx, {{"models",true},{"q","Test%_"},{"slot","0"},{"type","0"},{"icon",""},{"offset",""}});
	Check(models.status == 200 && json::parse(models.body).at("models") == json::array({"0","1","13"}),
	      "model search combines name, type and slot, normalizes aliases and ignores invalid IDs");
	auto exact = json::parse(search("3","22","7","42").body).at("rows");
	Check(exact.size() == 1 && exact.at(0).at("slots") == "4194305" && exact.at(0).at("id") == "3",
	      "icon lookup combines ID, ammo bit, type and icon");
	auto list = json::parse(search("%_","0","0","42").body);
	auto last = json::parse(search("%_","0","0","42","50").body);
	Check(list.at("more") == true && list.at("rows").size() == 50 && last.at("more") == false &&
	      last.at("rows").at(0).at("id") == "151", "literal icon search, charm bit and item type zero");
	Check(search("","23").status == 400 && search("","","256").status == 400 &&
	      search("","","","-1").status == 400 && search(std::string(81,'a')).status == 400,
	      "reject invalid icon filters");
}

void TestZoneMap(WorkerContext& ctx, bool split)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.Content().QueryDatabase(statement).Success()) throw std::runtime_error("zone map fixture");
	};
	if (!split) sql("RENAME TABLE zone TO previous_zone");
	sql("CREATE TABLE zone(id INT PRIMARY KEY,zoneidnumber INT,version INT,short_name VARCHAR(32),long_name VARCHAR(100),"
	    "expansion INT,canbind INT,cancombat INT,min_level INT,max_level INT,safe_x FLOAT,safe_y FLOAT,safe_z FLOAT,"
	    "type INT,castoutdoor INT,hotzone INT,canlevitate INT)");
	sql("INSERT INTO zone VALUES(1,50,1,'ridge','Wind% Ridge',-1,2,0,1,75,-20,0,11,4,0,1,0),"
	    "(2,50,0,'ridge','Wind Ridge',1,0,1,10,65,0,0,0,0,1,0,1),"
	    "(3,51,0,'empty','Empty',0,0,0,0,0,0,0,0,2,1,1,0)");
	sql("CREATE TABLE spawn2(id INT PRIMARY KEY,zone VARCHAR(32),version INT,x FLOAT,y FLOAT,z FLOAT,heading FLOAT,spawngroupID INT)");
	sql("CREATE TABLE doors(id INT PRIMARY KEY,zone VARCHAR(32),version INT,pos_x FLOAT,pos_y FLOAT,pos_z FLOAT,heading FLOAT,name VARCHAR(64) CHARACTER SET latin1)");
	sql("CREATE TABLE traps(id INT PRIMARY KEY,zone VARCHAR(32),version INT,x INT,y INT,z INT,effect INT)");
	sql("CREATE TABLE zone_points(id INT PRIMARY KEY,zone VARCHAR(32),version INT,x FLOAT,y FLOAT,z FLOAT,heading FLOAT,target_zone_id INT)");
	sql("INSERT INTO spawn2 VALUES(1,'ridge',-1,2,3,4,15,55),(2,'ridge',0,0,0,0,0,2),(3,'other',1,7,8,9,0,3)");
	sql("INSERT INTO doors VALUES(9,'ridge',1,1.5,6,3,0,'Gâte'),(10,'ridge',-1,0,0,0,0,'Shared')");
	sql("INSERT INTO traps VALUES(1,'ridge',1,10,15,20,6),(2,'ridge',-1,10,15,20,1)");
	sql("INSERT INTO zone_points VALUES(8,'ridge',-1,999999,0,5,123,51)");
	const json list = {{"id",""},{"q",""},{"expansion",""},{"bind",""},{"combat",""},{"min_level",""},
	                   {"zone_type",""},{"outdoor",""},{"hotzone",""},{"offset",""}};
	auto get = [&](json input) {
		auto query = list;
		query.update(input);
		return api::ZoneMap(ctx,query);
	};
	auto read = [&](json input) {
		auto response = get(input);
		if (response.status != 200) throw std::runtime_error("zone map query");
		return json::parse(response.body);
	};
	auto matches = read({{"q","%"},{"expansion","-1"},{"bind","1"},{"combat","0"}}).at("rows");
	Check(matches.size() == 1 && matches.at(0).at("x") == "-20" && matches.at(0).at("bind") == "2",
	      "zone filters retain raw bind flag and safe point");
	const auto filtered = read({{"zone_type","4"},{"min_level","1"},{"outdoor","0"},{"hotzone","1"}}).at("rows");
	Check(filtered.size() == 1 && filtered.at(0).at("id") == "1" && filtered.at(0).at("type") == "4" &&
	      filtered.at(0).at("outdoor") == "0" && filtered.at(0).at("hotzone") == "1" &&
	      filtered.at(0).at("levitate") == "0",
	      "zone type, minimum level, outdoor and hotzone filters");
	Check(read({{"min_level","0"}}).at("rows").size() == 3 && read({{"min_level","10"}}).at("rows").size() == 1 &&
	      read({{"outdoor","1"}}).at("rows").size() == 2 && read({{"hotzone","0"}}).at("rows").size() == 1,
	      "zone level and flag filters include zero and false values");
	auto versions = read({{"q","50"}}).at("rows");
	Check(versions.size() == 2 && versions.at(0).at("id") == "2", "zone number and version distinct from row ID");
	const auto map = read({{"id","1"}});
	const auto& points = map.at("points");
	Check(map.at("zone").at("version") == "1" && points.size() == 5 && map.at("more") == false,
	      "zone map version scoping and shared rows");
	Check(points.at(0).at("label") == "Gâte" && points.at(0).at("x") == "1.5" && points.at(1).at("version") == "-1" &&
	      points.at(2).at("label") == "51" && points.at(3).at("label") == "55" && points.at(4).at("heading") == "",
	      "door, exit, spawn and trap coordinate projections");
	Check(read({{"id","3"}}).at("points").empty() && get({{"id","4"}}).status == 404, "empty and missing zones distinct");
	Check(get({{"bind","2"}}).status == 400 && get({{"expansion","128"}}).status == 400 &&
	      get({{"min_level","256"}}).status == 400 && get({{"zone_type","6"}}).status == 400 &&
	      get({{"outdoor","2"}}).status == 400 && get({{"hotzone","x"}}).status == 400 &&
	      get({{"id","1"},{"q","ridge"}}).status == 400, "invalid zone selection");
	sql("CREATE TABLE grid_entries(zoneid INT,gridid INT,number INT,x FLOAT,y FLOAT,z FLOAT,heading FLOAT,"
	    "pause INT,centerpoint TINYINT,PRIMARY KEY(zoneid,gridid,number))");
	sql("INSERT INTO grid_entries VALUES(50,7,2,3,4,5,128,10,1),(50,7,1,0,0,0,-1,0,0),(99,7,3,1,1,1,1,1,1)");
	auto paths = [&](const char* id) {
		auto response = api::ZonePaths(ctx, id);
		if (response.status != 200) throw std::runtime_error("waypoint query");
		return json::parse(response.body).at("paths");
	};
	auto trail = paths("1");
	Check(trail.size() == 2 && trail.front().at("number") == "1" && trail.back().at("center") == "1" &&
	      trail.back().at("pause") == "10" && trail == paths("2"), "waypoints follow zone number across versions");
	Check(paths("3").empty() && api::ZonePaths(ctx, "4").status == 404 && api::ZonePaths(ctx, "-1").status == 400,
	      "empty and invalid waypoint selections");
	sql("INSERT INTO grid_entries SELECT 50,8,seq,0,0,0,0,0,0 FROM seq_1_to_5000");
	auto first = json::parse(api::ZonePaths(ctx, "1").body);
	auto last = json::parse(api::ZonePaths(ctx, "1", "8:4998").body);
	Check(first.at("more") == true && first.at("paths").size() == 5000 &&
	      first.at("paths").back().at("number") == "4998" &&
	      last.at("more") == false && last.at("paths").size() == 2 &&
	      last.at("paths").front().at("number") == "4999", "waypoints continue inside a grid");
	Check(api::ZonePaths(ctx, "1", "8:").status == 400 && api::ZonePaths(ctx, "1", "0:0:1").status == 400 &&
	      api::ZonePaths(ctx, "1", "2147483648:1").status == 400, "invalid waypoint keys");
	sql("INSERT INTO spawn2 SELECT seq+10,'ridge',1,0,0,0,0,1 FROM seq_1_to_5000");
	auto capped = read({{"id","1"}});
	Check(capped.at("more") == true && capped.at("points").size() == 5000, "large zone reports point limit");
	namespace cc = hs::content::changes;
	std::string error;
	Check(cc::LoadColumns(ctx.Content(),error), "load zone catalog");
	for (const char* name : {"zone","doors","traps","zone_points","spawn2"}) {
		const auto* t = cc::FindTable(name);
		const bool writable = std::string_view(name) == "zone" || std::string_view(name) == "spawn2";
		Check(t && t->loaded && t->editable == writable, "zone editor write boundary");
	}
}

void TestEmoteGroups(WorkerContext& ctx)
{
	// Reuse the currency NPCs and the zone map's multi-version spawn points.
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("emote group fixture");
	};
	sql("ALTER TABLE npc_types ADD name VARCHAR(64), ADD emoteid INT UNSIGNED DEFAULT 0");
	sql("CREATE TABLE npc_emotes(id INT PRIMARY KEY,emoteid INT UNSIGNED,event_ INT,type INT,text VARCHAR(514)) ENGINE=InnoDB");
	Check(content::EmoteIds(db).body == json{{"id","1"},{"emoteid","1"}}, "empty emote IDs start at one");
	sql("INSERT INTO npc_emotes VALUES(1234,17,4,0,'Greeting'),(56,1235,7,1,'Spawn')");
	Check(content::EmoteIds(db).body == json{{"id","1235"},{"emoteid","1236"}}, "suggest IDs from all published lines");
	std::string error;
	Check(hs::content::changes::LoadColumns(db,error), "emote catalog loaded");
	content::SearchRequest search;
	search.table = "npc_emotes";
	search.q = "23";
	Check(content::Search(db, search).body.at("items").size() == 2, "emote search matches partial line and group IDs");
	search.filters = {{"event_","4"},{"type","0"}};
	Check(content::Search(db, search).body.at("items").size() == 1, "emote search honors zero delivery filter");
	search.filters = {{"emoteid","23"}};
	Check(content::Search(db, search).body.at("items").empty(), "emote group filter remains exact");
	sql("INSERT INTO npc_types(id,name,emoteid) SELECT seq+10,CONCAT('Actor',seq),17 FROM seq_1_to_26");
	sql("CREATE TABLE spawnentry(npcID INT,spawngroupID INT)");
	sql("INSERT INTO spawn2(id,zone,spawngroupID) VALUES(5050,'RIDGE',55)");
	sql("INSERT INTO spawnentry VALUES(11,55),(11,2),(11,3),(12,99),(1,3),(36,55)");
	const auto first = content::EmoteGroups(db, "17", "");
	Check(first.status == 200 && first.body.at("total") == "26" && first.body.at("more") == true &&
	      first.body.at("rows").size() == 25 && first.body.at("rows").front() ==
	      json{{"id","11"},{"name","Actor1"},{"zones",json::array({"other","ridge"})}} &&
	      first.body.at("rows").at(1).at("zones").empty() && first.body.at("rows").at(2).at("zones").empty(),
	      "emote group includes unspawned NPCs and unique sorted zones across versions");
	const auto last = content::EmoteGroups(db, "17", "25");
	Check(last.body.at("more") == false && last.body.at("rows").size() == 1 &&
	      last.body.at("rows").front().at("id") == "36", "emote group pages count NPCs");
	const auto beyond = content::EmoteGroups(db, "17", "26");
	Check(beyond.body.at("total") == "26" && beyond.body.at("rows").empty() &&
	      content::EmoteGroups(db, "4294967295", "0").body.at("total") == "0", "empty emote pages retain counts");
	for (const auto* value : {"", "0", "01", "-1", "4294967296", "1 OR 1"})
		Check(content::EmoteGroups(db, value, "0").status == 400, "reject invalid emote group");
	Check(content::EmoteGroups(db, "17", "-1").status == 400 &&
	      content::EmoteGroups(db, "17", "4294967296").status == 400, "reject invalid emote group offsets");
	sql("INSERT INTO spawnentry SELECT id,101 FROM npc_types WHERE emoteid=17");
	sql("INSERT INTO spawn2(id,zone,spawngroupID) SELECT seq+6000,CONCAT('area',seq),101 FROM seq_1_to_1001");
	Check(content::EmoteGroups(db, "17", "0").status == 422, "oversized emote pages are never silently truncated");
	sql("UPDATE npc_types SET emoteid=4294967294 WHERE id=1");
	sql("INSERT INTO npc_emotes VALUES(2147483646,17,4,0,'Boundary')");
	const json expected = {{"id","2147483647"},{"emoteid","4294967295"}};
	Check(content::EmoteIds(db).body == expected && content::EmoteIds(db).body == expected,
	      "NPC-only groups count and suggestions do not reserve IDs");
	sql("INSERT INTO npc_emotes VALUES(2147483647,17,4,0,'Last line')");
	Check(content::EmoteIds(db).body == json{{"id",""},{"emoteid","4294967295"}}, "signed emote line exhausted independently");
	sql("UPDATE npc_types SET emoteid=4294967295 WHERE id=1");
	Check(content::EmoteIds(db).body == json{{"id",""},{"emoteid",""}}, "unsigned emote group does not wrap");
}

void TestNpcSearch(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("NPC search fixture");
	};
	sql("ALTER TABLE npc_types ADD level TINYINT UNSIGNED, ADD `class` TINYINT UNSIGNED, ADD race SMALLINT UNSIGNED,"
	    "ADD bodytype INT, ADD hp BIGINT, ADD mindmg INT, ADD maxdmg INT, ADD mana BIGINT, ADD raw_data BLOB,"
	    "ADD size DECIMAL(8,2)");
	sql("INSERT INTO npc_types(id,name,level,`class`,race,bodytype,hp,mindmg,maxdmg,mana) VALUES"
	    "(101,'Guard%_101',75,1,1,1,9007199254740993,13,66,62),"
	    "(102,'Guard101',75,2,128,1,50,3,7,90),(103,'Guard',25,1,2,2,60,2,4,10),"
	    "(104,'Guard',0,0,0,0,1,0,0,0),(105,'Guard',26,1,1,257,2,0,0,0)");
	sql("INSERT INTO npc_types(id,name) SELECT seq+200,CONCAT('Extra',seq) FROM seq_1_to_20");
	sql("UPDATE npc_types SET size=-1.25 WHERE id IN (101,102)");
	std::string error;
	Check(hs::content::changes::LoadColumns(db,error), "NPC search catalog loaded");
	auto search = [&](const json& input) { return content::NpcSearch(db, input); };
	const auto first = search(json::object());
	Check(first.status == 200 && first.body.at("rows").size() == 50 && first.body.at("more") == true &&
	      !first.body.contains("options"), "NPC search defaults to 50 rows and no options");
	const auto lookup = search({{"q","101"},{"options","1"}});
	const auto& rows = lookup.body.at("rows");
	const auto& options = lookup.body.at("options");
	Check(rows.size() == 1 && rows.front().at("id") == "101" && rows.front().at("hp") == "9007199254740993" &&
	      rows.front().at("mana") == "62" && rows.front().at("texture") == "" &&
	      rows.front().at("className") == "Warrior" && rows.front().at("raceName") == "Human" &&
	      rows.front().at("bodytypeName") == "Humanoid", "exact NPC ID, runtime labels and lossless stats");
	Check(options.at("classes").at("1") == "Warrior" && options.at("races").at("1") == "Human" &&
	      options.at("bodytypes").at("1") == "Humanoid" && options.at("classes").contains("0") &&
	      options.at("columns").at("level") == "number" && options.at("columns").at("name") == "text" &&
	      !options.at("columns").contains("raw_data"), "NPC choices and safe columns from server definitions");
	Check(search({{"q","%_"}}).body.at("rows").size() == 1 &&
	      search({{"bodytype","257"}}).body.at("rows").front().at("bodytypeName") == "UNKNOWN BODY TYPE",
	      "literal NPC substring and no body type truncation");
	json filters = {{"q","Guard"},{"classes","1,2"},{"races","128,1"},{"bodytype","1"},{"level","75"},
	                {"levelOp","ge"},{"sort","level"},{"direction","desc"},{"limit","1"}};
	auto page = search(filters);
	Check(page.body.at("more") == true && page.body.at("rows").front().at("id") == "101", "combined NPC filters");
	filters["offset"] = "1";
	page = search(filters);
	Check(page.body.at("more") == false && page.body.at("rows").front().at("id") == "102", "stable NPC sort ties");
	Check(search({{"classes","0"},{"races","0"},{"bodytype","0"}}).body.at("rows").front().at("id") == "104",
	      "explicit zero NPC filters");
	for (const auto& [op,count] : std::map<std::string,size_t>{{"eq",1},{"ne",4},{"lt",1},{"le",2},{"gt",3},{"ge",4}})
		Check(search({{"q","Guard"},{"level","25"},{"levelOp",op}}).body.at("rows").size() == count,
		      "NPC level comparison");
	auto clause = [](std::string field, std::string op, json value) {
		return json{{"field",field},{"op",op},{"value",value}};
	};
	auto advanced = [&](const json& conditions) { return search({{"filters",conditions.dump()}}); };
	const auto sized = clause("size","eq","-1.25");
	const auto joined = advanced(json::array({sized,clause("name","lacks","%_")}));
	Check(joined.status == 200 && joined.body.at("rows").size() == 1 &&
	      joined.body.at("rows").front().at("id") == "102", "NPC signed decimal and literal text filters combine");
	const auto exact = advanced(json::array({clause("name","contains","%_"),clause("hp","gt","9007199254740992")}));
	Check(exact.body.at("rows").size() == 1 && exact.body.at("rows").front().at("id") == "101",
	      "NPC compound filter retains exact large numeric comparison");
	for (const auto& bad : {clause("raw_data","eq","1"),clause("absent","eq","1"),clause("level","contains","1"),
	                        clause("name","ge","Guard"),clause("size","eq",42),clause("size","eq","1.2.3"),
	                        clause("size","eq","-"),clause("size","eq","1e2"),clause("name","contains","")})
		Check(advanced(json::array({bad})).status == 400, "reject invalid NPC advanced column, operator or value");
	Check(advanced(json(std::vector<json>(9,sized))).status == 400 && advanced(sized).status == 400 &&
	      search({{"filters","["}}).status == 400, "reject excessive and malformed NPC conditions");
	for (const auto& [key,value] : std::vector<std::pair<std::string,std::string>>{
	         {"q",std::string(81,'a')},{"q","2147483648"},{"sort","name DESC"},{"direction","down"},{"level","256"},
	         {"levelOp","="},{"bodytype","-1"},{"classes","1,1"},{"classes","256"},{"classes","1,"},{"races","65536"},
	         {"races","1 OR 1"},{"limit","501"},{"limit","0"},{"offset","-1"},{"options","2"},{"unknown","1"}})
		Check(search({{key,value}}).status == 400, "reject malformed NPC search");
	for (const auto& params : std::vector<json>{{{"zone","ridge"}},{{"version","0"}},{{"zone","ridge!"},{"version","0"}},
	                                          {{"zone","ridge"},{"version","-2"}},{{"zone","ridge"},{"version","01"}},
	                                          {{"zone","ridge"},{"version","32768"}},{{"zone","ridge"},{"version","1 OR 1"}}})
		Check(search(params).status == 400, "reject partial or invalid zone and version selectors");
	sql("INSERT INTO npc_types(id,name,level) VALUES(901,'aardvark',10),(902,'Zelda',10),(903,'Zelda',10),"
	    "(904,'Amber',11),(905,'Wildcard',11),(906,'Elsewhere',11)");
	sql("INSERT INTO spawn2(id,zone,version,spawngroupID) VALUES(80001,'cove',0,91),(80002,'cove',0,91),"
	    "(80003,'cove',0,92),(80004,'cove',-1,93),(80005,'shore',0,94)");
	sql("INSERT INTO spawnentry VALUES(901,91),(902,91),(902,92),(903,92),(904,92),(905,93),(906,94)");
	json scoped = {{"zone","cove"},{"version","0"},{"sort","zone_name"},{"limit","2"}};
	const auto scoped_page = search(scoped);
	Check(scoped_page.body.at("total") == 4 && scoped_page.body.at("rows").size() == 2 && scoped_page.body.at("rows").at(0).at("id") == "904" &&
	      scoped_page.body.at("rows").at(1).at("id") == "902" && scoped_page.body.at("more") == true,
	      "zone NPC sort puts uppercase first and uses ID for ties");
	scoped["offset"] = "2";
	const auto next = search(scoped);
	Check(next.body.at("rows").size() == 2 && next.body.at("rows").at(0).at("id") == "903" &&
	      next.body.at("rows").at(1).at("id") == "901" && next.body.at("more") == false,
	      "zone filter excludes wildcard and other zones, deduplicates groups and placements before paging");
	scoped["offset"] = "4";
	Check(search(scoped).body == json{{"total",4},{"rows",json::array()},{"more",false}},
	      "zone NPC total survives an empty page");
	scoped["offset"] = "0";
	scoped["direction"] = "desc";
	scoped["level"] = "10";
	const auto reverse = search(scoped);
	Check(reverse.body.at("total") == 3 && reverse.body.at("rows").at(0).at("id") == "901" &&
	      reverse.body.at("rows").at(1).at("id") == "902",
	      "descending zone grouping with level filter");
	scoped.erase("level");
	scoped["version"] = "-1";
	const auto wildcard = search(scoped);
	Check(wildcard.body.at("rows").size() == 1 && wildcard.body.at("rows").front().at("id") == "905",
	      "explicit wildcard placement selection");
	scoped["version"] = "32767";
	Check(search(scoped).body == json{{"total",0},{"rows",json::array()},{"more",false}},
	      "zone NPC total for no matching placements");
	sql("DELETE FROM spawnentry WHERE npcID BETWEEN 901 AND 906");
	sql("DELETE FROM spawn2 WHERE id BETWEEN 80001 AND 80005");
	sql("DELETE FROM npc_types WHERE id BETWEEN 901 AND 906");
}

void TestNpcLoot(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("NPC loot fixture");
	};
	sql("ALTER TABLE npc_types ADD loottable_id INT UNSIGNED DEFAULT 0");
	sql("UPDATE npc_types SET loottable_id=id WHERE id IN (101,102,103,104)");
	sql("CREATE TABLE loottable(id INT UNSIGNED PRIMARY KEY,name VARCHAR(64),mincash INT,maxcash INT,avgcoin INT,"
	    "done TINYINT,min_expansion TINYINT,max_expansion TINYINT,content_flags VARCHAR(100),content_flags_disabled VARCHAR(100))");
	sql("CREATE TABLE loottable_entries(loottable_id INT UNSIGNED,lootdrop_id INT UNSIGNED,multiplier TINYINT,"
	    "droplimit TINYINT,mindrop TINYINT,probability FLOAT)");
	sql("CREATE TABLE lootdrop(id INT UNSIGNED PRIMARY KEY,name VARCHAR(64),min_expansion TINYINT,max_expansion TINYINT,"
	    "content_flags VARCHAR(100),content_flags_disabled VARCHAR(100))");
	sql("CREATE TABLE lootdrop_entries(lootdrop_id INT UNSIGNED,item_id INT,item_charges INT,equip_item TINYINT,"
	    "chance FLOAT,disabled_chance FLOAT,trivial_min_level INT,trivial_max_level INT,multiplier TINYINT,"
	    "npc_min_level INT,npc_max_level INT,min_expansion TINYINT,max_expansion TINYINT,"
	    "content_flags VARCHAR(100),content_flags_disabled VARCHAR(100))");
	sql("INSERT INTO loottable VALUES(101,'Guard cache',10,200,60,1,-1,3,'winter',NULL),(103,'Empty',0,0,0,1,-1,-1,NULL,NULL)");
	sql("INSERT INTO loottable_entries VALUES(101,5,1,0,0,100),(101,3,2,4,1,12.5),(101,4,1,0,0,50),(102,3,1,0,0,1)");
	sql("INSERT INTO lootdrop VALUES(3,'Armor',1,4,NULL,'summer'),(5,'Empty drop',-1,-1,NULL,NULL)");
	sql("INSERT INTO lootdrop_entries VALUES(3,99999,1,0,0,70,0,0,1,0,0,-1,-1,NULL,NULL),"
	    "(3,101,7,1,2.5,0,3,4,2,5,6,7,8,'winter','summer'),(4,102,1,0,100,0,0,0,1,0,0,-1,-1,NULL,NULL)");
	auto read = [&](const std::string& id) { return content::NpcLoot(db, {{"id",id}}); };
	const auto result = read("101");
	const auto& table = result.body.at("loottable");
	const auto& drops = result.body.at("drops");
	Check(result.status == 200 && result.body.at("name") == "Guard%_101" && result.body.at("loottable_id") == "101" &&
	      table.at("name") == "Guard cache" && table.at("maxcash") == "200" && table.at("content_flags_disabled").is_null() &&
	      drops.size() == 3 && drops.at(0).at("entry") == json{{"loottable_id","101"},{"lootdrop_id","3"},{"multiplier","2"},
	      {"droplimit","4"},{"mindrop","1"},{"probability","12.5"}} && drops.at(0).at("lootdrop").at("name") == "Armor",
	      "NPC loot retains cash, flags, link probabilities and drop limits");
	const auto& items = drops.front().at("items");
	const auto& entry = items.front().at("entry");
	Check(items.size() == 2 && items.front().at("name") == "Test%_1" && items.front().at("icon") == "42" &&
	      entry.at("item_charges") == "7" && entry.at("equip_item") == "1" && entry.at("chance") == "2.5" &&
	      entry.at("npc_min_level") == "5" && entry.at("trivial_max_level") == "4" && entry.at("max_expansion") == "8" &&
	      entry.at("content_flags_disabled") == "summer" && items.back().at("name").is_null() &&
	      items.back().at("icon").is_null() && items.back().at("entry").at("disabled_chance") == "70",
	      "NPC loot item metadata, level and expansion conditions, missing item");
	Check(drops.at(1).at("lootdrop").is_null() && drops.at(1).at("items").size() == 1 &&
	      drops.back().at("items").empty() && read("102").body.at("loottable").is_null() &&
	      read("102").body.at("drops").size() == 1 && read("103").body.at("drops").empty() &&
	      read("105").body.at("loottable_id") == "0" && read("105").body.at("loottable").is_null(),
	      "NPC loot keeps broken links distinct from empty and unassigned tables");
	Check(read("999999").status == 404 && read("0").status == 400 && read("01").status == 400 &&
	      read("2147483648").status == 400 && content::NpcLoot(db, {{"id",1}}).status == 400 &&
	      content::NpcLoot(db, {{"id","1"},{"limit","1"}}).status == 400, "NPC loot ID and parameter checks");
	sql("INSERT INTO loottable_entries SELECT 104,seq+100,1,0,0,100 FROM seq_1_to_257");
	Check(read("104").status == 422, "oversized link set rejected");
	sql("INSERT INTO loottable_entries VALUES(103,9,1,0,0,50),(103,9,2,0,0,100)");
	sql("INSERT INTO lootdrop_entries(lootdrop_id,item_id) SELECT 9,seq FROM seq_1_to_2501");
	Check(read("103").status == 422 && read("101").status == 200,
	      "repeated loot links count toward item cap and release read transaction");
}

void TestNpcChoices(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("NPC assignment fixture");
	};
	auto choices = [&](const std::string& field, const std::string& q = "") {
		return content::NpcChoices(db, {{"field",field},{"q",q}});
	};
	Check(choices("npc_spells_effects_id").status == 503, "missing effect tables cannot fall back to spell lists");
	sql("CREATE TABLE npc_spells_effects(id INT UNSIGNED PRIMARY KEY,name VARCHAR(64),parent_list INT UNSIGNED)");
	sql("CREATE TABLE npc_spells_effects_entries(id INT UNSIGNED PRIMARY KEY,npc_spells_effects_id INT,spell_effect_id INT)");
	sql("INSERT INTO npc_spells_effects VALUES(30,'Thorns',0),(31,'Empty',30)");
	sql("INSERT INTO npc_spells_effects_entries VALUES(1,30,37)");
	sql("CREATE TABLE npc_faction(id INT PRIMARY KEY,name VARCHAR(64))");
	sql("CREATE TABLE npc_faction_entries(npc_faction_id INT,faction_id INT)");
	sql("INSERT INTO npc_faction VALUES(1,'Guards')");
	sql("INSERT INTO npc_faction_entries VALUES(1,2),(1,3)");
	sql("ALTER TABLE npc_types ADD merchant_id INT UNSIGNED DEFAULT 0");
	sql("UPDATE npc_types SET merchant_id=8 WHERE id IN (101,103)");
	sql("CREATE TABLE merchantlist(merchantid INT,slot INT,item INT)");
	sql("INSERT INTO merchantlist VALUES(8,1,101),(8,2,102),(8,3,99999),(9,1,103),(0,1,101)");
	sql("INSERT INTO alternate_currency VALUES(41,104),(42,99999)");
	auto item = [&](const std::string& field, const std::string& q) {
		const auto answer = choices(field,q);
		Check(answer.status == 200 && answer.body.at("total") == 1 && answer.body.at("items").size() == 1,
		      "one matching NPC assignment");
		return answer.body.at("items").front();
	};
	Check(item("npc_spells_id","30") == json{{"id","30"},{"name","Ward%_A"},{"count","2"}} &&
	      item("npc_spells_effects_id","30") == json{{"id","30"},{"name","Thorns"},{"count","1"}} &&
	      item("npc_spells_effects_id","Empty").at("count") == "0",
	      "effect and spell lists use separate definitions and direct entry counts");
	Check(item("npc_faction_id","Guard").at("count") == "2" && item("loottable_id","101").at("count") == "3" &&
	      item("loottable_id","Empty").at("count") == "2", "faction and loot assignments count linked entries");
	Check(item("merchant_id","%_101") == json{{"id","8"},{"name","Guard%_101"},{"count","3"}} &&
	      item("merchant_id","Test%_2").at("count") == "3" && item("merchant_id","Test%_3").at("id") == "9" &&
	      choices("merchant_id","101").body.at("total") == 0 && choices("merchant_id").body.at("total") == 2,
	      "shared merchants search any NPC or item without multiplying or filtering slots");
	Check(item("alt_currency_id","Test%_4") == json{{"id","41"},{"name","Test%_4"},{"count","1"}} &&
	      item("alt_currency_id","42") == json{{"id","42"},{"name","Unknown #99999"},{"count","0"}},
	      "currency choices resolve item labels and preserve broken references");
	const auto page = content::NpcChoices(db, {{"field","npc_spells_id"},{"limit","1"},{"offset","1"}});
	Check(page.body.at("total") == 26 && page.body.at("items").size() == 1 && page.body.at("items").front().at("id") == "40" &&
	      content::NpcChoices(db, {{"field","npc_spells_id"},{"offset","26"}}).body == json{{"total",26},{"items",json::array()}},
	      "NPC choice total and ordering beyond last page");
	for (const auto& input : std::vector<json>{{{"field","npc_types"}},{{"field","loottable_id"},{"limit","101"}},
	                                       {{"field","merchant_id"},{"q",std::string(81,'x')}},{{"field","merchant_id"},{"q","4294967296"}},
	                                       {{"field","merchant_id"},{"offset","-1"}},{{"field","merchant_id"},{"extra","id"}},
	                                       {{"field",1}},{{"q","1"}}})
		Check(content::NpcChoices(db,input).status == 400, "NPC choices reject invalid fields, query and pagination");
}

void TestNpcSpellLists(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("NPC spells fixture");
	};
	sql("CREATE TABLE npc_spells(id INT UNSIGNED PRIMARY KEY,name VARCHAR(64),parent_list INT UNSIGNED)");
	sql("INSERT INTO npc_spells VALUES(30,'Ward%_A',40),(40,'Ward30',0)");
	sql("INSERT INTO npc_spells SELECT seq+100,CONCAT('Book',seq),0 FROM seq_1_to_24");
	sql("CREATE TABLE npc_spells_entries(id INT UNSIGNED PRIMARY KEY,npc_spells_id INT,spellid INT,type INT UNSIGNED,"
	    "minlevel INT,maxlevel INT,priority INT,manacost INT,recast_delay INT,resist_adjust INT,min_hp INT,max_hp INT)");
	sql("INSERT INTO npc_spells_entries VALUES(1,30,37,1,2,50,5,-1,60,-10,20,90),"
	    "(2,30,38,2,3,60,1,5,8,1,1,50),(3,40,37,1,2,10,0,5,6,7,0,0)");
	sql("INSERT INTO spells_new(id,name) VALUES(37,'Ward Fixture')");
	sql("ALTER TABLE npc_types ADD npc_spells_id INT UNSIGNED DEFAULT 0");
	sql("UPDATE npc_types SET npc_spells_id=30 WHERE id IN (101,102,103)");
	sql("INSERT INTO spawnentry VALUES(101,55),(101,2),(101,3),(102,99)");
	std::string error;
	Check(hs::content::changes::LoadColumns(db,error), "NPC spell catalog loaded");
	auto lists = [&](json input) { return content::NpcSpellLists(db,input); };
	auto users = [&](json input) { return content::NpcSpellUsers(db,input); };
	auto page = lists(json::object());
	Check(page.status == 200 && page.body.at("total") == 26 && page.body.at("items").size() == 25 &&
	      page.body.at("items").front() == json{{"id","30"},{"name","Ward%_A"},{"parent_list","40"},
	      {"spell_count","2"},{"npc_count","3"}}, "NPC spells count entries and NPCs independently");
	page = lists({{"offset","25"}});
	Check(page.body.at("total") == 26 && page.body.at("items").size() == 1 &&
	      page.body.at("items").front().at("spell_count") == "0" && page.body.at("items").front().at("npc_count") == "0",
	      "NPC spells include empty lists on later pages");
	Check(lists({{"q","30"}}).body.at("total") == 1 && lists({{"q","%_"}}).body.at("total") == 1 &&
	      lists({{"q","Ward"},{"offset","2"}}).body == json{{"total",2},{"items",json::array()}},
	      "NPC spells numeric, literal text and beyond-page search");
	const auto assigned = users({{"id","30"},{"limit","2"}});
	Check(assigned.status == 200 && assigned.body.at("total") == 3 && assigned.body.at("items").size() == 2 &&
	      assigned.body.at("items").front() == json{{"id","101"},{"name","Guard%_101"},{"level","75"},
	      {"zones",json::array({"other","ridge"})}} && assigned.body.at("items").back().at("zones").empty(),
	      "NPC spell users include NPC level and deduplicated spawn zones");
	Check(users({{"id","30"},{"offset","2"}}).body.at("items").front().at("id") == "103" &&
	      users({{"id","30"},{"offset","3"}}).body == json{{"total",3},{"items",json::array()}} &&
	      users({{"id","40"}}).body.at("total") == 0, "unspawned NPCs included without inheriting users");
	Check(lists({{"q",std::string(81,'x')}}).status == 400 && lists({{"q","4294967296"}}).status == 400 &&
	      lists({{"offset","-1"}}).status == 400 && users({{"id","0"}}).status == 400 &&
	      users({{"id","30"},{"limit","101"}}).status == 400 && users({{"id","30"},{"limit","0"}}).status == 400 &&
	      users({{"id","x"}}).status == 400, "invalid NPC spell queries rejected");
	auto entries = content::Search(db, {.table="npc_spells_entries", .filters={{"npc_spells_id","30"}}});
	const auto& items = entries.body.at("items");
	const auto& first = items.front();
	Check(items.size() == 2 && first.at("key").at("id") == "1" && first.at("npc_spells_id") == "30" &&
	      first.at("spellid") == "37" && first.at("spell_name") == "Ward Fixture" && first.at("type") == "1" &&
	      first.at("minlevel") == "2" && first.at("maxlevel") == "50" && first.at("priority") == "5" &&
	      first.at("manacost") == "-1" && first.at("recast_delay") == "60" && first.at("resist_adjust") == "-10" &&
	      first.at("min_hp") == "20" && first.at("max_hp") == "90" && !items.back().contains("spell_name"),
	      "NPC spell list content search scopes entries and preserves unknown spell IDs");
}

void TestAuraDirectory(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("aura directory fixture");
	};
	if (ctx.content_own) {
		std::string extras = "ALTER TABLE spells_new ADD new_icon INT, ADD player_1 VARCHAR(4)";
		for (int i = 1; i <= 12; ++i) extras += ", ADD effectid" + std::to_string(i) + " INT";
		sql(extras);
	}
	sql("CREATE TABLE auras(type INT PRIMARY KEY,name VARCHAR(64),npc_type INT,spell_id INT,distance INT,"
	    "aura_type INT,spawn_type INT,movement INT,duration INT,icon INT,cast_time INT)");
	auto read = [&] { return content::AuraDirectory(db,json::object()); };
	Check(read().body.at("rows").empty() && content::AuraDirectory(db,{{"q","x"}}).status == 400,
	      "aura directory empty and unknown filters");
	sql("INSERT INTO spells_new(id,name,player_1,new_icon,effectid12) VALUES"
	    "(92001,'Create','x',10,351),(92002,'Trigger','x',18,0)");
	sql("INSERT INTO auras VALUES(92001,'Visible',11,92002,45,0,1,1,10,-1,0),"
	    "(92003,'Missing',999999,92001,60,1,2,0,5400,-1,-1)");
	auto result = read();
	Check(result.ok() && result.body.at("rows").size()==2, "aura directory includes unresolved definitions");
	const auto& rows = result.body.at("rows");
	Check(rows.front().at("casting_name")=="Create" && rows.front().at("spell_name")=="Trigger" &&
	      rows.front().at("new_icon")=="18" && rows.front().at("cast_persistent")=="1" &&
	      rows.front().at("effect_persistent")=="0", "aura triggers, effective icon and last spell effect");
	Check(rows.back().at("casting_name").is_null() && rows.back().at("npc_name").is_null() &&
	      rows.back().at("effect_persistent")=="1", "missing aura references and recursive trigger warning");
	sql("INSERT INTO auras(type) SELECT seq FROM seq_1_to_4999");
	Check(read().status==422, "reject oversized aura directory without truncation");
}

void TestBotSpellLists(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	const auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("bot spells fixture");
	};
	const auto lists = [&] { return content::BotSpellLists(db,json::object()); };
	Check(content::BotSpellLists(db,{{"skill","2"}}).status == 400, "bot list directory rejects parameters");
	sql("CREATE TABLE bot_spells_entries(id INT UNSIGNED PRIMARY KEY,npc_spells_id INT,spell_id INT,"
	    "type INT UNSIGNED,minlevel TINYINT UNSIGNED,maxlevel TINYINT UNSIGNED,manacost SMALLINT,"
	    "recast_delay INT,priority SMALLINT,resist_adjust INT,min_hp SMALLINT,max_hp SMALLINT,"
	    "bucket_name VARCHAR(64),bucket_value VARCHAR(64),bucket_comparison TINYINT UNSIGNED)");
	Check(lists().body == json{{"items",json::array()},{"nextId","1"}},
	      "custom lists alone do not create class headers");
	sql("INSERT INTO npc_spells VALUES(3000,'Parent',0),(3002,'Cleric',3000),(3016,'Berserker',0),"
	    "(3017,'Sibling',0),(3001,'Warrior',0)");
	sql("INSERT INTO bot_spells_entries VALUES(2,3002,37,1,1,10,-1,-1,3,-5,10,85,'gate','on',0),"
	    "(3,3002,999999,1,1,10,12,8,4,0,0,0,NULL,NULL,0),(90,3000,37,1,1,80,5,1,1,0,0,0,NULL,NULL,0)");
	const auto page = lists();
	Check(page.ok() && page.body.at("nextId") == "91" && page.body.at("items").size() == 3 &&
	      page.body.at("items").front().at("id") == "3001" && page.body.at("items").back().at("id") == "3016" &&
	      page.body.at("items").back().at("spell_count") == "0" &&
	      page.body.at("items").at(1) == json{{"id","3002"},{"name","Cleric"},{"parent_list","3000"},{"spell_count","2"}},
	      "class range, direct counts including unresolved spells and global next entry ID");
	if (ctx.content_own) sql("ALTER TABLE spells_new ADD mana INT, ADD recast_time INT");
	sql("UPDATE spells_new SET mana=43,recast_time=1200 WHERE id=37");
	std::string error;
	Check(hs::content::changes::LoadColumns(db,error),"bot spell catalog");
	const auto entries = content::Search(db, {.table="bot_spells_entries",.filters={{"npc_spells_id","3002"}}});
	const auto& items = entries.body.at("items");
	const auto& entry = items.front();
	Check(items.size() == 2 && entry.at("label") == "37" && entry.at("spell_name") == "Ward Fixture" &&
	      entry.at("spell_mana") == "43" && entry.at("spell_recast") == "1200" &&
	      entry.at("manacost") == "-1" && entry.at("recast_delay") == "-1" && entry.at("resist_adjust") == "-5" &&
	      entry.at("min_hp") == "10" && entry.at("max_hp") == "85" && entry.at("bucket_name") == "gate" &&
	      entry.at("bucket_value") == "on" && entry.at("bucket_comparison") == "0" &&
	      items.back().at("bucket_name").is_null() && !items.back().contains("spell_mana") &&
	      !items.back().contains("spell_recast") && !items.back().contains("spell_name"),
	      "bot preview preserves nullable conditions and spell defaults alongside overrides");
	Check(content::Search(db, {.table="bot_spells_entries",.q="1200"}).body.at("items").empty() &&
	      content::Search(db, {.table="bot_spells_entries",.q="Ward"}).body.at("items").size() == 2,
	      "search uses spell names without matching recast or mana");
	sql("UPDATE bot_spells_entries SET id=4294967295 WHERE id=90");
	Check(lists().body.at("nextId") == "", "bot entry ID exhaustion does not wrap");
}

void TestSpawnBrowser(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("spawn browser fixture");
	};
	sql("CREATE TABLE spawngroup(id INT PRIMARY KEY,name VARCHAR(64),spawn_limit INT)");
	sql("INSERT INTO spawngroup VALUES(1,'Many',1),(2,'Second',0),(3,'Third',1),(55,'Shared',NULL),(99,'Empty',0)");
	sql("ALTER TABLE spawnentry ADD PRIMARY KEY(spawngroupID,npcID), ADD chance SMALLINT DEFAULT 100,"
	    "ADD content_flags VARCHAR(32)");
	sql("INSERT INTO spawnentry(npcID,spawngroupID,chance) VALUES(9999,55,10)");
	sql("UPDATE spawnentry SET chance=25 WHERE npcID=101 AND spawngroupID=55");
	auto npcs = [&](json input) { return content::SpawnNpcs(db,input); };
	auto groups = [&](json input) { return content::SpawnGroups(db,input); };
	auto page = npcs({{"q","%_"},{"zones","other,empty"}});
	Check(page.status == 200 && page.body.at("total") == 1 && page.body.at("items").front() ==
	      json{{"id","101"},{"name","Guard%_101"},{"level","75"},{"class","1"},{"race","1"},
	           {"groups",json::array({"2","3","55"})},{"zones",json::array({"other","ridge"})}},
	      "spawn search matches literal names, OR zones and all shared assignments");
	Check(npcs({{"q","102"}}).body.at("total") == 0 && npcs({{"q","103"}}).body.at("total") == 0 &&
	      npcs({{"q","102"},{"spawned","0"}}).body.at("items").front().at("groups") == json::array({"99"}) &&
	      npcs({{"q","103"},{"spawned","0"}}).body.at("items").front().at("groups").empty(),
	      "spawn search distinguishes unplaced groups from unassigned NPCs");
	Check(npcs({{"q","Guard"},{"spawned","0"},{"zones","ridge"}}).body.at("total") == 1 &&
	      npcs({{"q","Guard"},{"spawned","0"},{"offset","5"}}).body == json{{"total",5},{"items",json::array()}} &&
	      npcs({{"q","Guard"},{"spawned","0"},{"limit","1"},{"offset","1"}}).body.at("items").front().at("id") == "102",
	      "spawn search filters and pages NPCs before joining placements");
	auto detail = groups({{"npc","101"}});
	const auto& items = detail.body.at("items");
	Check(items.size() == 3 && items.front().at("group").at("id") == "2" &&
	      items.at(1).at("points").front().at("version") == "1" && items.back().at("points").size() == 2 &&
	      items.back().at("points").front().at("version") == "-1" && items.back().at("group").at("spawn_limit").is_null(),
	      "spawn group details preserve zone versions, wildcard placements and null columns");
	const auto& entries = items.back().at("entries");
	Check(entries.size() == 4 && entries.at(2).at("name") == "Guard%_101" &&
	      entries.at(2).at("row").at("chance") == "25" && entries.at(2).at("row").at("npcID") == "101" &&
	      entries.at(2).at("row").at("spawngroupID") == "55" && entries.back().at("name").is_null() &&
	      groups({{"group","55"}}).body.at("items").front() == items.back(),
	      "spawn group lookup preserves sibling keys and dangling NPC references");
	Check(groups({{"group","99"}}).body.at("items").front().at("points").empty() &&
	      groups({{"npc","103"}}).body.at("items").empty() && groups({{"group","404"}}).body.at("items").empty(),
	      "empty spawn assignments and absent group");
	for (const auto& params : std::vector<json>{{{"zones","ridge,"}},{{"zones","ridge,ridge"}},{{"zones","ridge!"}},
	                                          {{"spawned","true"}},{{"limit","101"}},{{"offset","-1"}},{{"q",std::string(81,'x')}}})
		Check(npcs(params).status == 400, "reject invalid spawn search parameters");
	Check(groups({{"group","1"},{"npc","2"}}).status == 400 && groups({{"group","0"}}).status == 400 &&
	      groups({{"npc","01"}}).status == 400 && groups({{"group","2147483648"}}).status == 400,
	      "spawn detail requires one canonical positive ID");
	sql("INSERT INTO spawn2(id,zone,spawngroupID) VALUES(9000,'ridge',1)");
	Check(groups({{"group","1"}}).status == 422 && groups({{"group","55"}}).status == 200,
	      "oversized spawn group fails without truncation and releases the read transaction");
}

void TestSpawnStatus(WorkerContext& ctx)
{
	auto sql = [&](const std::string& statement) {
		if (!ctx.db.QueryDatabase(statement).Success()) throw std::runtime_error("spawn status fixture");
	};
	const auto table = std::string(hs::db::Split() ? "fixture_runtime." : "") + "spawn2_disabled";
	sql("CREATE TABLE " + table + "(id BIGINT AUTO_INCREMENT PRIMARY KEY,spawn2_id INT,instance_id INT DEFAULT 0,"
	    "disabled SMALLINT DEFAULT 0, UNIQUE KEY spawn2_id(spawn2_id,instance_id)) ENGINE=InnoDB AUTO_INCREMENT=4294967300");
	auto read = [&](std::string instance = "0", std::string point = "1") {
		auto response = api::SpawnStatus(ctx, {{"point",point},{"instance",instance}}, {});
		if (response.status != 200) throw std::runtime_error("spawn status read");
		return json::parse(response.body);
	};
	auto save = [&](const json& before, std::string action) {
		return api::SpawnStatus(ctx, {{"before",before},{"action",action},{"reason","  fixture  "}}, {}).status;
	};
	const auto initial = read();
	Check(initial == json{{"point","1"},{"instance","0"},{"zone","ridge"},{"group","55"},{"version","-1"},
	                      {"enabled",true},{"base",nullptr},{"override",nullptr}} &&
	      api::SpawnStatus(ctx, {{"point","999999"}}, {}).status == 404, "spawn default and missing point");
	if (ctx.content_own) {
		Check(save(initial, "disable") == 503, "separate content requires a lockable player compatibility view");
		sql("CREATE TABLE spawn2 AS SELECT * FROM fixture_content.spawn2 WHERE id=1");
		Check(save(initial, "disable") == 503, "matching player shadow does not authorize a write");
		sql("RENAME TABLE spawn2 TO shadow_spawn2");
		sql("CREATE ALGORITHM=MERGE SQL SECURITY INVOKER VIEW spawn2 AS SELECT * FROM fixture_content.spawn2");
	}
	// TestAudit installed the rejecting trigger in the disposable Logs schema.
	Check(save(initial, "disable") == 503 && read() == initial, "failed audit rolls back runtime spawn override");
	sql(std::string("DROP TRIGGER ") + (hs::db::Split() ? "fixture_logs." : "") + "reject_audit");
	const auto inherited = read("65535");
	Check(save(initial, "reset") == 409 && save(initial, "disable") == 200 &&
	      save(initial, "disable") == 409, "base override avoids no-op and replay");
	const auto base = read();
	Check(!base.at("enabled").get<bool>() && base.at("base") == base.at("override") &&
	      base.at("base").at("disabled") == true && base.at("base").at("id").get<std::string>().size() > 9 &&
	      save(inherited,"enable") == 409, "instance zero and stale inheritance, BIGINT id retained");
	const auto specific = read("65535");
	Check(specific.at("base") == base.at("base") && specific.at("override").is_null() && specific.at("enabled") == false &&
	      save(specific, "disable") == 200 && save(specific, "enable") == 409,
	      "pin an inherited value and reject stale instance");
	const auto pinned = read("65535");
	Check(save(pinned, "disable") == 409 && save(pinned, "enable") == 200 &&
	      read("65535").at("enabled") == true && read("65535").at("override").at("id") == pinned.at("override").at("id") &&
	      read() == base && read("1").at("enabled") == false && read("65535","2").at("override").is_null(),
	      "instance wins over base without changing other instances or points");
	const auto active = read("65535");
	Check(save(base, "reset") == 200 && read() == initial && save(active, "reset") == 409 &&
	      read("65535").at("override") == active.at("override") && save(read("65535"), "reset") == 200 &&
	      read("65535") == inherited, "reset only exact override and check even masked base changes");
	sql("UPDATE spawn2 SET spawngroupID=1 WHERE id=1");
	Check(save(initial, "disable") == 409, "spawn identity changed since selection");
	auto audit = ctx.db.QueryDatabase("SELECT id FROM hs_audit_log WHERE action LIKE 'spawn_status.%' AND "
		"target_type='spawn2_disabled' AND target_key IN ('1:0','1:65535') AND message='fixture' AND "
		"`before` IS NOT NULL AND `after` IS NOT NULL");
	Check(audit.Success() && audit.RowCount() == 5, "each successful change audited once");
	sql("ALTER TABLE " + table + " DROP INDEX spawn2_id");
	Check(save(read(), "disable") == 503, "reject missing unique point and instance key");
	sql("ALTER TABLE " + table + " ADD UNIQUE KEY spawn2_id(spawn2_id,instance_id), ENGINE=MyISAM");
	Check(save(read(), "disable") == 503 && read().at("enabled") == true, "reject non-transactional override table");
}

void TestMerchants(WorkerContext& ctx)
{
	namespace cc = hs::content::changes;
	namespace cs = hs::control::changesets;
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("merchant fixture");
	};
	sql("ALTER TABLE merchantlist MODIFY slot INT UNSIGNED, ADD PRIMARY KEY(merchantid,slot), ADD UNIQUE KEY by_item(merchantid,item),"
	    "ADD faction_required INT DEFAULT -100, ADD level_required INT DEFAULT 0, ADD min_status INT DEFAULT 0,"
	    "ADD max_status INT DEFAULT 255, ADD alt_currency_cost INT DEFAULT 0, ADD classes_required INT DEFAULT 65535,"
	    "ADD probability INT DEFAULT 100, ADD bucket_name VARCHAR(32), ADD bucket_value VARCHAR(32), ADD bucket_comparison INT DEFAULT 0,"
	    "ADD min_expansion INT DEFAULT -1, ADD max_expansion INT DEFAULT -1, ADD content_flags VARCHAR(32), ADD content_flags_disabled VARCHAR(32)");
	sql("UPDATE merchantlist SET level_required=127,min_status=1,probability=75,bucket_name='show',bucket_value='1' "
	    "WHERE merchantid=8 AND slot=1");
	sql("INSERT INTO merchantlist(merchantid,slot,item) VALUES(9,0,101),(9,500,102)");
	sql("ALTER TABLE items ADD price INT, ADD stacksize INT");
	sql("UPDATE items SET price=12345,stacksize=20 WHERE id=101");
	sql("UPDATE npc_types SET merchant_id=37 WHERE id=104");
	std::string error;
	Check(cc::LoadColumns(db,error) && cc::EnsureTables(db,error), "merchant change set tables");
	const auto* descriptor = cc::FindTable("merchantlist");
	Check(descriptor && descriptor->loaded && descriptor->check_row &&
	      descriptor->key == std::vector<std::string>{"merchantid","slot"}, "merchant composite slot key");
	for (const auto& [column,value] : std::vector<std::pair<std::string,std::string>>{
	        {"merchantid","0"},{"merchantid","2147483648"},{"slot","0"},{"slot","501"},{"item","-1"}}) {
		cc::RowValues row{{"merchantid","8"},{"slot","1"},{"item","101"}};
		row[column] = value;
		std::vector<std::string> errors, warnings;
		descriptor->check_row(row,errors,warnings);
		Check(!errors.empty(), "reject invalid merchant, slot and item identifiers");
	}
	auto lists = [&](const json& params) { return content::Merchants(db,params); };
	auto detail = [&](const std::string& id) { return content::Merchant(db,{{"id",id}}); };
	const auto page = lists({{"limit","1"}});
	Check(page.ok() && page.body.at("total") == 2 && page.body.at("nextId") == "38" &&
	      page.body.at("items").size() == 1 && page.body.at("items").front().at("id") == "8" &&
	      page.body.at("items").front().at("count") == "3", "positive lists counted without shared NPC or slot duplication");
	const auto& npcs = page.body.at("items").front().at("npcs");
	Check(npcs.size() == 2 && npcs.front().at("zones") == json::array({"other","ridge"}) &&
	      npcs.back().at("zones").empty() && lists({{"offset","1"}}).body.at("items").front().at("npcs").empty() &&
	      lists({{"offset","2"}}).body == json{{"total",2},{"nextId","38"},{"items",json::array()}},
	      "all merchant assignments including unspawned NPCs, unused lists and empty pages");
	Check(lists({{"q","%_101"},{"item","Test%_2"}}).body.at("total") == 1 &&
	      lists({{"q","9"},{"item","101"}}).body.at("total") == 1 && lists({{"item","99999"}}).body.at("total") == 1 &&
	      lists({{"zone","other"},{"version","-1"}}).body.at("total") == 1 &&
	      lists({{"zone","other"},{"version","0"}}).body.at("total") == 0 &&
	      lists({{"zone","other"},{"version","1"}}).body.at("total") == 1,
	      "literal names, exact IDs, missing items, zone and version semantics");
	const auto merchant = detail("8");
	const auto& rows = merchant.body.at("items");
	Check(merchant.body.at("npcs") == npcs && merchant.body.at("nextSlot") == "4" && rows.size() == 3 &&
	      rows.front().at("readOnly") == false && rows.front().at("row").at("level_required") == "127" &&
	      rows.front().at("row").at("bucket_name") == "show" && rows.front().at("price") == "12345" &&
	      rows.front().at("name") == "Test%_1" && rows.front().at("stacksize") == "20" &&
	      rows.front().at("icon") == "42" && rows.back().at("readOnly") == true &&
	      rows.back().at("name").is_null() && rows.back().at("price").is_null(),
	      "merchant entries preserve restrictions, item metadata and broken references");
	Check(content::Row(db,"merchantlist",{{"merchantid","8"},{"slot","3"}}).body.at("editable") == false &&
	      content::Row(db,"merchantlist",{{"merchantid","8"},{"slot","1"}}).body.at("editable") == true,
	      "generic row editor cannot change orphaned inventory");
	const auto legacy = detail("9");
	Check(legacy.body.at("items").front().at("readOnly") == true && legacy.body.at("nextSlot") == "" &&
	      detail("37").status == 404 && detail("0").status == 400 && detail("01").status == 400 &&
	      detail("2147483648").status == 400 && content::Merchant(db,{{"id","8"},{"slot","1"}}).status == 400,
	      "legacy slot zero visible, no suggested overflow, strict merchant lookup");
	for (const auto& bad : std::vector<json>{{{"q",std::string(81,'a')}},{{"item","2147483648"}},{{"zone","ridge"}},
	                                       {{"version","0"}},{{"zone","a!"},{"version","0"}},{{"zone","a"},{"version","-2"}},
	                                       {{"limit","101"}},{{"offset","-1"}},{{"unknown","1"}}})
		Check(lists(bad).status == 400, "invalid merchant query");
	cs::Actor actor;
	actor.id = actor.who.id = 1;
	actor.name = "fixture";
	actor.role = "admin";
	actor.who.edit = actor.who.publish = true;
	const auto draft = cs::Create(db,actor,"Merchant test","");
	Check(draft.ok(), "open merchant draft");
	const auto id = draft.body.at("id").get<uint64_t>();
	cs::PutRequest req;
	req.table = "merchantlist";
	req.key = {{"merchantid","9"},{"slot","0"}};
	req.op = cc::Op::Delete;
	Check(cs::PutRow(db,id,actor,req).status == 422, "cannot delete a legacy slot that cannot be restored");
	req.partial = true;
	req.op = cc::Op::Update;
	req.row = {{"item","102"}};
	Check(cs::PutRow(db,id,actor,req).status == 422, "cannot edit a legacy slot that cannot be restored");
	req.key = {{"merchantid","8"},{"slot","3"}};
	req.row = {{"item","104"}};
	Check(cs::PutRow(db,id,actor,req).status == 422, "cannot replace an orphaned merchant item");
	req.op = cc::Op::Delete;
	req.row.clear();
	Check(cs::PutRow(db,id,actor,req).status == 422, "cannot delete an orphaned merchant item");
	req.op = cc::Op::Update;
	req.key = {{"merchantid","8"},{"slot","1"}};
	for (const auto& [column,value] : std::vector<std::pair<std::string,std::string>>{
	        {"item","0"},{"level_required","128"},{"max_status","0"},{"min_status","256"},{"probability","101"},
	        {"bucket_comparison","10"},{"bucket_value",""},{"min_expansion","128"},{"alt_currency_cost","65536"},
	        {"faction_required","32768"}}) {
		req.row = {{column,value}};
		Check(cs::PutRow(db,id,actor,req).status == 422, "reject runtime-invalid merchant restriction");
	}
	req.row = {{"min_expansion","3"},{"max_expansion","2"}};
	Check(cs::PutRow(db,id,actor,req).status == 422, "merchant expansion ordering");
	req.row = {{"item","102"}};
	Check(cs::PutRow(db,id,actor,req).ok(), "stage first half of merchant swap");
	req.key["slot"] = "2";
	req.row = {{"item","101"}};
	Check(cs::PutRow(db,id,actor,req).ok() && cs::Show(db,id).body.at("rows").size() == 2 &&
	      detail("8").body == merchant.body, "stage second half without writing the published inventory");
	sql("UPDATE items SET id=999998 WHERE id=101");
	const auto stale = cs::Publish(db,id,actor,{.validate_only=true});
	Check(stale.status == 422 && stale.message == "This legacy merchant slot cannot be safely restored.",
	      "locked publication rechecks an item removed after drafting");
	sql("UPDATE items SET id=101 WHERE id=999998");
	Check(detail("8").body == merchant.body, "orphaned swap left published slots unchanged");
	sql("INSERT INTO merchantlist(merchantid,slot,item) SELECT 50,seq,seq FROM seq_1_to_5001");
	Check(detail("50").status == 422 && detail("8").ok(), "oversized merchant detail releases the read transaction");
}

void TestFactions(WorkerContext& ctx)
{
	namespace cc = hs::content::changes;
	namespace cs = hs::control::changesets;
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("faction fixture");
	};
	Check(ctx.db.QueryDatabase("CREATE TABLE faction_values(char_id INT,faction_id INT,current_value INT,temp INT,"
	                           "PRIMARY KEY(char_id,faction_id)) ENGINE=InnoDB").Success(),"player standing fixture");
	sql("CREATE TABLE faction_list(id INT PRIMARY KEY,name VARCHAR(64),base SMALLINT)");
	sql("CREATE TABLE faction_list_mod(id INT UNSIGNED PRIMARY KEY,faction_id INT UNSIGNED,mod_name VARCHAR(16),"
	    "`mod` SMALLINT,UNIQUE KEY modifier(faction_id,mod_name))");
	sql("CREATE TABLE faction_base_data(client_faction_id SMALLINT PRIMARY KEY,`min` SMALLINT,`max` SMALLINT,"
	    "unk_hero1 SMALLINT,unk_hero2 SMALLINT,unk_hero3 SMALLINT)");
	std::string association = "CREATE TABLE faction_association(id INT PRIMARY KEY";
	for (int i = 1; i <= 10; ++i) association += fmt::format(",id_{} INT DEFAULT 0,mod_{} FLOAT DEFAULT 0",i,i);
	sql(association + ")");
	sql("ALTER TABLE npc_faction ADD primaryfaction INT DEFAULT 0,ADD ignore_primary_assist TINYINT DEFAULT 0");
	sql("ALTER TABLE npc_faction_entries ADD PRIMARY KEY(npc_faction_id,faction_id),ADD value INT DEFAULT 0,"
	    "ADD npc_value TINYINT DEFAULT 0,ADD temp TINYINT DEFAULT 0");
	sql("ALTER TABLE items ADD factionmod1 INT DEFAULT 0,ADD factionmod2 INT DEFAULT 0,"
	    "ADD factionmod3 INT DEFAULT 0,ADD factionmod4 INT DEFAULT 0");
	sql("ALTER TABLE tasks ADD title VARCHAR(64),ADD faction_reward INT DEFAULT 0,ADD faction_amount INT DEFAULT 0");
	sql("ALTER TABLE npc_types ADD npc_faction_id INT DEFAULT 0");
	sql("INSERT INTO faction_list VALUES(0,'Sentinel',0),(2,'Ally%_',-500),(3,'Guard 2',50),(4,'Rivals',0),(8,'Unused',0)");
	sql("INSERT INTO faction_list_mod VALUES(5,2,'r128',100),(7,2,'d201',-40)");
	sql("INSERT INTO faction_base_data VALUES(2,-900,1400,NULL,3,4)");
	sql("INSERT INTO faction_association(id,id_1,id_10) VALUES(2,3,0),(4,2,2)");
	sql("UPDATE npc_faction SET primaryfaction=2,ignore_primary_assist=1 WHERE id=1");
	sql("INSERT INTO npc_faction VALUES(3,'Archers',4,0),(9,'Unused',0,0)");
	sql("UPDATE npc_faction_entries SET value=25,npc_value=-1,temp=3 WHERE faction_id=2");
	sql("INSERT INTO npc_faction_entries VALUES(3,2,-10,1,1),(3,999,0,0,0)");
	sql("UPDATE items SET factionmod1=2,factionmod4=2 WHERE id=101");
	sql("UPDATE npc_types SET npc_faction_id=1 WHERE id IN (101,103)");
	sql("UPDATE tasks SET title='Player reward',faction_reward=2,faction_amount=-5 WHERE id=1");
	sql("UPDATE tasks SET title='NPC reward',faction_reward=1,faction_amount=0 WHERE id=2");
	std::string error;
	Check(cc::LoadColumns(db,error), "faction content catalog");
	auto list = [&](const json& input) { return content::Factions(db,input); };
	auto detail = [&](std::string kind, std::string id) { return content::Faction(db,{{"kind",kind},{"id",id}}); };
	const auto page = list({{"kind","player"},{"limit","1"}});
	Check(page.ok() && page.body.at("total") == 4 && page.body.at("nextId") == "1" && page.body.at("nextMod") == "8" &&
	      page.body.at("items").size() == 1 && page.body.at("items").front().at("row").at("id") == "2" &&
	      page.body.at("items").front().at("counts") == json{{"modifiers","2"},{"primary","1"},{"standings","2"},
	      {"items","1"},{"tasks","1"}}, "player directory counts, first gap, sentinel exclusion and multi-slot item deduplication");
	const auto beyond = list({{"kind","npc"},{"offset","3"}});
	Check(beyond.body == json{{"total",3},{"items",json::array()},{"nextId","2"},{"nextMod",""}} &&
	      list({{"kind","player"},{"q","2"}}).body.at("total") == 2 &&
	      list({{"kind","player"},{"q","%_"}}).body.at("total") == 1,
	      "faction name and numeric ID union search, literal wildcards and stable paging");
	const auto faction = detail("player","2");
	const auto& data = faction.body;
	Check(data.at("base").at("min") == "-900" && data.at("base").at("unk_hero1").is_null() &&
	      data.at("modifiers").front().at("mod_name") == "d201" && data.at("modifiers").front().at("mod") == "-40" &&
	      data.at("counts").at("associations") == "2" && !data.at("counts").contains("characters") &&
	      data.at("templates").front().at("extra") == "standing" && data.at("templates").back().at("extra") == "both" &&
	      data.at("items").front().at("id") == "101" && data.at("tasks").front().at("name") == "Player reward" &&
	      detail("player","8").body.at("base").is_null(), "player detail surfaces only content references and optional bounds");
	const auto npc = detail("npc","1");
	Check(npc.body.at("row").at("ignore_primary_assist") == "1" && npc.body.at("primaryName") == "Ally%_" &&
	      npc.body.at("counts") == json{{"npcs","2"},{"entries","2"},{"tasks","1"}} &&
	      npc.body.at("entries").front().at("row").at("temp") == "3" && npc.body.at("npcs").size() == 2 &&
	      npc.body.at("tasks").front().at("name") == "NPC reward" &&
	      detail("npc","3").body.at("entries").front().at("name").is_null(),
	      "NPC templates include all assignments, raw standing modes, missing references and zero-amount task rewards");
	Check(detail("player","0").status == 400 && detail("player","32768").status == 400 &&
	      detail("npc","01").status == 400 && detail("npc","2147483648").status == 400 &&
	      detail("npc","11").status == 404 && list({{"kind","other"}}).status == 400 &&
	      list({{"kind","player"},{"limit","101"}}).status == 400 && list({{"kind","npc"},{"q",std::string(81,'x')}}).status == 400,
	      "invalid faction lookups and directory bounds");
	const auto check = [&](const char* table, cc::RowValues row) {
		std::vector<std::string> errors,warnings;
		const auto* t = cc::FindTable(table);
		if (!t || !t->loaded || !t->check_row) throw std::runtime_error("missing faction descriptor");
		t->check_row(row,errors,warnings);
		return errors.empty();
	};
	for (const auto& mod : {"r0","c256","d65536","R1","c01","r1x","z1"})
		Check(!check("faction_list_mod",{{"id","1"},{"faction_id","2"},{"mod","0"},{"mod_name",mod}}),
		      "reject ineffective modifier names");
	Check(check("faction_list_mod",{{"id","1"},{"faction_id","2"},{"mod","-1"},{"mod_name","d201"}}) &&
	      !check("faction_list",{{"id","32768"},{"name","Too high"},{"base","0"}}) &&
	      !check("faction_list",{{"id","1"},{"name",std::string(50,'x')},{"base","0"}}) &&
	      !check("faction_base_data",{{"client_faction_id","1"},{"min","5"},{"max","2"}}) &&
	      !check("npc_faction",{{"id","1"},{"name"," "},{"primaryfaction","0"},{"ignore_primary_assist","0"}}) &&
	      !check("npc_faction_entries",{{"npc_faction_id","1"},{"faction_id","2"},{"value","0"},{"npc_value","0"},{"temp","4"}}),
	      "faction descriptor validation follows runtime bounds");
	cc::RowChange retire;
	retire.table = "faction_list";
	retire.op = cc::Op::Delete;
	retire.base_row = cc::CanonicalJson({{"id","2"}});
	const auto orphans = cc::OrphansOf({retire});
	Check(std::count_if(orphans.begin(),orphans.end(),[](const auto& r){ return r.table=="items"; }) == 4 &&
	      std::count_if(orphans.begin(),orphans.end(),[](const auto& r){ return r.table=="faction_association"; }) == 11,
	      "all item and association references protect player faction retirement");
	cs::Actor actor;
	actor.id = actor.who.id = 1;
	actor.name = "fixture";
	actor.role = "admin";
	actor.who.edit = actor.who.publish = true;
	const auto draft = cs::Create(db,actor,"Reassign NPCs","");
	Check(draft.ok(),"open template reassignment draft");
	const auto id = draft.body.at("id").get<uint64_t>();
	for (const auto& assignment : npc.body.at("npcs")) {
		cs::PutRequest req;
		req.table = "npc_types";
		req.key = {{"id",assignment.at("id").get<std::string>()}};
		req.partial = true;
		req.op = cc::Op::Update;
		req.row = {{"npc_faction_id","3"}};
		Check(cs::PutRow(db,id,actor,req).ok(),"stage linked NPC reassignment");
	}
	Check(cs::Show(db,id).body.at("rows").size() == 2 && detail("npc","1").body == npc.body,
	      "reassignment staged without mutating assignments");
	sql("INSERT INTO npc_types(id,name,npc_faction_id) SELECT seq+100000,'Follower',9 FROM seq_1_to_8295");
	const auto large = detail("npc","9");
	Check(large.ok() && large.body.at("counts").at("npcs") == "8295" &&
	      large.body.at("npcs").size() == 8295 && large.body.at("npcs").back().at("id") == "108295",
	      "large template retains every assignment in stable order");
	sql("INSERT INTO npc_types(id,name,npc_faction_id) SELECT seq+108295,'Follower',9 FROM seq_1_to_1706");
	Check(detail("npc","9").status == 422,"oversized assignments fail without silent truncation");
	sql("DELETE FROM npc_types WHERE npc_faction_id=9 AND id BETWEEN 100001 AND 110001");
}

void TestFactionGuards(WorkerContext& ctx)
{
	namespace cc = hs::content::changes;
	namespace cs = hs::control::changesets;
	auto& db = ctx.Content();
	auto& player = ctx.db;
	cs::Actor actor;
	actor.id = actor.who.id = 1;
	actor.name = "fixture";
	actor.role = "admin";
	actor.who.edit = actor.who.publish = true;
	const auto draft = cs::Create(db, actor, "Faction reference guards", "");
	Check(draft.ok(), "open faction guard draft");
	const auto id = draft.body.at("id").get<uint64_t>();
	cs::PutRequest req;
	req.table = "faction_list";
	req.key = {{"id", "8"}};
	req.op = cc::Op::Delete;
	Check(cs::PutRow(db, id, actor, req, &player).ok(), "draft a currently unused faction deletion");
	Check(player.QueryDatabase("INSERT INTO faction_values (char_id,faction_id,current_value,temp)"
	                           " VALUES (55,8,25,0),(55,123,5,0)").Success(), "simulate a new standing after drafting");
	const auto stale = cs::Publish(db, id, actor, {.validate_only=true}, &player);
	Check(stale.status == 422 && stale.message == "This faction ID cannot be safely allocated or retired.",
	      "publication rechecks standing on Player without exposing identities");
	Check(db.QueryDatabase("SELECT id FROM faction_list WHERE id=8").RowCount() == 1 &&
	      player.QueryDatabase("SELECT char_id FROM faction_values WHERE char_id=55 AND current_value=25").RowCount() == 1,
	      "refused retirement preserves the definition and standing");
	Check(cs::PutRow(db, id, actor, req, &player).status == 422, "cannot retire a faction with standings");
	req.key["id"] = "123";
	req.op = cc::Op::Insert;
	req.partial = true;
	req.row = {{"name","New faction"},{"base","0"}};
	Check(cs::PutRow(db, id, actor, req, &player).status == 422, "cannot reuse an orphaned standing ID");
	Check(player.QueryDatabase("DELETE FROM faction_values WHERE char_id=55").Success(), "clear synthetic standings");
	for (bool npc : {false, true}) {
		const auto target = npc ? "9" : "8";
		const auto reward = npc ? "0" : "10";
		Check(db.QueryDatabase(fmt::format("UPDATE tasks SET faction_reward={},faction_amount={} WHERE id=3",
		                                  target, reward)).Success(), "set synthetic faction reward");
		if (npc) {
			req = {};
			req.table = "npc_faction";
			req.key = {{"id", target}};
			req.op = cc::Op::Delete;
			Check(cs::PutRow(db, id, actor, req, &player).ok(), "stage NPC faction retirement for reference check");
		}
		const auto result = cs::Publish(db, id, actor, {.validate_only=true}, &player);
		Check(result.status == 422 && result.message == "Cannot verify that this faction is unused by task rewards.",
		      npc ? "zero amount protects NPC faction" : "nonzero amount protects player faction");
	}
}

void TestMaintenanceGuard(WorkerContext& ctx, const hs::control::changesets::Actor& actor)
{
	namespace cs = hs::control::changesets;
	namespace cc = hs::content::changes;
	auto& content = ctx.Content();
	auto player = [&](const std::string& sql) {
		auto result = ctx.db.QueryDatabase(sql);
		if (!result.Success()) throw std::runtime_error("maintenance guard fixture");
		return result;
	};
	player(hs::zone_owner::kCreateSql);
	// The earlier currency delivery used a synthetic lease. With LeaseMode 0
	// no online rows would exist, even while the leader is admitting players.
	player("DELETE FROM hs_character_online WHERE character_id=9");
	Check(!player("SELECT 1 FROM hs_character_online").RowCount(), "maintenance fixture has no character leases");

	auto stage = [&](const cs::PutRequest& put) {
		const auto id = cs::Create(content, actor, "Maintenance guard", "").body.at("id").get<uint64_t>();
		Check(cs::PutRow(content, id, actor, put, &ctx.db).ok(), "stage protected change for real publication checks");
		return id;
	};
	cs::PutRequest task;
	task.table = "task_activities";
	task.key = {{"taskid","1"},{"activityid","0"}};
	task.op = cc::Op::Update;
	task.partial = true;
	task.row = {{"goalcount","4"}};
	const auto objective = stage(task);
	cs::PutRequest recipe;
	recipe.table = "tradeskill_recipe";
	recipe.key = {{"id","2"}};
	recipe.op = cc::Op::Delete;
	const auto retirement = stage(recipe);
	auto unchanged = [&] {
		auto t = content.QueryDatabase("SELECT 1 FROM task_activities WHERE taskid=1 AND activityid=0 AND goalcount=1");
		auto r = content.QueryDatabase("SELECT 1 FROM tradeskill_recipe WHERE id=2");
		return t.Success() && t.RowCount() == 1 && r.Success() && r.RowCount() == 1;
	};
	auto blocked = [&](const cs::PublishOptions& options, const char* label) {
		const auto t = cs::Publish(content, objective, actor, options, &ctx.db);
		const auto r = cs::Publish(content, retirement, actor, options, &ctx.db);
		Check(t.status == 409 && t.code == "busy" && r.status == 409 && r.code == "busy" && unchanged(), label);
	};
	const cs::PublishOptions offline{.offline_maintenance = true};
	blocked({}, "ordinary control cannot attest to a clean drain even when ownership tables are empty");
	Database world;
	Check(world.Connect("127.0.0.1", "root", "", "fixture", 3306), "independent disposable world session");
	hs::db::NamedLock leader(world, hs::db::kWorldLeaderLock, false);
	Check(leader.Take() == hs::db::LockResult::Taken, "synthetic world holds admission lock");
	blocked(offline, "active world blocks task structure and recipe retirement without character leases");
	Check(leader.Release(), "disposable leader relinquishes admission");
	player("INSERT INTO hs_zone_owner(zone_id,instance_id,epoch,host,lease_until,updated_at) "
	       "VALUES(73,4,7,'guard-fixture',NOW(3)+INTERVAL 1 MINUTE,NOW(3))");
	blocked(offline, "live zone ownership prevents both protected publications");
	player("UPDATE hs_zone_owner SET lease_until=NOW(3)-INTERVAL 1 MINUTE,updated_at=NOW(3)-INTERVAL 2 MINUTE "
	       "WHERE zone_id=73 AND instance_id=4");
	blocked(offline, "an expired zone lease without clean release is not a drain");
	Check(player(hs::zone_owner::ReleaseSql(73,4,7,"guard-fixture")).RowsAffected() == 1,
	      "release through the actual zone ownership SQL");
	blocked({}, "a clean release still requires explicit offline maintenance");

	// No complete registry in this fixture. The protected histories seeded
	// by the task and recipe tests are exact sentinels past the admission
	// check, before RunApply. A generic registry error must never pass.
	const auto t = cs::Publish(content, objective, actor, offline, &ctx.db);
	const auto r = cs::Publish(content, retirement, actor, offline, &ctx.db);
	Check(t.status == 422 && t.message.find("saved progress") != std::string::npos &&
	      r.status == 422 && r.message.find("learned recipes") != std::string::npos && unchanged(),
	      "clean shutdown admits both edits to history checks without discarding persistent state");
	Check(leader.Take() == hs::db::LockResult::Taken && leader.Release(),
	      "all refusal paths release the world admission lock");
}

void TestRecipeReads(WorkerContext& ctx)
{
	auto& db = ctx.Content();
	const auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("recipe fixture");
	};
	sql("CREATE TABLE tradeskill_recipe(id INT PRIMARY KEY,name VARCHAR(64) NOT NULL DEFAULT '',"
	    "tradeskill SMALLINT NOT NULL DEFAULT 0,skillneeded SMALLINT NOT NULL DEFAULT 0,"
	    "trivial SMALLINT NOT NULL DEFAULT 0,nofail TINYINT NOT NULL DEFAULT 0,"
	    "replace_container TINYINT NOT NULL DEFAULT 0,notes VARCHAR(255),must_learn TINYINT NOT NULL DEFAULT 0,"
	    "learned_by_item_id INT NOT NULL DEFAULT 0,quest TINYINT NOT NULL DEFAULT 0,enabled TINYINT NOT NULL DEFAULT 0,"
	    "min_expansion TINYINT NOT NULL DEFAULT -1,max_expansion TINYINT NOT NULL DEFAULT -1,"
	    "content_flags VARCHAR(255),content_flags_disabled VARCHAR(255)) ENGINE=InnoDB");
	sql("CREATE TABLE tradeskill_recipe_entries(id INT PRIMARY KEY,recipe_id INT NOT NULL DEFAULT 0,"
	    "item_id INT NOT NULL DEFAULT 0,successcount TINYINT NOT NULL DEFAULT 0,failcount TINYINT NOT NULL DEFAULT 0,"
	    "componentcount TINYINT NOT NULL DEFAULT 0,salvagecount TINYINT NOT NULL DEFAULT 0,"
	    "iscontainer TINYINT NOT NULL DEFAULT 0,KEY(recipe_id)) ENGINE=InnoDB");
	const auto list = [&](const json& input) { return content::Recipes(db,input); };
	const auto detail = [&](const std::string& id) { return content::Recipe(db,{{"id",id}}); };
	const auto empty = list(json::object());
	Check(empty.ok() && empty.body.at("counts").empty() && empty.body.at("nextId") == "1" &&
	      empty.body.at("nextEntry") == "1", "empty recipe directory suggests positive keys");
	sql("INSERT INTO tradeskill_recipe(id,name,tradeskill,skillneeded,trivial,enabled,learned_by_item_id,must_learn,min_expansion)"
	    " VALUES(2,'Bun%_',60,1,7,1,101,18,0),(9,'Bun 2',60,6,20,0,0,0,-1),(5,'Anvil',63,1,7,1,0,0,-1)");
	sql("INSERT INTO tradeskill_recipe_entries VALUES(13,2,102,0,0,2,1,0),(11,2,15,0,0,0,0,1),"
	    "(14,2,103,1,0,0,0,0),(15,2,999999,0,1,0,0,0),(21,5,104,0,0,0,0,1)");
	const auto page = list({{"skill","60"},{"maxTrivial","7"},{"q","bun%_"}});
	Check(page.ok() && page.body.at("counts") == json{{"60",2},{"63",1}} && page.body.at("total") == 1 &&
	      page.body.at("items").front() == json{{"id","2"},{"name","Bun%_"},{"tradeskill","60"},{"skillneeded","1"},
	      {"trivial","7"},{"enabled","1"},{"quest","0"},{"entries","4"}} &&
	      page.body.at("nextId") == "10" && page.body.at("nextEntry") == "22",
	      "recipe literal name, inclusive trivial threshold, skill counts and global key suggestions");
	Check(list({{"q","2"}}).body.at("total") == 2 && list({{"skill","60"},{"maxTrivial","7"}}).body.at("total") == 1 &&
	      list({{"sort","trivial"},{"direction","desc"},{"limit","1"}}).body.at("items").front().at("enabled") == "0" &&
	      list({{"sort","skillneeded"},{"offset","1"}}).body.at("items").front().at("id") == "5",
	      "recipe title or numeric ID, disabled rows, numeric sort and stable ID ties");
	const auto beyond = list({{"offset","3"},{"sort","id"}});
	Check(beyond.body.at("total") == 3 && beyond.body.at("items").empty(),"empty recipe page retains filtered total");
	const auto recipe = detail("2");
	const auto& data = recipe.body;
	Check(recipe.ok() && data.at("row").at("notes").is_null() && data.at("row").at("min_expansion") == "0" &&
	      data.at("row").at("must_learn") == "18" && data.at("entries").size() == 4 &&
	      data.at("entries").front().at("id") == "11" && data.at("entries").at(1).at("salvagecount") == "1" &&
	      data.at("entries").back().at("failcount") == "1" && data.at("items").size() == 3 &&
	      data.at("items").at("101").at("icon") == "42" && !data.at("items").contains("999999") &&
	      data.at("nextId") == "10" && data.at("nextEntry") == "22",
	      "whole recipe retains raw clone fields and all entry roles, learned item and missing references");
	Check(detail("9").body.at("entries").empty() && detail("99").status == 404 && detail("01").status == 400 &&
	      detail("0").status == 400 && detail("2147483648").status == 400 &&
	      content::Recipe(db,{{"id","1"},{"q","x"}}).status == 400, "recipe detail selection and empty entries");
	for (const auto& input : {json{{"skill","-1"}},json{{"maxTrivial","32768"}},json{{"limit","101"}},
	     json{{"limit","0"}},json{{"q",std::string(81,'x')}},json{{"q",5}},json{{"sort","price"}},
	     json{{"direction","bad"}},json{{"offset","-1"}},json{{"unknown",""}}}) {
		Check(list(input).status == 400,"reject malformed recipe filter");
	}
	sql("INSERT INTO tradeskill_recipe(id) VALUES(2147483647)");
	sql("INSERT INTO tradeskill_recipe_entries(id,recipe_id) VALUES(2147483647,9)");
	Check(detail("2").body.at("nextId") == "" && list(json::object()).body.at("nextEntry") == "",
	      "recipe ID exhaustion does not wrap");
	sql("DELETE FROM tradeskill_recipe_entries");
	sql("DELETE FROM tradeskill_recipe");
	namespace cc = hs::content::changes;
	namespace cs = hs::control::changesets;
	sql("ALTER TABLE items ADD bagtype INT DEFAULT 0");
	Check(ctx.db.QueryDatabase("CREATE TABLE IF NOT EXISTS char_recipe_list(recipe_id INT)").Success(),
	      "prepare learned recipe history");
	sql("INSERT INTO tradeskill_recipe(id,name,tradeskill,enabled,must_learn) VALUES(1,'Original',60,1,5),(2,'Copy',60,0,6)");
	sql("INSERT INTO tradeskill_recipe_entries(id,recipe_id,item_id,iscontainer,componentcount,successcount) VALUES"
	    "(11,1,15,1,0,0),(12,1,101,0,1,0),(13,1,102,0,0,1),"
	    "(21,2,15,1,0,0),(22,2,101,0,1,0),(23,2,103,0,0,1)");
	std::string error;
	Check(cc::LoadColumns(db,error), "load recipe descriptors");
	cs::Actor actor;
	actor.id = actor.who.id = 1;
	actor.name = "fixture";
	actor.role = "admin";
	actor.who.edit = actor.who.publish = true;
	auto validate = [&](cc::Op op, const std::string& field, const std::string& value) {
		const auto id = cs::Create(db,actor,"Recipe guard","").body.at("id").get<uint64_t>();
		cs::PutRequest put;
		put.table = "tradeskill_recipe";
		put.key = {{"id","2"}};
		put.op = op;
		if (op == cc::Op::Update) {
			put.partial = true;
			put.row = {{field,value}};
		}
		Check(cs::PutRow(db,id,actor,put,&ctx.db).ok(), "stage recipe edit");
		return cs::Publish(db,id,actor,{.validate_only=true},&ctx.db);
	};
	auto enable = [&] { return validate(cc::Op::Update,"enabled","1"); };
	// The fixture has no complete registry. Check the exact rejection
	// before RunApply so an unrelated registry error cannot pass the test.
	auto ambiguous = enable();
	Check(ambiguous.status == 422 && ambiguous.details.dump().find("same manual combine") != std::string::npos &&
	      detail("2").body.at("row").at("enabled") == "0",
	      "reject ambiguous manual combine and roll back");
	sql("UPDATE tradeskill_recipe_entries SET componentcount=2 WHERE id=22");
	sql("INSERT INTO tradeskill_recipe_entries(id,recipe_id,item_id,componentcount) VALUES(24,2,101,1)");
	auto split = enable();
	Check(split.status == 422 && split.details.dump().find("duplicate component") != std::string::npos, "reject split component quantities");
	sql("DELETE FROM tradeskill_recipe_entries WHERE id=24");
	auto missing = validate(cc::Op::Update,"learned_by_item_id","999999");
	Check(missing.status == 422 && missing.message == "references do not hold", "check recipe learning item");
	sql("DELETE FROM tradeskill_recipe_entries WHERE recipe_id=2");
	Check(ctx.db.QueryDatabase("INSERT INTO char_recipe_list(recipe_id) VALUES(2)").Success(), "record learned recipe");
	auto learned = validate(cc::Op::Delete,"","");
	Check(learned.status == 422 && learned.message.find("learned recipes") != std::string::npos &&
	      detail("2").ok(), "preserve learned recipe identity");
	TestMaintenanceGuard(ctx, actor);
	Check(ctx.db.QueryDatabase("DELETE FROM char_recipe_list WHERE recipe_id=2").Success(), "clear learned fixture");
}

void TestTaskEditor(WorkerContext& ctx)
{
	namespace cc = hs::content::changes;
	namespace cs = hs::control::changesets;
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("task editor fixture");
	};
	sql("ALTER TABLE tasks ADD enabled TINYINT DEFAULT 1, ADD type TINYINT DEFAULT 2, "
	    "ADD lock_activity_id INT DEFAULT -1, ADD reward_method INT DEFAULT 0, "
	    "ADD request_timer_group INT DEFAULT 0, ADD replay_timer_group INT DEFAULT 0");
	sql("UPDATE tasks SET title='Example %_ task', request_timer_group=77 WHERE id=1");
	sql("UPDATE tasks SET request_timer_group=77 WHERE id=2");
	sql("UPDATE tasks SET title='Disabled entry',enabled=0 WHERE id=3");
	sql("CREATE TABLE task_activities(taskid INT, activityid INT, req_activity_id INT DEFAULT -1, "
	    "optional TINYINT DEFAULT 0, goalcount INT DEFAULT 1, PRIMARY KEY(taskid,activityid))");
	sql("INSERT INTO task_activities(taskid,activityid,req_activity_id) VALUES(1,1,0),(1,0,-1)");
	sql("CREATE TABLE tasksets(id INT,taskid INT,PRIMARY KEY(id,taskid))");
	sql("INSERT INTO tasksets VALUES(1,1),(2,0)");
	std::string error;
	Check(cc::LoadColumns(db,error), "load task editor descriptors");
	auto page = content::TaskList(db,{{"q","%_"}});
	Check(page.ok() && page.body.at("total")==1 && page.body.at("nextId")=="4" &&
	      page.body.at("items").front().at("activities")=="2", "task literal search, counts and next ID");
	Check(content::TaskList(db,{{"q","3"}}).body.at("items").front().at("enabled")=="0" &&
	      content::TaskList(db,{{"offset","3"}}).body.at("total")==3, "disabled task and empty page");
	auto groups = content::TaskChoices(db,{{"kind","request"}});
	Check(groups.ok() && groups.body.at("items").front().at("id")=="77" &&
	      groups.body.at("items").front().at("uses")=="2", "request timer group usage");
	for (const auto& kind : {"npc","zone","item","replay"})
		Check(content::TaskChoices(db,{{"kind",kind}}).ok(), "task selector");
	auto detail = content::TaskDetail(db,{{"id","1"}});
	Check(detail.ok() && detail.body.at("activities").front().at("activityid")=="0" &&
	      detail.body.at("sets").size()==1 && detail.body.at("classRestrictions")==false, "ordered task detail");
	Check(content::TaskDetail(db,{{"id","99"}}).status==404 && content::TaskDetail(db,{{"id","01"}}).status==400 &&
	      content::TaskList(db,{{"limit","101"}}).status==400 &&
	      content::TaskChoices(db,{{"kind","unknown"}}).status==400, "reject invalid task selections");

	cs::Actor actor;
	actor.id = actor.who.id = 1;
	actor.name = "fixture";
	actor.role = "admin";
	actor.who.edit = actor.who.publish = true;
	cs::PutRequest put;
	put.table = "task_activities";
	put.key = {{"taskid","1"},{"activityid","0"}};
	put.op = cc::Op::Update;
	put.partial = true;
	auto rejected = [&](const std::string& field, const std::string& value, const std::string& reason) {
		const auto draft = cs::Create(db,actor,"Task edit","");
		const auto id = draft.body.at("id").get<uint64_t>();
		put.row = {{field,value}};
		Check(cs::PutRow(db,id,actor,put,&ctx.db).ok(), "stage task change");
		auto v = cs::Publish(db,id,actor,{.validate_only=true},&ctx.db);
		Check(v.status==422 && v.message.find(reason)!=std::string::npos, "reject unsafe task publication");
		Check(content::TaskDetail(db,{{"id","1"}}).body==detail.body, "task rejection rolls back");
	};
	rejected("req_activity_id","1","cycle");
	rejected("req_activity_id","5","Unknown task prerequisite");
	for (const auto* table : {"character_tasks","character_activities","character_enabledtasks","completed_tasks",
	                          "character_task_timers","character_task_reward_instances","character_task_reward_selections",
	                          "shared_tasks","completed_shared_tasks","shroud_task_templates"}) {
		Check(ctx.db.QueryDatabase(fmt::format("CREATE TABLE IF NOT EXISTS {}(taskid INT,task_id INT)",table)).Success(),
		      "prepare disposable task state");
	}
	Check(ctx.db.QueryDatabase("INSERT INTO hs_character_online "
	      "(character_id,account_id,state,holder_id,holder_epoch,lease_token,zone_id,instance_id,session_id,acquired_at,updated_at) "
	      "VALUES(1,1,2,'task-fixture',1,1,1,0,1,NOW(),NOW())").Success(), "synthetic zoning character");
	const auto busy_id = cs::Create(db,actor,"Active task guard","").body.at("id").get<uint64_t>();
	put.row = {{"goalcount","2"}};
	Check(cs::PutRow(db,busy_id,actor,put,&ctx.db).ok(), "stage objective change before an active lease check");
	const auto busy = cs::Publish(db,busy_id,actor,{.validate_only=true},&ctx.db);
	Check(busy.status == 409 && busy.code == "busy" && content::TaskDetail(db,{{"id","1"}}).body == detail.body,
	      "active character protects progress not yet saved");
	Check(ctx.db.QueryDatabase("DELETE FROM hs_character_online WHERE character_id=1").Success() &&
	      ctx.db.QueryDatabase("INSERT INTO character_tasks(taskid) VALUES(1)").Success(), "synthetic saved task");
	rejected("goalcount","2","saved progress");
	Check(ctx.db.QueryDatabase("DELETE FROM character_tasks WHERE taskid=1").Success() &&
	      ctx.db.QueryDatabase("INSERT INTO shared_tasks(task_id) VALUES(1)").Success(), "synthetic shared task");
	rejected("goalcount","3","saved progress");
	Check(ctx.db.QueryDatabase("SELECT task_id FROM shared_tasks WHERE task_id=1").RowCount()==1,
	      "task editor preserves shared progress");
}

void TestLootEditor(WorkerContext& ctx)
{
	namespace cc = hs::content::changes;
	namespace cs = hs::control::changesets;
	auto& db = ctx.Content();
	auto sql = [&](const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("loot editor fixture");
	};
	// The NPC preview test deliberately included duplicate links to test its
	// cap. Use production composite keys for the editor and staging checks.
	sql("DELETE FROM loottable_entries WHERE loottable_id=103");
	sql("ALTER TABLE loottable_entries ADD PRIMARY KEY(loottable_id,lootdrop_id)");
	sql("ALTER TABLE lootdrop_entries ADD PRIMARY KEY(lootdrop_id,item_id)");
	sql("INSERT INTO loottable(id,name,mincash,maxcash) VALUES(105,'Solo%_Chest',0,10),(106,'Spare',0,0)");
	sql("INSERT INTO loottable_entries VALUES(105,3,1,0,0,75)");
	sql("CREATE TABLE global_loot(id INT PRIMARY KEY,description VARCHAR(255),loottable_id INT NOT NULL,"
	    "enabled TINYINT NOT NULL DEFAULT 1,min_level INT NOT NULL DEFAULT 0,max_level INT NOT NULL DEFAULT 0,"
	    "rare TINYINT NULL,raid TINYINT NULL,race MEDIUMTEXT NULL,class MEDIUMTEXT NULL,bodytype MEDIUMTEXT NULL,"
	    "zone MEDIUMTEXT NULL,hot_zone TINYINT NULL,min_expansion TINYINT NOT NULL DEFAULT -1,"
	    "max_expansion TINYINT NOT NULL DEFAULT -1,content_flags VARCHAR(100) NULL,content_flags_disabled VARCHAR(100) NULL)");
	sql("INSERT INTO global_loot(id,loottable_id) VALUES(1,101),(2,900)");
	std::string error;
	Check(cc::LoadColumns(db,error), "loot editor content catalog");
	auto list = [&](const json& input) { return content::LootTables(db,input); };
	auto detail = [&](const std::string& id) { return content::LootTable(db,{{"id",id}}); };
	auto choices = [&](std::string kind, std::string q) {
		return content::LootChoices(db,{{"kind",kind},{"q",q}});
	};
	const auto first = list({{"limit","1"}});
	Check(first.ok() && first.body.at("total") == 4 && first.body.at("nextId") == "901" &&
	      first.body.at("nextDrop") == "358" && first.body.at("items") == json::array({
	      json{{"id","101"},{"name","Guard cache"},{"mincash","10"},{"maxcash","200"},{"drops","3"},{"npcs","1"}}}),
	      "loot list counts, cash and suggestions include orphan references");
	const auto beyond = list({{"offset","4"}});
	Check(beyond.body.at("total") == 4 && beyond.body.at("items").empty() &&
	      list({{"q","%_"}}).body.at("items").front().at("id") == "105" &&
	      list({{"q","103"}}).body.at("items").front().at("drops") == "0", "loot paging and literal search");
	Check(list({{"drop","Armor"},{"item","Test%_1"}}).body.at("total") == 2 &&
	      list({{"drop","3"},{"item","102"}}).body.at("total") == 0 &&
	      list({{"drop","4"},{"item","102"}}).body.at("total") == 1 &&
	      list({{"item","99999"}}).body.at("total") == 2, "linked loot filters require the same drop and include broken IDs");
	const auto card = detail("101");
	const auto& drops = card.body.at("drops");
	Check(card.body.at("globals") == "1" && card.body.at("npcs") == json::array({
	      json{{"id","101"},{"name","Guard%_101"},{"level","75"},{"race","1"}}}) &&
	      drops.at(0).at("uses") == "3" && drops.at(1).at("lootdrop").is_null() &&
	      drops.at(0).at("items").at(0).at("entry").at("chance") == "2.5" &&
	      detail("106").body.at("npcs").empty() && detail("103").body.at("drops").empty() &&
	      detail("102").status == 404, "loot tree exposes shared drops, global references, assignments and empty tables");
	Check(choices("drop","Armor").body.at("items") == json::array({
	      json{{"id","3"},{"name","Armor"},{"icon",nullptr},{"uses","3"}}}) &&
	      choices("item","101").body.at("items") == json::array({
	      json{{"id","101"},{"name","Test%_1"},{"icon","42"},{"uses","2"}}}) &&
	      choices("item","Test%_").body.at("total") == 51 && choices("item","Test%_").body.at("items").size() == 20,
	      "loot choices count distinct parent links and expose item icons");
	Check(detail("01").status == 400 && detail("0").status == 400 && detail("4294967296").status == 400 &&
	      choices("bad","").status == 400 && choices("item","2147483648").status == 400 &&
	      list({{"drop",std::string(81,'x')}}).status == 400 && list({{"limit","101"}}).status == 400 &&
	      list({{"invalid","1"}}).status == 400, "reject malformed loot selectors");
	cs::Actor actor;
	actor.id = actor.who.id = 1;
	actor.name = "fixture";
	actor.role = "admin";
	actor.who.edit = actor.who.publish = true;
	const auto draft = cs::Create(db,actor,"Loot test","");
	Check(draft.ok(),"open loot draft");
	const auto id = draft.body.at("id").get<uint64_t>();
	cs::PutRequest req;
	req.table = "loottable";
	req.key = {{"id","101"}};
	req.op = cc::Op::Delete;
	Check(cs::PutRow(db,id,actor,req).status == 422, "cannot remove a table used by global loot");
	req.key["id"] = "106";
	Check(cs::PutRow(db,id,actor,req).ok(), "unused loot table can be staged for removal");
	sql("INSERT INTO global_loot(id,loottable_id) VALUES(3,106)");
	const auto stale = cs::Publish(db,id,actor,{.validate_only=true});
	Check(stale.status == 422 && stale.message == "Cannot verify that this table is unused by global loot." &&
	      detail("106").body.at("globals") == "1", "locked publication rechecks global loot references");
	req.table = "lootdrop_entries";
	req.key = {{"lootdrop_id","3"},{"item_id","101"}};
	req.op = cc::Op::Update;
	req.partial = true;
	for (const auto& [column,value] : std::vector<std::pair<std::string,std::string>>{
	        {"chance","-0.01"},{"disabled_chance","101"},{"equip_item","2"},{"npc_min_level","7"},
	        {"trivial_min_level","5"},{"min_expansion","10"},{"item_charges","32768"},{"item_charges","65535"}}) {
		req.row = {{column,value}};
		Check(cs::PutRow(db,id,actor,req).status == 422, "reject invalid loot entry restriction");
	}
	req.row = {{"chance","2200000"},{"item_charges","32767"}};
	Check(cs::PutRow(db,id,actor,req).ok(), "preserve item weights over 100");
	req.table = "loottable_entries";
	req.key = {{"loottable_id","101"},{"lootdrop_id","3"}};
	req.row = {{"probability","100.1"}};
	Check(cs::PutRow(db,id,actor,req).status == 422, "reject out-of-range table probability");
	req.row = {{"probability","37.5"}};
	Check(cs::PutRow(db,id,actor,req).ok() && detail("101").body == card.body, "composite loot drafts leave live tables untouched");

	const auto safety = cs::Create(db,actor,"Loot restoration checks","");
	Check(safety.ok(), "open loot restoration draft");
	const auto safety_id = safety.body.at("id").get<uint64_t>();
	auto blocked = [&](const std::string& table, const json& key) {
		const auto original = content::Row(db,table,key);
		Check(original.ok() && !original.body.at("editable").get<bool>(), "unrestorable loot row is visible and read-only");
		cs::PutRequest put;
		put.table = table;
		Check(cs::RowValuesFrom(key,put.key,error), "read loot key");
		put.op = cc::Op::Delete;
		Check(cs::PutRow(db,safety_id,actor,put).status == 422, "cannot remove unrestorable loot");
		put.op = cc::Op::Update;
		put.partial = true;
		put.row = table == "loottable" || table == "lootdrop" ? cc::RowValues{{"name","Repair"}} : cc::RowValues{{"multiplier","2"}};
		Check(cs::PutRow(db,safety_id,actor,put).status == 422, "cannot overwrite unrestorable loot");
	};
	blocked("loottable_entries",{{"loottable_id","102"},{"lootdrop_id","3"}});
	blocked("loottable_entries",{{"loottable_id","101"},{"lootdrop_id","4"}});
	blocked("lootdrop_entries",{{"lootdrop_id","3"},{"item_id","99999"}});
	blocked("lootdrop_entries",{{"lootdrop_id","4"},{"item_id","102"}});
	sql("INSERT INTO loottable(id,name,min_expansion,max_expansion) VALUES(201,'Wrong expansion',3,1)");
	sql("INSERT INTO lootdrop(id,name,min_expansion,max_expansion) VALUES(202,'Wrong expansion',4,2)");
	sql("INSERT INTO lootdrop_entries(lootdrop_id,item_id,item_charges) VALUES(3,102,32768)");
	blocked("loottable",{{"id","201"}});
	blocked("lootdrop",{{"id","202"}});
	blocked("lootdrop_entries",{{"lootdrop_id","3"},{"item_id","102"}});
	req.table = "lootdrop_entries";
	req.key = {{"lootdrop_id","3"},{"item_id","101"}};
	req.op = cc::Op::Delete;
	req.row.clear();
	Check(cs::PutRow(db,safety_id,actor,req).ok(), "stage valid loot item removal");
	sql("UPDATE items SET id=999998 WHERE id=101");
	const auto removed = cs::Publish(db,safety_id,actor,{.validate_only=true});
	Check(removed.status == 422 && removed.message == "This loot row cannot be safely restored.",
	      "publication rechecks a loot item removed after staging");
	sql("UPDATE items SET id=101 WHERE id=999998");
	req.table = "lootdrop";
	req.op = cc::Op::Insert;
	req.key = {{"id","4"}};
	req.row = {{"name","Reconnect"}};
	const auto repair = cs::PutRow(db,safety_id,actor,req);
	Check(repair.ok() && !repair.body.at("warnings").empty(), "intentional missing drop repair warns about existing links");

	// A cash-only table and an unused drop have no children to restore.
	// Exercise the actual canonical delete and inverse insert inside a rollback.
	sql("INSERT INTO loottable(id,name,mincash,maxcash) VALUES(901,'Cash only',20,20)");
	sql("INSERT INTO lootdrop(id,name) VALUES(901,'Empty')");
	for (const auto* table : {"loottable","lootdrop"}) {
		const auto* descriptor = cc::FindTable(table);
		const cc::RowValues key{{"id","901"}};
		bool ok = false;
		Check(descriptor && db.TransactionBeginStrict().Success(), "begin empty loot restore");
		const auto before = cc::ReadCurrent(db,*descriptor,key,true,ok,error);
		Check(ok && before.row && before.canonical && cs::LootRestorable(db,*descriptor,*before.row,true),
		      "empty loot header is independently restorable");
		cc::RowChange del;
		del.table = table;
		del.key = cc::KeyJson(key);
		del.op = cc::Op::Delete;
		del.base_row = before.canonical;
		Check(cc::WriteChange(db,*descriptor,del,{},error) &&
		      !cc::ReadCurrent(db,*descriptor,key,false,ok,error).row && ok &&
		      cc::WriteChange(db,*descriptor,cc::RevertOf(del),{},error) &&
		      cc::ReadCurrent(db,*descriptor,key,false,ok,error).canonical == before.canonical && ok,
		      "empty loot delete and revert round-trip all header fields");
		db.TransactionRollbackStrict();
	}

	const auto* global_descriptor = cc::FindTable("global_loot");
	const cc::RowValues global_key{{"id", "1"}};
	bool global_ok = false;
	Check(global_descriptor && db.TransactionBeginStrict().Success(), "begin global loot restore");
	const auto global_before = cc::ReadCurrent(db, *global_descriptor, global_key, true, global_ok, error);
	Check(global_ok && global_before.row && global_before.canonical &&
	      cs::LootRestorable(db, *global_descriptor, *global_before.row, true),
	      "global loot with an existing loottable is restorable");
	cc::RowChange global_delete;
	global_delete.table = "global_loot";
	global_delete.key = cc::KeyJson(global_key);
	global_delete.op = cc::Op::Delete;
	global_delete.base_row = global_before.canonical;
	Check(cc::WriteChange(db, *global_descriptor, global_delete, {}, error) &&
	      !cc::ReadCurrent(db, *global_descriptor, global_key, false, global_ok, error).row && global_ok &&
	      cs::LootRestorable(db, *global_descriptor, *global_before.row, true) &&
	      cc::WriteChange(db, *global_descriptor, cc::RevertOf(global_delete), {}, error) &&
	      cc::ReadCurrent(db, *global_descriptor, global_key, false, global_ok, error).canonical == global_before.canonical && global_ok,
	      "global loot delete and revert round-trip all fields with the parent locked");
	db.TransactionRollbackStrict();
	const auto missing_global = content::Row(db, "global_loot", json{{"id", "2"}});
	Check(missing_global.ok() && missing_global.body.at("row").is_object(), "read global loot with a missing parent");
	cc::RowValues missing_global_row;
	Check(cs::RowValuesFrom(missing_global.body.at("row"), missing_global_row, error) && global_descriptor &&
	      !cs::LootRestorable(db, *global_descriptor, missing_global_row, false),
	      "global loot with a missing loottable cannot be restored");
}

void TestCurrencyBalances(WorkerContext& ctx)
{
	auto sql = [&](Database& db, const std::string& statement) {
		if (!db.QueryDatabase(statement).Success()) throw std::runtime_error("currency fixture");
	};
	sql(ctx.Content(), "CREATE TABLE alternate_currency(id INT PRIMARY KEY,item_id INT)");
	sql(ctx.Content(), "INSERT INTO alternate_currency VALUES(1,3),(2,4),(3,5)");
	if (ctx.content_own) {
		sql(ctx.db, "CREATE TABLE alternate_currency(id INT PRIMARY KEY,item_id INT)");
		sql(ctx.db, "INSERT INTO alternate_currency VALUES(4,3)");
	}
	sql(ctx.db, "CREATE TABLE character_alt_currency(char_id INT UNSIGNED,currency_id INT UNSIGNED,"
	    "amount INT UNSIGNED,PRIMARY KEY(char_id,currency_id))");
	sql(ctx.db, "INSERT INTO character_data VALUES(101,'Alias%_x',NULL)");
	sql(ctx.db, "INSERT INTO character_alt_currency VALUES(1,1,4294967295),(2,1,4294967295),(99,1,4),(8,3,99),(8,4,15)");
	sql(ctx.db, "INSERT INTO character_alt_currency SELECT seq+100,1,4 FROM seq_1_to_50");
	auto balances = [&](std::string currency, std::string q = "", std::string offset = "") {
		return api::ReadCurrencyBalances(ctx, {{"currency",currency},{"q",q},{"offset",offset}});
	};
	auto page = [&](std::string currency, std::string q = "", std::string offset = "") {
		const auto response = balances(currency, q, offset);
		if (response.status != 200) throw std::runtime_error("currency balance query");
		return json::parse(response.body);
	};
	auto first = page("1");
	const auto& rows = first.at("rows");
	Check(first.at("currency") == "1" && first.at("total") == "53" && first.at("held") == "8589934794" &&
	      first.at("matched") == "53" && rows.size() == 50, "currency totals cover every page and exceed uint32");
	Check(rows.at(0) == json{{"character","1"},{"name","Fixture"},{"state","active"},{"amount","4294967295"}} &&
	      rows.at(1).at("character") == "2" && rows.at(1).at("state") == "deleted" &&
	      rows.at(2) == json{{"character","99"},{"name",""},{"state","missing"},{"amount","4"}},
	      "currency balances retain deleted and missing holders with deterministic ties");
	auto last = page("1", "", "50");
	Check(rows.back().at("character") == "147" && last.at("rows").size() == 3 &&
	      last.at("rows").front().at("character") == "148" && last.at("rows").back().at("character") == "150",
	      "currency paging preserves amount and character order");
	auto literal = page("1", "%_");
	Check(literal.at("total") == "53" && literal.at("held") == "8589934794" && literal.at("matched") == "1" &&
	      literal.at("rows").size() == 1 && literal.at("rows").front().at("character") == "101",
	      "literal name filter retains unfiltered currency totals");
	auto exact = page("1", "1");
	Check(exact.at("matched") == "1" && exact.at("rows").front().at("character") == "1" &&
	      page("1", "99").at("rows").front().at("state") == "missing", "currency holder ID matching is exact");
	auto beyond = page("1", "Fixture", "50");
	Check(beyond.at("matched") == "1" && beyond.at("rows").empty() && beyond.at("total") == "53",
	      "empty currency page retains filtered and unfiltered counts");
	auto empty = page("2");
	Check(empty.at("rows").empty() && empty.at("total") == "0" && empty.at("held") == "0" && empty.at("matched") == "0",
	      "defined currency without holders has zero totals");
	Check(balances("4").status == 404, "player balances cannot substitute for a missing Content definition");
	Check(balances("").status == 400 && balances("-1").status == 400 && balances("1","","-1").status == 400,
	      "invalid currency selection and offset");
	auto storage = api::Storage(ctx, {{"mode","currency"},{"character","1"},{"offset",""}});
	Check(storage.status == 200 && json::parse(storage.body).at("rows") ==
	      json::array({json{{"currency","1"},{"amount","4294967295"}}}), "storage exposes only selected character balances");

	sql(ctx.Content(), "CREATE TABLE npc_types(id INT PRIMARY KEY,alt_currency_id INT)");
	sql(ctx.Content(), "CREATE TABLE tasks(id INT PRIMARY KEY,reward_point_type INT)");
	sql(ctx.Content(), "INSERT INTO npc_types VALUES(1,1),(2,1),(3,2),(4,0)");
	sql(ctx.Content(), "INSERT INTO tasks VALUES(1,1),(2,3),(3,2)");
	auto replacement = [&](std::string source, std::string target) {
		return api::CurrencyReplacement(ctx, {{"currency",source},{"target",target}});
	};
	Check(replacement("1","1").status == 400 && replacement("-1","2").status == 400 &&
	      replacement("1","").status == 400, "replacement requires distinct valid currencies");
	Check(replacement("4","2").status == 404 && replacement("1","4").status == 404,
	      "source and target must both exist in Content");
	auto none = replacement("2","1");
	Check(none.status == 200 && json::parse(none.body) == json{
	      {"currency","2"},{"target","1"},{"item","3"},{"npcs","1"},{"tasks","1"},{"balances","0"},
	      {"held","0"},{"collisions","0"},{"overflow","0"},{"examples",json::array()}},
	      "currency with no holders still reports its own content references");

	// Character 99 reaches exactly UINT32_MAX. Only larger sums overflow.
	// Character 8 holds the target alone and must not count as a collision.
	sql(ctx.db, "INSERT INTO character_alt_currency VALUES(1,2,4294967295),(2,2,1),(99,2,4294967291),(8,2,9)");
	sql(ctx.db, "INSERT INTO character_alt_currency SELECT seq+100,2,4294967292 FROM seq_1_to_10");
	const auto targetBefore = page("2");
	const auto preview = replacement("1","2");
	Check(preview.status == 200, "currency replacement preview available");
	const auto impact = json::parse(preview.body);
	Check(impact.at("currency") == "1" && impact.at("target") == "2" && impact.at("item") == "4" &&
	      impact.at("npcs") == "2" && impact.at("tasks") == "1" && impact.at("balances") == "53" &&
	      impact.at("held") == "8589934794", "replacement uses target item and source dependency counts");
	Check(impact.at("collisions") == "13" && impact.at("overflow") == "12",
	      "replacement distinguishes overlapping balances from actual overflow");
	const auto& examples = impact.at("examples");
	Check(examples.size() == 10 && examples.front() == json{{"character","1"},{"source","4294967295"},
	      {"target","4294967295"},{"combined","8589934590"}} && examples.at(1).at("character") == "2" &&
	      examples.at(2).at("character") == "101" && examples.back().at("character") == "108",
	      "replacement lists only first ten overflowing holders ordered by numeric character ID");
	Check(first == page("1") && last == page("1","","50") && targetBefore == page("2"),
	      "replacement preview preserves source and target balances");
}

void TestCurrencyAdjustments(WorkerContext& ctx)
{
	static_assert(hs::currency::ApplyDelta(UINT32_MAX, 1) == UINT32_MAX);
	static_assert(hs::currency::ApplyDelta(UINT32_MAX, -1) == UINT32_MAX - 1);
	static_assert(hs::currency::ApplyDelta(INT32_MAX, 1) == 2147483648u);
	static_assert(hs::currency::ApplyDelta(10, INT32_MIN) == 0);
	auto sql = [&](const std::string& statement) {
		if (!ctx.db.QueryDatabase(statement).Success()) throw std::runtime_error("currency adjustment fixture");
	};
	auto scalar = [&](const std::string& statement) {
		auto result = ctx.db.QueryDatabase(statement);
		if (!result.Success() || result.RowCount() != 1 || !result.begin()[0])
			throw std::runtime_error("currency adjustment assertion");
		return std::string(result.begin()[0]);
	};
	sql("ALTER TABLE character_data ADD account_id INT UNSIGNED NOT NULL DEFAULT 1");
	for (const auto& migration : DatabaseUpdate::CustomEntries()) {
		if (migration.version == 16 || migration.version == 42) sql(migration.sql);
	}
	sql(hs::lease::kCreateSql);
	hs::lease::DbStore leases(ctx.db);
	hs::lease::Holder holder{"fixture-zone", 7};
	hs::lease::AcquireRequest request;
	request.character_id = 9;
	request.account_id = 1;
	request.zone_id = 1;
	request.token = UINT64_MAX;
	auto acquire = [&] {
		hs::lease::HolderRow row;
		row.holder_id = holder.holder_id;
		row.epoch = holder.epoch;
		if (!leases.WriteHolder(row)) throw std::runtime_error("currency holder fixture");
		auto outcome = leases.Acquire(holder, request, 15);
		return !outcome.error && hs::lease::Takes(outcome.decision);
	};
	std::map<uint32_t, uint32_t> definitions{{1,3},{2,4}};
	auto deliver = [&] { return hs::currency::Deliver(ctx.db, holder, request, definitions); };
	auto balance = [&] {
		return scalar("SELECT COALESCE(MAX(amount),-1) FROM character_alt_currency WHERE char_id=9 AND currency_id=1");
	};
	auto account = [&](const std::string& character) {
		return api::CurrencyAccount(ctx, {{"currency","1"},{"character",character}});
	};
	auto latest = [&] {
		auto response = api::CurrencyHistory(ctx, {{"currency","1"},{"offset",""}});
		if (response.status != 200) throw std::runtime_error("currency history");
		return json::parse(response.body).at("rows").at(0);
	};
	hs::audit::Entry actor;
	actor.admin_id = 1;
	actor.admin_name = "fixture";
	auto adjustment = [](unsigned n, const char* op, const char* expected, const char* amount) {
		return json{{"currency","1"},{"item","3"},{"character","9"},{"name","Empty"},{"operation",op},
			{"expected",expected},{"amount",amount},{"reason","Operator's test"},
			{"request",fmt::format("00000000-0000-4000-8000-{:012d}", n)}};
	};
	auto queue = [&](const json& body) { return api::QueueCurrency(ctx, body, actor); };
	Check(json::parse(account("Empty").body) == json{{"currency","1"},{"item","3"},{"character","9"},{"name","Empty"},{"amount","0"}} &&
	      account("Deleted").status == 404 && account("Fixture").status == 409, "currency lookup requires one active character");
	auto add = adjustment(1, "add", "0", "4294967295");
	auto deleted = add;
	deleted["character"] = "2";
	deleted["name"] = "Deleted";
	deleted["operation"] = "subtract";
	deleted["expected"] = "4294967295";
	Check(queue(deleted).status == 409 && queue(adjustment(2,"add","4294967295","1")).status == 400 &&
	      queue(adjustment(3,"subtract","0","1")).status == 400, "refuse deleted or out-of-range currency adjustments");
	auto queued = queue(add);
	Check(queued.status == 200 && json::parse(queued.body).at("state") == "pending" && balance() == "-1" &&
	      latest().at("reason") == "Operator's test", "queue exact uint32 maximum without writing the player balance");
	auto changed = add;
	changed["amount"] = "1";
	Check(queue(add).body == queued.body && queue(changed).status == 409 && queue(adjustment(4,"add","0","1")).status == 409,
	      "same request reuses receipt, changed or overlapping request conflicts");
	actor.admin_id = 2;
	Check(queue(add).status == 409, "another actor cannot reuse a currency request");
	actor.admin_id = 1;
	Check(scalar("SELECT COUNT(*) FROM hs_audit_log WHERE action='currency.queue'") == "1" &&
	      scalar("SELECT COUNT(*) FROM hs_currency_adjustments") == "1", "duplicate requests create no extra audit or receipt");
	Check(!deliver() && acquire(), "currency delivery waits for an acquired lease");
	auto wrong = request;
	wrong.token--;
	Check(!hs::currency::Deliver(ctx.db, holder, wrong, definitions) && balance() == "-1", "reject wrong lease token");
	sql("UPDATE character_data SET account_id=2 WHERE id=9");
	Check(!deliver() && latest().at("state") == "pending", "ownership change blocks lease delivery");
	sql("UPDATE character_data SET account_id=1 WHERE id=9");
	sql("UPDATE hs_holders SET epoch=8 WHERE holder_id='fixture-zone'");
	Check(!deliver() && balance() == "-1", "superseded holder cannot adjust currency");
	holder.epoch = 8;
	request.token--;
	Check(acquire(), "replacement holder takes character lease");
	sql("UPDATE hs_holders SET heartbeat_at=NOW()-INTERVAL 60 SECOND WHERE holder_id='fixture-zone'");
	Check(!deliver() && balance() == "-1" && latest().at("state") == "pending", "expired heartbeat rolls back delivery");
	sql("UPDATE hs_holders SET heartbeat_at=NOW(3) WHERE holder_id='fixture-zone'");
	Check(!hs::currency::Deliver(ctx.db, holder, request, {}) && latest().at("state") == "pending",
	      "unavailable currency catalog preserves pending adjustments");
	sql("CREATE TRIGGER reject_receipt BEFORE UPDATE ON hs_currency_adjustments FOR EACH ROW "
	    "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='synthetic receipt failure'");
	Check(!deliver() && latest().at("state") == "pending" && balance() == "-1", "receipt failure rolls back currency insertion");
	sql("DROP TRIGGER reject_receipt");
	Check(deliver() && deliver() && balance() == "4294967295" && latest().at("state") == "applied" &&
	      latest().at("finished") != "", "delivery commits exactly once under the new holder");
	Check(json::parse(queue(add).body).at("state") == "applied" && balance() == "4294967295",
	      "replay after delivery returns the completed receipt");
	Check(queue(adjustment(5,"subtract","4294967295","4294967295")).status == 200 &&
	      deliver() && balance() == "-1" && latest().at("state") == "applied", "zero balance deletes the currency row");
	Check(queue(adjustment(6,"set","0","11")).status == 200, "queue adjustment for expiration");
	sql("UPDATE hs_currency_adjustments SET expires=UNIX_TIMESTAMP()-1 WHERE state='pending'");
	Check(latest().at("state") == "expired" && deliver() && latest().at("finished") != "" && balance() == "-1",
	      "expired adjustment never credits the player");
	Check(queue(adjustment(7,"set","0","12")).status == 200, "queue before rename");
	sql("UPDATE character_data SET name='Renamed' WHERE id=9");
	Check(deliver() && latest().at("state") == "stale" && balance() == "-1", "rename invalidates queued character identity");
	sql("UPDATE character_data SET name='Empty' WHERE id=9");
	definitions[1] = 44;
	Check(queue(adjustment(8,"set","0","13")).status == 200 && deliver() &&
	      latest().at("state") == "stale" && balance() == "-1", "changed zone currency mapping refuses delivery");
	definitions[1] = 3;
	Check(queue(adjustment(9,"add","0","1")).status == 200, "queue before balance changes");
	sql("INSERT INTO character_alt_currency VALUES(9,1,15)");
	Check(deliver() && latest().at("state") == "stale" && balance() == "15" &&
	      queue(adjustment(10,"set","0","2")).status == 409, "balance drift blocks delivery and stale requests");
	Check(queue(adjustment(11,"subtract","15","4")).status == 200 && deliver() && balance() == "11",
	      "existing balance updates by the queued amount");
}

void TestCrashArchive(WorkerContext& ctx)
{
	auto sql = [&](const std::string& query) {
		if (!ctx.db.QueryDatabase(query).Success()) throw std::runtime_error("crash archive fixture");
	};
	hs::audit::Entry staff;
	staff.admin_id = 1;
	staff.admin_name = "fixture";

	bool found = false;
	for (const auto& migration : DatabaseUpdate::CustomEntries()) {
		if (migration.version != 43) continue;
		found = true;
		Check(migration.phase == MigrationPhase::Expand && !migration.content_schema_update, "archive expand phase");
		sql(migration.sql);
		sql(migration.sql);
	}
	Check(found, "archive migration present");
	sql("DELETE FROM hs_crash_archive");

	auto status = [&](const json& input) { return api::CrashArchive(ctx, input, staff).status; };
	auto get = [&](const json& input) {
		const auto response = api::CrashArchive(ctx, input, staff);
		Check(response.status == 200, "GET status");
		json body = json::parse(response.body, nullptr, false);
		Check(body.is_object() && body.size() == 2 && body.contains("rows") && body["rows"].is_array() &&
			body.contains("more") && body["more"].is_boolean(), "GET shape");
		return body;
	};
	auto row = [](uint64_t id, const std::string& fp, const std::string& version = "1.2.3+789") {
		return json{{"id", id}, {"server_version", version}, {"fingerprint", fp},
			{"created_at", "2026-01-15 10:30:00"}, {"resolved", 0u}};
	};
	auto load = [](const json& rows) {
		return json{{"action", "import"}, {"rows", rows}, {"reason", "fixture import"}};
	};
	auto act = [](const char* action, const std::string& fp, const json& before) {
		return json{{"action", action}, {"fingerprint", fp}, {"before", before}, {"reason", "fixture decision"}};
	};
	const std::string a(32, 'a'), b(32, 'b');

	Check(get(json::object()) == json{{"rows", json::array()}, {"more", false}}, "empty list");
	Check(get({{"offset", "0"}})["rows"].empty(), "empty offset");
	for (const json& input : std::vector<json>{
		json::array(), {{"unknown", "x"}}, {{"offset", 0}}, {{"offset", "-1"}}, {{"offset", "x"}},
		{{"offset", "999999999999999999999999"}}, {{"fingerprint", ""}}, {{"fingerprint", std::string(32, 'A')}},
		{{"fingerprint", a}, {"offset", "0"}}}) {
		Check(status(input) == 400, "invalid GET");
	}

	auto unclassified = row(4, "");
	unclassified["resolved"] = 1u;
	const json original = json::array({row(1, a), row(2, a, "1.3.0"), row(3, b), unclassified});
	Check(status(load(original)) == 200, "import, including empty fingerprint");
	Check(status(load(original)) == 200, "idempotent reimport");
	const json initial = get(json::object())["rows"];
	Check(initial.size() == 4 && initial[0]["id"] == 4 && initial[0]["resolved"] == 1, "source state kept");
	const json group = get({{"fingerprint", a}})["rows"];
	Check(group.size() == 2 && group[0]["id"] == 1 && group[1]["id"] == 2, "filter ascending across releases");
	Check(group[0] == json{{"id", 1}, {"server_version", "1.2.3+789"}, {"fingerprint", a},
		{"created_at", "2026-01-15 10:30:00"}, {"resolved", 0}, {"revision", 0}}, "exact row");
	const json release_page = get({{"server_version", "1.3.0"}});
	Check(release_page["rows"].size() == 1 && release_page["rows"][0]["id"] == 2,
	      "exact release archive filter");
	Check(get({{"server_version", "1.3.0"}, {"offset", "0"}})["rows"] == release_page["rows"],
	      "exact release first page");
	Check(status({{"server_version", "1.3.0"}, {"fingerprint", a}}) == 400,
	      "release and fingerprint filters cannot combine");
	Check(status({{"server_version", "../bad"}}) == 400, "unsafe release rejected");
	// Each bad row follows a valid new one: neither may be stored.
	const std::vector<std::pair<const char*, json>> mutations{
		{"id", 0u}, {"id", -1}, {"id", 1.5}, {"id", "11"}, {"id", true}, {"id", 9007199254740992ULL},
		{"server_version", "1..2"}, {"server_version", "1.2(3)"}, {"server_version", ""},
		{"server_version", std::string(51, '1')}, {"server_version", 1},
		{"fingerprint", std::string(32, 'A')}, {"fingerprint", "abc"}, {"fingerprint", nullptr},
		{"created_at", "2026-02-30 00:00:00"}, {"created_at", "2026-01-01T00:00:00"}, {"created_at", 0},
		{"resolved", 2u}, {"resolved", false}, {"resolved", "0"}, {"report", "raw report body"}};
	for (const auto& [key, value] : mutations) {
		auto bad = row(11, b);
		bad[key] = value;
		Check(status(load(json::array({row(10, b), bad}))) == 400, "invalid import row");
	}
	auto missing = row(11, b);
	missing.erase("created_at");
	Check(status(load(json::array({missing}))) == 400, "missing row key");
	Check(status(load(json::array({1}))) == 400, "non-object row");
	Check(status(load(json::object())) == 400, "rows not array");
	Check(status(load(json::array())) == 400, "zero rows");
	Check(status(load(json::array({row(10, b), row(10, b)}))) == 400, "duplicate input");
	json excess = json::array();
	for (uint64_t id = 200; id <= 300; ++id) excess.push_back(row(id, b));
	Check(status(load(excess)) == 400, "101 rows");

	const json valid = load(json::array({row(10, b)}));
	for (const auto& [key, value] : std::vector<std::pair<const char*, json>>{
		{"report", "raw"}, {"action", "delete"}, {"action", 1}, {"reason", "   "},
		{"reason", std::string(201, 'x')}, {"reason", 1}}) {
		auto bad = valid;
		bad[key] = value;
		Check(status(bad) == 400, "invalid POST");
	}
	for (int invalid = 0; invalid < 3; ++invalid) {
		auto who = staff;
		if (invalid == 0) who.admin_id.reset();
		if (invalid == 1) who.admin_id = 0;
		if (invalid == 2) who.admin_name.clear();
		for (const auto& input : {valid, act("resolve", a, group)}) {
			const auto code = api::CrashArchive(ctx, input, who).status;
			Check(code == 400 || code == 403, "invalid actor");
		}
	}
	Check(status(load(json::array({row(20, b), row(1, a, "9.9.9")}))) == 409, "source conflict");
	Check(get(json::object())["rows"] == initial, "rejected writes leave no rows or changes");
	const auto single_group = get({{"fingerprint", b}})["rows"];
	const auto one = single_group[0];
	const json decide = {{"action", "resolve"}, {"reason", "single fixture decision"},
	                     {"id", one["id"]}, {"before", one}};
	Check(status(decide) == 200, "single record resolve");
	Check(status(decide) == 409, "stale single record resolve");
	auto resolved_one = get({{"fingerprint", b}})["rows"];
	Check(resolved_one.size() == 1 && resolved_one[0]["resolved"] == 1 &&
	      resolved_one[0]["revision"] == 1, "single resolve changes selected record");
	auto reopen_one = resolved_one[0];
	Check(status({{"action", "reopen"}, {"reason", "single fixture reopen"},
	              {"id", reopen_one["id"]}, {"before", reopen_one}}) == 200,
	      "single record reopen");
	auto current_group = get({{"fingerprint", b}})["rows"];
	Check(current_group[0]["resolved"] == 0 && current_group[0]["revision"] == 2,
	      "single reopen advances only selected record");

	// Membership changes after the snapshot.
	Check(status(load(json::array({row(5, a, "1.4.0")}))) == 200, "new group member");
	Check(status(act("resolve", a, group)) == 409, "stale membership");
	const json open = get({{"fingerprint", a}})["rows"];
	auto stale = open;
	stale[0]["revision"] = 9999u;
	Check(status(act("resolve", a, stale)) == 409, "stale revision");
	auto wrong_type = open;
	wrong_type[0]["revision"] = 0.0; // compares equal to 0 in nlohmann::json
	const auto code = status(act("resolve", a, wrong_type));
	Check(code == 400 || code == 409, "before types are exact");
	Check(status(act("resolve", a, json::array({{{"id", 1u}}}))) == 400, "incomplete before");
	Check(status(act("resolve", "", json::array())) == 400, "empty resolve fingerprint");
	Check(status(act("reopen", "", json::array())) == 400, "empty reopen fingerprint");
	Check(status(act("reopen", a, open)) == 409, "reopen no-op");
	Check(get({{"fingerprint", a}})["rows"] == open, "failures do not mutate");

	const json other = get({{"fingerprint", b}})["rows"];
	Check(status(act("resolve", a, open)) == 200, "resolve");
	const json resolved = get({{"fingerprint", a}})["rows"];
	Check(resolved.size() == 3, "resolved membership");
	for (const auto& item : resolved) Check(item["resolved"] == 1 && item["revision"] == 1, "group resolved");
	Check(get({{"fingerprint", b}})["rows"] == other, "other group unchanged");
	Check(status(act("resolve", a, resolved)) == 409, "resolve no-op");
	Check(status(load(original)) == 200, "reimport after resolve");
	Check(get({{"fingerprint", a}})["rows"] == resolved, "decision survives reimport");
	auto changed_source = row(1, a);
	changed_source["resolved"] = 1u; // matches current state, not immutable source state
	Check(status(load(json::array({changed_source}))) == 409, "source state immutable");
	Check(status(act("reopen", a, open)) == 409, "old snapshot");
	Check(status(act("reopen", a, resolved)) == 200, "reopen");
	for (const auto& reopened = get({{"fingerprint", a}}); const auto& item : reopened["rows"]) {
		Check(item["resolved"] == 0 && item["revision"] == 2, "group reopened");
	}

	for (const char* action : {"crashes.resolve", "crashes.reopen"}) {
		auto result = ctx.db.QueryDatabase(fmt::format(
			"SELECT COUNT(*) FROM {}hs_audit_log WHERE action='{}' "
			"AND target_type='hs_crash_archive' AND target_key='{}' "
			"AND admin_id=1 AND admin_name='fixture' "
			"AND JSON_UNQUOTE(JSON_EXTRACT(`after`,'$.reason'))='fixture decision' "
			"AND JSON_LENGTH(`after`,'$.ids')=3 AND JSON_CONTAINS(`after`,'[1,2,5]','$.ids')",
			hs::db::Split() ? "fixture_logs." : "", action, a));
		Check(result.Success() && result.begin()[0] && std::string(result.begin()[0]) != "0",
		      "archive decision audited");
	}

	// Paging and the 100-row import boundary.
	sql("DELETE FROM hs_crash_archive");
	json batch = json::array();
	for (uint64_t id = 1; id <= 100; ++id) batch.push_back(row(id, b));
	Check(status(load(batch)) == 200, "100 rows");
	for (int offset : {0, 50}) {
		const json page = get({{"offset", std::to_string(offset)}});
		Check(page["rows"].size() == 50 && page["more"] == (offset == 0), "page size and more");
		for (size_t i = 0; i < page["rows"].size(); ++i) {
			Check(page["rows"][i]["id"] == 100 - offset - static_cast<int>(i), "descending ids");
		}
	}

	// Empty-input MD5 marker.
	sql("DELETE FROM hs_crash_archive");
	const std::string marker = "d41d8cd98f00b204e9800998ecf8427e";
	Check(status(load(json::array({row(1, marker), row(2, marker), row(3, a)}))) == 200, "marker import");
	const json stored = get(json::object())["rows"];
	Check(stored.size() == 3, "marker rows stored");
	for (const auto& r : stored) {
		if (r["id"] != 3) Check(r["fingerprint"] == "", "marker stored empty");
	}
	Check(status({{"fingerprint", marker}}) == 400, "marker filter rejected");
	const json before = get({{"fingerprint", a}})["rows"];
	Check(status(act("resolve", marker, before)) == 400, "marker resolve refused");
	Check(status(act("resolve", a, before)) == 200, "same before is valid");

	// Fingerprint cap: 1000 accepted, 1001 rejected.
	sql("DELETE FROM hs_crash_archive");
	auto seed = [&](int id) {
		sql(fmt::format("INSERT INTO hs_crash_archive(id,server_version,fingerprint,created_at,source_resolved,"
			"resolved,revision) VALUES({},'1.0','{}','2026-01-01 00:00:00',0,0,0)", id, a));
	};
	for (int id = 1; id <= 1000; ++id) seed(id);
	const json full = get({{"fingerprint", a}})["rows"];
	Check(full.size() == 1000 && full[0]["id"] == 1 && full[999]["id"] == 1000, "1000-row group");
	seed(1001);
	const auto overflow = status({{"fingerprint", a}});
	Check(overflow >= 400 && overflow < 500, "GET overflow rejected");
	const auto write = status(act("resolve", a, full));
	Check(write >= 400 && write < 500, "resolve overflow rejected");
	sql("DELETE FROM hs_crash_archive");
}

void TestCrashes(WorkerContext& ctx)
{
	auto sql = [&](const std::string& query) {
		if (!ctx.db.QueryDatabase(query).Success()) throw std::runtime_error("crash fixture");
	};
	hs::audit::Entry staff;
	staff.admin_id = 1;
	staff.admin_name = "fixture";
	auto list = [&](const std::string& state = "", const std::string& q = "") {
		auto response = api::Crashes(ctx, {{"state",state},{"q",q},{"offset",""}}, staff);
		if (response.status != 200) throw std::runtime_error("crash lookup");
		return json::parse(response.body).at("rows");
	};
	auto edit = [&](const json& before, const std::string& action, const std::string& reason = "reviewed") {
		return api::Crashes(ctx, {{"before",before},{"action",action},{"reason",reason}}, staff).status;
	};
	for (const auto& migration : DatabaseUpdate::CustomEntries()) {
		if (migration.version == 34) sql(migration.sql);
	}
	Check(api::Crashes(ctx, json::object(), staff).status == 503, "triage unavailable before migration");
	for (const auto& migration : DatabaseUpdate::CustomEntries()) {
		if (migration.version != 41) continue;
		Check(migration.phase == MigrationPhase::Expand && !migration.content_schema_update, "triage expand phase");
		sql(migration.sql);
		sql(migration.sql);
	}
	sql("INSERT INTO hs_process_events(id,`at`,process,kind,`signal`,detail) VALUES"
	    "(1,NOW(),'quiet','exit',0,NULL),(2,NOW(),'other','start',0,NULL),"
	    "(3,NOW(),'world','crash',6,'broken private JSON'),"
	    "(4,NOW(),'login','crash',6,JSON_OBJECT('release','private','core','private')),"
	    "(100,NOW(),'breadcrumb','crash',0,JSON_OBJECT('breadcrumb',CAST(JSON_OBJECT('signal',11,'stack','private') AS CHAR))),"
	    "(101,NOW(),'bad-breadcrumb','crash',0,JSON_OBJECT('breadcrumb','not JSON')),"
	    "(102,NOW(),'bad-signal','crash',0,JSON_OBJECT('breadcrumb',CAST(JSON_OBJECT('signal',1000) AS CHAR))),"
	    "(9007199254740993,NOW(),'test%_','give_up',11,JSON_OBJECT('release',REPEAT('a',40),'core','private'))");
	auto rows = list("open");
	Check(rows.size() == 6 && rows.dump().find("private") == std::string::npos &&
	      rows.at(0).at("id") == "9007199254740993" && rows.at(0).at("signal") == "11" &&
	      rows.at(1).at("id") == "102" && rows.at(1).at("signal") == "0" &&
	      rows.at(2).at("id") == "101" && rows.at(2).at("signal") == "0" &&
	      rows.at(3).at("id") == "100" && rows.at(3).at("signal") == "11" &&
	      rows.at(4).at("release") == "" && rows.at(5).at("release") == "", "metadata only, valid release IDs and sanitized breadcrumb signals");
	const std::string report_id(32, 'a');
	const auto report_root = std::filesystem::temp_directory_path() /
		("hs-crashes-api-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	const auto report_dir = report_root / "logs" / "crashes";
	std::filesystem::create_directories(report_dir);
	{
		std::ofstream report(report_dir / ("crash-" + report_id + ".log"), std::ios::binary);
		report << "synthetic event-matched report\nframe.cpp:42\n";
	}
	sql("INSERT INTO hs_process_events(id,`at`,process,kind,detail) VALUES"
	    "(103,NOW(),'report-test','crash',JSON_OBJECT('crash_id',REPEAT('a',32)))");
	const auto local_report = api::Crashes(ctx, {{"report", "103"}}, staff, report_root.string());
	const auto old_report = api::Crashes(ctx, {{"report", "3"}}, staff, report_root.string());
	Check(local_report.status == 200 && json::parse(local_report.body).at("available") == true &&
	      json::parse(local_report.body).at("text").get<std::string>().find("frame.cpp:42") != std::string::npos &&
	      old_report.status == 200 && json::parse(old_report.body).at("available") == false,
	      "event-matched local report uses configured server root and reports unavailable older events");
	sql("DELETE FROM hs_process_events WHERE id=103");
	std::filesystem::remove_all(report_root);
	auto matching = api::Crashes(ctx, {{"release","aaaa"}}, staff);
	Check(matching.status == 200 && json::parse(matching.body).at("rows").size() == 1 &&
	      api::Crashes(ctx, {{"release","%"}}, staff).status == 400, "release prefix uses validated IDs");
	auto selected = rows.at(0);
	Check(selected.at("id") == "9007199254740993" && list("","%_").size() == 1 && list("resolved").empty(),
	      "exact crash ID and literal process filter");
	auto bad = selected;
	bad["id"] = "09007199254740993";
	Check(edit(bad,"resolve") == 400 && edit(selected,"resolve"," ") == 400 &&
	      edit(selected,"resolve",std::string(201,'a')) == 400 && edit(selected,"remove") == 400,
	      "reject bad IDs, actions and reasons");
	Check(edit(selected,"reopen") == 409 && edit(selected,"resolve") == 200 && edit(selected,"resolve") == 409,
	      "resolve once from current revision");
	auto resolved = list("resolved").at(0);
	Check(resolved.at("revision") == "1" && resolved.at("actor") == "fixture" &&
	      resolved.at("reason") == "reviewed" && edit(resolved,"reopen") == 200, "reopen with reviewer");
	Check(list("open").at(0).at("revision") == "2" && edit(selected,"resolve") == 409,
	      "reopen does not make an old selection current");
	auto audit = ctx.db.QueryDatabase("SELECT DISTINCT action FROM hs_audit_log WHERE result='ok' "
		"AND action IN ('crashes.resolve','crashes.reopen') AND target_key='9007199254740993'");
	Check(audit.Success() && audit.RowCount() == 2, "triage decisions audited");
	auto history = [&](const std::string& id, const std::string& offset = "") {
		return api::Crashes(ctx, {{"history", id}, {"offset", offset}}, staff);
	};
	const std::string key = "9007199254740993";
	const auto decisions = json::parse(history(key).body);
	const auto& changes = decisions.at("rows");
	Check(changes.size() == 2 && changes.at(0).at("state") == "open" && changes.at(0).at("revision") == "2" &&
	      changes.at(1).at("state") == "resolved" && changes.at(1).at("actor") == "fixture" &&
	      changes.at(1).at("reason") == "reviewed" && changes.at(1).contains("changedAt") &&
	      changes.at(0).size() == 5 && decisions.at("more") == false, "exact event history newest first");
	Check(history("0" + key).status == 400 && history("18446744073709551616").status == 400 &&
	      history(key,"-1").status == 400 && history("").status == 400, "invalid decision history request");
	Check(json::parse(history("4").body).at("rows").empty() && json::parse(history("1").body).at("rows").empty(),
	      "decisions scoped to selected crash");
	for (int i = 3; i <= 51; ++i)
		sql(fmt::format("INSERT INTO hs_crash_actions(event_id,revision,actor_id,actor,reason,state,`at`) "
		                "VALUES({},{},1,'fixture','check','open',UNIX_TIMESTAMP())", key, i));
	const auto first = json::parse(history(key).body);
	const auto next = json::parse(history(key, "50").body);
	Check(first.at("rows").size() == 50 && first.at("more") == true && next.at("rows").size() == 1 &&
	      next.at("more") == false && next.at("rows").at(0).at("revision") == "1", "paged decision history");
	sql("DELETE FROM hs_crash_actions WHERE event_id=" + key + " AND revision>2");
	sql("DELETE FROM hs_process_events WHERE id IN(100,101,102)");
	const std::string release(40, 'a');
	auto report = [&](json input) {
		auto response = api::Crashes(ctx, input, staff);
		Check(response.status == 200 && response.body.find("private") == std::string::npos,
		      "crash release report only returns projected fields");
		return json::parse(response.body);
	};
	for (const auto& bad : json::array({
		{{"group","node"}}, {{"group","release"},{"history",key}}, {{"group","release"},{"offset","-1"}},
		{{"group","release"},{"exact_release",release}}, {{"release","aa"},{"exact_release",release}},
		{{"exact_release",""}}, {{"exact_release","aaa"}}, {{"exact_release",std::string(40, 'A')}},
		{{"exact_release",release+"-dev-"}}, {{"exact_release",release+"-dev-"+std::string(65, 'a')}},
		{{"exact_release",release+"-dev-%"}}, {{"exact_release",release+"\n"}}
	})) Check(api::Crashes(ctx, bad, staff).status == 400, "reject invalid or ambiguous crash grouping");

	sql("UPDATE hs_process_events SET `at`=FROM_UNIXTIME(1700000000) WHERE id=" + key);
	sql("INSERT INTO hs_process_events(id,`at`,process,kind,detail) VALUES"
	    "(5,FROM_UNIXTIME(1700000100),'world','crash',JSON_OBJECT('release',REPEAT('a',40))),"
	    "(6,FROM_UNIXTIME(1700000200),'world','crash',JSON_OBJECT('release',CONCAT(REPEAT('a',40),'-dev-A'))),"
	    "(7,FROM_UNIXTIME(1700000200),'world','crash',JSON_OBJECT('release',CONCAT(REPEAT('a',40),'-dev-a'))),"
	    "(8,NOW(),'world','crash',JSON_OBJECT('release',CONCAT(REPEAT('a',40),CHAR(10)))),"
	    "(9,NOW(),'world','crash',NULL),"
	    "(10,NOW(),'world','crash',JSON_OBJECT('release',CONCAT(REPEAT('a',40),'-dev-',REPEAT('a',65))))");
	sql("INSERT INTO hs_crash_actions(event_id,revision,actor_id,actor,reason,state,`at`) "
	    "VALUES(5,1,1,'fixture','check','resolved',UNIX_TIMESTAMP())");
	{
		const std::string a(64, 'a'), b(64, 'b'), c(64, 'c'), zero(64, '0');

		sql("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.stack_key',REPEAT('a',64)) WHERE id IN(5,6)");
		// Assumes detail is unconstrained text, as the JSON_VALID guard implies.
		sql("UPDATE hs_process_events SET detail=CONCAT('{\"stack_key\":\"',REPEAT('a',64),'\"') WHERE id=9");

		for (const char* invalid : {"CONCAT(REPEAT('a',64),CHAR(10))", "REPEAT('A',64)",
		                            "REPEAT('a',63)", "REPEAT('a',65)", "''", "1"}) {
			sql(std::string("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.stack_key',") +
			    invalid + ") WHERE id=7");
			const auto body = report({{"group","stack"}});
			Check(body.at("rows").size() == 1 && body.at("rows").at(0).at("stack") == a &&
			      body.at("rows").at(0).at("total") == "2" && body.at("more") == false,
			      "invalid and malformed stack keys are excluded");
		}

		const auto group = report({{"group","stack"}}).at("rows").at(0);
		Check(group.at("open") == "1" && group.at("resolved") == "1" &&
		      std::stoll(group.at("firstAt").get<std::string>()) == 1700000100 &&
		      std::stoll(group.at("lastAt").get<std::string>()) == 1700000200,
		      "stack aggregate spans releases and uses latest state");

		const auto found = report({{"exact_stack",a}});
		Check(found.at("stack") == a && found.at("more") == false && found.at("rows").size() == 2 &&
		      found.at("rows").at(0).at("id") == "6" && found.at("rows").at(1).at("id") == "5" &&
		      found.at("rows").at(0).at("release") == release+"-dev-A" &&
		      found.at("rows").at(1).at("release") == release,
		      "exact stack returns matching ids newest first");
		for (const auto& row : found.at("rows"))
			Check(row.size() == 15 && !row.contains("detail") && !row.contains("stack") &&
			      !row.contains("stack_key"), "exact stack keeps the ordinary projection");

		const auto paged = report({{"exact_stack",a},{"offset","1"}}).at("rows");
		Check(paged.size() == 1 && paged.at(0).at("id") == "5", "exact stack honors offset");
		Check(report({{"exact_stack",b}}).at("rows").empty(), "absent stack is empty");

		// Ordering: count, then lastAt, then stack. Also covers give_up.
		sql("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.stack_key',REPEAT('c',64)) WHERE id=8");
		sql("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.stack_key',REPEAT('b',64)) WHERE id=10");
		sql("INSERT INTO hs_process_events(id,`at`,process,kind,detail) VALUES"
		    "(11,FROM_UNIXTIME(1700000300),'world','give_up',JSON_OBJECT('stack_key',REPEAT('0',64)))");
		const auto ordered = report({{"group","stack"}}).at("rows");
		Check(ordered.size() == 4 && ordered.at(0).at("stack") == a && ordered.at(1).at("stack") == b &&
		      ordered.at(2).at("stack") == c && ordered.at(3).at("stack") == zero,
		      "stack groups have stable ordering");

		for (const auto& bad : json::array({
			{{"exact_stack",""}}, {{"exact_stack",std::string(63, 'a')}}, {{"exact_stack",std::string(65, 'a')}},
			{{"exact_stack",std::string(64, 'A')}}, {{"exact_stack",std::string(64, 'g')}},
			{{"exact_stack",a+"\n"}}, {{"exact_stack","' OR 1=1 --"}},
			{{"exact_stack",a},{"group","stack"}}, {{"exact_stack",a},{"group","release"}},
			{{"exact_stack",a},{"release","aa"}}, {{"exact_stack",a},{"q","x"}},
			{{"exact_stack",a},{"state","open"}}, {{"exact_stack",a},{"history",key}},
			{{"exact_stack",a},{"exact_release",release}}, {{"exact_stack",a},{"offset","-1"}},
			{{"group","stack"},{"release","aa"}}, {{"group","stack"},{"q","x"}},
			{{"group","stack"},{"state","open"}}, {{"group","stack"},{"history",key}},
			{{"group","stack"},{"exact_release",release}}, {{"group","stack"},{"offset","4294967296"}}
		})) Check(api::Crashes(ctx, bad, staff).status == 400, "reject invalid stack query");

		{
			const auto result = report({{"group","release"}});
			const auto check = [&](const std::string& id, const char* stacks, const char* resolved) {
				bool found = false;
				for (const auto& row : result.at("rows")) {
					if (row.at("release") != id) continue;
					found = true;
					Check(row.at("stacks") == stacks, "unique release stacks");
					Check(row.at("resolvedStacks") == resolved, "fully resolved release stacks");
				}
				Check(found, "stack release exists");
			};
			check(release, "1", "1"); // also has an unknown key
			check(release + "-dev-A", "1", "0");
			check(release + "-dev-a", "0", "0"); // invalid stack key
		}

		{
			sql("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.release',REPEAT('a',40)) WHERE id=6");
			const auto mixed = report({{"group", "release"}});
			// Restore before asserting, so a failed Check cannot leave event 6 changed.
			sql("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.release','" + release + "-dev-A') WHERE id=6");

			bool ok = false;
			for (const auto& row : mixed.at("rows")) {
				if (row.at("release") == std::string(40, 'a'))
					ok = row.at("stacks") == "1" && row.at("resolvedStacks") == "0";
			}
			Check(ok, "mixed release: expected stacks=1, resolvedStacks=0");
		}

		{
			const std::string d(64, 'd'), e(64, 'e');
			sql("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.stack_key',REPEAT('d',64)) WHERE id IN(5,6)");
			sql("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.stack_key',REPEAT('e',64)) WHERE id=7");

			auto rowsFor = [&](const std::string& stack) { return report({{"exact_stack",stack}}).at("rows"); };
			auto request = [&](const char* action, const std::string& stack, const json& before) {
				return json{{"action",action},{"stack",stack},{"reason","reviewed"},{"before",before}};
			};
			auto status = [&](const json& input) { return api::Crashes(ctx, input, staff).status; };
			auto auditRows = [&] {
				auto result = ctx.db.QueryDatabase(
					"SELECT COUNT(*) FROM hs_audit_log WHERE result='ok' AND target_type='hs_process_events' "
					"AND action IN ('crashes.resolve_stack','crashes.reopen_stack') AND target_key IN ('5','6') "
					"AND JSON_VALUE(`after`,'$.stack')=REPEAT('d',64)");
				Check(result.Success() && result.RowCount() == 1, "stack audit query");
				return std::stoi(result.begin()[0]);
			};

			const json initial = rowsFor(d);
			const json other = rowsFor(e);
			Check(initial.size() == 2 && initial.at(0).at("id") == "6" && initial.at(0).at("state") == "open" &&
			      initial.at(0).at("revision") == "0" && initial.at(1).at("id") == "5" &&
			      initial.at(1).at("state") == "resolved" && initial.at(1).at("revision") == "1" &&
			      other.size() == 1 && other.at(0).at("id") == "7" && other.at(0).at("state") == "open",
			      "group action fixture is mixed with an unrelated open group");

			const json valid = request("resolve_stack", d, initial);
			json invalid = json::array();
			for (const json& key : json::array({std::string(63,'d'), std::string(65,'d'), std::string(64,'D'),
			                                    std::string(64,'g'), 1})) {
				json input = valid;
				input["stack"] = key;
				invalid.push_back(input);
			}
			std::string longReason;
			for (int index = 0; index < 67; ++index) longReason += "\xE2\x82\xAC";
			for (const json& reason : json::array({"", "   ", longReason, 1})) {
				json input = valid;
				input["reason"] = reason;
				invalid.push_back(input);
			}
			json tooMany = json::array();
			for (int index = 0; index < 1001; ++index) tooMany.push_back(initial.at(0));
			json numericField = initial, extraField = initial, missingField = initial;
			numericField.at(0)["revision"] = 0;
			extraField.at(0)["extra"] = "x";
			missingField.at(0).erase("revision");
			for (const json& before : json::array({json::array(), json::object(), tooMany,
			                                      numericField, extraField, missingField}))
				invalid.push_back(request("resolve_stack", d, before));
			invalid.push_back(request("close_stack", d, initial));
			json extraKey = valid;
			extraKey["extra"] = "x";
			invalid.push_back(extraKey);
			json noReason = valid;
			noReason.erase("reason");
			invalid.push_back(noReason);
			for (const json& input : invalid)
				Check(status(input) == 400, "reject invalid group action shape, action, key or reason");

			json reordered = json::array({initial.at(1), initial.at(0)});
			json omitted = json::array({initial.at(0)});
			json added = initial;
			added.push_back(other.at(0));
			json altered = initial;
			altered.at(0)["revision"] = "99";
			for (const json& before : json::array({reordered, omitted, added, altered}))
				Check(status(request("resolve_stack", d, before)) == 409, "reject mismatched group snapshot");
			Check(status(request("reopen_stack", e, other)) == 409, "reject no-op group action");
			Check(rowsFor(d) == initial && rowsFor(e) == other, "rejected group actions change nothing");

			const auto auditBefore = auditRows();
			std::string maxReason;
			for (int index = 0; index < 66; ++index) maxReason += "\xE2\x82\xAC";
			maxReason += "ok";
			json resolveInput = valid;
			resolveInput["reason"] = maxReason;
			const auto resolveResponse = api::Crashes(ctx, resolveInput, staff);
			Check(resolveResponse.status == 200 &&
			      json::parse(resolveResponse.body).at("message").is_string(),
			      "mixed group resolves with a 200 byte reason");
			const json resolved = rowsFor(d);
			Check(resolved.size() == 2 && resolved.at(0).at("state") == "resolved" &&
			      resolved.at(0).at("revision") == "1" && resolved.at(1) == initial.at(1),
			      "resolve updates only the open event");
			const auto auditResolved = auditRows();
			Check(auditResolved == auditBefore + 1, "group resolve is audited");

			Check(status(valid) == 409, "reject stale group retry");
			Check(status(request("resolve_stack", d, resolved)) == 409, "reject already resolved group");
			Check(rowsFor(d) == resolved, "rejected retries retain revisions");

			Check(status(request("reopen_stack", d, resolved)) == 200, "reopen group across releases");
			const json reopened = rowsFor(d);
			Check(reopened.size() == 2 && reopened.at(0).at("state") == "open" &&
			      reopened.at(0).at("revision") == "2" && reopened.at(1).at("state") == "open" &&
			      reopened.at(1).at("revision") == "2", "reopen advances both events");
			Check(auditRows() == auditResolved + 2, "group reopen is audited");
			Check(rowsFor(e) == other, "group actions leave unrelated events untouched");

			sql("DELETE FROM hs_crash_actions WHERE (event_id=5 AND revision>1) OR (event_id=6 AND revision>0)");
			Check(rowsFor(d) == initial, "group action fixture decisions restored");
		}

		// Restore the fixture for the release tests.
		sql("DELETE FROM hs_process_events WHERE id=11");
		sql("UPDATE hs_process_events SET detail=JSON_REMOVE(detail,'$.stack_key') WHERE id IN(5,6,7,8,10)");
		sql("UPDATE hs_process_events SET detail=NULL WHERE id=9");
	}

	const auto groups = report({{"group","release"},{"release","aa"}}).at("rows");
	Check(groups.size() == 3 && groups.at(0).at("release") == release+"-dev-A" &&
	      groups.at(1).at("release") == release+"-dev-a" &&
	      groups.at(2) == json{{"release",release},{"total","2"},{"open","1"},{"resolved","1"},
	                           {"firstAt","1700000000"},{"lastAt","1700000100"},{"stacks","0"},{"resolvedStacks","0"}},
	      "release counts include give_up, use latest decision and distinguish development builds");
	const auto unknown = report({{"group","release"}}).at("rows");
	Check(unknown.size() == 4 && unknown.at(0).at("release") == "" && unknown.at(0).at("total") == "5" &&
	      report({{"exact_release","unknown"}}).at("rows").size() == 5,
	      "invalid and missing releases share a drilldown without clean exits");
	Check(report({{"exact_release",release}}).at("rows").size() == 2 &&
	      report({{"exact_release",release},{"q","world"},{"state","resolved"}}).at("rows").at(0).at("id") == "5" &&
	      report({{"exact_release",release+"-dev-A"}}).at("rows").size() == 1 &&
	      report({{"group","release"},{"state","resolved"}}).at("rows").at(0).at("total") == "1",
	      "exact crash release drilldown preserves process and state filters");
	for (int i = 0; i < 51; ++i)
		sql(fmt::format("INSERT INTO hs_process_events(id,`at`,process,kind,detail) VALUES"
		                "({},FROM_UNIXTIME(1700000000),'paged','crash',JSON_OBJECT('release',LPAD({},40,'0')))",
		                100 + i, i));
	const auto page1 = report({{"group","release"},{"q","paged"}});
	const auto page2 = report({{"group","release"},{"q","paged"},{"offset","50"}});
	Check(page1.at("rows").size() == 50 && page1.at("more") == true && page2.at("rows").size() == 1 &&
	      page2.at("more") == false && page2.at("rows").at(0).at("release") == std::string(38,'0') + "50",
	      "crash summary pagination is deterministic across equal timestamps");
	sql("DELETE FROM hs_process_events WHERE id=3");
	Check(edit(rows.at(2),"resolve") == 409, "retired crash cannot be resolved");
}

json LootSetting(WorkerContext& ctx)
{
	auto settings = json::parse(api::PlayerEvents(ctx, {{"action","settings"}}, {}).body);
	for (const auto& row : settings.at("rows")) if (row.at("id") == "14") return row;
	throw std::runtime_error("missing loot setting");
}

void TestEventRouting(WorkerContext& ctx)
{
	Check(ctx.db.QueryDatabase("ALTER TABLE player_event_log_settings ENGINE=InnoDB").Success() &&
	      ctx.db.QueryDatabase("INSERT INTO player_event_log_settings VALUES(14,'Loot Item',1,7,0,0)").Success(),
	      "ETL control fixture");
	auto settings = json::parse(api::PlayerEvents(ctx, {{"action","settings"}}, {}).body);
	auto routes = settings.at("etlRoutes");
	Check(routes.size() == 10 && routes.at("14") == "player_event_loot_items" &&
	      routes.at("54") == "player_event_speech" && !routes.contains("1"), "detail destinations mirror routing");
	auto before = LootSetting(ctx);
	json change = {{"row",before},{"before",before},{"reason","test routing"}};
	auto save = [&] { return api::PlayerEvents(ctx, change, {}).status; };
	change["row"]["etl_enabled"] = "2";
	Check(save() == 400, "reject nonbinary event routing");
	change["row"]["etl_enabled"] = "1";
	Check(save() == 503 && LootSetting(ctx) == before, "reject missing detail destination");
	TestEventEtl(ctx.db, [&](bool enable) {
		change["row"] = change["before"] = LootSetting(ctx);
		change["row"]["etl_enabled"] = enable ? "1" : "0";
		Check(save() == 200 && LootSetting(ctx) == change["row"] && save() == 409, "save and reject stale routing change");
	});
	auto audit = ctx.db.QueryDatabase("SELECT id FROM hs_audit_log WHERE action='player_events.save' AND "
	                                  "target_key='14' AND message='test routing' AND result='ok'");
	Check(audit.Success() && audit.RowCount() == 3, "audit all detail setting changes");
}

void TestAudit(WorkerContext& ctx)
{
	auto generated = ctx.db.QueryDatabase("SELECT DISTINCT target_key FROM hs_audit_log WHERE action='client_files.export' "
		"AND target_type='client_file' AND `before` IS NULL AND `after` IS NULL AND message LIKE '% bytes generated'");
	Check(generated.Success() && generated.RowCount() == 4, "client generation audited without contents");
	auto audit = ctx.db.QueryDatabase(
		"SELECT DISTINCT action FROM hs_audit_log WHERE result='ok' AND message='fixture' AND "
		"action IN ('titles.save','titles.delete','titles.grant','titles.revoke','flags.save','flags.delete','rules.save','player_events.save','motd.save','log_settings.save')");
	Check(audit.Success() && audit.RowCount() == 10, "all successful mutation kinds audited");
	{
		auto meta = api::QuestState(ctx, {{"mode","player"},{"scope",""},{"state",""},{"q","%"},{"offset",""}});
		Check(meta.status == 200, "usage metadata");
		const auto rows = json::parse(meta.body).at("rows");
		Check(!rows.empty(), "usage row");
		const json inspect = {{"mode","player"},{"row", rows.at(0)}};
		const auto key = rows.at(0).at("key").get<std::string>();
		hs::audit::Entry entry;
		entry.admin_id = 1;
		entry.admin_name = "fixture";
		{
			RefTables usageRefs(ctx.db, ctx.Content());
			Check(usageRefs.Ready(), "usage reference tables");
			auto item = ctx.Content().QueryDatabase("SELECT Name FROM items WHERE id=3");
			Check(item.Success() && item.RowCount() == 1, "item 3");
			const std::string name = item.begin()[0];
			auto stmt = ctx.Content().Prepare("INSERT INTO merchantlist (bucket_name,merchantid,slot,item) "
			                                  "VALUES (?,1,1,3),(?,1,2,999999)");
			Check(stmt.Execute({key, key}).RowsAffected() == 2, "usage merchants");
			auto shown = api::QuestValue(ctx, inspect, entry, true);
			Check(shown.status == 200, "split usage");
			const auto samples = json::parse(shown.body).at("usage").at("merchantlist").at("samples");
			Check(samples.at(0).at("label") == "Merchant 1 slot 1 · " + name, "item name label");
			Check(samples.at(1).at("label") == "Merchant 1 slot 2 · Item #999999", "item fallback label");
		}
		auto missing = api::QuestValue(ctx, inspect, entry, true);
		Check(missing.status == 200 && json::parse(missing.body).at("usage").is_null(), "usage unavailable");
	}
	Check(ctx.db.QueryDatabase(std::string("CREATE TRIGGER ") + (hs::db::Split() ? "fixture_logs." : "") +
		"reject_audit BEFORE INSERT ON hs_audit_log FOR EACH ROW "
		"SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='synthetic audit failure'").Success(), "simulate audit write failure");
	{
		auto meta = api::QuestState(ctx, {{"mode","player"},{"scope",""},{"state",""},{"q","%"},{"offset",""}});
		Check(meta.status == 200 && meta.body.find("private") == std::string::npos, "quest metadata");
		const auto rows = json::parse(meta.body).at("rows");
		Check(!rows.empty(), "quest row to inspect");
		hs::audit::Entry entry;
		entry.admin_id = 1;
		entry.admin_name = "fixture";
		entry.role = "admin";
		entry.request_id = "quest-audit-fail";
		auto denied = api::QuestValue(ctx, {{"mode","player"},{"row",rows.at(0)}}, entry);
		Check(denied.status == 503 && denied.body.find("private") == std::string::npos,
		      "failed audit withholds quest value");
	}
	{
		auto meta = api::QuestState(ctx, {{"mode","runtime"},{"scope",""},{"state","active"},
		                                  {"q","upd-global"},{"offset",""}});
		Check(meta.status == 200, "bucket rollback metadata");
		const json input = {{"mode","runtime"},{"row",json::parse(meta.body).at("rows").at(0)},
		                    {"before","global-v2"},{"after","global-v3"},{"reason","audit rollback"},{"expires","4294967295"}};
		hs::audit::Entry entry;
		entry.admin_id = 1;
		entry.admin_name = "fixture";
		auto response = api::UpdateBucket(ctx, input, entry);
		Check(response.status == 503 && response.body.find("global-v2") == std::string::npos &&
		      response.body.find("global-v3") == std::string::npos, "bucket audit failure");
		auto result = ctx.db.QueryDatabase("SELECT 1 FROM runtime_data_buckets "
		                                   "WHERE id=1000000000001 AND `value`='global-v2' AND expires=0");
		Check(result.Success() && result.RowCount() == 1, "bucket audit failure rolls back");
		RefTables auditRefs(ctx.db, ctx.Content());
		Check(auditRefs.Ready(), "delete audit reference tables");
		json removal = input;
		removal.erase("after");
		removal.erase("expires");
		removal["confirmDelete"] = true;
		const auto key = removal.at("row").at("key").get<std::string>();
		auto add = [&](Database& db, const char* table) {
			auto stmt = db.Prepare(std::string("INSERT INTO ") + table + " (bucket_name) VALUES (?)");
			Check(stmt.Execute({key}).RowsAffected() == 1, "delete audit reference insert");
		};
		add(ctx.db, "spell_buckets");
		add(ctx.Content(), "merchantlist");
		add(ctx.Content(), "bot_spells_entries");
		auto retained = [&] {
			auto row = ctx.db.QueryDatabase("SELECT 1 FROM runtime_data_buckets "
			                                "WHERE id=1000000000001 AND `value`='global-v2' AND expires=0");
			return row.Success() && row.RowCount() == 1;
		};
		auto warning = api::UpdateBucket(ctx, removal, entry);
		Check(warning.status == 409 && retained(), "delete audit requires consent");
		const auto counts = json::parse(warning.body).at("error").at("details").at("counts");
		Check(counts.at("merchantlist") == 1 && counts.at("spell_buckets") == 1 &&
		      counts.at("bot_spells_entries") == 1, "delete audit reference counts");
		removal["allowReferencedKey"] = true;
		auto denied = api::UpdateBucket(ctx, removal, entry);
		Check(denied.status == 503 && denied.body.find("global-v2") == std::string::npos, "delete audit failure");
		{
			const json creation = {{"key","audit-fail-key"},{"value","audit-fail-value"},{"npc","0"},
			                       {"expires","0"},{"reason","forced audit failure"}};
			auto response = api::CreateBucket(ctx, creation, entry);
			Check(response.status == 503 && response.body.find("audit-fail-") == std::string::npos,
			      "create audit failure");
			auto result = ctx.db.QueryDatabase(
			    "SELECT 1 FROM runtime_data_buckets WHERE `key`='audit-fail-key'");
			Check(result.Success() && result.RowCount() == 0, "create audit failure rolls back");
		}
		Check(retained(), "delete audit failure rolls back");
	}
	auto loot = LootSetting(ctx);
	json disable = {{"before",loot},{"row",loot},{"reason","rollback"}};
	disable["row"]["etl_enabled"] = "0";
	Check(api::PlayerEvents(ctx, disable, {}).status == 503 && LootSetting(ctx) == loot,
	      "failed audit rolls back detail setting");
	Check(api::ClientFile(ctx, ctx.content_own ? "dbstring" : "basedata", {}).status == 503,
	      "failed audit withholds download");
	hs::audit::Entry staff;
	staff.admin_id = 1;
	staff.admin_name = "fixture";
	const json funding = {{"currency","1"},{"item","3"},{"character","9"},{"name","Empty"},{"operation","set"},
		{"expected","11"},{"amount","15"},{"reason","Rollback exercise"},{"request","00000000-0000-4000-8000-000000000099"}};
	const auto history = api::CurrencyHistory(ctx, {{"currency","1"}});
	Check(history.status == 200 && api::QueueCurrency(ctx, funding, staff).status == 503 &&
	      api::CurrencyHistory(ctx, {{"currency","1"}}).body == history.body, "failed audit leaves no pending adjustment");
	{
		hs::audit::Entry actor;
		actor.admin_id = 1;
		actor.admin_name = "fixture";
		const json input = {{"action", "import"}, {"reason", "fixture decision"},
			{"rows", json::array({{{"id", 1u}, {"server_version", "1.3.0"},
				{"fingerprint", std::string(32, 'a')}, {"created_at", "2024-06-15 12:00:00"},
				{"resolved", 0u}}})}};
		Check(api::CrashArchive(ctx, input, actor).status == 503, "crash import audit failure");
		auto result = ctx.db.QueryDatabase("SELECT COUNT(*) FROM hs_crash_archive");
		Check(result.Success() && result.begin()[0] && std::string(result.begin()[0]) == "0",
		      "crash import rolled back");
	}
	{
		const std::string syntheticStack(64, 'f');
		ctx.db.QueryDatabase("UPDATE hs_process_events SET detail=JSON_SET(detail,'$.stack_key',REPEAT('f',64)) "
		                     "WHERE id IN(5,6)");
		auto readStack = [&] {
			const auto response = api::Crashes(ctx, {{"exact_stack",syntheticStack}}, staff);
			Check(response.status == 200, "read synthetic crash stack");
			return json::parse(response.body).at("rows");
		};

		const json before = readStack();
		Check(before.size() == 2 && before.at(0).at("id") == "6" && before.at(1).at("id") == "5",
		      "audit failure fixture has both events");
		const auto response = api::Crashes(ctx, {{"action","resolve_stack"},{"stack",syntheticStack},
		    {"reason","audit failure"},{"before",before}}, staff);
		Check(response.status == 503, "failed audit rejects group action");
		Check(readStack() == before, "failed audit rolls back the whole group");

		ctx.db.QueryDatabase("UPDATE hs_process_events SET detail=JSON_REMOVE(detail,'$.stack_key') WHERE id IN(5,6)");
	}

	auto crash = [&] { return json::parse(api::Crashes(ctx, json::object(), staff).body).at("rows").at(0); };
	const auto event = crash();
	Check(api::Crashes(ctx, {{"before",event},{"action","resolve"},{"reason","reviewed"}}, staff).status == 503 &&
	      crash() == event, "failed audit rolls back crash resolution");
	auto read = [&] { return json::parse(api::Support(ctx, {{"dib","1"}}, staff).body).at("rows").at(0); };
	Check(api::Chat(ctx, {{"mode","reserved"},{"before",nullptr},{"after",{{"name","Rollback"}}},{"reason","fixture"}}, staff).status == 503 &&
	      json::parse(api::Chat(ctx, {{"mode","reserved"},{"q",""},{"offset",""}}, staff).body).at("rows").empty(),
	      "failed audit rolls back chat mutation");
	const auto selection = read();
	Check(api::Support(ctx, {{"before",selection},{"action","claim"},{"reason","fixture"}}, staff).status == 503 &&
	      read() == selection, "failed audit rolls back claim");
	const json row = {{"id","0"},{"flag_name","rollback"},{"enabled","1"},{"notes",""}};
	const auto flags_before = Rows(ctx, false, {{"action","list"}});
	Check(Call(ctx, false, {{"action","save"},{"before",nullptr},{"row",row}}).status == 503 &&
	      Rows(ctx, false, {{"action","list"}}) == flags_before, "failed audit rolls back flag insert");
}
} // namespace

#include "tests/repair_achievements_db_test.h"
#include "tests/zone_rows_db_test.h"
#include "tests/repair_character_db_test.h"
#include "tests/repair_delivery_db_test.h"
#include "tests/repair_items_db_test.h"
#include "tests/repair_petitions_db_test.h"

int main(int argc, char** argv) try
{
	const bool split = argc == 2 && std::string_view(argv[1]) == "--disposable-split-fixture";
	const bool crash_archive_only = argc == 2 &&
		std::string_view(argv[1]) == "--disposable-crash-archive-fixture";
	if (!split && !crash_archive_only &&
	    (argc != 2 || std::string_view(argv[1]) != "--disposable-fixture")) {
		std::cerr << "Requires a disposable fixture mode in an isolated MariaDB test environment.\n";
		return 2;
	}
	EQEmuLogSys::Instance()->LoadLogSettingsDefaults();
	hs::control::WorkerContext ctx;
	Fixture(ctx, split);
	if (crash_archive_only) {
		TestCrashArchive(ctx);
		std::cout << "\nChecks passed " << passed << std::endl;
		return 0;
	}
	TestTitles(ctx);
	TestRepairAchievements(ctx);
	TestZoneRows(ctx.db);
	TestRepairCharacter(ctx);
	TestRepairDelivery(ctx);
	TestRepairItems(ctx);
	TestRepairPetitions(ctx);
	TestFlags(ctx);
	TestNpcSpellValidation();
	TestSpawnEntryValidation();
	TestMotd(ctx);
	TestRuntime(ctx);
	TestRuleCatalog(ctx);
	TestCategories(ctx);
	TestEvolution(ctx);
	TestStrings(ctx);
	TestSupport(ctx);
	TestChat(ctx);
	TestStorage(ctx);
	TestQuestState(ctx);
	TestWebhooks(ctx);
	TestClientFiles(ctx);
	TestIcons(ctx, split);
	TestFlagReferences(ctx, false);
	TestCurrencyBalances(ctx);
	TestCurrencyAdjustments(ctx);
	TestCrashes(ctx);
	TestCrashArchive(ctx);
	TestEventRouting(ctx);
	TestAudit(ctx);
	TestFlagReferences(ctx, true);
	TestZoneMap(ctx, split);
	TestEmoteGroups(ctx);
	TestNpcSearch(ctx);
	TestNpcSpellLists(ctx);
	TestNpcLoot(ctx);
	TestNpcChoices(ctx);
	TestSpawnBrowser(ctx);
	TestSpawnStatus(ctx);
	TestMerchants(ctx);
	TestLootEditor(ctx);
	TestFactions(ctx);
	TestFactionGuards(ctx);
	TestTaskEditor(ctx);
	TestRecipeReads(ctx);
	TestBotSpellLists(ctx);
	TestAuraDirectory(ctx);
	std::cout << "\nChecks passed " << passed << std::endl;
	return 0;
} catch (const std::exception& error) {
	std::cerr << "FAIL " << error.what() << '\n';
	return 1;
}
