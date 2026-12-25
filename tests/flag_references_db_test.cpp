// The isolated definitions DB fixture calls this after configuring Content,
// then again after installing its audit failure trigger. No external inputs.
#include "hs-control/api/definitions.h"

#include <iostream>
#include <stdexcept>

void TestFlagReferences(hs::control::WorkerContext& ctx, bool audit_failure)
{
	using namespace hs::control;
	using api::json;
	auto check = [](bool success, const char* message) {
		if (!success) throw std::runtime_error(message);
		std::cout << "PASS " << message << '\n';
	};
	auto sql = [](Database& db, const std::string& statement) {
		auto result = db.QueryDatabase(statement);
		if (!result.Success()) throw std::runtime_error("flag references fixture");
		return result;
	};
	auto& content = ctx.Content();
	auto read = [&]() {
		auto result = api::Flags(ctx, {{"action","usage"}, {"id",301}}, {});
		if (result.status != 200) throw std::runtime_error("usage preview unavailable");
		return json::parse(result.body);
	};
	const json source = {{"id","301"},{"flag_name","fixture_a"},{"enabled","1"},{"notes",""}};
	const json other = {{"id","302"},{"flag_name","fixture_b"},{"enabled","0"},{"notes",""}};
	auto change = [&](const std::string& action, const json& before, const json& row, const json& snapshot = nullptr,
	                  const json& replacement = nullptr) {
		hs::audit::Entry entry;
		entry.action = "flags." + action;
		entry.target_type = "content_flags";
		entry.message = "reference fixture";
		json input = {{"action",action},{"before",before},{"row",row},{"reason",entry.message}};
		if (!snapshot.is_null()) input["snapshot"] = snapshot;
		if (!replacement.is_null()) input["replacement"] = replacement;
		return api::Flags(ctx, input, entry).status;
	};
	auto renamed = source;
	renamed["flag_name"] = "fixture_c";
	if (audit_failure) {
		const auto preview = read();
		check(change("rename",source,renamed,preview.at("snapshot")) == 503 &&
		      sql(ctx.db,"SELECT id FROM content_flags WHERE id=301 AND flag_name='fixture_a'").RowCount() == 1 &&
		      sql(content,"SELECT id FROM find_locations WHERE content_flags='fixture_a'").RowCount() == 1,
		      "audit failure rolls back both content reference and definition");
		return;
	}
	sql(ctx.db,"INSERT INTO content_flags(id,flag_name,enabled,notes) VALUES "
		"(301,'fixture_a',1,''),(302,'fixture_b',0,'')");
	sql(content,"CREATE TABLE find_locations(zone VARCHAR(32),version INT,id INT,content_flags VARCHAR(64),"
		"content_flags_disabled VARCHAR(64),PRIMARY KEY(zone,version,id)) ENGINE=InnoDB");
	sql(content,"INSERT INTO find_locations VALUES('fixture',-1,91,'fixture_abc, other , fixture_a,fixture_a',NULL),"
		"('fixture',0,91,NULL,'fixture_a'),('other',0,2,'fixture_abc','')");
	if (ctx.content_own) {
		sql(ctx.db,"CREATE TABLE find_locations(id INT PRIMARY KEY,content_flags VARCHAR(64)) ENGINE=InnoDB");
		sql(ctx.db,"INSERT INTO find_locations VALUES(1,'fixture_a')");
		ctx.content_connected = false;
		check(change("delete", source, source) == 503, "content outage never falls back to a player shadow table");
		ctx.content_connected = true;
	}
	const auto initial = read();
	check(initial.at("writable") == true && initial.at("rows").size() == 2 &&
	      initial.at("rows")[0].at("samples") == json::array({"fixture/-1/91"}),
	      "preview includes both columns and mixed composite keys");
	auto snapshot = initial.at("snapshot");
	sql(content,"UPDATE find_locations SET id=92 WHERE version=-1");
	check(change("rename",source,renamed,snapshot) == 409, "same number of uses at different keys is stale");
	snapshot = read().at("snapshot");
	check(change("save",source,renamed) == 409 && change("delete",source,source) == 409,
	      "legacy actions cannot rewrite references");
	sql(content,"UPDATE find_locations SET content_flags_disabled='fixture_c' WHERE id=2");
	check(change("rename",source,renamed,snapshot) == 409, "rename cannot activate unrelated orphan requirements");
	sql(content,"UPDATE find_locations SET content_flags_disabled='' WHERE id=2");
	check(change("rename",source,renamed,snapshot) == 200 &&
	      sql(content,"SELECT id FROM find_locations WHERE BINARY content_flags='fixture_abc, other ,fixture_c' AND version=-1").RowCount() == 1 &&
	      sql(content,"SELECT id FROM find_locations WHERE content_flags_disabled='fixture_c' AND content_flags IS NULL").RowCount() == 1 &&
	      change("rename",source,renamed,snapshot) == 409, "atomic rename preserves unrelated spaces, token boundaries and rejects replay");
	if (ctx.content_own)
		check(sql(ctx.db,"SELECT id FROM find_locations WHERE content_flags='fixture_a'").RowCount() == 1,
		      "only the authoritative content schema is edited");
	sql(content,"UPDATE find_locations SET content_flags_disabled='fixture_b' WHERE version=-1");
	check(change("replace",renamed,renamed,read().at("snapshot"),other) == 409,
	      "prevent opposite requirements for the same replacement");
	sql(content,"UPDATE find_locations SET content_flags_disabled=NULL WHERE version=-1");
	snapshot = read().at("snapshot");
	auto stale = other;
	stale["enabled"] = "1";
	check(change("replace",renamed,renamed,snapshot,stale) == 409 && change("replace",renamed,renamed,snapshot,other) == 200 &&
	      read().at("rows").empty(), "replacement requires exact destination state and preserves original definition");
	sql(content,"UPDATE find_locations SET content_flags_disabled='fixture_a' WHERE id=2");
	check(change("save",renamed,source) == 409, "unreferenced rename also checks destination requirements");
	sql(content,"UPDATE find_locations SET content_flags_disabled='' WHERE id=2");
	check(change("save",renamed,source) == 200 && change("delete",source,source) == 200,
	      "unreferenced rename and delete on the authoritative server");
	sql(ctx.db,"INSERT INTO content_flags(id,flag_name,enabled,notes) VALUES(301,'fixture_a',1,'')");
	sql(content,"UPDATE find_locations SET content_flags='fixture_a' WHERE version=-1");
	snapshot = read().at("snapshot");
	check(change("remove",source,source,snapshot) == 200 && change("remove",source,source,snapshot) == 409 &&
	      sql(content,"SELECT id FROM find_locations WHERE version=-1 AND content_flags=''").RowCount() == 1,
	      "remove only the references and reject a replay");
	sql(content,"UPDATE find_locations SET content_flags='fixture_a' WHERE version=-1");
	sql(content,"CREATE TABLE blocked_spells(id INT PRIMARY KEY,content_flags VARCHAR(64)) ENGINE=MyISAM");
	check(!read().at("writable").get<bool>() && change("remove",source,source,read().at("snapshot")) == 409,
	      "nontransactional content blocks reference changes");
	sql(content,"DROP TABLE blocked_spells");
}
