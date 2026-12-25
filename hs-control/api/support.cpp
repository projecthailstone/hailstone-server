#include "hs-control/api/support.h"
#include "hs-control/api/transactional.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

#include <algorithm>
#include <utility>

namespace hs::control::api {
namespace {
using http::Response;

Response Invalid()
{
	return Response::Error(400, "invalid", "Check the petition selection, filters, action and reason.");
}

Response Conflict()
{
	return Response::Error(409, "conflict", "Petition changed, missing, ambiguous or checked out. Refresh and review it.");
}

Response Unavailable()
{
	return Response::Error(503, "unavailable", "Support unavailable. Check the expand migration for hs_support_actions and refresh.");
}

bool Text(const std::string& value, size_t limit)
{
	return value.size() <= limit && std::none_of(value.begin(), value.end(), [](unsigned char c) {
		return c < 32 || c == 127;
	});
}

bool Number(const json& value, uint32_t& out)
{
	if (value.is_string()) return live::Number(value.get_ref<const std::string&>(), out);
	if (!value.is_number_integer() || value.get<uint64_t>() > UINT32_MAX) return false;
	out = value.get<uint32_t>();
	return true;
}

// Game petition IDs may be reused. Match the full identity, including the
// case-sensitive character name, before exposing even a historical owner.
const std::string projection =
	"SELECT p.dib,p.petid,p.charname,p.senttime,p.zone,p.urgency,p.ischeckedout,p.checkouts,"
	"COALESCE(a.revision,0),COALESCE(a.owner,''),COALESCE(a.state,'open'),COALESCE(a.category,'')";
const std::string join =
	" FROM petitions p LEFT JOIN hs_support_actions a ON a.dib=p.dib AND a.petid=p.petid "
	"AND a.senttime=p.senttime AND a.charname=BINARY p.charname";
const std::string detail =
	projection + ",p.petitiontext,p.gmtext,a.owner_id,a.actor,a.action,a.reason,UNIX_TIMESTAMP(a.`at`)" + join;

json Petition(MySQLRequestResult& result, MySQLRequestRow& r, bool full)
{
	// LengthOfColumn caches the first row's lengths. Use it only on the
	// first (detail) row to retain embedded NULs in the compared text.
	const auto get = [&](int i) -> std::string {
		if (!r[i]) return {};
		return full ? std::string(r[i], result.LengthOfColumn(i)) : std::string(r[i]);
	};
	json row = {{"dib", get(0)}, {"petid", get(1)}, {"charname", get(2)}, {"senttime", get(3)},
		{"zone", get(4)}, {"urgency", get(5)}, {"ischeckedout", get(6)}, {"checkouts", get(7)},
		{"revision", get(8)}, {"owner", get(9)}, {"state", get(10)}, {"category", get(11)}};
	if (full) {
		row["petitiontext"] = get(12);
		row["gmtext"] = get(13);
	}
	return row;
}

// Only these two roles currently have players.manage, players.read and logs.read.
const std::string staff_query =
	"SELECT id,name FROM hs_admin_accounts WHERE disabled=0 AND role IN ('admin','owner')";

Response Read(Database& db, const json& input, uint32_t actor)
{
	if (input.contains("staff")) {
		if (input.at("staff") != "1") return Invalid();
		auto staff = db.QueryDatabase(staff_query + " ORDER BY name");
		if (!staff.Success()) return Unavailable();
		json accounts = json::array();
		for (auto row = staff.begin(); row != staff.end(); ++row)
			accounts.push_back({{"id",row[0]}, {"name",row[1]}});
		return Ok({{"staff",accounts}});
	}
	uint32_t dib = 0, offset = 0;
	if (input.contains("dib") && input.at("dib") != "") {
		if (!Number(input.at("dib"), dib) || !dib) return Invalid();
		// One statement gives the detail and its history the same snapshot.
		auto result = db.QueryDatabase(detail + fmt::format(" WHERE p.dib={} ORDER BY a.revision DESC LIMIT 100", dib));
		if (!result.Success()) return Unavailable();
		if (!result.RowCount()) return Conflict();
		auto row = Petition(result, result.begin(), true);
		json history = json::array();
		for (auto r = result.begin(); r != result.end() && r[15]; ++r) {
			history.push_back({{"revision", r[8]}, {"actor", r[15]}, {"action", r[16]},
				{"owner", r[9]}, {"reason", r[17]}, {"at", r[18] ? r[18] : ""}});
		}
		return Ok({{"rows", json::array({row})}, {"history", history}, {"more", false}});
	}

	const auto q = StringField(input, "q"), state = StringField(input, "state");
	if (!q || !Text(*q, 64) || !state ||
	    (input.contains("offset") && input.at("offset") != "" && !Number(input.at("offset"), offset))) return Invalid();

	std::string sql = projection + join +
		" AND a.revision=(SELECT MAX(h.revision) FROM hs_support_actions h WHERE h.dib=p.dib AND h.petid=p.petid "
		"AND h.senttime=p.senttime AND h.charname=BINARY p.charname) WHERE 1";
	if (!q->empty()) {
		sql += fmt::format(" AND (LOCATE('{}',p.charname)>0", db.Escape(*q));
		uint32_t id;
		if (live::Number(*q, id)) sql += fmt::format(" OR p.petid={}", id);
		sql += ")";
	}
	if (*state == "unclaimed") sql += " AND COALESCE(a.owner_id,0)=0";
	else if (*state == "mine" && actor) sql += fmt::format(" AND a.owner_id={}", actor);
	else if (*state == "waiting" || *state == "escalated") sql += " AND a.state='" + *state + "'";
	else if (!state->empty()) return Invalid();

	auto result = db.QueryDatabase(sql + fmt::format(" ORDER BY (COALESCE(a.state,'open')='escalated') DESC,p.senttime DESC,p.dib DESC LIMIT 51 OFFSET {}", offset));
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r) rows.push_back(Petition(result, r, false));
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}

Response Write(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	const auto& before = input.at("before");
	const auto action = StringField(input, "action").value_or("");
	const auto reason = StringField(input, "reason").value_or("");
	const auto category = StringField(input, "category").value_or("");
	const uint32_t actor = entry.admin_id.value_or(0);
	uint32_t dib, revision, assignee = 0;
	if (!before.is_object() || before.size() != 14 || !before.contains("dib") || !before.contains("revision") ||
	    !Number(before.at("dib"), dib) || !dib || !Number(before.at("revision"), revision) || revision == UINT32_MAX ||
	    !actor || entry.admin_name.empty() || !Text(reason, 200) || reason.find_first_not_of(' ') == std::string::npos ||
	    input.size() != ((action == "category" || action == "assign") ? 4 : 3)) return Invalid();
	if (action == "assign") {
		if (!input.contains("assignee") || !Number(input.at("assignee"), assignee) || !assignee) return Invalid();
	} else if (action == "category") {
		if (category != "item" && category != "corpse" && category != "location" && category != "quest" &&
		    category != "conduct" && category != "bug" && category != "account" && category != "other") return Invalid();
	} else if (action != "claim" && action != "release" && action != "takeover" && action != "note" && action != "wait" &&
	           action != "escalate" && action != "reopen") return Invalid();

	auto& db = ctx.db;
	if (!ctx.store || !db.TransactionBeginStrict().Success()) return Unavailable();
	const auto abort = [&](Response response) {
		db.TransactionRollbackStrict();
		return response;
	};
	if (!Transactional(db, "petitions") || !Transactional(db, "hs_support_actions")) return abort(Unavailable());

	// Lock the game's primary key first, including for a first claim with no
	// sidecar row. This serializes staff edits with checkout, check-in and deletion.
	auto lock = db.QueryDatabase(fmt::format("SELECT dib FROM petitions WHERE dib={} FOR UPDATE", dib), false);
	if (!lock.Success()) return abort(Unavailable());
	if (lock.RowCount() != 1) return abort(Conflict());
	const auto select = detail + fmt::format(
		" WHERE p.dib={} AND p.ischeckedout=0 AND NOT EXISTS "
		"(SELECT 1 FROM petitions d WHERE d.petid=p.petid AND d.dib<>p.dib) ORDER BY a.revision DESC LIMIT 1 FOR UPDATE", dib);
	auto current = db.QueryDatabase(select, false);
	if (!current.Success()) return abort(Unavailable());
	if (!current.RowCount() || Petition(current, current.begin(), true) != before) return abort(Conflict());

	uint32_t owner = 0;
	if (revision && (!current.begin()[14] || !live::Number(current.begin()[14], owner))) return abort(Unavailable());
	if ((action == "claim" && owner) ||
	    (action == "takeover" && (!owner || owner == actor)) ||
	    (action == "assign" && owner && owner != actor) ||
	    (action != "claim" && action != "takeover" && action != "assign" && owner != actor))
		return abort(Response::Error(409, "conflict", "Check the current owner before updating this petition."));

	auto after = before;
	if (action == "assign") {
		auto target = db.QueryDatabase(staff_query + fmt::format(" AND id={} FOR UPDATE", assignee), false);
		if (!target.Success()) return abort(Unavailable());
		if (target.RowCount() != 1 || !target.begin()[1]) return abort(Conflict());
		owner = assignee;
		after["owner"] = target.begin()[1];
	} else if (action == "claim" || action == "release" || action == "takeover") {
		owner = action == "release" ? 0 : actor;
		after["owner"] = owner ? entry.admin_name : "";
	} else if (action == "category") after["category"] = category;
	else if (action == "wait") after["state"] = "waiting";
	else if (action == "escalate") after["state"] = "escalated";
	else if (action == "reopen") after["state"] = "open";
	if (action != "note" && after == before) return abort(Invalid());
	after["revision"] = std::to_string(revision + 1);

	const auto insert = fmt::format(
		"INSERT INTO hs_support_actions (dib,petid,senttime,charname,revision,actor_id,actor,action,reason,`at`,owner_id,owner,state,category) "
		"SELECT dib,petid,senttime,BINARY charname,{},{},'{}','{}','{}',NOW(),{},'{}','{}','{}' FROM petitions WHERE dib={}",
		revision + 1, actor, db.Escape(entry.admin_name), action, db.Escape(reason), owner,
		db.Escape(after.at("owner").get<std::string>()), db.Escape(after.at("state").get<std::string>()),
		db.Escape(after.at("category").get<std::string>()), dib);
	auto result = db.QueryDatabase(insert, false);
	if (!result.Success() || result.RowsAffected() != 1) return abort(Unavailable());
	auto saved = db.QueryDatabase(select, false);
	if (!saved.Success() || !saved.RowCount() || Petition(saved, saved.begin(), true) != after ||
	    !saved.begin()[14] || saved.begin()[14] != std::to_string(owner) || !saved.begin()[15] ||
	    saved.begin()[15] != entry.admin_name || !saved.begin()[16] || saved.begin()[16] != action ||
	    !saved.begin()[17] || saved.begin()[17] != reason) return abort(Unavailable());

	entry.action = "support." + action;
	entry.target_type = "petitions";
	entry.target_key = std::to_string(dib);
	entry.before.reset();
	entry.after.reset();
	entry.message.clear();
	if (!ctx.store->WriteAudit(entry)) return abort(Unavailable());
	if (!db.TransactionCommitStrict().Success()) return Unavailable();
	return Ok({{"message", "Staff action recorded. The in-game petition is unchanged."}});
}
} // namespace

http::Response Support(WorkerContext& ctx, const json& input, hs::audit::Entry entry)
{
	if (!ctx.connected) return Unavailable();
	if (!input.is_object()) return Invalid();
	if (input.contains("before")) return Write(ctx, input, std::move(entry));
	if (input.contains("action")) return Invalid();
	return Read(ctx.db, input, entry.admin_id.value_or(0));
}

void RegisterSupport(http::Router& router, Services& s)
{
	constexpr auto read = auth::kPlayersRead | auth::kLogsRead;
	for (bool post : {false, true}) {
		router.AddSession(post ? "POST" : "GET", "support", post ? read | auth::kPlayersManage : read,
			[&s, post](http::Request& req, http::Reply reply) {
				json input = json::object();
				if (post) {
					auto body = BodyObject(req, reply);
					if (!body) return;
					if (!body->contains("before")) return reply(Invalid());
					input = std::move(*body);
				} else {
					if (auto staff = req.QueryParam("staff")) {
						if (!(req.caller->perms & auth::kPlayersManage))
							return reply(Response::Error(403, "denied", "Player management required."));
						input["staff"] = *staff;
					}
					for (const auto* key : {"q", "state", "offset", "dib"}) input[key] = req.QueryParam(key).value_or("");
				}
				hs::audit::Entry entry;
				entry.source = req.caller->AuditSource();
				entry.admin_id = req.caller->admin_id;
				entry.admin_name = req.caller->name;
				entry.role = auth::RoleName(req.caller->role);
				entry.request_id = req.request_id;
				s.workers.Then<Response>(s.loop, [input = std::move(input), entry](WorkerContext& ctx) {
					return Support(ctx, input, entry);
				}, reply);
			});
	}
}

} // namespace hs::control::api
