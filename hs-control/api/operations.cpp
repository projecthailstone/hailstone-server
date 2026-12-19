#include "hs-control/api/common.h"
#include "hs-control/world_link.h"
#include "common/hs_audit.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"

namespace hs::control::api {
namespace {
using http::Request;
using http::Response;
using http::Reply;

Response Invalid() { return Response::Error(400, "invalid", "Check the search, selection and action."); }
Response Unavailable() { return Response::Error(503, "unavailable", "Management data unavailable."); }

struct Page {
	std::string query;
	uint32_t offset = 0, hours = 0;
	bool Read(Request& req)
	{
		query = req.QueryParam("q").value_or("");
		return live::Number(req.QueryParam("hours").value_or("0"), hours) && hours <= 720 && live::Filter(query) && live::Number(req.QueryParam("offset").value_or("0"), offset);
	}
};

hs::audit::Entry Entry(Request& req, const std::string& type, uint32_t id, const std::string& action)
{
	hs::audit::Entry e;
	e.source = req.caller->AuditSource();
	e.admin_id = req.caller->admin_id;
	e.admin_name = req.caller->name;
	e.role = auth::RoleName(req.caller->role);
	e.request_id = req.request_id;
	e.action = type + "." + action;
	e.target_type = type;
	e.target_key = std::to_string(id);
	return e;
}

Response WorldAnswer(const WorldLink::Result& result)
{
	if (!result.answered) return Response::Error(503, "unavailable", "World did not answer. Outcome unknown.");
	if (result.status == protocol::Status::Ok) return Ok(result.body);
	return Response::Error(result.status == protocol::Status::Refused ? 409 : 502, "world_error",
		result.body.value("message", "World could not complete this request."));
}

bool Input(const json& j, uint32_t& id, std::string& action)
{
	if (!j.contains("id") || !j["id"].is_number_unsigned() || j["id"].get<uint64_t>() > UINT32_MAX) return false;
	id = j["id"].get<uint32_t>();
	action = StringField(j, "action").value_or("");
	return id != 0;
}

Response Moderate(WorkerContext& ctx, uint32_t id, bool ban, hs::audit::Entry e)
{
	if (!ctx.connected || !ctx.store || !ctx.db.TransactionBeginStrict().Success()) return Unavailable();
	// Only ordinary game accounts, and only bans made by this tool. A new login
	// observes the status. Terminating a current session is a separate operation.
	const auto sql = fmt::format(
		"UPDATE account a SET status={}, ban_reason='{}' WHERE a.id={} AND a.status={} {} "
		"AND NOT EXISTS (SELECT 1 FROM hs_admin_accounts h WHERE h.game_account_id=a.id)",
		ban ? -2 : 0, ban ? "hs-control moderation" : "", id, ban ? 0 : -2,
		ban ? "" : "AND a.ban_reason='hs-control moderation'");
	auto r = ctx.db.QueryDatabase(sql);
	if (!r.Success()) {
		ctx.db.TransactionRollbackStrict();
		e.result = "failed";
		ctx.store->WriteAudit(e);
		return Unavailable();
	}
	const bool changed = r.RowsAffected() == 1;
	if (!changed) e.result = "denied";
	if (!ctx.store->WriteAudit(e)) {
		ctx.db.TransactionRollbackStrict();
		return Unavailable();
	}
	if (!ctx.db.TransactionCommitStrict().Success()) return Unavailable();
	if (!changed) return Response::Error(409, "conflict", "Account changed or is protected.");
	return Ok({{"message", ban ? "Future logins blocked" : "Login block removed"}});
}

Response Browse(WorkerContext& ctx, const Page& page, bool logs)
{
	if (!ctx.connected) return Unavailable();
	// Only fixed metadata. No process detail JSON, addresses, credentials or communication bodies.
	const std::string sql = logs ? fmt::format(
		"SELECT id, UNIX_TIMESTAMP(at), node, process, kind, pid, exit_code, `signal`, zone "
		"FROM hs_process_events WHERE LOCATE('{}',process)>0 AND ({}=0 OR at >= NOW() - INTERVAL {} HOUR) ORDER BY id DESC LIMIT 51 OFFSET {}",
		page.query, page.hours, page.hours, page.offset) : fmt::format(
		"SELECT a.id,a.name,a.status,EXISTS(SELECT 1 FROM hs_admin_accounts h WHERE h.game_account_id=a.id),"
		"a.ban_reason='hs-control moderation' FROM account a WHERE LOCATE('{}',a.name)>0 ORDER BY a.id LIMIT 51 OFFSET {}",
		page.query, page.offset);
	auto result = ctx.db.QueryDatabase(sql);
	if (!result.Success()) return Unavailable();
	json rows = json::array();
	for (auto r = result.begin(); r != result.end() && rows.size() < 50; ++r) {
		auto str = [&](int i) { return r[i] ? std::string(r[i]) : std::string(); };
		if (logs) rows.push_back({{"id", str(0)}, {"at", str(1)}, {"node", str(2)}, {"process", str(3)},
			{"kind", str(4)}, {"pid", str(5)}, {"exit", str(6)}, {"signal", str(7)}, {"zone", str(8)}});
		else rows.push_back({{"id", std::stoul(str(0))}, {"name", str(1)}, {"status", str(2)},
			{"action", str(3) != "0" ? "" : str(2) == "0" ? "ban" : str(2) == "-2" && str(4) == "1" ? "unban" : ""}});
	}
	return Ok({{"rows", rows}, {"more", result.RowCount() > 50}});
}
} // namespace

void RegisterOperations(http::Router& router, Services& s)
{
	router.AddSession("GET", "players", auth::kPlayersRead, [&s](Request& req, Reply reply) {
		Page page;
		if (!page.Read(req)) return reply(Invalid());
		if (!s.world || !s.world->Connected()) return reply(Unavailable());
		s.world->Request("players.list", {{"q", page.query}, {"offset", page.offset},
			{"manage", bool(req.caller->perms & auth::kPlayersManage)}},
			[reply](WorldLink::Result r) { reply(WorldAnswer(r)); }, 5000);
	});
	router.AddSession("POST", "players/action", auth::kPlayersManage, [&s](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id;
		std::string action;
		auto key = StringField(*body, "selection").value_or("");
		auto msg = StringField(*body, "message").value_or("");
		if (!Input(*body, id, action) || (action != "kick" && action != "message") ||
			key.empty() || key.size() > 24 || key.find_first_not_of("0123456789") != std::string::npos ||
			(action == "message" && msg.empty()) || msg.size() > 200 ||
			std::any_of(msg.begin(), msg.end(), [](unsigned char c){ return c < 32 || c == 127; })) return reply(Invalid());
		auto e = Entry(req, "player", id, action);
		auto finish = [&s, e, reply](WorldLink::Result r) mutable {
			if (!r.answered || r.status != protocol::Status::Ok) e.result = "failed";
			e.message = r.answered ? protocol::StatusName(r.status) : "outcome unknown";
			s.workers.Then<bool>(s.loop, [e](WorkerContext& ctx) {
				return ctx.connected && ctx.store && ctx.store->WriteAudit(e);
			}, [r, reply](bool ok) {
				reply(ok ? WorldAnswer(r) : Response::Error(503, "audit_failed", "Audit failed. Check player state before retrying."));
			});
		};
		if (!s.world || !s.world->Connected()) return finish(WorldLink::Result{});
		s.world->Request("players.action", {{"id", id}, {"selection", key}, {"action", action}, {"message", msg}}, finish, 5500);
	});
	router.AddSession("GET", "rules", auth::kRulesRead, [&s](Request&, Reply reply) {
		if (!s.world || !s.world->Connected()) return reply(Unavailable());
		s.world->Request("rules.list", json::object(), [&s, reply](WorldLink::Result r) {
			if (!r.answered || r.status != protocol::Status::Ok) return reply(WorldAnswer(r));
			s.workers.Then<Response>(s.loop, [body = r.body](WorkerContext& ctx) {
				if (!ctx.connected) return Unavailable();
				auto stored = ctx.db.QueryDatabase(fmt::format(
					"SELECT rule_name,rule_value FROM rule_values WHERE ruleset_id={}", body.value("id", 0)));
				if (!stored.Success()) return Unavailable();
				json values = json::object();
				for (auto row = stored.begin(); row != stored.end(); ++row)
					if (row[0] && row[1] && body.at("values").contains(row[0])) values[row[0]] = row[1];
				auto out = body;
				out["stored"] = std::move(values);
				return Ok(out);
			}, reply);
		}, 5000);
	});
	for (bool logs : {false, true}) {
		router.AddSession("GET", logs ? "logs" : "accounts", logs ? auth::kLogsRead : auth::kAccountsRead,
			[&s, logs](Request& req, Reply reply) {
				Page page;
				if (!page.Read(req)) return reply(Invalid());
				s.workers.Then<Response>(s.loop, [page, logs](WorkerContext& ctx) { return Browse(ctx, page, logs); }, reply);
			});
	}
	router.AddSession("POST", "accounts/moderate", auth::kAccountsManage, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id;
		std::string action;
		if (!Input(*body, id, action) || (action != "ban" && action != "unban")) return reply(Invalid());
		auto e = Entry(req, "account", id, action);
		s.workers.Then<Response>(s.loop, [id, action, e](WorkerContext& ctx) {
			return Moderate(ctx, id, action == "ban", e);
		}, reply);
	});
}
} // namespace hs::control::api
